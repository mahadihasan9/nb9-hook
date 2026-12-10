// SPDX-License-Identifier: MIT
/*
 * nb9_bp.c - hardware breakpoints (609..613), emulated software BRK
 *            breakpoints (622..627) and the inline-hook observation point
 *            (615..619).
 *
 * All three features are built on perf user breakpoints.  That keeps them
 * independent of text patching and safe on 4.19 where text_poke() is not
 * exported.  The register modification fields of HW_BP_INFO/BRK_BP_INFO are
 * applied in the overflow handler before the target resumes.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/err.h>
#include <linux/mutex.h>
#include <linux/list.h>
#include <linux/spinlock.h>
#include <linux/perf_event.h>
#include <linux/hw_breakpoint.h>
#include <linux/sched.h>

#include "nb9.h"

static LIST_HEAD(nb9_bps);
static DEFINE_MUTEX(nb9_bps_mutex);
DEFINE_MUTEX(nb9_cmd_mutex);

struct nb9_bp *nb9_hook_bp;

static int nb9_bp_type_to_hw(s32 type)
{
	switch (type) {
	case HW_BP_TYPE_R:
		return HW_BREAKPOINT_R;
	case HW_BP_TYPE_W:
		return HW_BREAKPOINT_W;
	case HW_BP_TYPE_RW:
		return HW_BREAKPOINT_RW;
	case HW_BP_TYPE_X:
		return HW_BREAKPOINT_X;
	default:
		return -1;
	}
}

struct nb9_bp *nb9_bp_find(s32 pid, u64 addr, bool is_brk, bool is_hook)
{
	struct nb9_bp *bp;

	list_for_each_entry(bp, &nb9_bps, node) {
		if (bp->pid == pid && bp->addr == addr &&
		    bp->is_brk == is_brk && bp->is_hook == is_hook)
			return bp;
	}
	return NULL;
}

struct nb9_bp *nb9_bp_create(s32 pid, u64 addr, s32 type, s32 len,
			     bool is_brk, bool is_hook)
{
	struct nb9_bp *bp;
	struct task_struct *task;

	if (pid <= 0 || !addr)
		return ERR_PTR(-EINVAL);
	if (nb9_bp_type_to_hw(type) < 0)
		return ERR_PTR(-EINVAL);
	if (type == HW_BP_TYPE_X && (addr & 3))
		return ERR_PTR(-EINVAL);

	task = nb9_task_get(pid);
	if (!task)
		return ERR_PTR(-ESRCH);

	bp = kzalloc(sizeof(*bp), GFP_KERNEL);
	if (!bp) {
		nb9_task_put(task);
		return ERR_PTR(-ENOMEM);
	}

	bp->pid = pid;
	bp->addr = addr;
	bp->type = type;
	bp->len = len;
	bp->task = task;
	bp->is_brk = is_brk;
	bp->is_hook = is_hook;
	spin_lock_init(&bp->lock);
	INIT_LIST_HEAD(&bp->node);

	mutex_lock(&nb9_bps_mutex);
	if (nb9_bp_find(pid, addr, is_brk, is_hook)) {
		mutex_unlock(&nb9_bps_mutex);
		nb9_task_put(task);
		kfree(bp);
		return ERR_PTR(-EEXIST);
	}
	list_add_tail(&bp->node, &nb9_bps);
	mutex_unlock(&nb9_bps_mutex);

	return bp;
}

void nb9_bp_destroy(struct nb9_bp *bp)
{
	if (!bp)
		return;

	/* Serialize with nb9_bp_clear() and the other ioctl commands.  The
	 * perf teardown may sleep, which is fine while holding a mutex. */
	mutex_lock(&nb9_bps_mutex);
	list_del_init(&bp->node);
	if (bp->ev) {
		perf_event_disable(bp->ev);
		unregister_hw_breakpoint(bp->ev);
		bp->ev = NULL;
	}
	nb9_task_put(bp->task);
	bp->task = NULL;
	if (bp == nb9_hook_bp)
		nb9_hook_bp = NULL;
	mutex_unlock(&nb9_bps_mutex);

	kfree(bp);
}

int nb9_bp_enable(struct nb9_bp *bp)
{
	struct perf_event_attr attr;
	struct perf_event *ev;
	int hw_type;

	if (!bp)
		return -ENOENT;

	if (bp->ev) {
		perf_event_enable(bp->ev);
		bp->enabled = true;
		return 0;
	}

	hw_type = nb9_bp_type_to_hw(bp->type);
	if (hw_type < 0)
		return -EINVAL;

	memset(&attr, 0, sizeof(attr));
	attr.type = PERF_TYPE_BREAKPOINT;
	attr.size = sizeof(attr);
	attr.bp_type = hw_type;
	attr.bp_addr = bp->addr;
	if (hw_type == HW_BREAKPOINT_X)
		attr.bp_len = HW_BREAKPOINT_LEN_4;
	else
		attr.bp_len = bp->len ? bp->len : HW_BREAKPOINT_LEN_4;
	attr.disabled = 1;
	attr.exclude_kernel = 1;
	attr.exclude_hv = 1;
	attr.pinned = 0;

	ev = register_user_hw_breakpoint(&attr, nb9_bp_overflow, bp, bp->task);
	if (IS_ERR(ev))
		return PTR_ERR(ev);

	bp->ev = ev;
	perf_event_enable(ev);
	bp->enabled = true;
	return 0;
}

