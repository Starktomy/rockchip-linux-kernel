// SPDX-License-Identifier: GPL-2.0-only
/* C1 no-card control ABI. Never claim a PCI function or grant a device lock. */
#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/uaccess.h>

struct xh2a_request {
	__u64 mask;
	__u64 opaque[2];
};

#define XH2A_LOCK	_IOW('c', 0xa0, struct xh2a_request)
#define XH2A_UNLOCK	_IOW('c', 0xa1, struct xh2a_request)

static const struct pci_device_id xh2a_ids[] = {
	{ PCI_DEVICE(0x1f6b, 0x0c00) },
	{ PCI_DEVICE(0x1ec8, 0x0c00) },
	{ }
};

static unsigned int xh2a_count(void)
{
	struct pci_dev *pdev = NULL;
	unsigned int count = 0;

	for_each_pci_dev(pdev) {
		if (pci_match_id(xh2a_ids, pdev))
			count++;
	}
	return count;
}

static ssize_t detected_functions_show(struct device *dev,
				       struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", xh2a_count());
}
static DEVICE_ATTR_RO(detected_functions);

static struct attribute *xh2a_attrs[] = {
	&dev_attr_detected_functions.attr,
	NULL,
};
ATTRIBUTE_GROUPS(xh2a);

static long xh2a_ctl_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct xh2a_request req;

	if (cmd != XH2A_LOCK && cmd != XH2A_UNLOCK)
		return -ENOTTY;
	if (copy_from_user(&req, (void __user *)arg, sizeof(req)))
		return -EFAULT;
	if (!req.mask)
		return 0;

	/* No stable mapping between PCI functions and vendor slot numbers. */
	return xh2a_count() ? -EOPNOTSUPP : -ENODEV;
}

static const struct file_operations xh2a_ctl_fops = {
	.owner = THIS_MODULE,
	.open = nonseekable_open,
	.unlocked_ioctl = xh2a_ctl_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
	.llseek = no_llseek,
};

static char *xh2a_devnode(struct device *dev, umode_t *mode)
{
	if (mode)
		*mode = 0660;
	return NULL;
}

static struct cdev xh2a_ctl;

static int __init xh2a_ctl_init(void)
{
	struct class *cls;
	struct device *dev;
	dev_t devt;
	int ret;

	ret = alloc_chrdev_region(&devt, 0, 1, "xh2a");
	if (ret)
		return ret;
	cls = class_create(THIS_MODULE, "xh2a_ctl");
	if (IS_ERR(cls)) {
		ret = PTR_ERR(cls);
		goto unregister;
	}
	cls->devnode = xh2a_devnode;
	cdev_init(&xh2a_ctl, &xh2a_ctl_fops);
	ret = cdev_add(&xh2a_ctl, devt, 1);
	if (ret)
		goto destroy_class;

	dev = device_create_with_groups(cls, NULL, devt, NULL, xh2a_groups, "xh2a_ctl0");
	if (!IS_ERR(dev))
		return 0;

	ret = PTR_ERR(dev);
	cdev_del(&xh2a_ctl);
destroy_class:
	class_destroy(cls);
unregister:
	unregister_chrdev_region(devt, 1);
	return ret;
}
device_initcall(xh2a_ctl_init);

MODULE_DESCRIPTION("C1 Houmo XH2A PCI inventory and no-card control ABI");
MODULE_LICENSE("GPL");
