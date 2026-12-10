// SPDX-License-Identifier: MIT
/*
 * nb9_hook.c - 615..619 inline/PTE hook observation point.
 *
 * On 4.19 the safe implementation of the NB9 "PTE hook" is an execute
 * hardware breakpoint on the requested user address.  The overflow handler
 * captures the full register file and applies the HOOK_SET_ROT register
 * recipe (command 4).  Command 2 means capture-only, command 3 is accepted
 * as a kernel-copy request and recorded; command 4 writes the stack_rot
 * triples (reg, value, width) into the task's registers.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/sched.h>
#include <linux/uaccess.h>
#include <linux/err.h>
#include <linux/spinlock.h>

#include "nb9.h"

long nb9_cmd_hook_attach(u64 uarg)
{
	HOOK_ATTACH a;
	struct nb9_bp *bp;
	int ret;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&a, (void __user *)uarg, sizeof(a)))
		return -EFAULT;
	if (a.pid <= 0 || !a.target_addr)
		return -EINVAL;
	if (a.target_addr & 3)
		return -EINVAL;

	if (nb9_hook_bp)
		nb9_bp_destroy(nb9_hook_bp);

	bp = nb9_bp_create(a.pid, a.target_addr, HW_BP_TYPE_X,
			   HW_BREAKPOINT_LEN_4, false, true);
	if (IS_ERR(bp))
		return PTR_ERR(bp);

	nb9_hook_bp = bp;
	ret = nb9_bp_enable(bp);
	if (ret) {
		nb9_bp_destroy(bp);
		return ret;
	}
	return 0;
}

long nb9_cmd_hook_detach(void)
{
	if (nb9_hook_bp)
		nb9_bp_destroy(nb9_hook_bp);
	return 0;
}

long nb9_cmd_hook_set_rot(u64 uarg)
{
	HOOK_SET_ROT r;
	unsigned long flags;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&r, (void __user *)uarg, sizeof(r)))
		return -EFAULT;
	if (r.stack_count > STACK_ROT_MAX)
		return -EINVAL;
	if (!nb9_hook_bp)
		return -ENOENT;

	spin_lock_irqsave(&nb9_hook_bp->lock, flags);
	memcpy(&nb9_hook_bp->rot, &r, sizeof(r));
	spin_unlock_irqrestore(&nb9_hook_bp->lock, flags);
	return 0;
}

long nb9_cmd_hook_status(u64 uarg)
{
	HOOK_STATUS st;
	unsigned long flags;

	if (!uarg)
		return -EINVAL;

	memset(&st, 0, sizeof(st));

	if (nb9_hook_bp) {
		spin_lock_irqsave(&nb9_hook_bp->lock, flags);
		st.active = 1;
		st.armed = nb9_hook_bp->enabled ? 1 : 0;
		st.pid = nb9_hook_bp->pid;
		st.vaddr = nb9_hook_bp->addr;
		st.target_addr = nb9_hook_bp->addr;
		memcpy(st.rot, nb9_hook_bp->rot.rot, sizeof(st.rot));
		memcpy(st.stack_rot, nb9_hook_bp->rot.stack_rot,
		       sizeof(st.stack_rot));
		st.stack_count = nb9_hook_bp->rot.stack_count;
		st.stack_offset = nb9_hook_bp->rot.stack_offset;
		st.hit_count = nb9_hook_bp->hit_count;
		st.captured_x0 = nb9_hook_bp->captured_x0;
		spin_unlock_irqrestore(&nb9_hook_bp->lock, flags);
	}

	if (copy_to_user((void __user *)uarg, &st, sizeof(st)))
		return -EFAULT;
	return 0;
}

long nb9_cmd_hook_readreg(u64 uarg)
{
	HOOK_READ_REG rr;
	unsigned long flags;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&rr, (void __user *)uarg, sizeof(rr)))
		return -EFAULT;
	if (rr.reg_idx > 30)
		return -EINVAL;
	if (!nb9_hook_bp)
		return -ENOENT;

	spin_lock_irqsave(&nb9_hook_bp->lock, flags);
	rr.value = nb9_hook_bp->last_regs[rr.reg_idx];
	rr.hit_count = nb9_hook_bp->hit_count;
	spin_unlock_irqrestore(&nb9_hook_bp->lock, flags);

	if (copy_to_user((void __user *)uarg, &rr, sizeof(rr)))
		return -EFAULT;
	return 0;
}
