/*
 * FastRPC operating system interface implementation
 *
 * Copyright (C) 2023 The Sensor Shell Contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <errno.h>
#include <fcntl.h>
#include <libhexagonrpc/error.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hexagonfs.h"
#include "interface/apps_std.h"
#include "iobuffer.h"
#include "listener.h"

#define RAM_RW_BASE_FD 1000
#define RAM_RW_MAX_FDS 64
#define RAM_RW_ROOT    "/dev/elish618_hfs/sensors/registry"

struct apps_std_ctx {
	int rootfd;
	int adsp_avs_cfg_dirfd;
	int adsp_library_dirfd;
	struct hexagonfs_fd *fds[HEXAGONFS_MAX_FD];
	int rw_fds[RAM_RW_MAX_FDS];
};

static const int apps_std_whence_table[] = {
	SEEK_SET,
	SEEK_CUR,
	SEEK_END,
};

/*
 * 将 SLPI 请求写入的 /mnt/vendor/persist/sensors/... 或 /persist/sensors/... 路径
 * 安全映射到内存 tmpfs 目录 /dev/elish618_hfs/sensors/registry/...（绝不写入持久化分区）。
 */
static bool translate_ram_rw_path(const char *dsp_path, char *out, size_t out_sz)
{
	const char *rel = NULL;
	const char *p1 = "/mnt/vendor/persist/sensors/";
	const char *p2 = "/persist/sensors/";

	if (strncmp(dsp_path, p1, strlen(p1)) == 0) {
		rel = dsp_path + strlen(p1);
	} else if (strncmp(dsp_path, p2, strlen(p2)) == 0) {
		rel = dsp_path + strlen(p2);
	} else {
		return false;
	}

	/* 规范化段，确保不会通过 .. 越出 RAM_RW_ROOT */
	char segs[32][128];
	int depth = 0;
	const char *cur = rel;
	while (*cur != '\0') {
		while (*cur == '/')
			cur++;
		if (*cur == '\0')
			break;
		const char *slash = strchr(cur, '/');
		size_t slen = slash ? (size_t)(slash - cur) : strlen(cur);
		if (slen == 1 && cur[0] == '.') {
			/* ignore */
		} else if (slen == 2 && cur[0] == '.' && cur[1] == '.') {
			if (depth == 0)
				return false;
			depth--;
		} else {
			if (depth >= 32 || slen >= sizeof(segs[0]))
				return false;
			memcpy(segs[depth], cur, slen);
			segs[depth][slen] = '\0';
			depth++;
		}
		cur += slen;
	}

	size_t pos = (size_t)snprintf(out, out_sz, "%s", RAM_RW_ROOT);
	for (int i = 0; i < depth; i++) {
		int n = snprintf(out + pos, out_sz - pos, "/%s", segs[i]);
		if (n < 0 || pos + (size_t)n >= out_sz)
			return false;
		pos += (size_t)n;
	}
	return true;
}

static int alloc_rw_slot(struct apps_std_ctx *ctx, int os_fd)
{
	for (int i = 0; i < RAM_RW_MAX_FDS; i++) {
		if (ctx->rw_fds[i] < 0) {
			ctx->rw_fds[i] = os_fd;
			return RAM_RW_BASE_FD + i;
		}
	}
	close(os_fd);
	return -1;
}

static int get_rw_os_fd(struct apps_std_ctx *ctx, uint32_t vfd)
{
	if (vfd < RAM_RW_BASE_FD || vfd >= RAM_RW_BASE_FD + RAM_RW_MAX_FDS)
		return -1;
	return ctx->rw_fds[vfd - RAM_RW_BASE_FD];
}

