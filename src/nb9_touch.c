// SPDX-License-Identifier: MIT
/*
 * nb9_touch.c - 628/629/630 multi-touch injection.
 *
 * The first (or best matching) multitouch input device is kept after
 * TOUCH_INIT and events are injected with input_event(): ABS_MT_SLOT,
 * ABS_MT_TRACKING_ID, ABS_MT_POSITION_X/Y and a single SYN_REPORT per
 * command.  Coordinates are scaled from the client's max_x/max_y to the
 * device absmax so the same client works on different panels.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/device.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/string.h>

#include "nb9.h"

static struct input_dev *nb9_touch_dev;
static s32 nb9_touch_max_x;
static s32 nb9_touch_max_y;

static bool nb9_is_touch_name(const char *name)
{
	static const char *needles[] = {
		"touch", "ts", "synaptics", "goodix", "focal", "novatek",
		"ft5", "ft6", "gt9", "nt3", "ili", "himax", "tddi",
	};
	int i;

	if (!name)
		return false;
	for (i = 0; i < ARRAY_SIZE(needles); i++)
		if (strstr(name, needles[i]))
			return true;
	return false;
}

struct nb9_pick {
	struct input_dev *best;
	int best_score;
};

static int nb9_pick_touch(struct device *dev, void *data)
{
	struct input_dev *idev = to_input_dev(dev);
	struct nb9_pick *p = data;
	int score = 0;

	if (!idev)
		return 0;
	if (!test_bit(EV_ABS, idev->evbit))
		return 0;
	if (!test_bit(ABS_MT_POSITION_X, idev->absbit) ||
	    !test_bit(ABS_MT_POSITION_Y, idev->absbit))
		return 0;

	score = 1;
	if (test_bit(ABS_MT_SLOT, idev->absbit))
		score += 2;
	if (test_bit(EV_KEY, idev->evbit) && test_bit(BTN_TOUCH, idev->keybit))
		score += 2;
	if (nb9_is_touch_name(idev->name))
		score += 10;

	if (score > p->best_score) {
		input_put_device(p->best);
		p->best = input_get_device(idev);
		p->best_score = score;
	}
	return 0;
}

static void nb9_touch_drop(void)
{
	input_put_device(nb9_touch_dev);
	nb9_touch_dev = NULL;
}

static u32 nb9_scale(u32 v, s32 in_max, s32 dev_max)
{
	u64 r;

	if (in_max <= 0 || dev_max <= 0)
		return v;
	r = (u64)v * (u64)dev_max;
	do_div(r, (u64)in_max);
	return (u32)r;
}

long nb9_cmd_touch_init(u64 uarg)
{
	struct touch_init ti;
	struct nb9_pick pick = { NULL, 0 };

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&ti, (void __user *)uarg, sizeof(ti)))
		return -EFAULT;

	nb9_touch_drop();

	class_for_each_device(&input_class, NULL, &pick, nb9_pick_touch);
	if (!pick.best)
		return -ENODEV;

	nb9_touch_dev = pick.best;
	nb9_touch_max_x = ti.max_x;
	nb9_touch_max_y = ti.max_y;
	return 0;
}

long nb9_cmd_touch_event(u64 uarg)
{
	struct touch_event ev;
	struct input_dev *dev;
	u32 x, y;
	int slot;
	int dev_max_x, dev_max_y;

	if (!uarg)
		return -EINVAL;
	if (copy_from_user(&ev, (void __user *)uarg, sizeof(ev)))
		return -EFAULT;
	if (ev.command != TOUCH_DOWN && ev.command != TOUCH_MOVE &&
	    ev.command != TOUCH_UP)
		return -EINVAL;
	if (!ev.slot_mask || (ev.slot_mask & ~NB9_TOUCH_MASK))
		return -EINVAL;

	dev = nb9_touch_dev;
	if (!dev)
		return -ENODEV;

	dev_max_x = dev->absinfo[ABS_MT_POSITION_X].maximum;
	dev_max_y = dev->absinfo[ABS_MT_POSITION_Y].maximum;
	x = nb9_scale(ev.x, nb9_touch_max_x, dev_max_x);
	y = nb9_scale(ev.y, nb9_touch_max_y, dev_max_y);

	for (slot = 0; slot < NB9_TOUCH_SLOTS; slot++) {
		if (!(ev.slot_mask & (1u << slot)))
			continue;

		input_event(dev, EV_ABS, ABS_MT_SLOT, slot);
		if (ev.command == TOUCH_UP) {
			input_event(dev, EV_ABS, ABS_MT_TRACKING_ID, -1);
			continue;
		}

		if (ev.command == TOUCH_DOWN)
			input_event(dev, EV_ABS, ABS_MT_TRACKING_ID,
				    slot + 1);
		input_event(dev, EV_ABS, ABS_MT_POSITION_X, x);
		input_event(dev, EV_ABS, ABS_MT_POSITION_Y, y);
		if (test_bit(ABS_MT_PRESSURE, dev->absbit))
			input_event(dev, EV_ABS, ABS_MT_PRESSURE,
				    dev->absinfo[ABS_MT_PRESSURE].maximum);
		if (test_bit(ABS_MT_TOUCH_MAJOR, dev->absbit))
			input_event(dev, EV_ABS, ABS_MT_TOUCH_MAJOR, 1);
	}

	input_event(dev, EV_SYN, SYN_REPORT, 0);
	return 0;
}

long nb9_cmd_touch_destroy(void)
{
	nb9_touch_drop();
	return 0;
}

void nb9_touch_exit(void)
{
	nb9_touch_drop();
}
