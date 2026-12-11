// SPDX-License-Identifier: MIT
/*
 * nb9_main.c - module entry, sys_call_table hook and ioctl dispatcher.
 *
 * The clients talk to the driver with ioctl(0, 601..630, arg).  We replace
 * sys_call_table[__NR_ioctl] with our wrapper and hand every other command
 * to the original __arm64_sys_ioctl.  Replacing the table entry (a data
 * pointer) is much safer than patching kernel text; the .rodata page is made
 * writable for the single store and restored immediately afterwards.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/err.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/atomic.h>
#include <linux/mutex.h>
#include <asm/syscall.h>
#include <asm/unistd.h>
#include <asm/pgtable.h>
#include <asm/tlbflush.h>

#include "nb9.h"

extern const syscall_fn_t sys_call_table[];

syscall_fn_t nb9_orig_ioctl;
static bool nb9_installed;
static atomic_t nb9_active = ATOMIC_INIT(0);

extern long nb9_entry(const struct pt_regs *regs);
long nb9_dispatch_regs(const struct pt_regs *regs);

/* ------------------------------------------------------------------ */
/* .rodata PTE flip for the single sys_call_table slot                 */
/* ------------------------------------------------------------------ */
/*
 * We only ever touch sys_call_table[__NR_ioctl], so remembering the exact
 * original entry is simpler (and safer) than trying to reconstruct the old
 * protection on the way out: some kernels leave .data..ro_after_init
 * writable, and blindly wrprotecting it would be wrong.
 */
static u64 nb9_saved_entry;
static bool nb9_saved_is_pmd;
static unsigned long nb9_saved_addr;
static bool nb9_saved_valid;

int nb9_page_set_writable(unsigned long addr, bool writable)
{
	pgd_t *pgd;
	p4d_t *p4d;
	pud_t *pud;
	pmd_t *pmd;

	pgd = pgd_offset_k(addr);
	if (pgd_none(*pgd) || pgd_bad(*pgd))
		return -EFAULT;

	p4d = p4d_offset(pgd, addr);
	if (p4d_none(*p4d) || p4d_bad(*p4d))
		return -EFAULT;

	pud = pud_offset(p4d, addr);
	if (pud_none(*pud))
		return -EFAULT;

	pmd = pmd_offset(pud, addr);
	if (pmd_none(*pmd))
		return -EFAULT;

	if (pmd_sect(*pmd)) {
		pmd_t p = READ_ONCE(*pmd);

		if (writable) {
			if (!nb9_saved_valid || nb9_saved_addr != addr) {
				nb9_saved_entry = pmd_val(p);
				nb9_saved_is_pmd = true;
				nb9_saved_addr = addr;
				nb9_saved_valid = true;
			}
			p = pmd_mkwrite(p);
		} else if (nb9_saved_valid && nb9_saved_is_pmd &&
			   nb9_saved_addr == addr) {
			p = __pmd(nb9_saved_entry);
		} else {
			p = pmd_wrprotect(p);
		}
		set_pmd(pmd, p);
	} else {
		pte_t *pte;
		pte_t p;

		pte = pte_offset_kernel(pmd, addr);
		if (pte_none(*pte) || !pte_present(*pte))
			return -EFAULT;

		p = READ_ONCE(*pte);
		if (writable) {
			if (!nb9_saved_valid || nb9_saved_addr != addr) {
				nb9_saved_entry = pte_val(p);
				nb9_saved_is_pmd = false;
				nb9_saved_addr = addr;
				nb9_saved_valid = true;
			}
			p = pte_mkwrite(p);
		} else if (nb9_saved_valid && !nb9_saved_is_pmd &&
			   nb9_saved_addr == addr) {
			p = __pte(nb9_saved_entry);
		} else {
			p = pte_wrprotect(p);
		}
		set_pte(pte, p);
	}

	__flush_tlb_kernel_pgtable(addr);
	return 0;
}

