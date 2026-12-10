// SPDX-License-Identifier: MIT
/*
 * nb9_mem.c - process memory access (601/602/620/621) and ELF base (603).
 *
 * access_process_vm() is used for cross-process copies.  Writes pass
 * FOLL_FORCE so that read-only private executable pages can be patched the
 * same way ptrace POKETEXT does (this is what the clients expect when they
 * write to a module's .text).
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/pid.h>
#include <linux/string.h>
#include <linux/dcache.h>
#include <linux/fs.h>

#include "nb9.h"

#define NB9_COPY_MAX (64u * 1024u * 1024u)

struct task_struct *nb9_task_get(s32 pid)
{
	struct pid *p;
	struct task_struct *task;

	if (pid <= 0)
		return NULL;

	p = find_get_pid(pid);
	if (!p)
		return NULL;

	task = get_pid_task(p, PIDTYPE_PID);
	put_pid(p);
	return task;
}

void nb9_task_put(struct task_struct *task)
{
	if (task)
		put_task_struct(task);
}

static int nb9_copy_chunk(struct task_struct *task, u64 addr, void *kbuf,
			  int len, bool write)
{
	unsigned int flags = write ? (FOLL_WRITE | FOLL_FORCE) : 0;

	return access_process_vm(task, (unsigned long)addr, kbuf, len, flags);
}

long nb9_cmd_copy(bool write, bool safe, u64 uarg)
{
	COPY_MEMORY cm;
	struct task_struct *task;
	void *kbuf;
	u64 done = 0;
	long ret = 0;
	void __user *ubuf;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&cm, (void __user *)uarg, sizeof(cm)))
		return -EFAULT;
	if (!cm.addr || !cm.buffer || !cm.size)
		return -EINVAL;
	if (cm.size > NB9_COPY_MAX)
		return -EINVAL;

	task = nb9_task_get(cm.pid);
	if (!task)
		return -ESRCH;

	kbuf = kmalloc(NB9_CHUNK, GFP_KERNEL);
	if (!kbuf) {
		nb9_task_put(task);
		return -ENOMEM;
	}

	ubuf = (void __user *)cm.buffer;

	while (done < cm.size) {
		int chunk = min_t(u64, cm.size - done, NB9_CHUNK);
		int n;

		if (write) {
			if (copy_from_user(kbuf, ubuf + done, chunk)) {
				ret = -EFAULT;
				break;
			}
			n = nb9_copy_chunk(task, cm.addr + done, kbuf, chunk,
					   true);
		} else {
			n = nb9_copy_chunk(task, cm.addr + done, kbuf, chunk,
					   false);
			if (n > 0 && copy_to_user(ubuf + done, kbuf, n)) {
				ret = -EFAULT;
				break;
			}
		}

		if (n <= 0) {
			ret = -EFAULT;
			break;
		}
		done += n;
		if (n < chunk)
			break;
	}

	kfree(kbuf);
	nb9_task_put(task);

	if (ret)
		return ret;
	if (safe && done != cm.size)
		return -EFAULT;
	if (done != cm.size)
		return -EFAULT;
	return 0;
}

/* ------------------------------------------------------------------ */
/* OP_CMD_BASE: lowest load address of a named file mapping            */
/* ------------------------------------------------------------------ */
static bool nb9_name_match(const char *dentry_name, const char *wanted,
			   const char *wanted_base)
{
	if (wanted_base && wanted_base[0] && !strcmp(dentry_name, wanted_base))
		return true;
	if (!strcmp(dentry_name, wanted))
		return true;
	return false;
}

long nb9_cmd_base(u64 uarg)
{
	MODULE_BASE mb;
	struct task_struct *task;
	struct mm_struct *mm;
	struct vm_area_struct *vma;
	char wanted[256];
	const char *base_name;
	u64 found[64];
	int nfound = 0;
	int i, j;
	long ret = 0;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&mb, (void __user *)uarg, sizeof(mb)))
		return -EFAULT;

	memset(wanted, 0, sizeof(wanted));
	if (!mb.name)
		return -EINVAL;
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
		if (!nb9_name_match(dn, wanted, base_name))
			continue;

		cand = vma->vm_start;
		if (vma->vm_pgoff) {
			u64 off = (u64)vma->vm_pgoff << PAGE_SHIFT;
			if (off > vma->vm_start)
				continue;
			cand -= off;
		}

		for (i = 0; i < nfound; i++)
			if (found[i] == cand)
				break;
		if (i != nfound || nfound >= ARRAY_SIZE(found))
			continue;
		found[nfound++] = cand;
	}
	up_read(&mm->mmap_lock);
	mmput(mm);
	nb9_task_put(task);

	if (!nfound) {
		ret = -ENOENT;
		goto out;
	}

	/* ascending order, stable and tiny */
	for (i = 1; i < nfound; i++) {
		u64 key = found[i];
		for (j = i - 1; j >= 0 && found[j] > key; j--)
			found[j + 1] = found[j];
		found[j + 1] = key;
	}

	if (mb.index < 0 || mb.index >= nfound) {
		ret = -ENOENT;
		goto out;
	}

	mb.base = found[mb.index];
	if (copy_to_user((void __user *)uarg, &mb, sizeof(mb)))
		ret = -EFAULT;

out:
	return ret;
}

long nb9_cmd_getpid(void)
{
	return (long)task_tgid_vnr(current);
}