static uint32_t open_ram_rw_file(struct apps_std_ctx *ctx, const char *path,
				 const char *mode, uint32_t *out_fd)
{
	char ram_path[512];
	if (!translate_ram_rw_path(path, ram_path, sizeof(ram_path))) {
		fprintf(stderr, "Rejected non-RAM write path: %s\n", path);
		return AEE_EUNSUPPORTED;
	}

	int flags = O_RDWR | O_CLOEXEC;
	if (mode[0] == 'w') {
		flags |= O_CREAT | O_TRUNC;
	} else if (mode[0] == 'a') {
		flags |= O_CREAT | O_APPEND;
	} else if (strchr(mode, '+') == NULL) {
		flags = O_RDONLY | O_CLOEXEC;
	}

	int os_fd = open(ram_path, flags, 0666);
	if (os_fd < 0)
		return AEE_EFAILED;

	int vfd = alloc_rw_slot(ctx, os_fd);
	if (vfd < 0)
		return AEE_ENOMEMORY;

	*out_fd = (uint32_t)vfd;
	return 0;
}

static uint32_t apps_std_fopen(void *data,
			       const struct fastrpc_io_buffer *inbufs,
			       struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	uint32_t *out = outbufs[0].p;
	const char *name = inbufs[1].p;
	const char *mode = inbufs[2].p;

	if (inbufs[1].s == 0 || name[inbufs[1].s - 1] != 0 ||
	    inbufs[2].s == 0 || mode[inbufs[2].s - 1] != 0)
		return AEE_EBADPARM;

	if (mode[0] == 'w' || mode[0] == 'a' || strchr(mode, '+') != NULL)
		return open_ram_rw_file(ctx, name, mode, out);

	int fd = hexagonfs_openat(ctx->fds, ctx->rootfd, ctx->rootfd, name);
	if (fd < 0)
		return AEE_EFAILED;

	*out = (uint32_t)fd;
	return 0;
}

static uint32_t apps_std_fflush(void *data,
				const struct fastrpc_io_buffer *inbufs,
				struct fastrpc_io_buffer *outbufs)
{
	(void)data;
	(void)inbufs;
	if (outbufs && outbufs[0].p && outbufs[0].s > 0)
		memset(outbufs[0].p, 0, outbufs[0].s);
	return 0;
}

static uint32_t apps_std_fsync(void *data,
			       const struct fastrpc_io_buffer *inbufs,
			       struct fastrpc_io_buffer *outbufs)
{
	(void)data;
	(void)inbufs;
	(void)outbufs;
	return 0;
}

static uint32_t apps_std_fclose(void *data,
				const struct fastrpc_io_buffer *inbufs,
				struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const uint32_t *first_in = inbufs[0].p;
	(void)outbufs;

	int os_fd = get_rw_os_fd(ctx, *first_in);
	if (os_fd >= 0) {
		close(os_fd);
		ctx->rw_fds[*first_in - RAM_RW_BASE_FD] = -1;
		return 0;
	}

	int ret = hexagonfs_close(ctx->fds, (int)*first_in);
	if (ret)
		return AEE_EFAILED;
	return 0;
}

static uint32_t apps_std_fread(void *data,
			       const struct fastrpc_io_buffer *inbufs,
			       struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const struct {
		uint32_t fd;
		uint32_t buf_size;
	} *first_in = inbufs[0].p;
	struct {
		uint32_t written;
		uint32_t is_eof;
	} *first_out = outbufs[0].p;
	ssize_t ret;

	int os_fd = get_rw_os_fd(ctx, first_in->fd);
	if (os_fd >= 0) {
		ret = read(os_fd, outbufs[1].p, first_in->buf_size);
		if (ret < 0)
			return AEE_EFAILED;
	} else {
		ret = hexagonfs_read(ctx->fds, (int)first_in->fd,
				     first_in->buf_size, outbufs[1].p);
		if (ret < 0)
			return AEE_EFAILED;
	}

	first_out->written = (uint32_t)ret;
	first_out->is_eof = first_out->written < first_in->buf_size;
	return 0;
}

static uint32_t apps_std_fwrite(void *data,
				const struct fastrpc_io_buffer *inbufs,
				struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const struct {
		uint32_t fd;
		uint32_t buf_len;
	} *first_in = inbufs[0].p;
	struct {
		uint32_t bytes_written;
		uint32_t is_eof;
	} *first_out = outbufs[0].p;

	int os_fd = get_rw_os_fd(ctx, first_in->fd);
	if (os_fd < 0)
		return AEE_EUNSUPPORTED;

	ssize_t w = write(os_fd, inbufs[1].p, inbufs[1].s);
	if (w < 0)
		return AEE_EFAILED;

	first_out->bytes_written = (uint32_t)w;
	first_out->is_eof = 0;
	return 0;
}

