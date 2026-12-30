/*
 * libgbm.so.1 for phones with Android drivers: buffers from Android's ION allocator.
 * They are plain rows of pixels (DRM_FORMAT_MOD_LINEAR) in cached memory, so the
 * graphics chip, the processor and the display can all use them without copying.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <gbm.h>
#include <linux/dma-buf.h>
#include <xf86drm.h>
#include "gpu.h"

#define LINEAR 0ULL
#define NO_MODIFIER 0x00ffffffffffffffULL

/* the old ION interface of the phones' 4.x kernels */
struct ion_alloc { size_t len, align; unsigned heaps, flags; int handle; };
struct ion_fd { int handle, fd; };
#define ION_ALLOC _IOWR('I', 0, struct ion_alloc)
#define ION_FREE _IOWR('I', 1, int)
#define ION_SHARE _IOWR('I', 4, struct ion_fd)
#define ION_CACHED 1

struct gbm_device { int fd, ion; };
struct gbm_bo {
	struct gbm_device *gbm;
	uint32_t width, height, stride, format, kms;
	int fd, imported;
	void *map, *user;
	int maps;
	void (*destroy)(struct gbm_bo *, void *);
};

static int bytes(uint32_t format)
{
	switch (format) {
	case GBM_FORMAT_ABGR8888: case GBM_FORMAT_XBGR8888:
	case GBM_FORMAT_ARGB8888: case GBM_FORMAT_XRGB8888:
		return 4;
	case GBM_FORMAT_RGB565: case GBM_FORMAT_GR88:
		return 2;
	case GBM_FORMAT_R8:
		return 1;
	}
	return 0;
}

GPU_EXPORT struct gbm_device *gbm_create_device(int fd)
{
	struct gbm_device *g = calloc(1, sizeof(*g));

	if (!g)
		return NULL;
	g->fd = fd;
	g->ion = open("/dev/ion", O_RDONLY | O_CLOEXEC);
	if (g->ion < 0) {
		free(g);
		return NULL;
	}
	return g;
}

GPU_EXPORT void gbm_device_destroy(struct gbm_device *g)
{
	close(g->ion);
	free(g);
}

GPU_EXPORT int gbm_device_get_fd(struct gbm_device *g) { return g->fd; }
GPU_EXPORT const char *gbm_device_get_backend_name(struct gbm_device *g) { return "tantraos-ion"; }

GPU_EXPORT int gbm_device_is_format_supported(struct gbm_device *g, uint32_t format, uint32_t usage)
{
	return bytes(format) != 0;
}

GPU_EXPORT int gbm_device_get_format_modifier_plane_count(struct gbm_device *g, uint32_t format, uint64_t modifier)
{
	return bytes(format) && modifier == LINEAR ? 1 : -1;
}

GPU_EXPORT struct gbm_bo *gbm_bo_create(struct gbm_device *g, uint32_t w, uint32_t h, uint32_t format, uint32_t flags)
{
	struct gbm_bo *bo;
	struct ion_alloc a = { .align = 4096, .heaps = 1 /* system */, .flags = ION_CACHED };
	struct ion_fd f = { .fd = -1 };
	int cpp = bytes(format), failed;

	if (!cpp || !w || !h || w > 8192 || h > 8192) {
		errno = EINVAL;
		return NULL;
	}
	bo = calloc(1, sizeof(*bo));
	if (!bo)
		return NULL;
	/* rows of whole 32-pixel blocks, as the display wants them */
	*bo = (struct gbm_bo){ .gbm = g, .width = w, .height = h, .stride = ((w + 31) & ~31) * cpp, .format = format, .fd = -1 };
	a.len = (bo->stride * h + 4095) & ~4095;
	if (ioctl(g->ion, ION_ALLOC, &a)) {
		free(bo);
		return NULL;
	}
	f.handle = a.handle;
	failed = ioctl(g->ion, ION_SHARE, &f);
	ioctl(g->ion, ION_FREE, &a.handle); /* the file descriptor keeps the memory */
	if (failed) {
		free(bo);
		return NULL;
	}
	bo->fd = f.fd;
	fcntl(bo->fd, F_SETFD, FD_CLOEXEC);
	return bo;
}