static int nb9_install_hook(void)
{
	unsigned long slot = (unsigned long)&sys_call_table[__NR_ioctl];
	int ret;

	if (nb9_installed)
		return 0;

	nb9_orig_ioctl = READ_ONCE(sys_call_table[__NR_ioctl]);
	if (!nb9_orig_ioctl)
		return -EINVAL;

	ret = nb9_page_set_writable(slot, true);
	if (ret)
		return ret;

	WRITE_ONCE(*(syscall_fn_t *)slot, nb9_entry);

	if (nb9_page_set_writable(slot, false))
		pr_err(NB9_NAME ": .rodata left writable after install\n");
	nb9_installed = true;
	return 0;
}

static void nb9_uninstall_hook(void)
{
	unsigned long slot = (unsigned long)&sys_call_table[__NR_ioctl];

	if (!nb9_installed)
		return;

	if (nb9_page_set_writable(slot, true) == 0) {
		WRITE_ONCE(*(syscall_fn_t *)slot, nb9_orig_ioctl);
		if (nb9_page_set_writable(slot, false)) {
			pr_err(NB9_NAME ": .rodata restore failed, retrying\n");
			nb9_page_set_writable(slot, false);
		}
	}
	nb9_installed = false;
}

/* ------------------------------------------------------------------ */
/* dispatcher                                                          */
/* ------------------------------------------------------------------ */
static long nb9_dispatch(unsigned int cmd, u64 arg)
{
	switch (cmd) {
	case OP_CMD_READ:
		return nb9_cmd_copy(false, false, arg);
	case OP_CMD_WRITE:
		return nb9_cmd_copy(true, false, arg);
	case OP_CMD_READ_SAFE:
		return nb9_cmd_copy(false, true, arg);
	case OP_CMD_WRITE_SAFE:
		return nb9_cmd_copy(true, true, arg);
	case OP_CMD_BASE:
		return nb9_cmd_base(arg);
	case OP_CMD_GETPID:
		return nb9_cmd_getpid();

	case OP_CMD_HIDE_PROCESS:
		return nb9_cmd_hide();
	case OP_CMD_RECOVER_PROCESS:
		return nb9_cmd_recover();
	case OP_CMD_UN_HOOK:
		nb9_bp_clear(false, false);
		nb9_bp_clear(true, false);
		nb9_bp_clear(false, true);
		nb9_cmd_touch_destroy();
		nb9_uninstall_hook();
		return 0;

	case OP_CMD_GYRO:
		return nb9_cmd_gyro(arg);

	case OP_CMD_HWBP_ADD:
		return nb9_cmd_bp_add(arg, false);
	case OP_CMD_HWBP_ENABLE:
		return nb9_cmd_bp_enable(arg, false);
	case OP_CMD_HWBP_DISABLE:
		return nb9_cmd_bp_disable(arg, false);
	case OP_CMD_HWBP_CLEAR:
		nb9_bp_clear(false, false);
		return 0;
	case OP_CMD_HWBP_GET_HITS:
		return nb9_cmd_bp_hits(arg, false);
	case OP_CMD_UPDATE_TRACKING:
		nb9_tracking_set(arg);
		return 0;

	case OP_CMD_HOOK_ATTACH:
		return nb9_cmd_hook_attach(arg);
	case OP_CMD_HOOK_DETACH:
		return nb9_cmd_hook_detach();
	case OP_CMD_HOOK_SET_ROT:
		return nb9_cmd_hook_set_rot(arg);
	case OP_CMD_HOOK_STATUS:
		return nb9_cmd_hook_status(arg);
	case OP_CMD_HOOK_READREG:
		return nb9_cmd_hook_readreg(arg);

	case OP_CMD_BRK_ADD:
		return nb9_cmd_bp_add(arg, true);
	case OP_CMD_BRK_ENABLE:
		return nb9_cmd_bp_enable(arg, true);
	case OP_CMD_BRK_DISABLE:
		return nb9_cmd_bp_disable(arg, true);
	case OP_CMD_BRK_CLEAR:
		nb9_bp_clear(true, false);
		return 0;
	case OP_CMD_BRK_GET_HITS:
		return nb9_cmd_bp_hits(arg, true);
	case OP_CMD_BRK_UPDATE_TRACKING:
		nb9_tracking_set(arg);
		return 0;

	case OP_CMD_TOUCH_INIT:
		return nb9_cmd_touch_init(arg);
	case OP_CMD_TOUCH_EVENT:
		return nb9_cmd_touch_event(arg);
	case OP_CMD_TOUCH_DESTROY:
		return nb9_cmd_touch_destroy();

	default:
		return -ENOSYS;
	}
}