int nb9_bp_disable(struct nb9_bp *bp)
{
	if (!bp)
		return -ENOENT;
	if (bp->ev)
		perf_event_disable(bp->ev);
	bp->enabled = false;
	return 0;
}

void nb9_bp_clear(bool is_brk, bool is_hook)
{
	struct nb9_bp *bp, *tmp;

	mutex_lock(&nb9_bps_mutex);
	list_for_each_entry_safe(bp, tmp, &nb9_bps, node) {
		if (bp->is_brk == is_brk && bp->is_hook == is_hook) {
			list_del(&bp->node);
			mutex_unlock(&nb9_bps_mutex);
			if (bp->ev) {
				perf_event_disable(bp->ev);
				unregister_hw_breakpoint(bp->ev);
			}
			nb9_task_put(bp->task);
			if (bp == nb9_hook_bp)
				nb9_hook_bp = NULL;
			kfree(bp);
			mutex_lock(&nb9_bps_mutex);
		}
	}
	mutex_unlock(&nb9_bps_mutex);
}

void nb9_bp_apply_info(struct nb9_bp *bp, const HW_BP_INFO *info)
{
	struct nb9_regcfg cfg;
	unsigned long flags;
	int n;

	if (!bp || !info)
		return;

	memset(&cfg, 0, sizeof(cfg));

	cfg.write_gp = info->is_write_gp_regs ? 1 : 0;
	n = info->gp_reg_count;
	if (n < 0)
		n = 0;
	if (n > MAX_MODIFY_REGS)
		n = MAX_MODIFY_REGS;
	cfg.gp_count = n;
	memcpy(cfg.gp_idx, info->gp_reg_indices, sizeof(cfg.gp_idx));
	memcpy(cfg.gp_val, info->gp_reg_values, sizeof(cfg.gp_val));

	cfg.write_fp = info->is_write_fp_regs ? 1 : 0;
	n = info->fp_reg_count;
	if (n < 0)
		n = 0;
	if (n > MAX_MODIFY_REGS)
		n = MAX_MODIFY_REGS;
	cfg.fp_count = n;
	memcpy(cfg.fp_idx, info->fp_reg_indices, sizeof(cfg.fp_idx));
	memcpy(cfg.fp_val, info->fp_reg_values, sizeof(cfg.fp_val));

	spin_lock_irqsave(&bp->lock, flags);
	memcpy(&bp->cfg, &cfg, sizeof(cfg));
	spin_unlock_irqrestore(&bp->lock, flags);
}

/* ------------------------------------------------------------------ */
/* overflow handler - runs in the debug exception on the target CPU     */
/* ------------------------------------------------------------------ */
void nb9_bp_overflow(struct perf_event *ev, struct perf_sample_data *data,
		     struct pt_regs *regs)
{
	struct nb9_bp *bp = ev ? ev->overflow_handler_context : NULL;
	struct nb9_hit *h;
	unsigned long flags;
	int i;

	if (!bp)
		return;

	spin_lock_irqsave(&bp->lock, flags);

	bp->hit_count++;
	bp->captured_x0 = regs ? regs->regs[0] : 0;

	if (regs) {
		if (bp->hit_cnt < NB9_MAX_HITS)
			bp->hit_cnt++;
		h = &bp->hits[bp->hit_head];
		bp->hit_head = (bp->hit_head + 1) % NB9_MAX_HITS;

		h->task_id = current->pid;
		h->hit_addr = bp->addr;
		h->hit_time = ktime_to_ns(ktime_get());
		for (i = 0; i < 31; i++) {
			h->regs.regs[i] = regs->regs[i];
			bp->last_regs[i] = regs->regs[i];
		}
		h->regs.sp = regs->sp;
		h->regs.pc = regs->pc;
		h->regs.pstate = regs->pstate;
		bp->last_ptregs = h->regs;

		if (bp->cfg.write_gp) {
			for (i = 0; i < bp->cfg.gp_count; i++) {
				int idx = bp->cfg.gp_idx[i];

				if (idx >= 0 && idx < 31)
					regs->regs[idx] = bp->cfg.gp_val[i];
			}
		}

		if (bp->is_hook && bp->rot.rot[2] == 4 &&
		    bp->rot.stack_count >= 3) {
			u32 cnt = bp->rot.stack_count;

			if (cnt > STACK_ROT_MAX)
				cnt = STACK_ROT_MAX;
			for (i = 0; (u32)(i + 2) < cnt; i += 3) {
				u32 idx = bp->rot.stack_rot[i];
				u32 val = bp->rot.stack_rot[i + 1];
				u32 width = bp->rot.stack_rot[i + 2];

				if (idx >= 31)
					continue;
				if (width == 1)
					regs->regs[idx] =
						(regs->regs[idx] &
						 ~0xffffffffULL) | val;
				else
					regs->regs[idx] = val;
			}
		}

		nb9_tracking_apply(regs, bp->addr);
	}