static uint32_t apps_std_fseek(void *data,
			       const struct fastrpc_io_buffer *inbufs,
			       struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const struct {
		uint32_t fd;
		int32_t pos;
		uint32_t whence;
	} *first_in = inbufs[0].p;
	(void)outbufs;

	if (first_in->whence >= 3)
		return AEE_EBADPARM;
	int whence = apps_std_whence_table[first_in->whence];

	int os_fd = get_rw_os_fd(ctx, first_in->fd);
	if (os_fd >= 0) {
		if (lseek(os_fd, first_in->pos, whence) == (off_t)-1)
			return AEE_EFAILED;
		return 0;
	}

	int ret = hexagonfs_lseek(ctx->fds, (int)first_in->fd, first_in->pos, whence);
	if (ret)
		return AEE_EFAILED;
	return 0;
}

static uint32_t apps_std_flen(void *data,
			      const struct fastrpc_io_buffer *inbufs,
			      struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const uint32_t *fd_in = inbufs[0].p;
	uint64_t *len_out = outbufs[0].p;
	struct stat st;

	int os_fd = get_rw_os_fd(ctx, *fd_in);
	if (os_fd >= 0) {
		if (fstat(os_fd, &st) != 0)
			return AEE_EFAILED;
		*len_out = (uint64_t)st.st_size;
		return 0;
	}

	if (hexagonfs_fstat(ctx->fds, (int)*fd_in, &st) != 0)
		return AEE_EFAILED;
	*len_out = (uint64_t)st.st_size;
	return 0;
}

static uint32_t apps_std_fopen_with_env(void *data,
					const struct fastrpc_io_buffer *inbufs,
					struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	uint32_t *out = outbufs[0].p;
	const char *envname = inbufs[1].p;
	const char *name = inbufs[3].p;
	const char *mode = inbufs[4].p;
	int dirfd, fd;

	if (inbufs[1].s == 0 || envname[inbufs[1].s - 1] != 0 ||
	    inbufs[3].s == 0 || name[inbufs[3].s - 1] != 0 ||
	    inbufs[4].s == 0 || mode[inbufs[4].s - 1] != 0)
		return AEE_EBADPARM;

	if (mode[0] == 'w' || mode[0] == 'a' || strchr(mode, '+') != NULL)
		return open_ram_rw_file(ctx, name, mode, out);

	if (!strcmp(envname, "ADSP_LIBRARY_PATH")) {
		dirfd = ctx->adsp_library_dirfd;
	} else if (!strcmp(envname, "ADSP_AVS_CFG_PATH")) {
		dirfd = ctx->adsp_avs_cfg_dirfd;
	} else {
		dirfd = ctx->rootfd;
	}

	if (dirfd < 0)
		return AEE_EFAILED;

	fd = hexagonfs_openat(ctx->fds, ctx->rootfd, dirfd, name);
	if (fd < 0)
		return AEE_EFAILED;

	*out = (uint32_t)fd;
	return 0;
}

static uint32_t apps_std_fremove(void *data,
				 const struct fastrpc_io_buffer *inbufs,
				 struct fastrpc_io_buffer *outbufs)
{
	(void)data;
	(void)outbufs;
	const char *name = inbufs[1].p;
	char ram_path[512];

	if (inbufs[1].s == 0 || name[inbufs[1].s - 1] != 0)
		return AEE_EBADPARM;
	if (!translate_ram_rw_path(name, ram_path, sizeof(ram_path)))
		return AEE_EUNSUPPORTED;
	if (unlink(ram_path) != 0 && errno != ENOENT)
		return AEE_EFAILED;
	return 0;
}

static uint32_t apps_std_mkdir(void *data,
			       const struct fastrpc_io_buffer *inbufs,
			       struct fastrpc_io_buffer *outbufs)
{
	(void)data;
	(void)outbufs;
	const char *name = inbufs[1].p;
	char ram_path[512];

