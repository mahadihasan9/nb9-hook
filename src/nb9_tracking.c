// SPDX-License-Identifier: MIT
/*
 * nb9_tracking.c - 614 / 627 tracking data.
 *
 * The tracking payload is stored so clients that use it as a "last aim
 * vector" keep working, and it is applied inside the breakpoint overflow
 * handler when the hit address matches.  Writing floats into x0..x2 is the
 * convention used by the NB9 clients for aim updates; clients that only set
 * the state (is_active=false) are unaffected.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/uaccess.h>
#include <linux/ptrace.h>

#include "nb9.h"

struct nb9_tracking_state nb9_tracking;

void nb9_tracking_set(u64 uarg)
{
	TRACKING_DATA d;

	if (!uarg)
		return;
	if (copy_from_user(&d, (void __user *)uarg, sizeof(d)))
		return;

	nb9_tracking.active = d.is_active ? true : false;
	nb9_tracking.bp_addr = d.bp_addr;
	memcpy(&nb9_tracking.x, &d.x, sizeof(nb9_tracking.x));
	memcpy(&nb9_tracking.y, &d.y, sizeof(nb9_tracking.y));
	memcpy(&nb9_tracking.z, &d.z, sizeof(nb9_tracking.z));
}

void nb9_tracking_apply(struct pt_regs *regs, u64 addr)
{
	if (!regs || !nb9_tracking.active)
		return;
	if (nb9_tracking.bp_addr && nb9_tracking.bp_addr != addr)
		return;

	regs->regs[0] = (regs->regs[0] & ~0xffffffffULL) | nb9_tracking.x;
	regs->regs[1] = (regs->regs[1] & ~0xffffffffULL) | nb9_tracking.y;
	regs->regs[2] = (regs->regs[2] & ~0xffffffffULL) | nb9_tracking.z;
}
