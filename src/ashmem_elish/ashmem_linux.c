// SPDX-License-Identifier: GPL-2.0
/*
 * ashmem_linux.c - 面向主线 Linux 6.18.32 的 Android /dev/ashmem 匿名共享内存模块
 *
 * 背景：HyperOS 4 的 libcutils.so 在 Chromium Seccomp 沙盒进程 (CrRendererMain) 内无法读取
 * /proc/self/fd/<n> 符号链接，会将共享内存句柄回退识别为传统 ashmem 并执行
 * ioctl(ASHMEM_SET_PROT_MASK / 0x7705)，在无 /dev/ashmem 驱动时触发死循环导致网页卡死。
 * 本模块基于主线 shmem_file_setup 提供完整 /dev/ashmem 字符设备与权限掩码语义。
 */

#include <linux/compat.h>
#include <linux/fcntl.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/ioctl.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/mman.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/shmem_fs.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/uio.h>

#define ASHMEM_NAME_LEN		256
#define ASHMEM_NAME_DEF		"dev/ashmem"
#define ASHMEM_NAME_PREFIX	"dev/ashmem/"
#define ASHMEM_NAME_PREFIX_LEN	(sizeof(ASHMEM_NAME_PREFIX) - 1)
#define ASHMEM_FULL_NAME_LEN	(ASHMEM_NAME_LEN + ASHMEM_NAME_PREFIX_LEN)

#define ASHMEM_NOT_PURGED	0
#define ASHMEM_IS_PINNED	1

struct ashmem_pin {
	__u32 offset;
	__u32 len;
};

#define __ASHMEMIOC		0x77
#define ASHMEM_SET_NAME		_IOW(__ASHMEMIOC, 1, char[ASHMEM_NAME_LEN])
#define ASHMEM_GET_NAME		_IOR(__ASHMEMIOC, 2, char[ASHMEM_NAME_LEN])
#define ASHMEM_SET_SIZE		_IOW(__ASHMEMIOC, 3, size_t)
#define ASHMEM_GET_SIZE		_IO(__ASHMEMIOC, 4)
#define ASHMEM_SET_PROT_MASK	_IOW(__ASHMEMIOC, 5, unsigned long)
#define ASHMEM_GET_PROT_MASK	_IO(__ASHMEMIOC, 6)
#define ASHMEM_PIN		_IOW(__ASHMEMIOC, 7, struct ashmem_pin)
#define ASHMEM_UNPIN		_IOW(__ASHMEMIOC, 8, struct ashmem_pin)
#define ASHMEM_GET_PIN_STATUS	_IO(__ASHMEMIOC, 9)
#define ASHMEM_PURGE_ALL_CACHES	_IO(__ASHMEMIOC, 10)

#ifdef CONFIG_COMPAT
#define COMPAT_ASHMEM_SET_SIZE		_IOW(__ASHMEMIOC, 3, compat_size_t)
#define COMPAT_ASHMEM_SET_PROT_MASK	_IOW(__ASHMEMIOC, 5, compat_ulong_t)
#endif

#define PROT_MASK		(PROT_EXEC | PROT_READ | PROT_WRITE)

struct ashmem_area {
	char name[ASHMEM_FULL_NAME_LEN];
	struct file *file;
	size_t size;
	unsigned long prot_mask;
};

static DEFINE_MUTEX(ashmem_mutex);

static inline vm_flags_t ashmem_vm_prot_bits(unsigned long prot)
{
	return ((prot & PROT_READ)  ? VM_READ  : 0) |
	       ((prot & PROT_WRITE) ? VM_WRITE : 0) |
	       ((prot & PROT_EXEC)  ? VM_EXEC  : 0);
}

static inline vm_flags_t ashmem_vm_may_flags(unsigned long prot)
{
	return ((prot & PROT_READ)  ? VM_MAYREAD  : 0) |
	       ((prot & PROT_WRITE) ? VM_MAYWRITE : 0) |
	       ((prot & PROT_EXEC)  ? VM_MAYEXEC  : 0);
}

static int ashmem_open(struct inode *inode, struct file *file)
{
	struct ashmem_area *asma;
	int ret;

	ret = generic_file_open(inode, file);
	if (ret)
		return ret;

	asma = kzalloc(sizeof(*asma), GFP_KERNEL);
	if (!asma)
		return -ENOMEM;

	memcpy(asma->name, ASHMEM_NAME_PREFIX, ASHMEM_NAME_PREFIX_LEN);
	asma->prot_mask = PROT_MASK;
	file->private_data = asma;
	return 0;
}