	if (inbufs[1].s == 0 || name[inbufs[1].s - 1] != 0)
		return AEE_EBADPARM;
	if (!translate_ram_rw_path(name, ram_path, sizeof(ram_path)))
		return AEE_EUNSUPPORTED;
	if (mkdir(ram_path, 0775) != 0 && errno != EEXIST)
		return AEE_EFAILED;
	return 0;
}

static uint32_t apps_std_frename(void *data,
				 const struct fastrpc_io_buffer *inbufs,
				 struct fastrpc_io_buffer *outbufs)
{
	(void)data;
	(void)outbufs;
	const char *oldname = inbufs[1].p;
	const char *newname = inbufs[2].p;
	char old_ram[512], new_ram[512];

	if (inbufs[1].s == 0 || oldname[inbufs[1].s - 1] != 0 ||
	    inbufs[2].s == 0 || newname[inbufs[2].s - 1] != 0)
		return AEE_EBADPARM;
	if (!translate_ram_rw_path(oldname, old_ram, sizeof(old_ram)) ||
	    !translate_ram_rw_path(newname, new_ram, sizeof(new_ram)))
		return AEE_EUNSUPPORTED;
	if (rename(old_ram, new_ram) != 0)
		return AEE_EFAILED;
	return 0;
}

static uint32_t apps_std_opendir(void *data,
				 const struct fastrpc_io_buffer *inbufs,
				 struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	uint64_t *dir_out = outbufs[0].p;
	int ret;

	if (inbufs[1].s == 0 || ((const char *) inbufs[1].p)[inbufs[1].s - 1] != 0)
		return AEE_EBADPARM;

	ret = hexagonfs_openat(ctx->fds, ctx->rootfd, ctx->rootfd, inbufs[1].p);
	if (ret < 0)
		return AEE_EFAILED;

	*dir_out = (uint64_t)ret;
	return 0;
}

static uint32_t apps_std_closedir(void *data,
				  const struct fastrpc_io_buffer *inbufs,
				  struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const uint64_t *dir = inbufs[0].p;
	(void)outbufs;

	if (hexagonfs_close(ctx->fds, (int)*dir))
		return AEE_EFAILED;
	return 0;
}

static uint32_t apps_std_readdir(void *data,
				 const struct fastrpc_io_buffer *inbufs,
				 struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	const uint64_t *dir = inbufs[0].p;
	struct {
		uint32_t inode;
		char name[255];
		uint32_t is_eof;
	} *first_out = outbufs[0].p;

	int ret = hexagonfs_readdir(ctx->fds, (int)*dir, 255, first_out->name);
	if (ret < 0)
		return AEE_EFAILED;

	first_out->inode = 0;
	first_out->is_eof = (*first_out->name == '\0');
	return 0;
}

static uint32_t apps_std_stat(void *data,
			      const struct fastrpc_io_buffer *inbufs,
			      struct fastrpc_io_buffer *outbufs)
{
	struct apps_std_ctx *ctx = data;
	struct {
		uint64_t tsz;
		uint64_t dev;
		uint64_t ino;
		uint32_t mode;
		uint32_t nlink;
		uint64_t rdev;
		uint64_t size;
		int64_t atime;
		int64_t atimensec;
		int64_t mtime;
		int64_t mtimensec;
		int64_t ctime;
		int64_t ctimensec;
	} *first_out = outbufs[0].p;
	const char *pathname = inbufs[1].p;
	struct stat stats;
	int fd, ret;

	if (inbufs[1].s == 0 || pathname[inbufs[1].s - 1] != 0)
		return AEE_EBADPARM;

	fd = hexagonfs_openat(ctx->fds, ctx->rootfd, ctx->adsp_library_dirfd, pathname);
	if (fd < 0)
		return AEE_EFAILED;

	ret = hexagonfs_fstat(ctx->fds, fd, &stats);
	hexagonfs_close(ctx->fds, fd);
	if (ret)
		return AEE_EFAILED;