long nb9_dispatch_regs(const struct pt_regs *regs)
{
	unsigned int cmd = (unsigned int)regs->regs[1];
	long ret;

	/* Reached only for 601..630 (see nb9_entry.S).  One command at a
	 * time: the handlers sleep (copy_from_user, access_process_vm) and
	 * the hook/hide/breakpoint state is not designed for concurrent
	 * mutation.  The handler runs in process context, so a mutex is
	 * allowed here.  nb9_exit() waits for this counter before freeing
	 * the module. */
	atomic_inc(&nb9_active);
	mutex_lock(&nb9_cmd_mutex);
	ret = nb9_dispatch(cmd, regs->regs[2]);
	mutex_unlock(&nb9_cmd_mutex);
	atomic_dec(&nb9_active);
	return ret;
}

/* ------------------------------------------------------------------ */
/* module entry                                                        */
/* ------------------------------------------------------------------ */
static int __init nb9_init(void)
{
	int ret;

	NB9_ABI_CHECKS();

	/* nb9_entry.S compares against these literals. */
	BUILD_BUG_ON(OP_CMD_READ != 601);
	BUILD_BUG_ON(OP_CMD_TOUCH_DESTROY != 630);

	nb9_proc_init();
	nb9_gyro_init();

	ret = nb9_install_hook();
	if (ret) {
		pr_err(NB9_NAME ": cannot hook sys_ioctl: %d\n", ret);
		nb9_gyro_exit();
		nb9_proc_exit();
		return ret;
	}

	pr_info(NB9_NAME ": ready (ABI 601..630, sys_ioctl hooked)\n");
	return 0;
}

static void __exit nb9_exit(void)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(30000);
	bool warned = false;

	/* Stop new calls from entering our text first.  A task that loaded
	 * the table entry just before the restore is not yet counted, so the
	 * wait has to cover that window too: the counter is re-checked in a
	 * loop after the restore, not just once.  Every handler is bounded
	 * (copy_from_user / access_process_vm / perf), so a long wait is
	 * only reached if the process is already wedged; we still cap it so
	 * rmmod can never hang forever.  Use a wall-clock deadline: a
	 * fixed iteration count with msleep(1) stretches to minutes on
	 * loaded devices because msleep() rounds up to a timer tick. */
	nb9_uninstall_hook();
	synchronize_sched();

	/* A task may have fetched the old table entry just before the
	 * restore and not yet reached nb9_dispatch_regs().  Give it a short
	 * grace window so nb9_active reflects it before the wait loop below
	 * decides there is nothing in flight. */
	msleep(100);

	while (atomic_read(&nb9_active) && time_before(jiffies, deadline)) {
		if (!warned &&
		    time_after(jiffies, deadline - msecs_to_jiffies(25000))) {
			pr_warn(NB9_NAME ": unload waiting for in-flight ioctl\n");
			warned = true;
		}
		msleep(20);
	}
	if (atomic_read(&nb9_active))
		pr_warn(NB9_NAME ": %d ioctl still active, unloading anyway\n",
			atomic_read(&nb9_active));
	synchronize_sched();

	nb9_bp_clear(false, false);
	nb9_bp_clear(true, false);
	nb9_bp_clear(false, true);
	nb9_touch_exit();
	nb9_gyro_exit();
	nb9_proc_exit();
	pr_info(NB9_NAME ": unloaded\n");
}

module_init(nb9_init);
module_exit(nb9_exit);

MODULE_LICENSE("Dual MIT/GPL");
MODULE_AUTHOR("nb9-hook contributors");
MODULE_DESCRIPTION("NB9 601..630 ioctl ABI for Linux 4.19 arm64 (educational)");
MODULE_VERSION("1.0.0");
