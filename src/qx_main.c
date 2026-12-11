// SPDX-License-Identifier: MIT
/*
 * qx_main.c - "QX" (Aloha Qx9-10) compatible character device driver.
 *
 * This is the second ABI family found in the vendor drops: instead of
 * hooking sys_call_table[__NR_ioctl], the driver registers a char device and
 * the client opens /dev/<random> and sends the command numbers 0x800..0x812.
 *
 * The rest of the engine (hardware breakpoints, memory access, hide/recover,
 * gyro and tracking) is shared with the NB9 module; the wire structures are
 * byte-for-byte identical, only MODULE_BASE is smaller (24 vs 32 bytes) and
 * the command numbering differs.
 *
 * The installer starts a small helper process whose argv[0] lives at
 * /data/<6 lowercase letters> and which keeps the driver open as fd 3.  That
 * is exactly what the QX client discovers: it reads /proc/<pid>/fd/3 to get
 * major/minor, mknods the node and talks to this driver.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/pid.h>
#include <linux/string.h>
#include <linux/dcache.h>
#include <linux/mutex.h>
#include <linux/atomic.h>
#include <linux/jiffies.h>
#include <linux/delay.h>

#include "nb9.h"

/* ------------------------------------------------------------------ */
/* QX command numbers                                                  */
/* ------------------------------------------------------------------ */
#define QX_INIT_KEY        0x800
#define QX_READ_MEM        0x801
#define QX_WRITE_MEM       0x802
#define QX_MODULE_BASE     0x803
#define QX_HIDE_PROCESS    0x804
#define QX_RECOVER_PROCESS 0x805
#define QX_GYRO            0x806
#define QX_HWBP_ADD        0x807
#define QX_HWBP_GET_HITS   0x808
#define QX_HWBP_ENABLE     0x809
#define QX_HWBP_CLEAR      0x810
#define QX_HWBP_DISABLE    0x811
#define QX_UPDATE_TRACKING 0x812

/* QX MODULE_BASE is naturally aligned: 4 + 4 pad + 8 + 8 = 24 bytes. */
struct qx_module_base {
	s32 pid;
	s32 pad;
	u64 name;
	u64 base;
};

static int qx_major = -1;
static bool qx_key_seen;
static atomic_t qx_active = ATOMIC_INIT(0);
static bool qx_dying;

/* ------------------------------------------------------------------ */
/* OP_MODULE_BASE (24-byte variant)                                    */
/* ------------------------------------------------------------------ */
long qx_cmd_base(u64 uarg)
{
	struct qx_module_base mb;
	struct task_struct *task;
	struct mm_struct *mm;
	struct vm_area_struct *vma;
	char wanted[256];
	const char *base_name;
	u64 best = 0;
	bool found = false;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&mb, (void __user *)uarg, sizeof(mb)))
		return -EFAULT;
	if (!mb.name)
		return -EINVAL;

	memset(wanted, 0, sizeof(wanted));
	if (strncpy_from_user(wanted, (void __user *)mb.name,
			      sizeof(wanted) - 1) < 0)
		return -EFAULT;
	if (!wanted[0])
		return -EINVAL;

	base_name = strrchr(wanted, '/');
	base_name = base_name ? base_name + 1 : wanted;

	task = nb9_task_get(mb.pid);
	if (!task)
		return -ESRCH;
	mm = get_task_mm(task);
	if (!mm) {
		nb9_task_put(task);
		return -ESRCH;
	}

	down_read(&mm->mmap_lock);
	for (vma = mm->mmap; vma; vma = vma->vm_next) {
		const char *dn;
		u64 cand;

		if (!vma->vm_file)
			continue;
		dn = vma->vm_file->f_path.dentry->d_name.name;
		if (strcmp(dn, wanted) && strcmp(dn, base_name))
			continue;

		cand = vma->vm_start;
		if (vma->vm_pgoff) {
			u64 off = (u64)vma->vm_pgoff << PAGE_SHIFT;

			if (off > vma->vm_start)
				continue;
			cand -= off;
		}
		if (!found || cand < best) {
			best = cand;
			found = true;
		}
	}
	up_read(&mm->mmap_lock);
	mmput(mm);
	nb9_task_put(task);

	if (!found)
		return -ENOENT;

	mb.base = best;
	if (copy_to_user((void __user *)uarg, &mb, sizeof(mb)))
		return -EFAULT;
	return 0;
}

