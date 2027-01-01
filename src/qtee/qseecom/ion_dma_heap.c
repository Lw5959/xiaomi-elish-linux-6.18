// SPDX-License-Identifier: GPL-2.0-only
// 旧版指纹/认证客户端与 KGSL 闭源 Adreno 用户态库（libgsl.so）通过 libion.so 申请 DMA-BUF。
// Android 17 系统自带的 /system/lib64/libion.so 已退化为恒返 -1 的空桩，
// 此实现基于主线 /dev/dma_heap/system 提供完整符号兼容，无需恢复内核全局 /dev/ion。
#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/types.h>
#include <stddef.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <unistd.h>

#define ION_MAX_HEAP_NAME 32
#define ION_HEAP_TYPE_SYSTEM 0U
/* 高通 SM8250 下游 ION system heap ID（与 libgsl.so gsl_ion_heap_id_mask(0)=1<<25 一致） */
#define ION_QCOM_SYSTEM_HEAP_ID 25U

struct ion_heap_data {
	char name[ION_MAX_HEAP_NAME];
	__u32 type;
	__u32 heap_id;
	__u32 reserved0;
	__u32 reserved1;
	__u32 reserved2;
};

int ion_open(void)
{
	return open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
}

int ion_close(int fd)
{
	return close(fd);
}

int ion_alloc_fd(int fd, size_t len, size_t align, unsigned int heap_mask,
		 unsigned int flags, int *buffer)
{
	struct dma_heap_allocation_data req = {
		.len = len,
		.fd_flags = O_RDWR | O_CLOEXEC,
	};

	(void)heap_mask;
	(void)flags;
	if (!buffer)
		return -EINVAL;
	if (align > (size_t)getpagesize())
		return -EINVAL;
	if (ioctl(fd, DMA_HEAP_IOCTL_ALLOC, &req))
		return -errno;
	*buffer = req.fd;
	return 0;
}

int ion_sync_fd(int fd, int handle_fd)
{
	struct dma_buf_sync start = { .flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW };
	struct dma_buf_sync end = { .flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW };

	(void)fd;
	if (handle_fd < 0)
		return -EBADF;
	if (ioctl(handle_fd, DMA_BUF_IOCTL_SYNC, &start) < 0)
		return -errno;
	if (ioctl(handle_fd, DMA_BUF_IOCTL_SYNC, &end) < 0)
		return -errno;
	return 0;
}

int ion_query_heap_cnt(int fd, int *cnt)
{
	if (fd < 0 || !cnt)
		return -EINVAL;
	*cnt = 1;
	return 0;
}

int ion_query_get_heaps(int fd, int cnt, void *buffers)
{
	struct ion_heap_data *heaps = (struct ion_heap_data *)buffers;

	if (fd < 0 || cnt <= 0 || !heaps)
		return -EINVAL;
	memset(&heaps[0], 0, sizeof(heaps[0]));
	strncpy(heaps[0].name, "ion_system_heap", ION_MAX_HEAP_NAME - 1);
	heaps[0].type = ION_HEAP_TYPE_SYSTEM;
	heaps[0].heap_id = ION_QCOM_SYSTEM_HEAP_ID;
	return 0;
}

int ion_is_legacy(int fd)
{
	(void)fd;
	return 0;
}

int ion_is_using_modular_heaps(int fd)
{
	(void)fd;
	return 0;
}

int ion_alloc(int fd, size_t len, size_t align, unsigned int heap_mask,
	      unsigned int flags, int *handle)
{
	(void)fd; (void)len; (void)align; (void)heap_mask; (void)flags; (void)handle;
	return -ENOTSUP;
}

int ion_free(int fd, int handle)
{
	(void)fd; (void)handle;
	return -ENOTSUP;
}

int ion_map(int fd, int handle, size_t length, int prot, int flags,
	    off_t offset, unsigned char **ptr, int *map_fd)
{
	(void)fd; (void)handle; (void)length; (void)prot; (void)flags;
	(void)offset; (void)ptr; (void)map_fd;
	return -ENOTSUP;
}

int ion_share(int fd, int handle, int *share_fd)
{
	(void)fd; (void)handle; (void)share_fd;
	return -ENOTSUP;
}

int ion_import(int fd, int share_fd, int *handle)
{
	(void)fd; (void)share_fd; (void)handle;
	return -ENOTSUP;
}
