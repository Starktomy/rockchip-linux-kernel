// SPDX-License-Identifier: GPL-2.0
/* Per-instance C1 Android touchscreen and navigation controls. */
#include <linux/cdev.h>
#include <linux/compat.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/input/mt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <asm/unaligned.h>

#define LG_INSTANCES	30
#define LG_CONTACTS	10
#define LG_FRAME_SIZE	(1 + 8 * LG_CONTACTS)
#define LG_SET_SIZE	_IOW('r', 1, __u32[2])

static const unsigned short lg_keys[] = {
	KEY_VOLUMEUP, KEY_VOLUMEDOWN, KEY_BACK, KEY_HOME, KEY_MENU,
};

struct lg_instance {
	struct input_dev *touch;
	struct input_dev *keys;
	char touch_name[32];
	char keys_name[32];
	struct mutex lock; /* Serializes complete frames and controller lifetime */
	unsigned int writers;
	u8 last[LG_FRAME_SIZE];
};

static struct lg_instance instances[LG_INSTANCES];
static struct cdev lg_cdev;

static int lg_open(struct inode *inode, struct file *file)
{
	unsigned int index = iminor(inode);
	struct lg_instance *inst;

	if (index >= LG_INSTANCES)
		return -ENODEV;
	inst = &instances[index];
	file->private_data = inst;
	if (file->f_mode & FMODE_WRITE) {
		mutex_lock(&inst->lock);
		inst->writers++;
		mutex_unlock(&inst->lock);
	}
	return nonseekable_open(inode, file);
}

static int lg_release(struct inode *inode, struct file *file)
{
	struct lg_instance *inst = file->private_data;
	unsigned int i;

	if (!(file->f_mode & FMODE_WRITE))
		return 0;

	mutex_lock(&inst->lock);
	if (!--inst->writers) {
		/* Don't leave stuck contacts or readable frames on slot reuse. */
		for (i = 0; i < LG_CONTACTS; i++) {
			input_mt_slot(inst->touch, i);
			input_report_abs(inst->touch, ABS_MT_TRACKING_ID, -1);
		}
		input_sync(inst->touch);
		for (i = 0; i < ARRAY_SIZE(lg_keys); i++)
			input_report_key(inst->keys, lg_keys[i], 0);
		input_sync(inst->keys);
		memset(inst->last, 0, sizeof(inst->last));
	}
	mutex_unlock(&inst->lock);
	return 0;
}

static long lg_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct lg_instance *inst = file->private_data;
	struct input_dev *dev = inst->touch;
	unsigned long flags;
	u32 size[2];

	if (cmd != LG_SET_SIZE)
		return -ENOTTY;
	if (!(file->f_mode & FMODE_WRITE))
		return -EBADF;
	if (copy_from_user(size, (void __user *)arg, sizeof(size)))
		return -EFAULT;
	if (!size[0] || !size[1] || size[0] > U16_MAX || size[1] > U16_MAX)
		return -EINVAL;

	mutex_lock(&inst->lock);
	spin_lock_irqsave(&dev->event_lock, flags);
	input_abs_set_max(dev, ABS_MT_POSITION_X, size[0]);
	input_abs_set_max(dev, ABS_MT_POSITION_Y, size[1]);
	spin_unlock_irqrestore(&dev->event_lock, flags);
	input_sync(dev);
	mutex_unlock(&inst->lock);
	return 0;
}

static ssize_t lg_read(struct file *file, char __user *buf, size_t len, loff_t *pos)
{
	struct lg_instance *inst = file->private_data;
	u8 frame[LG_FRAME_SIZE];

	if (len != sizeof(frame))
		return 0;
	mutex_lock(&inst->lock);
	memcpy(frame, inst->last, sizeof(frame));
	mutex_unlock(&inst->lock);
	if (copy_to_user(buf, frame, sizeof(frame)))
		return -EFAULT;
	return sizeof(frame);
}

static int lg_report(struct lg_instance *inst, const u8 *frame)
{
	struct input_dev *dev = inst->touch;
	const u8 *p;

	if (frame[0] == 1) {
		if (!frame[1] || frame[1] > ARRAY_SIZE(lg_keys))
			return -EINVAL;
		input_report_key(inst->keys, lg_keys[frame[1] - 1], !!frame[2]);
		input_sync(inst->keys);
		return 0;
	}
	if (frame[0] != 2)
		return -EINVAL;

	/* Validate the whole batch before emitting events for any contact. */
	for (p = frame + 1; p < frame + LG_FRAME_SIZE; p += 8) {
		if (!p[0])
			continue;
		if (!p[1] || p[1] > LG_CONTACTS || (p[2] != 1 && p[2] != 2))
			return -EINVAL;
	}
	for (p = frame + 1; p < frame + LG_FRAME_SIZE; p += 8) {
		if (!p[0])
			continue;
		input_mt_slot(dev, p[1] - 1);
		if (p[2] == 2) {
			input_report_abs(dev, ABS_MT_TRACKING_ID, -1);
			continue;
		}
		input_report_abs(dev, ABS_MT_TRACKING_ID, p[1] - 1);
		input_report_abs(dev, ABS_MT_POSITION_X, get_unaligned_le16(p + 4));
		input_report_abs(dev, ABS_MT_POSITION_Y, get_unaligned_le16(p + 6));
		input_report_abs(dev, ABS_MT_TOUCH_MAJOR, p[3]);
		input_report_abs(dev, ABS_MT_WIDTH_MAJOR, p[3]);
	}
	input_sync(dev);
	return 0;
}