GPU_EXPORT struct gbm_bo *gbm_bo_create_with_modifiers2(struct gbm_device *g, uint32_t w, uint32_t h, uint32_t format,
							const uint64_t *mods, const unsigned int n, uint32_t flags)
{
	for (unsigned int i = 0; i < n; i++)
		if (mods[i] == LINEAR || mods[i] == NO_MODIFIER)
			return gbm_bo_create(g, w, h, format, flags);
	errno = EINVAL;
	return NULL;
}

GPU_EXPORT struct gbm_bo *gbm_bo_create_with_modifiers(struct gbm_device *g, uint32_t w, uint32_t h, uint32_t format,
						       const uint64_t *mods, const unsigned int n)
{
	return gbm_bo_create_with_modifiers2(g, w, h, format, mods, n, 0);
}

GPU_EXPORT struct gbm_bo *gbm_bo_import(struct gbm_device *g, uint32_t type, void *data, uint32_t flags)
{
	struct gbm_bo *bo, b = { .gbm = g, .imported = 1 };

	if (type == GBM_BO_IMPORT_FD) {
		struct gbm_import_fd_data *d = data;
		b.width = d->width; b.height = d->height; b.stride = d->stride; b.format = d->format; b.fd = d->fd;
	} else if (type == GBM_BO_IMPORT_FD_MODIFIER) {
		struct gbm_import_fd_modifier_data *d = data;
		if (d->num_fds != 1 || d->offsets[0] || (d->modifier != LINEAR && d->modifier != NO_MODIFIER)) {
			errno = EINVAL;
			return NULL;
		}
		b.width = d->width; b.height = d->height; b.stride = d->strides[0]; b.format = d->format; b.fd = d->fds[0];
	} else {
		errno = ENOSYS;
		return NULL;
	}
	if (!bytes(b.format)) {
		errno = EINVAL;
		return NULL;
	}
	b.fd = fcntl(b.fd, F_DUPFD_CLOEXEC, 0);
	bo = b.fd < 0 ? NULL : malloc(sizeof(*bo));
	if (bo)
		*bo = b;
	else if (b.fd >= 0)
		close(b.fd);
	return bo;
}

GPU_EXPORT void gbm_bo_destroy(struct gbm_bo *bo)
{
	if (bo->destroy)
		bo->destroy(bo, bo->user);
	if (bo->map)
		munmap(bo->map, bo->stride * bo->height);
	if (bo->kms) {
		struct drm_gem_close c = { .handle = bo->kms };
		drmIoctl(bo->gbm->fd, DRM_IOCTL_GEM_CLOSE, &c);
	}
	close(bo->fd);
	free(bo);
}

static int cpu_access(struct gbm_bo *bo, uint64_t flags)
{
	struct dma_buf_sync s = { flags | DMA_BUF_SYNC_RW };

	return ioctl(bo->fd, DMA_BUF_IOCTL_SYNC, &s);
}

GPU_EXPORT void *gbm_bo_map(struct gbm_bo *bo, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
			    uint32_t flags, uint32_t *stride, void **data)
{
	if (!bo->map) {
		void *m = mmap(NULL, bo->stride * bo->height, PROT_READ | PROT_WRITE, MAP_SHARED, bo->fd, 0);
		if (m == MAP_FAILED)
			return NULL;
		bo->map = m;
	}
	if (!bo->maps++)
		cpu_access(bo, DMA_BUF_SYNC_START);
	*stride = bo->stride;
	*data = bo;
	return (char *)bo->map + y * bo->stride + x * bytes(bo->format);
}

GPU_EXPORT void gbm_bo_unmap(struct gbm_bo *bo, void *data)
{
	if (bo->maps && !--bo->maps)
		cpu_access(bo, DMA_BUF_SYNC_END);
}

GPU_EXPORT int gbm_bo_write(struct gbm_bo *bo, const void *buf, size_t count)
{
	uint32_t stride;
	void *data, *to;

	if (count > (size_t)bo->stride * bo->height || !(to = gbm_bo_map(bo, 0, 0, bo->width, bo->height, 0, &stride, &data)))
		return -1;
	memcpy(to, buf, count);
	gbm_bo_unmap(bo, data);
	return 0;
}

