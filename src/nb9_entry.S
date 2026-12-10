/* SPDX-License-Identifier: MIT */
/*
 * nb9_entry.S - sys_call_table[__NR_ioctl] trampoline.
 *
 * This lives in its own translation unit so it can be a real (non-naked)
 * assembly symbol: the return path for every ioctl that is NOT one of our
 * commands must not leave a frame inside this module.  If it did, a task
 * blocked in the original handler (binder and friends are common) would still
 * have a return address into module text, and rmmod would free that text
 * under it.  A tail branch keeps such tasks entirely inside the kernel.
 *
 *   x0 = struct pt_regs *
 *   regs[1] (offset 8) = ioctl request
 *   regs[2] (offset 16) = ioctl argument
 */
#include <linux/linkage.h>

#define NB9_CMD_LO 601
#define NB9_CMD_HI 630

	.text
ENTRY(nb9_entry)
	ldr	x1, [x0, #8]
	sub	x1, x1, #NB9_CMD_LO
	cmp	x1, #(NB9_CMD_HI - NB9_CMD_LO)
	b.hi	1f

	/* Our command: a normal call is fine, handlers are bounded and are
	 * accounted for by nb9_active before this module can be unloaded. */
	b	nb9_dispatch_regs

1:
	/* Someone else's ioctl: tail-call the real handler. */
	adrp	x16, nb9_orig_ioctl
	ldr	x16, [x16, #:lo12:nb9_orig_ioctl]
	br	x16
ENDPROC(nb9_entry)
