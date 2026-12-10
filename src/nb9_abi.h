/* SPDX-License-Identifier: MIT */
/*
 * nb9_abi.h - kernel side mirror of the userspace "kernel.h" (NB9) ABI.
 *
 * Every structure in this file must stay byte-for-byte identical to the
 * definition published by the client header.  The client is compiled as
 * aarch64 C++ and validates the sizes with static_assert(); the sizes are
 * repeated at the bottom of this file as BUILD_BUG_ON() checks so a wrong
 * layout can never reach the device.
 *
 * The driver is reached by hooking sys_call_table[__NR_ioctl] and matching
 * the ioctl command number (601..630).  fd 0 is used by the header, but the
 * command match is fd independent, exactly like the vendor module.
 */
#ifndef NB9_ABI_H
#define NB9_ABI_H

#include <linux/types.h>

/* ------------------------------------------------------------------ */
/* ioctl commands                                                      */
/* ------------------------------------------------------------------ */
#define OP_CMD_READ                 601
#define OP_CMD_WRITE                602
#define OP_CMD_BASE                 603
#define OP_CMD_GETPID               604
#define OP_CMD_HIDE_PROCESS         605
#define OP_CMD_UN_HOOK              606
#define OP_CMD_RECOVER_PROCESS      607
#define OP_CMD_GYRO                 608
#define OP_CMD_HWBP_ADD             609
#define OP_CMD_HWBP_GET_HITS        610
#define OP_CMD_HWBP_ENABLE          611
#define OP_CMD_HWBP_CLEAR           612
#define OP_CMD_HWBP_DISABLE         613
#define OP_CMD_UPDATE_TRACKING      614
#define OP_CMD_HOOK_ATTACH          615
#define OP_CMD_HOOK_DETACH          616
#define OP_CMD_HOOK_SET_ROT         617
#define OP_CMD_HOOK_STATUS          618
#define OP_CMD_HOOK_READREG         619
#define OP_CMD_READ_SAFE            620
#define OP_CMD_WRITE_SAFE           621
#define OP_CMD_BRK_ADD              622
#define OP_CMD_BRK_GET_HITS         623
#define OP_CMD_BRK_ENABLE           624
#define OP_CMD_BRK_CLEAR            625
#define OP_CMD_BRK_DISABLE          626
#define OP_CMD_BRK_UPDATE_TRACKING  627
#define OP_CMD_TOUCH_INIT           628
#define OP_CMD_TOUCH_EVENT          629
#define OP_CMD_TOUCH_DESTROY        630

#define MAX_MODIFY_REGS     10
#define BRK_MAX_HIT_RECORDS 16
#define STACK_ROT_MAX       12

#define HW_BP_TYPE_R    1
#define HW_BP_TYPE_W    2
#define HW_BP_TYPE_RW   3
#define HW_BP_TYPE_X    4
#define BRK_BP_TYPE_X   4

#define GYRO_MASK_GYRO  (1u << 0)
#define GYRO_MASK_UNCAL (1u << 1)
#define GYRO_MASK_ALL   (GYRO_MASK_GYRO | GYRO_MASK_UNCAL)

#define NB9_TOUCH_SLOTS 10
#define NB9_TOUCH_MASK  ((1U << NB9_TOUCH_SLOTS) - 1U)

/* ------------------------------------------------------------------ */
/* structures - keep in sync with the client kernel.h                  */
/* ------------------------------------------------------------------ */
typedef struct _TRACKING_DATA {
	u8        is_active;      /* C++ bool is 1 byte */
	u8        pad0[7];
	u64       bp_addr;
	float     x;
	float     y;
	float     z;
	u32       pad1;
} TRACKING_DATA;

typedef struct _HW_BP_INFO {
	s32       pid;
	s32       pad0;
	u64       addr;
	s32       type;
	s32       len;

	u8        is_write_gp_regs;
	u8        pad1[3];
	s32       gp_reg_count;
	s32       gp_reg_indices[MAX_MODIFY_REGS];
	u64       gp_reg_values[MAX_MODIFY_REGS];

	u8        is_write_fp_regs;
	u8        pad2[3];
	s32       fp_reg_count;
	s32       fp_reg_indices[MAX_MODIFY_REGS];
	u64       fp_reg_values[MAX_MODIFY_REGS][2];
} HW_BP_INFO;

typedef struct _BRK_BP_INFO {
	s32       pid;
	s32       pad0;
	u64       addr;
	s32       type;
	s32       len;

	u8        is_write_gp_regs;
	u8        pad1[3];
	s32       gp_reg_count;
	s32       gp_reg_indices[MAX_MODIFY_REGS];
	u64       gp_reg_values[MAX_MODIFY_REGS];

	u8        is_write_fp_regs;
	u8        pad2[3];
	s32       fp_reg_count;
	s32       fp_reg_indices[MAX_MODIFY_REGS];
	u64       fp_reg_values[MAX_MODIFY_REGS][2];
} BRK_BP_INFO;