static ssize_t lg_write(struct file *file, const char __user *buf, size_t len, loff_t *pos)
{
	struct lg_instance *inst = file->private_data;
	u8 frame[LG_FRAME_SIZE];
	int ret;

	if (len != sizeof(frame))
		return 0;
	if (copy_from_user(frame, buf, sizeof(frame)))
		return -EFAULT;
	mutex_lock(&inst->lock);
	ret = lg_report(inst, frame);
	if (!ret)
		memcpy(inst->last, frame, sizeof(frame));
	mutex_unlock(&inst->lock);
	/* The C1 command ABI returns zero, not a byte count, on success. */
	return ret;
}

static const struct file_operations lg_fops = {
	.owner		= THIS_MODULE,
	.open		= lg_open,
	.release	= lg_release,
	.read		= lg_read,
	.write		= lg_write,
	.unlocked_ioctl	= lg_ioctl,
	.compat_ioctl	= compat_ptr_ioctl,
	.llseek		= no_llseek,
};

static int __init lg_register(struct device *parent, unsigned int n, bool touch)
{
	struct lg_instance *inst = &instances[n];
	struct input_dev *dev;
	unsigned int i;
	int ret;

	dev = input_allocate_device();
	if (!dev)
		return -ENOMEM;
	dev->dev.parent = parent;
	dev->id.bustype = n;
	dev->id.vendor = (touch ? 0x1234 : 0x1235) + n;
	dev->id.product = 0x5678 + n;
	dev->id.version = 1;
	if (touch) {
		snprintf(inst->touch_name, sizeof(inst->touch_name), "LG TouchScreen:%u", n);
		dev->name = inst->touch_name;
		/* No single-touch axes or BTN_TOUCH in the C1 protocol. */
		ret = input_mt_init_slots(dev, LG_CONTACTS, 0);
		if (ret)
			goto free;
		__set_bit(INPUT_PROP_DIRECT, dev->propbit);
		input_set_abs_params(dev, ABS_MT_TRACKING_ID, 0, LG_CONTACTS, 0, 0);
		input_set_abs_params(dev, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
		input_set_abs_params(dev, ABS_MT_WIDTH_MAJOR, 0, 255, 0, 0);
		input_set_abs_params(dev, ABS_MT_POSITION_X, 0, 720, 0, 0);
		input_set_abs_params(dev, ABS_MT_POSITION_Y, 0, 1280, 0, 0);
	} else {
		snprintf(inst->keys_name, sizeof(inst->keys_name), "LG KeyBoard:%u", n);
		dev->name = inst->keys_name;
		for (i = 0; i < ARRAY_SIZE(lg_keys); i++)
			input_set_capability(dev, EV_KEY, lg_keys[i]);
	}
	ret = input_register_device(dev);
	if (ret)
		goto free;
	if (touch)
		inst->touch = dev;
	else
		inst->keys = dev;
	return 0;
free:
	input_free_device(dev);
	return ret;
}

static int __init lginput_init(void)
{
	struct class *cls;
	struct device *dev;
	dev_t base;
	int ret, i;

	ret = alloc_chrdev_region(&base, 0, LG_INSTANCES, "myinput");
	if (ret)
		return ret;
	cls = class_create(THIS_MODULE, "myinput");
	if (IS_ERR(cls)) {
		ret = PTR_ERR(cls);
		goto unregister;
	}
	for (i = 0; i < LG_INSTANCES; i++) {
		mutex_init(&instances[i].lock);
		dev = device_create(cls, NULL, base + i, NULL,
				    i ? "myinput%d" : "myinput", i);
		if (IS_ERR(dev)) {
			ret = PTR_ERR(dev);
			goto unwind;
		}
		ret = lg_register(dev, i, true);
		if (ret)
			goto destroy;
		ret = lg_register(dev, i, false);
		if (ret)
			goto drop_touch;
	}

	/* Publish the control operations only after all pairs are ready. */
	cdev_init(&lg_cdev, &lg_fops);
	ret = cdev_add(&lg_cdev, base, LG_INSTANCES);
	if (!ret)
		return 0;
unwind:
	while (i--) {
		input_unregister_device(instances[i].keys);
drop_touch:
		input_unregister_device(instances[i].touch);
destroy:
		device_destroy(cls, base + i);
	}
	class_destroy(cls);
unregister:
	unregister_chrdev_region(base, LG_INSTANCES);
	return ret;
}
device_initcall(lginput_init);

MODULE_DESCRIPTION("C1 per-instance Android input controls");
MODULE_LICENSE("GPL");