	spin_unlock_irqrestore(&bp->lock, flags);
}

long nb9_bp_get_hits(bool is_brk, s32 pid, u64 addr, u64 ubuf, s32 out_len,
		     s32 *real_count)
{
	struct nb9_bp *bp;
	struct HWBP_HIT_ITEM *tmp;
	int n, start, i;

	if (real_count)
		*real_count = 0;
	if (!ubuf || out_len <= 0)
		return -EINVAL;

	mutex_lock(&nb9_bps_mutex);
	bp = nb9_bp_find(pid, addr, is_brk, false);
	if (!bp) {
		mutex_unlock(&nb9_bps_mutex);
		return -ENOENT;
	}

	spin_lock_irq(&bp->lock);
	n = min_t(int, bp->hit_cnt, out_len);
	n = min_t(int, n, NB9_MAX_HITS);
	start = (bp->hit_head - n + NB9_MAX_HITS) % NB9_MAX_HITS;
	tmp = kmalloc_array(n ? n : 1, sizeof(*tmp), GFP_ATOMIC);
	if (!tmp) {
		spin_unlock_irq(&bp->lock);
		mutex_unlock(&nb9_bps_mutex);
		return -ENOMEM;
	}
	for (i = 0; i < n; i++) {
		struct nb9_hit *h = &bp->hits[(start + i) % NB9_MAX_HITS];

		tmp[i].task_id = h->task_id;
		tmp[i].pad0 = 0;
		tmp[i].hit_addr = h->hit_addr;
		tmp[i].hit_time = h->hit_time;
		memcpy(&tmp[i].regs_info, &h->regs, sizeof(h->regs));
	}
	spin_unlock_irq(&bp->lock);
	mutex_unlock(&nb9_bps_mutex);

	if (n && copy_to_user((void __user *)ubuf, tmp,
			      n * sizeof(*tmp))) {
		kfree(tmp);
		return -EFAULT;
	}
	kfree(tmp);
	if (real_count)
		*real_count = n;
	return 0;
}

/* ------------------------------------------------------------------ */
/* ioctl command helpers shared by the NB9 and QX front-ends           */
/* ------------------------------------------------------------------ */
long nb9_cmd_bp_add(u64 uarg, bool is_brk)
{
	HW_BP_INFO info;
	struct nb9_bp *bp;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&info, (void __user *)uarg, sizeof(info)))
		return -EFAULT;

	if (info.pid <= 0 || !info.addr)
		return -EINVAL;
	if (is_brk) {
		if (info.type != BRK_BP_TYPE_X || info.len != 4 ||
		    (info.addr & 3))
			return -EINVAL;
	}

	bp = nb9_bp_find(info.pid, info.addr, is_brk, false);
	if (!bp) {
		bp = nb9_bp_create(info.pid, info.addr, info.type,
				   is_brk ? 4 : info.len, is_brk, false);
		if (IS_ERR(bp))
			return PTR_ERR(bp);
	}
	nb9_bp_apply_info(bp, &info);
	return 0;
}

long nb9_cmd_bp_enable(u64 uarg, bool is_brk)
{
	HW_BP_INFO info;
	struct nb9_bp *bp;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&info, (void __user *)uarg, sizeof(info)))
		return -EFAULT;

	if (info.pid <= 0 || !info.addr)
		return -EINVAL;
	if (is_brk) {
		if (info.type != BRK_BP_TYPE_X || (info.addr & 3))
			return -EINVAL;
	}

	bp = nb9_bp_find(info.pid, info.addr, is_brk, false);
	if (!bp) {
		bp = nb9_bp_create(info.pid, info.addr, info.type,
				   is_brk ? 4 : info.len, is_brk, false);
		if (IS_ERR(bp))
			return PTR_ERR(bp);
	}
	nb9_bp_apply_info(bp, &info);
	return nb9_bp_enable(bp);
}

long nb9_cmd_bp_disable(u64 uarg, bool is_brk)
{
	HW_BP_INFO info;
	struct nb9_bp *bp;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&info, (void __user *)uarg, sizeof(info)))
		return -EFAULT;

	bp = nb9_bp_find(info.pid, info.addr, is_brk, false);
	if (!bp)
		return -ENOENT;
	return nb9_bp_disable(bp);
}

long nb9_cmd_bp_hits(u64 uarg, bool is_brk)
{
	HWBP_HIT_ARGS args;
	long ret;
	s32 real = 0;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&args, (void __user *)uarg, sizeof(args)))
		return -EFAULT;
	if (!args.out_buf || args.out_len <= 0)
		return -EINVAL;

	ret = nb9_bp_get_hits(is_brk, args.pid, args.addr, args.out_buf,
			      args.out_len, &real);
	if (ret)
		return ret;

	args.real_count = real;
	if (copy_to_user((void __user *)uarg, &args, sizeof(args)))
		return -EFAULT;
	return 0;
}