GPU_EXPORT uint32_t gbm_bo_get_width(struct gbm_bo *bo) { return bo->width; }
GPU_EXPORT uint32_t gbm_bo_get_height(struct gbm_bo *bo) { return bo->height; }
GPU_EXPORT uint32_t gbm_bo_get_stride(struct gbm_bo *bo) { return bo->stride; }
GPU_EXPORT uint32_t gbm_bo_get_stride_for_plane(struct gbm_bo *bo, int plane) { return plane ? 0 : bo->stride; }
GPU_EXPORT uint32_t gbm_bo_get_format(struct gbm_bo *bo) { return bo->format; }
GPU_EXPORT uint32_t gbm_bo_get_bpp(struct gbm_bo *bo) { return bytes(bo->format) * 8; }
GPU_EXPORT uint32_t gbm_bo_get_offset(struct gbm_bo *bo, int plane) { return 0; }
GPU_EXPORT struct gbm_device *gbm_bo_get_device(struct gbm_bo *bo) { return bo->gbm; }
GPU_EXPORT uint64_t gbm_bo_get_modifier(struct gbm_bo *bo) { return LINEAR; }
GPU_EXPORT int gbm_bo_get_plane_count(struct gbm_bo *bo) { return 1; }
GPU_EXPORT int gbm_bo_get_fd(struct gbm_bo *bo) { return fcntl(bo->fd, F_DUPFD_CLOEXEC, 0); }
GPU_EXPORT int gbm_bo_get_fd_for_plane(struct gbm_bo *bo, int plane) { return plane ? -1 : gbm_bo_get_fd(bo); }
GPU_EXPORT void *gbm_bo_get_user_data(struct gbm_bo *bo) { return bo->user; }

/* The number the display driver knows the buffer by */
GPU_EXPORT union gbm_bo_handle gbm_bo_get_handle(struct gbm_bo *bo)
{
	union gbm_bo_handle h;

	if (!bo->kms)
		drmPrimeFDToHandle(bo->gbm->fd, bo->fd, &bo->kms);
	h.u64 = 0;
	h.u32 = bo->kms;
	return h;
}

GPU_EXPORT union gbm_bo_handle gbm_bo_get_handle_for_plane(struct gbm_bo *bo, int plane)
{
	return gbm_bo_get_handle(bo);
}

GPU_EXPORT void gbm_bo_set_user_data(struct gbm_bo *bo, void *data, void (*destroy)(struct gbm_bo *, void *))
{
	bo->user = data;
	bo->destroy = destroy;
}

/* Window surfaces: not yet, see egl.c */
GPU_EXPORT struct gbm_surface *gbm_surface_create(struct gbm_device *g, uint32_t w, uint32_t h, uint32_t format, uint32_t flags)
{
	errno = ENOSYS;
	return NULL;
}
GPU_EXPORT struct gbm_surface *gbm_surface_create_with_modifiers(struct gbm_device *g, uint32_t w, uint32_t h, uint32_t format, const uint64_t *m, const unsigned int n)
{
	return gbm_surface_create(g, w, h, format, 0);
}
GPU_EXPORT struct gbm_surface *gbm_surface_create_with_modifiers2(struct gbm_device *g, uint32_t w, uint32_t h, uint32_t format, const uint64_t *m, const unsigned int n, uint32_t flags)
{
	return gbm_surface_create(g, w, h, format, flags);
}
GPU_EXPORT struct gbm_bo *gbm_surface_lock_front_buffer(struct gbm_surface *s) { return NULL; }
GPU_EXPORT void gbm_surface_release_buffer(struct gbm_surface *s, struct gbm_bo *bo) { }
GPU_EXPORT int gbm_surface_has_free_buffers(struct gbm_surface *s) { return 0; }
GPU_EXPORT void gbm_surface_destroy(struct gbm_surface *s) { }

GPU_EXPORT char *gbm_format_get_name(uint32_t format, struct gbm_format_name_desc *desc)
{
	memcpy(desc->name, &format, 4);
	desc->name[4] = 0;
	return desc->name;
}