static int ashmem_release(struct inode *inode, struct file *file)
{
	struct ashmem_area *asma = file->private_data;

	if (asma) {
		if (asma->file)
			fput(asma->file);
		kfree(asma);
	}
	return 0;
}

static ssize_t ashmem_read_iter(struct kiocb *iocb, struct iov_iter *iter)
{
	struct ashmem_area *asma = iocb->ki_filp->private_data;
	struct file *vmfile = NULL;
	struct kiocb sub_iocb;
	ssize_t ret;

	mutex_lock(&ashmem_mutex);
	if (asma->size == 0) {
		mutex_unlock(&ashmem_mutex);
		return 0;
	}
	if (!asma->file) {
		mutex_unlock(&ashmem_mutex);
		return -EBADF;
	}
	vmfile = get_file(asma->file);
	mutex_unlock(&ashmem_mutex);

	sub_iocb = *iocb;
	sub_iocb.ki_filp = vmfile;
	ret = vmfile->f_op->read_iter(&sub_iocb, iter);
	if (ret > 0)
		iocb->ki_pos = sub_iocb.ki_pos;
	fput(vmfile);
	return ret;
}

static loff_t ashmem_llseek(struct file *file, loff_t offset, int origin)
{
	struct ashmem_area *asma = file->private_data;
	struct file *vmfile = NULL;
	loff_t ret;

	mutex_lock(&ashmem_mutex);
	if (asma->size == 0) {
		mutex_unlock(&ashmem_mutex);
		return -EINVAL;
	}
	if (!asma->file) {
		mutex_unlock(&ashmem_mutex);
		return -EBADF;
	}
	vmfile = get_file(asma->file);
	mutex_unlock(&ashmem_mutex);

	ret = vfs_llseek(vmfile, offset, origin);
	if (ret >= 0)
		file->f_pos = vmfile->f_pos;
	fput(vmfile);
	return ret;
}

static int ashmem_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct ashmem_area *asma = file->private_data;
	vm_flags_t vm_flags = vma->vm_flags;
	struct file *vmfile;
	int ret = 0;

	mutex_lock(&ashmem_mutex);
	if (!asma->size) {
		ret = -EINVAL;
		goto out_unlock;
	}
	/* 严格拦截超出当前 prot_mask 的映射请求，并在 VMA 入树前清除对应 VM_MAY* 防止后续 mprotect 提权 */
	if ((vm_flags & ~ashmem_vm_prot_bits(asma->prot_mask)) &
	    (VM_READ | VM_WRITE | VM_EXEC)) {
		ret = -EPERM;
		goto out_unlock;
	}
	__vm_flags_mod(vma, 0, ashmem_vm_may_flags(~asma->prot_mask));

	if (!asma->file) {
		char *name = ASHMEM_NAME_DEF;

		if (asma->name[ASHMEM_NAME_PREFIX_LEN] != '\0')
			name = asma->name;
		vmfile = shmem_file_setup(name, asma->size, VM_NORESERVE);
		if (IS_ERR(vmfile)) {
			ret = PTR_ERR(vmfile);
			goto out_unlock;
		}
		vmfile->f_mode |= FMODE_LSEEK;
		asma->file = vmfile;
	}
	vmfile = get_file(asma->file);
	mutex_unlock(&ashmem_mutex);

	ret = vmfile->f_op->mmap(vmfile, vma);
	if (ret == 0)
		vma_set_file(vma, vmfile);
	fput(vmfile);
	return ret;

out_unlock:
	mutex_unlock(&ashmem_mutex);
	return ret;
}

static int set_name(struct ashmem_area *asma, void __user *name)
{
	char local_name[ASHMEM_NAME_LEN];
	int ret = 0;

	if (copy_from_user(local_name, name, ASHMEM_NAME_LEN))
		return -EFAULT;
	local_name[ASHMEM_NAME_LEN - 1] = '\0';

	mutex_lock(&ashmem_mutex);
	if (asma->file)
		ret = -EINVAL;
	else
		strscpy(asma->name + ASHMEM_NAME_PREFIX_LEN, local_name,
			ASHMEM_NAME_LEN);
	mutex_unlock(&ashmem_mutex);
	return ret;
}

