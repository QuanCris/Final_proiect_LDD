// SPDX-License-Identifier: GPL-2.0
/*
 * sbpipe - simplebuf (Lab 5, bai 5.3) mo rong thanh mot pipe.
 *
 * Hai thiet bi /dev/sbpipe0 va /dev/sbpipe1. Moi thiet bi co ring buffer,
 * mutex va hai wait queue rieng. Nhieu tien trinh co the doc/ghi dong thoi;
 * write() <= SBPIPE_ATOMIC byte duoc luu nguyen khoi.
 */
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <linux/wait.h>

#define DEVICE_NAME	"sbpipe"
#define DEVICE_COUNT	2
#define SBPIPE_ATOMIC	64		/* write() toi da 64 byte: khong bi xen ke */
#define SBPIPE_MAX_CAP	(1U << 20)

/*
 * Ban loi co chu dinh, chi dung de chung minh bo test phat hien duoc loi:
 *   make SBPIPE_BUG=1 : read()/write() sua ring buffer ma khong lay mutex
 *   make SBPIPE_BUG=2 : read() ngu tren readq trong khi van giu dev->lock
 */
#ifndef SBPIPE_BUG
#define SBPIPE_BUG 0
#endif

static unsigned int capacity = 4096;
module_param(capacity, uint, 0444);
MODULE_PARM_DESC(capacity, "Ring buffer size of each device in bytes (64..1048576)");

struct sbpipe_device {
	struct cdev cdev;
	dev_t devt;
	char *buffer;			/* ring buffer, size byte */
	size_t size;			/* = capacity, khong doi sau init */
	size_t head;			/* chi so byte cu nhat */
	size_t count;			/* so byte dang chua */
	unsigned int nwriters;		/* so file dang mo co FMODE_WRITE */
	struct mutex lock;		/* bao ve head, count, nwriters, buffer */
	wait_queue_head_t readq;	/* reader cho du lieu hoac EOF */
	wait_queue_head_t writeq;	/* writer cho cho trong */
};

static dev_t first_devt;
static struct sbpipe_device sbdevs[DEVICE_COUNT];
static struct class *sbclass;

#if SBPIPE_BUG == 1
static int sbpipe_lock(struct sbpipe_device *dev)
{
	return 0;
}

static void sbpipe_unlock(struct sbpipe_device *dev)
{
}
#else
static int sbpipe_lock(struct sbpipe_device *dev)
{
	/* mutex_lock_interruptible() tra -EINTR, doi thanh -ERESTARTSYS */
	return mutex_lock_interruptible(&dev->lock) ? -ERESTARTSYS : 0;
}

static void sbpipe_unlock(struct sbpipe_device *dev)
{
	mutex_unlock(&dev->lock);
}
#endif

/*
 * Hai ham duoi day doc trang thai khong khoa, chi dung lam dieu kien danh
 * thuc trong wait_event_interruptible(). Sau khi thuc day, read()/write()
 * lay lai mutex va kiem tra lai dieu kien.
 */
static bool sbpipe_readable(struct sbpipe_device *dev)
{
	return READ_ONCE(dev->count) > 0 || READ_ONCE(dev->nwriters) == 0;
}

static size_t sbpipe_space(struct sbpipe_device *dev)
{
	return dev->size - READ_ONCE(dev->count);
}

static int sbpipe_open(struct inode *inode, struct file *filp)
{
	struct sbpipe_device *dev;

	dev = container_of(inode->i_cdev, struct sbpipe_device, cdev);
	filp->private_data = dev;

	if (filp->f_mode & FMODE_WRITE) {
		mutex_lock(&dev->lock);
		WRITE_ONCE(dev->nwriters, dev->nwriters + 1);
		mutex_unlock(&dev->lock);
	}

	pr_debug("sbpipe: open minor=%u mode=%#x\n", iminor(inode),
		 (unsigned int)filp->f_mode);
	/* thiet bi la luong tuan tu: lseek(), pread(), pwrite() -> -ESPIPE */
	return stream_open(inode, filp);
}

