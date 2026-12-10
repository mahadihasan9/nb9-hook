// SPDX-License-Identifier: MIT
/*
 * nb9_gyro.c - 608 gyro/sensor feed.
 *
 * The vendor module hooks a userspace side sensor path with uprobes.  A
 * clean 4.19 implementation can instead rewrite the value argument of
 * input_event() for the accelerometer/gyro input device: any sensor client
 * (HAL included) then observes the values requested by the cheat app.  A
 * kprobe on input_event() is used because the function is not called through
 * a replaceable pointer.
 *
 * Float arguments are converted to milli-units with integer math; the kernel
 * is not allowed to touch the FP/SIMD registers.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/input.h>
#include <linux/device.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#include "nb9.h"

static struct input_dev *nb9_gyro_dev;
static bool nb9_gyro_on;
static bool nb9_gyro_kp_ok;
static struct gyro_config_cmd nb9_gyro_cfg;
static DEFINE_SPINLOCK(nb9_gyro_lock);

struct nb9_gpick {
	struct input_dev *best;
	int best_score;
};

static int nb9_gyro_score(const char *name)
{
	int score = 0;

	if (!name)
		return 0;
	if (strstr(name, "gyro"))
		score += 20;
	if (strstr(name, "accel"))
		score += 15;
	if (strstr(name, "gsensor"))
		score += 10;
	if (strstr(name, "sensor"))
		score += 5;
	if (strstr(name, "magn"))
		score -= 10;
	return score;
}

static int nb9_pick_gyro(struct device *dev, void *data)
{
	struct input_dev *idev = to_input_dev(dev);
	struct nb9_gpick *p = data;
	int score;

	if (!idev)
		return 0;
	if (!test_bit(EV_ABS, idev->evbit) && !test_bit(EV_REL, idev->evbit))
		return 0;
	if (!test_bit(ABS_X, idev->absbit) &&
	    !test_bit(REL_X, idev->relbit))
		return 0;

	score = nb9_gyro_score(idev->name);
	if (score <= 0)
		return 0;

	if (score > p->best_score) {
		input_put_device(p->best);
		p->best = input_get_device(idev);
		p->best_score = score;
	}
	return 0;
}

/* IEEE-754 binary32 -> milli units, no FP/SIMD in the kernel. */
static s32 nb9_float_milli(u32 bits)
{
	int sign = (bits >> 31) & 1;
	int exp = (bits >> 23) & 0xff;
	s64 mant;
	int shift;

	if (exp == 0)
		return 0;
	if (exp == 0xff)
		return sign ? -1000000 : 1000000;

	mant = (s64)((bits & 0x7fffff) | 0x800000) * 1000;
	shift = exp - 127 - 23;
	if (shift > 0) {
		if (shift > 20)
			mant = 0x7fffffffffffffffLL;
		else
			mant <<= shift;
	} else if (shift < 0) {
		int s = -shift;

		if (s > 40)
			mant = 0;
		else
			mant >>= s;
	}
	if (mant > 0x7fffffff)
		mant = 0x7fffffff;
	if (mant < -0x7fffffff)
		mant = -0x7fffffff;
	return sign ? (s32)-mant : (s32)mant;
}

static int nb9_gyro_pre(struct kprobe *p, struct pt_regs *regs)
{
	struct input_dev *dev;
	unsigned int type, code;
	s32 vx = 0, vy = 0, vz = 0;
	bool on;
	unsigned long flags;
	u32 bx, by, bz;

	if (!READ_ONCE(nb9_gyro_kp_ok))
		return 0;

	spin_lock_irqsave(&nb9_gyro_lock, flags);
	on = nb9_gyro_on;
	memcpy(&bx, &nb9_gyro_cfg.x, sizeof(bx));
	memcpy(&by, &nb9_gyro_cfg.y, sizeof(by));
	memcpy(&bz, &nb9_gyro_cfg.z, sizeof(bz));
	spin_unlock_irqrestore(&nb9_gyro_lock, flags);

	if (!on)
		return 0;

	vx = nb9_float_milli(bx);
	vy = nb9_float_milli(by);
	vz = nb9_float_milli(bz);

	dev = (struct input_dev *)(unsigned long)regs->regs[0];
	if (!dev || dev != READ_ONCE(nb9_gyro_dev))
		return 0;

	type = (unsigned int)regs->regs[1];
	code = (unsigned int)regs->regs[2];

	if (type == EV_ABS) {
		if (code == ABS_X)
			regs->regs[3] = (u32)vx;
		else if (code == ABS_Y)
			regs->regs[3] = (u32)vy;
		else if (code == ABS_Z)
			regs->regs[3] = (u32)vz;
	} else if (type == EV_REL) {
		if (code == REL_X)
			regs->regs[3] = (u32)vx;
		else if (code == REL_Y)
			regs->regs[3] = (u32)vy;
		else if (code == REL_Z)
			regs->regs[3] = (u32)vz;
	}
	return 0;
}

static struct kprobe nb9_gyro_kp = {
	.symbol_name = "input_event",
	.pre_handler = nb9_gyro_pre,
};

static void nb9_gyro_drop(void)
{
	struct input_dev *old = READ_ONCE(nb9_gyro_dev);

	if (!old)
		return;
	WRITE_ONCE(nb9_gyro_dev, NULL);
	input_put_device(old);
}

int nb9_gyro_init(void)
{
	int ret;

	memset(&nb9_gyro_cfg, 0, sizeof(nb9_gyro_cfg));
	ret = register_kprobe(&nb9_gyro_kp);
	if (ret) {
		pr_warn(NB9_NAME ": input_event kprobe unavailable: %d\n", ret);
		nb9_gyro_kp_ok = false;
		return 0;
	}
	nb9_gyro_kp_ok = true;
	return 0;
}

void nb9_gyro_exit(void)
{
	bool was_ok = nb9_gyro_kp_ok;

	nb9_gyro_on = false;
	nb9_gyro_kp_ok = false;
	nb9_gyro_drop();
	if (was_ok)
		unregister_kprobe(&nb9_gyro_kp);
}

long nb9_cmd_gyro(u64 uarg)
{
	struct gyro_config_cmd cfg;
	struct nb9_gpick pick = { NULL, 0 };

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&cfg, (void __user *)uarg, sizeof(cfg)))
		return -EFAULT;
	if (!READ_ONCE(nb9_gyro_kp_ok))
		return -EOPNOTSUPP;

	if (!cfg.enable) {
		unsigned long flags;

		spin_lock_irqsave(&nb9_gyro_lock, flags);
		nb9_gyro_on = false;
		spin_unlock_irqrestore(&nb9_gyro_lock, flags);
		return 0;
	}

	if (!READ_ONCE(nb9_gyro_dev)) {
		class_for_each_device(&input_class, NULL, &pick, nb9_pick_gyro);
		if (!pick.best)
			return -ENODEV;
		WRITE_ONCE(nb9_gyro_dev, pick.best);
	}

	{
		unsigned long flags;

		spin_lock_irqsave(&nb9_gyro_lock, flags);
		nb9_gyro_cfg = cfg;
		nb9_gyro_on = true;
		spin_unlock_irqrestore(&nb9_gyro_lock, flags);
	}
	return 0;
}