static int get_name(struct ashmem_area *asma, void __user *name)
{
	char local_name[ASHMEM_NAME_LEN];
	size_t len;

	mutex_lock(&ashmem_mutex);
	if (asma->name[ASHMEM_NAME_PREFIX_LEN] != '\0') {
		len = strlen(asma->name + ASHMEM_NAME_PREFIX_LEN) + 1;
		memcpy(local_name, asma->name + ASHMEM_NAME_PREFIX_LEN, len);
	} else {
		len = sizeof(ASHMEM_NAME_DEF);
		memcpy(local_name, ASHMEM_NAME_DEF, len);
	}
	mutex_unlock(&ashmem_mutex);

	if (copy_to_user(name, local_name, len))
		return -EFAULT;
	return 0;
}

static int set_prot_mask(struct ashmem_area *asma, unsigned long prot)
{
	int ret = 0;

	mutex_lock(&ashmem_mutex);
	/* prot_mask 只能单向收窄权限（例如 RW -> R），禁止重新增加权限位 */
	if ((asma->prot_mask & prot) != prot)
		ret = -EINVAL;
	else
		asma->prot_mask = prot;
	mutex_unlock(&ashmem_mutex);
	return ret;
}

static long ashmem_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ashmem_area *asma = file->private_data;
	struct ashmem_pin pin;
	long ret = -ENOTTY;

	switch (cmd) {
	case ASHMEM_SET_NAME:
		ret = set_name(asma, (void __user *)arg);
		break;
	case ASHMEM_GET_NAME:
		ret = get_name(asma, (void __user *)arg);
		break;
	case ASHMEM_SET_SIZE:
		ret = -EINVAL;
		mutex_lock(&ashmem_mutex);
		if (!asma->file) {
			asma->size = (size_t)arg;
			ret = 0;
		}
		mutex_unlock(&ashmem_mutex);
		break;
	case ASHMEM_GET_SIZE:
		mutex_lock(&ashmem_mutex);
		ret = asma->size;
		mutex_unlock(&ashmem_mutex);
		break;
	case ASHMEM_SET_PROT_MASK:
		ret = set_prot_mask(asma, arg);
		break;
	case ASHMEM_GET_PROT_MASK:
		mutex_lock(&ashmem_mutex);
		ret = asma->prot_mask;
		mutex_unlock(&ashmem_mutex);
		break;
	case ASHMEM_PIN:
	case ASHMEM_UNPIN:
		if (copy_from_user(&pin, (void __user *)arg, sizeof(pin)))
			return -EFAULT;
		ret = ASHMEM_NOT_PURGED;
		break;
	case ASHMEM_GET_PIN_STATUS:
		ret = ASHMEM_IS_PINNED;
		break;
	case ASHMEM_PURGE_ALL_CACHES:
		ret = capable(CAP_SYS_ADMIN) ? 0 : -EPERM;
		break;
	}
	return ret;
}

#ifdef CONFIG_COMPAT
static long compat_ashmem_ioctl(struct file *file, unsigned int cmd,
				unsigned long arg)
{
	switch (cmd) {
	case COMPAT_ASHMEM_SET_SIZE:
		cmd = ASHMEM_SET_SIZE;
		break;
	case COMPAT_ASHMEM_SET_PROT_MASK:
		cmd = ASHMEM_SET_PROT_MASK;
		break;
	}
	return ashmem_ioctl(file, cmd, (unsigned long)compat_ptr(arg));
}
#endif

static const struct file_operations ashmem_fops = {
	.owner		= THIS_MODULE,
	.open		= ashmem_open,
	.release	= ashmem_release,
	.read_iter	= ashmem_read_iter,
	.llseek		= ashmem_llseek,
	.mmap		= ashmem_mmap,
	.unlocked_ioctl	= ashmem_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl	= compat_ashmem_ioctl,
#endif
};

static struct miscdevice ashmem_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "ashmem",
	.fops	= &ashmem_fops,
	.mode	= 0666,
};

static int __init ashmem_init(void)
{
	int ret = misc_register(&ashmem_misc);

	if (ret) {
		pr_err("ashmem_elish: failed to register /dev/ashmem (%d)\n", ret);
		return ret;
	}
	pr_info("ashmem_elish: initialized /dev/ashmem for Linux 6.18\n");
	return 0;
}

static void __exit ashmem_exit(void)
{
	misc_deregister(&ashmem_misc);
}

module_init(ashmem_init);
module_exit(ashmem_exit);

MODULE_DESCRIPTION("Android Ashmem Compatibility Driver for Linux 6.18");
MODULE_LICENSE("GPL");
