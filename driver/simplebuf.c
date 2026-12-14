// SPDX-License-Identifier: GPL-2.0
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/version.h>

#define DEVICE_NAME  "simplebuf"
#define BUFFER_SIZE  128
#define DEVICE_COUNT 2

struct simplebuf_device {
	struct cdev cdev;
	dev_t devt;
	char buffer[BUFFER_SIZE];
	size_t data_size;
};

static dev_t first_devt;
static struct simplebuf_device sbdevs[DEVICE_COUNT];
static struct class *sbclass;

static int simplebuf_open(struct inode *inode, struct file *filp)
{
	struct simplebuf_device *dev;

	dev = container_of(inode->i_cdev, struct simplebuf_device, cdev);
	filp->private_data = dev;

	pr_info("simplebuf: opened minor=%u\n", iminor(inode));
	return 0;
}

static int simplebuf_release(struct inode *inode, struct file *filp)
{
	pr_info("simplebuf: released minor=%u\n", iminor(inode));
	return 0;
}

static ssize_t simplebuf_read(struct file *filp, char __user *buf,
			      size_t count, loff_t *ppos)
{
	struct simplebuf_device *dev = filp->private_data;
	size_t length, copied;

	if (count == 0)
		return 0;
	if (*ppos < 0 || *ppos > BUFFER_SIZE)
		return -EINVAL;
	if (*ppos >= (loff_t)dev->data_size)
		return 0;

	length = min(count, dev->data_size - (size_t)*ppos);
	copied = length - copy_to_user(buf, dev->buffer + *ppos, length);
	if (copied == 0)
		return -EFAULT;

	*ppos += copied;
	return copied;
}

static ssize_t simplebuf_write(struct file *filp, const char __user *buf,
			       size_t count, loff_t *ppos)
{
	struct simplebuf_device *dev = filp->private_data;
	char incoming[BUFFER_SIZE];
	size_t length, copied;

	if (count == 0)
		return 0;
	if (*ppos < 0 || *ppos > BUFFER_SIZE)
		return -EINVAL;
	if (*ppos == BUFFER_SIZE)
		return -ENOSPC;

	length = min(count, BUFFER_SIZE - (size_t)*ppos);
	copied = length - copy_from_user(incoming, buf, length);
	if (copied == 0)
		return -EFAULT;

	memcpy(dev->buffer + *ppos, incoming, copied);
	*ppos += copied;
	if (*ppos > (loff_t)dev->data_size)
		dev->data_size = (size_t)*ppos;
	return copied;
}

static loff_t simplebuf_llseek(struct file *filp, loff_t offset, int whence)
{
	struct simplebuf_device *dev = filp->private_data;
	loff_t end = (loff_t)dev->data_size;
	loff_t base;

	switch (whence) {
	case SEEK_SET:
		base = 0;
		break;
	case SEEK_CUR:
		base = filp->f_pos;
		break;
	case SEEK_END:
		base = end;
		break;
	default:
		return -EINVAL;
	}

	if (offset < -base || offset > end - base)
		return -EINVAL;

	filp->f_pos = base + offset;
	return filp->f_pos;
}

static const struct file_operations simplebuf_fops = {
	.owner   = THIS_MODULE,
	.open    = simplebuf_open,
	.release = simplebuf_release,
	.read    = simplebuf_read,
	.write   = simplebuf_write,
	.llseek  = simplebuf_llseek,
};

static int __init simplebuf_init(void)
{
	struct simplebuf_device *dev;
	struct device *node;
	unsigned int i;
	int ret;

	ret = alloc_chrdev_region(&first_devt, 0, DEVICE_COUNT, DEVICE_NAME);
	if (ret < 0)
		return ret;

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 4, 0)
	sbclass = class_create(THIS_MODULE, DEVICE_NAME);
#else
	sbclass = class_create(DEVICE_NAME);
#endif
	if (IS_ERR(sbclass)) {
		ret = PTR_ERR(sbclass);
		goto err_region;
	}

	for (i = 0; i < DEVICE_COUNT; i++) {
		dev = &sbdevs[i];
		dev->devt = first_devt + i;
		cdev_init(&dev->cdev, &simplebuf_fops);
		dev->cdev.owner = THIS_MODULE;
		ret = cdev_add(&dev->cdev, dev->devt, 1);
		if (ret < 0)
			goto err_devices;

		node = device_create(sbclass, NULL, dev->devt, NULL, "%s%u",
				     DEVICE_NAME, i);
		if (IS_ERR(node)) {
			ret = PTR_ERR(node);
			cdev_del(&dev->cdev);
			goto err_devices;
		}
		pr_info("simplebuf: registered %s%u (major=%u, minor=%u)\n",
			DEVICE_NAME, i, MAJOR(dev->devt), MINOR(dev->devt));
	}
	return 0;

err_devices:
	while (i > 0) {
		dev = &sbdevs[--i];
		device_destroy(sbclass, dev->devt);
		cdev_del(&dev->cdev);
	}
	class_destroy(sbclass);
err_region:
	unregister_chrdev_region(first_devt, DEVICE_COUNT);
	return ret;
}

static void __exit simplebuf_exit(void)
{
	unsigned int i = DEVICE_COUNT;

	while (i > 0) {
		struct simplebuf_device *dev = &sbdevs[--i];

		device_destroy(sbclass, dev->devt);
		cdev_del(&dev->cdev);
	}
	class_destroy(sbclass);
	unregister_chrdev_region(first_devt, DEVICE_COUNT);
	pr_info("simplebuf: unregistered %u device(s)\n", DEVICE_COUNT);
}

module_init(simplebuf_init);
module_exit(simplebuf_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Modern simplebuf driver with independent storage per device");