static int sbpipe_release(struct inode *inode, struct file *filp)
{
	struct sbpipe_device *dev = filp->private_data;

	if (filp->f_mode & FMODE_WRITE) {
		mutex_lock(&dev->lock);
		WRITE_ONCE(dev->nwriters, dev->nwriters - 1);
		mutex_unlock(&dev->lock);
		/* writer cuoi cung dong: reader dang ngu phai thay EOF */
		wake_up_interruptible(&dev->readq);
	}
	return 0;
}

static ssize_t sbpipe_read(struct file *filp, char __user *buf,
			   size_t count, loff_t *ppos)
{
	struct sbpipe_device *dev = filp->private_data;
	size_t head, n, first;

	if (count == 0)
		return 0;

	if (sbpipe_lock(dev))
		return -ERESTARTSYS;

	while (dev->count == 0) {
		if (dev->nwriters == 0) {
			/* buffer rong va khong con writer: het file */
			sbpipe_unlock(dev);
			return 0;
		}
		if (filp->f_flags & O_NONBLOCK) {
			sbpipe_unlock(dev);
			return -EAGAIN;
		}
#if SBPIPE_BUG == 2
		/* LOI: ngu ma van giu lock, writer khong vao duoc de danh thuc */
		if (wait_event_interruptible(dev->readq, sbpipe_readable(dev))) {
			sbpipe_unlock(dev);
			return -ERESTARTSYS;
		}
#else
		sbpipe_unlock(dev);
		if (wait_event_interruptible(dev->readq, sbpipe_readable(dev)))
			return -ERESTARTSYS;
		if (sbpipe_lock(dev))
			return -ERESTARTSYS;
#endif
	}

	head = dev->head;
	n = min(count, dev->count);
	first = min(n, dev->size - head);
	if (copy_to_user(buf, dev->buffer + head, first) ||
	    copy_to_user(buf + first, dev->buffer, n - first)) {
		/* chua cap nhat head/count: buffer giu nguyen */
		sbpipe_unlock(dev);
		return -EFAULT;
	}
	dev->head = (head + n) % dev->size;
	WRITE_ONCE(dev->count, dev->count - n);
	sbpipe_unlock(dev);

	wake_up_interruptible(&dev->writeq);
	return n;
}

static ssize_t sbpipe_write(struct file *filp, const char __user *buf,
			    size_t count, loff_t *ppos)
{
	struct sbpipe_device *dev = filp->private_data;
	size_t need, tail, n, first;

	if (count == 0)
		return 0;

	/* ghi <= 64 byte phai cho du cho cho ca khoi; ghi lon chi can 1 byte */
	need = count <= SBPIPE_ATOMIC ? count : 1;

	if (sbpipe_lock(dev))
		return -ERESTARTSYS;

	while (dev->size - dev->count < need) {
		sbpipe_unlock(dev);
		if (filp->f_flags & O_NONBLOCK)
			return -EAGAIN;
		if (wait_event_interruptible(dev->writeq,
					     sbpipe_space(dev) >= need))
			return -ERESTARTSYS;
		if (sbpipe_lock(dev))
			return -ERESTARTSYS;
	}

	tail = (dev->head + dev->count) % dev->size;
	n = min(count, dev->size - dev->count);
	first = min(n, dev->size - tail);
	if (copy_from_user(dev->buffer + tail, buf, first) ||
	    copy_from_user(dev->buffer, buf + first, n - first)) {
		/* byte vua chep nam ngoai vung du lieu, count chua doi */
		sbpipe_unlock(dev);
		return -EFAULT;
	}
	WRITE_ONCE(dev->count, dev->count + n);
	sbpipe_unlock(dev);

	wake_up_interruptible(&dev->readq);
	return n;
}