	first_out->tsz = 0;
	first_out->dev = stats.st_dev;
	first_out->ino = stats.st_ino;
	first_out->mode = stats.st_mode;
	first_out->nlink = stats.st_nlink;
	first_out->rdev = stats.st_rdev;
	first_out->size = stats.st_size;
	first_out->atime = (int64_t) stats.st_atim.tv_sec;
	first_out->atimensec = (int64_t) stats.st_atim.tv_nsec;
	first_out->mtime = (int64_t) stats.st_mtim.tv_sec;
	first_out->mtimensec = (int64_t) stats.st_mtim.tv_nsec;
	first_out->ctime = (int64_t) stats.st_ctim.tv_sec;
	first_out->ctimensec = (int64_t) stats.st_ctim.tv_nsec;

	return 0;
}

struct fastrpc_interface *fastrpc_apps_std_init(struct hexagonfs_dirent *root)
{
	struct fastrpc_interface *iface;
	struct apps_std_ctx *ctx;

	iface = malloc(sizeof(struct fastrpc_interface));
	if (iface == NULL)
		return NULL;

	ctx = calloc(1, sizeof(struct apps_std_ctx));
	if (ctx == NULL)
		goto err_free_iface;

	for (int i = 0; i < RAM_RW_MAX_FDS; i++)
		ctx->rw_fds[i] = -1;

	memcpy(iface, &apps_std_interface, sizeof(struct fastrpc_interface));

	ctx->rootfd = hexagonfs_open_root(ctx->fds, root);
	if (ctx->rootfd < 0)
		goto err_free_ctx;

	ctx->adsp_avs_cfg_dirfd = hexagonfs_openat(ctx->fds,
						   ctx->rootfd,
						   ctx->rootfd,
						   "/vendor/etc/acdbdata/");
	ctx->adsp_library_dirfd = hexagonfs_openat(ctx->fds,
						   ctx->rootfd,
						   ctx->rootfd,
						   "/usr/lib/qcom/adsp/");

	iface->data = ctx;
	return iface;

err_free_ctx:
	free(ctx);
err_free_iface:
	free(iface);
	return NULL;
}

void fastrpc_apps_std_deinit(struct fastrpc_interface *iface)
{
	struct apps_std_ctx *ctx = iface->data;
	for (int i = 0; i < HEXAGONFS_MAX_FD; i++) {
		if (ctx->fds[i] != NULL)
			hexagonfs_close(ctx->fds, i);
	}
	for (int i = 0; i < RAM_RW_MAX_FDS; i++) {
		if (ctx->rw_fds[i] >= 0)
			close(ctx->rw_fds[i]);
	}
	free(iface->data);
	free(iface);
}

static const struct fastrpc_function_impl apps_std_procs[] = {
	[0]  = { .def = &apps_std_fopen_def,          .impl = apps_std_fopen },
	[1]  = { .def = NULL,                         .impl = NULL },
	[2]  = { .def = &apps_std_fflush_def,         .impl = apps_std_fflush },
	[3]  = { .def = &apps_std_fclose_def,         .impl = apps_std_fclose },
	[4]  = { .def = &apps_std_fread_def,          .impl = apps_std_fread },
	[5]  = { .def = &apps_std_fwrite_def,         .impl = apps_std_fwrite },
	[9]  = { .def = &apps_std_fseek_def,          .impl = apps_std_fseek },
	[10] = { .def = &apps_std_flen_def,           .impl = apps_std_flen },
	[19] = { .def = &apps_std_fopen_with_env_def, .impl = apps_std_fopen_with_env },
	[23] = { .def = &apps_std_fsync_def,          .impl = apps_std_fsync },
	[24] = { .def = &apps_std_fremove_def,        .impl = apps_std_fremove },
	[26] = { .def = &apps_std_opendir_def,        .impl = apps_std_opendir },
	[27] = { .def = &apps_std_closedir_def,       .impl = apps_std_closedir },
	[28] = { .def = &apps_std_readdir_def,        .impl = apps_std_readdir },
	[29] = { .def = &apps_std_mkdir_def,          .impl = apps_std_mkdir },
	[31] = { .def = &apps_std_stat_def,           .impl = apps_std_stat },
	[33] = { .def = &apps_std_frename_def,        .impl = apps_std_frename },
};

const struct fastrpc_interface apps_std_interface = {
	.name = "apps_std",
	.n_procs = sizeof(apps_std_procs) / sizeof(apps_std_procs[0]),
	.procs = apps_std_procs,
};
