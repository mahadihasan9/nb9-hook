/* SPDX-License-Identifier: MIT */
#ifndef NB9_H
#define NB9_H

#include <linux/types.h>
#include <linux/list.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/mm.h>
#include <linux/pid.h>
#include <linux/perf_event.h>
#include <linux/hw_breakpoint.h>
#include <linux/ktime.h>
#include <asm/ptrace.h>

#include "nb9_abi.h"

#define NB9_NAME "nb9"
#define NB9_MAX_HITS 32
#define NB9_MAX_TASKS 64
#define NB9_MAX_BPS   32
#define NB9_CHUNK     4096

/* ------------------------------------------------------------------ */
/* register modification config (shared by HWBP / BRK / inline hook)   */
/* ------------------------------------------------------------------ */
struct nb9_regcfg {
	u8  write_gp;
	u8  write_fp;
	s32 gp_count;
	s32 gp_idx[MAX_MODIFY_REGS];
	u64 gp_val[MAX_MODIFY_REGS];
	s32 fp_count;
	s32 fp_idx[MAX_MODIFY_REGS];
	u64 fp_val[MAX_MODIFY_REGS][2];
};

struct nb9_rot {
	u32 rot[3];
	u32 stack_rot[STACK_ROT_MAX];
	u32 stack_count;
	u32 stack_offset;
};

struct nb9_hit {
	s32 task_id;
	u64 hit_addr;
	u64 hit_time;
	struct REGS_INFO regs;
};

/*
 * One breakpoint / watchpoint / inline observation point.
 *
 * is_brk   : command group 622..627 (software BRK emulated with an exec HWBP)
 * is_hook  : command group 615..619 (PTE hook emulated with an exec HWBP)
 * otherwise: command group 609..613 (plain hardware breakpoint)
 */
struct nb9_bp {
	struct list_head node;
	bool is_brk;
	bool is_hook;
	bool enabled;

	s32 pid;
	u64 addr;
	s32 type;
	s32 len;

	struct task_struct *task;
	struct perf_event *ev;

	struct nb9_regcfg cfg;
	struct nb9_rot rot;

	u64 hit_count;
	u64 captured_x0;
	u64 last_regs[31];
	struct REGS_INFO last_ptregs;

	struct nb9_hit hits[NB9_MAX_HITS];
	int hit_head;
	int hit_cnt;

	spinlock_t lock;
};

/* ------------------------------------------------------------------ */
/* src/nb9_main.c                                                      */
/* ------------------------------------------------------------------ */
extern struct nb9_bp *nb9_hook_bp;
int nb9_page_set_writable(unsigned long addr, bool writable);
void nb9_bp_overflow(struct perf_event *ev, struct perf_sample_data *data,
		     struct pt_regs *regs);

/* ------------------------------------------------------------------ */
/* src/nb9_bp.c                                                        */
/* ------------------------------------------------------------------ */
extern struct mutex nb9_cmd_mutex;	/* serializes ioctl commands */

struct nb9_bp *nb9_bp_find(s32 pid, u64 addr, bool is_brk, bool is_hook);
struct nb9_bp *nb9_bp_create(s32 pid, u64 addr, s32 type, s32 len,
			     bool is_brk, bool is_hook);
void nb9_bp_destroy(struct nb9_bp *bp);
void nb9_bp_destroy_if(struct nb9_bp *bp, bool is_brk, bool is_hook);
int  nb9_bp_enable(struct nb9_bp *bp);
int  nb9_bp_disable(struct nb9_bp *bp);
void nb9_bp_clear(bool is_brk, bool is_hook);
void nb9_bp_apply_info(struct nb9_bp *bp, const HW_BP_INFO *info);
long nb9_bp_get_hits(bool is_brk, s32 pid, u64 addr, u64 ubuf, s32 out_len,
		     s32 *real_count);

/* ------------------------------------------------------------------ */
/* src/nb9_mem.c                                                       */
/* ------------------------------------------------------------------ */
struct task_struct *nb9_task_get(s32 pid);
void nb9_task_put(struct task_struct *task);
long nb9_cmd_copy(bool write, bool safe, u64 uarg);
long nb9_cmd_base(u64 uarg);
long nb9_cmd_getpid(void);

/* src/nb9_main.c - shared breakpoint command helpers (also used by QX) */
long nb9_cmd_bp_add(u64 uarg, bool is_brk);
long nb9_cmd_bp_enable(u64 uarg, bool is_brk);
long nb9_cmd_bp_disable(u64 uarg, bool is_brk);
long nb9_cmd_bp_hits(u64 uarg, bool is_brk);

/* ------------------------------------------------------------------ */
/* src/nb9_proc.c                                                      */
/* ------------------------------------------------------------------ */
int  nb9_proc_init(void);
void nb9_proc_exit(void);
long nb9_cmd_hide(void);
long nb9_cmd_recover(void);

/* ------------------------------------------------------------------ */
/* src/nb9_touch.c                                                     */
/* ------------------------------------------------------------------ */
long nb9_cmd_touch_init(u64 uarg);
long nb9_cmd_touch_event(u64 uarg);
long nb9_cmd_touch_destroy(void);
void nb9_touch_exit(void);

/* ------------------------------------------------------------------ */
/* src/nb9_gyro.c                                                      */
/* ------------------------------------------------------------------ */
int  nb9_gyro_init(void);
void nb9_gyro_exit(void);
long nb9_cmd_gyro(u64 uarg);

/* ------------------------------------------------------------------ */
/* src/nb9_tracking.c                                                  */
/* ------------------------------------------------------------------ */
struct nb9_tracking_state {
	bool active;
	u64  bp_addr;
	u32  x, y, z;		/* raw IEEE-754 bits, never touched as float */
};
extern struct nb9_tracking_state nb9_tracking;

void nb9_tracking_set(u64 uarg);
void nb9_tracking_apply(struct pt_regs *regs, u64 addr);

/* ------------------------------------------------------------------ */
/* src/nb9_hook.c                                                      */
/* ------------------------------------------------------------------ */
long nb9_cmd_hook_attach(u64 uarg);
long nb9_cmd_hook_detach(void);
long nb9_cmd_hook_set_rot(u64 uarg);
long nb9_cmd_hook_status(u64 uarg);
long nb9_cmd_hook_readreg(u64 uarg);

#endif /* NB9_H */