static __poll_t sbpipe_poll(struct file *filp, poll_table *wait)
{
	struct sbpipe_device *dev = filp->private_data;
	__poll_t mask = 0;

	poll_wait(filp, &dev->readq, wait);
	poll_wait(filp, &dev->writeq, wait);

	mutex_lock(&dev->lock);
	if (dev->count > 0)
		mask |= EPOLLIN | EPOLLRDNORM;
	else if (dev->nwriters == 0)
		mask |= EPOLLHUP;
	if (dev->count < dev->size)
		mask |= EPOLLOUT | EPOLLWRNORM;
	mutex_unlock(&dev->lock);

	return mask;
}

static const struct file_operations sbpipe_fops = {
	.owner   = THIS_MODULE,
	.open    = sbpipe_open,
	.release = sbpipe_release,
	.read    = sbpipe_read,
	.write   = sbpipe_write,
	.poll    = sbpipe_poll,
};

static void sbpipe_free_one(struct sbpipe_device *dev)
{
	kvfree(dev->buffer);
	dev->buffer = NULL;
	mutex_destroy(&dev->lock);
}

static int __init sbpipe_init(void)
{
	struct sbpipe_device *dev;
	struct device *node;
	int i, ret;

	if (capacity < SBPIPE_ATOMIC || capacity > SBPIPE_MAX_CAP) {
		pr_err("sbpipe: capacity=%u out of range [%u, %u]\n",
		       capacity, SBPIPE_ATOMIC, SBPIPE_MAX_CAP);
		return -EINVAL;
	}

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
		dev->devt = MKDEV(MAJOR(first_devt), MINOR(first_devt) + i);
		dev->size = capacity;
		dev->head = 0;
		dev->count = 0;
		dev->nwriters = 0;
		mutex_init(&dev->lock);
		init_waitqueue_head(&dev->readq);
		init_waitqueue_head(&dev->writeq);

		/* trang thai phai san sang truoc cdev_add(): node co the mo ngay */
		dev->buffer = kvmalloc(dev->size, GFP_KERNEL);
		if (!dev->buffer) {
			ret = -ENOMEM;
			mutex_destroy(&dev->lock);
			goto err_devices;
		}

		cdev_init(&dev->cdev, &sbpipe_fops);
		dev->cdev.owner = THIS_MODULE;
		ret = cdev_add(&dev->cdev, dev->devt, 1);
		if (ret < 0) {
			sbpipe_free_one(dev);
			goto err_devices;
		}

		node = device_create(sbclass, NULL, dev->devt, NULL, "%s%d",
				     DEVICE_NAME, i);
		if (IS_ERR(node)) {
			ret = PTR_ERR(node);
			cdev_del(&dev->cdev);
			sbpipe_free_one(dev);
			goto err_devices;
		}
		pr_info("sbpipe: registered %s%d (major=%u, minor=%u, capacity=%zu)\n",
			DEVICE_NAME, i, MAJOR(dev->devt), MINOR(dev->devt),
			dev->size);
	}
#if SBPIPE_BUG
	pr_warn("sbpipe: built with SBPIPE_BUG=%d (test-only faulty driver)\n",
		SBPIPE_BUG);
#endif
	return 0;

err_devices:
	while (--i >= 0) {
		dev = &sbdevs[i];
		device_destroy(sbclass, dev->devt);
		cdev_del(&dev->cdev);
		sbpipe_free_one(dev);
	}
	class_destroy(sbclass);
err_region:
	unregister_chrdev_region(first_devt, DEVICE_COUNT);
	return ret;
}

static void __exit sbpipe_exit(void)
{
	int i = DEVICE_COUNT;

	while (--i >= 0) {
		struct sbpipe_device *dev = &sbdevs[i];

		device_destroy(sbclass, dev->devt);
		cdev_del(&dev->cdev);
		sbpipe_free_one(dev);
	}
	class_destroy(sbclass);
	unregister_chrdev_region(first_devt, DEVICE_COUNT);
	pr_info("sbpipe: unregistered %d device(s)\n", DEVICE_COUNT);
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Dang Ba Quan");
MODULE_DESCRIPTION("sbpipe: simplebuf extended into a multi-reader/multi-writer pipe");