/* ------------------------------------------------------------------ */
/* ioctl                                                               */
/* ------------------------------------------------------------------ */
static long qx_do_ioctl(unsigned int cmd, unsigned long arg)
{
	switch (cmd) {
	case QX_INIT_KEY:
		/* The client sends a NUL-terminated key in a 0x100 buffer.
		 * We accept any key; APatch/SELinux is the real gate. */
		qx_key_seen = true;
		return 0;

	case QX_READ_MEM:
		return nb9_cmd_copy(false, false, arg);
	case QX_WRITE_MEM:
		return nb9_cmd_copy(true, false, arg);
	case QX_MODULE_BASE:
		return qx_cmd_base(arg);

	case QX_HIDE_PROCESS:
		return nb9_cmd_hide();
	case QX_RECOVER_PROCESS:
		return nb9_cmd_recover();
	case QX_GYRO:
		return nb9_cmd_gyro(arg);

	case QX_HWBP_ADD:
		return nb9_cmd_bp_add(arg, false);
	case QX_HWBP_ENABLE:
		return nb9_cmd_bp_enable(arg, false);
	case QX_HWBP_DISABLE:
		return nb9_cmd_bp_disable(arg, false);
	case QX_HWBP_CLEAR:
		nb9_bp_clear(false, false);
		return 0;
	case QX_HWBP_GET_HITS:
		return nb9_cmd_bp_hits(arg, false);
	case QX_UPDATE_TRACKING:
		nb9_tracking_set(arg);
		return 0;

	default:
		return -ENOTTY;
	}
}

static long qx_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	long ret;

	atomic_inc(&qx_active);
	if (READ_ONCE(qx_dying)) {
		atomic_dec(&qx_active);
		return -ENODEV;
	}

	mutex_lock(&nb9_cmd_mutex);
	ret = qx_do_ioctl(cmd, arg);
	mutex_unlock(&nb9_cmd_mutex);
	atomic_dec(&qx_active);
	return ret;
}

static const struct file_operations qx_fops = {
	.owner          = THIS_MODULE,
	.unlocked_ioctl = qx_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl   = qx_ioctl,
#endif
};

/* ------------------------------------------------------------------ */
/* module entry                                                        */
/* ------------------------------------------------------------------ */
static int __init qx_init(void)
{
	int ret;

	NB9_ABI_CHECKS();
	BUILD_BUG_ON(sizeof(struct qx_module_base) != 24);

	qx_major = register_chrdev(0, "qx", &qx_fops);
	if (qx_major < 0) {
		pr_err("qx: register_chrdev failed: %d\n", qx_major);
		return qx_major;
	}

	nb9_proc_init();
	nb9_gyro_init();

	pr_info("qx: ready (major %d, commands 0x800..0x812)\n", qx_major);
	return 0;
}

static void __exit qx_exit(void)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(30000);

	/* Stop new ioctls (including ones on already-open fds), then drop
	 * the device before freeing any shared state. */
	WRITE_ONCE(qx_dying, true);
	if (qx_major >= 0)
		unregister_chrdev(qx_major, "qx");

	while (atomic_read(&qx_active) && time_before(jiffies, deadline))
		msleep(20);
	if (atomic_read(&qx_active))
		pr_warn("qx: %d ioctl still active, unloading anyway\n",
			atomic_read(&qx_active));
	synchronize_sched();

	mutex_lock(&nb9_cmd_mutex);
	nb9_bp_clear(false, false);
	nb9_gyro_exit();
	nb9_proc_exit();
	mutex_unlock(&nb9_cmd_mutex);
	qx_major = -1;
	pr_info("qx: unloaded\n");
}

module_init(qx_init);
module_exit(qx_exit);

MODULE_LICENSE("Dual MIT/GPL");
MODULE_AUTHOR("nb9-hook contributors");
MODULE_DESCRIPTION("QX 0x800..0x812 char-device ABI for Linux 4.19 arm64");
MODULE_VERSION("1.0.0");