struct REGS_INFO {
	u64 regs[31];
	u64 sp;
	u64 pc;
	u64 pstate;
};

struct HWBP_HIT_ITEM {
	s32       task_id;
	s32       pad0;
	u64       hit_addr;
	u64       hit_time;
	struct REGS_INFO regs_info;
};

typedef struct _HWBP_HIT_ARGS {
	s32       pid;
	s32       pad0;
	u64       addr;
	u64       out_buf;
	s32       out_len;
	s32       real_count;
} HWBP_HIT_ARGS;

struct BRK_HIT_ITEM {
	s32       task_id;
	s32       pad0;
	u64       hit_addr;
	u64       hit_time;
	struct REGS_INFO regs_info;
};

typedef struct _BRK_HIT_ARGS {
	s32       pid;
	s32       pad0;
	u64       addr;
	u64       out_buf;
	s32       out_len;
	s32       real_count;
} BRK_HIT_ARGS;

typedef struct _COPY_MEMORY {
	s32       pid;
	s32       pad0;
	u64       addr;
	u64       buffer;
	u64       size;
} COPY_MEMORY;

typedef struct _MODULE_BASE {
	s32       pid;
	s32       pad0;
	u64       name;
	u64       base;
	s16       index;
	s16       pad1[3];
} MODULE_BASE;

typedef struct _HOOK_ATTACH {
	s32       pid;
	s32       pad0;
	u64       target_addr;
} HOOK_ATTACH;

typedef struct _HOOK_SET_ROT {
	u32       rot[3];
	u32       stack_rot[STACK_ROT_MAX];
	u32       stack_count;
	u32       stack_offset;
} HOOK_SET_ROT;

typedef struct _HOOK_STATUS {
	u8        active;
	u8        armed;
	u8        pad0[2];
	s32       pid;
	u64       vaddr;
	u64       target_addr;
	u32       rot[3];
	u32       stack_rot[3];
	u32       stack_count;
	u32       stack_offset;
	u64       hit_count;
	u64       captured_x0;
} HOOK_STATUS;

typedef struct _HOOK_READ_REG {
	u32       reg_idx;
	u32       pad0;
	u64       value;
	u64       hit_count;
} HOOK_READ_REG;

struct gyro_config_cmd {
	s32       enable;
	u32       type_mask;
	float     x;
	float     y;
	float     z;
};

struct touch_init {
	s32       max_x;
	s32       max_y;
};

enum touch_command {
	TOUCH_DOWN = 1,
	TOUCH_MOVE = 2,
	TOUCH_UP   = 3,
};

struct touch_event {
	u32       command;
	u32       x;
	u32       y;
	u16       slot_mask;
	u16       reserved;
};

/* ------------------------------------------------------------------ */
/* layout sanity                                                       */
/* ------------------------------------------------------------------ */
#define NB9_ABI_CHECKS()                                                     \
	BUILD_BUG_ON(sizeof(COPY_MEMORY) != 32);                             \
	BUILD_BUG_ON(sizeof(MODULE_BASE) != 32);                             \
	BUILD_BUG_ON(sizeof(TRACKING_DATA) != 32);                           \
	BUILD_BUG_ON(sizeof(HW_BP_INFO) != 360);                             \
	BUILD_BUG_ON(sizeof(BRK_BP_INFO) != 360);                            \
	BUILD_BUG_ON(sizeof(struct HWBP_HIT_ITEM) != 296);                   \
	BUILD_BUG_ON(sizeof(struct BRK_HIT_ITEM) != 296);                    \
	BUILD_BUG_ON(sizeof(HWBP_HIT_ARGS) != 32);                           \
	BUILD_BUG_ON(sizeof(BRK_HIT_ARGS) != 32);                            \
	BUILD_BUG_ON(sizeof(HOOK_ATTACH) != 16);                             \
	BUILD_BUG_ON(sizeof(HOOK_SET_ROT) != 68);                            \
	BUILD_BUG_ON(sizeof(HOOK_STATUS) != 72);                             \
	BUILD_BUG_ON(sizeof(HOOK_READ_REG) != 24);                           \
	BUILD_BUG_ON(sizeof(struct gyro_config_cmd) != 20);                  \
	BUILD_BUG_ON(sizeof(struct touch_init) != 8);                        \
	BUILD_BUG_ON(sizeof(struct touch_event) != 16)

#endif /* NB9_ABI_H */
