/*
 * beryl_kms_gbm.c - Tiny LD_PRELOAD bridge for Mesa Zink on split KMS/GPU.
 *
 * When GALLIUM_DRIVER=zink runs on a display-only KMS node (/dev/dri/card0),
 * gbm_bo_get_handle() / gbm_bo_get_handle_for_plane() returns 0 because Zink
 * only exposes WINSYS_HANDLE_TYPE_FD (DMA-BUF), not card0 GEM handles.
 *
 * When handle.u32 == 0, this shim exports the BO's DMA-BUF fd and imports it
 * into card0 via DRM_IOCTL_PRIME_FD_TO_HANDLE so ADDFB2 succeeds zero-copy.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

struct drm_prime_handle {
	uint32_t handle;
	uint32_t flags;
	int32_t fd;
};
#define DRM_IOCTL_PRIME_FD_TO_HANDLE _IOWR('d', 0x2e, struct drm_prime_handle)

struct gbm_bo;
struct gbm_device;

union gbm_bo_handle {
	void *ptr;
	int32_t s32;
	uint32_t u32;
	int64_t s64;
	uint64_t u64;
};

static union gbm_bo_handle (*real_gbm_bo_get_handle)(struct gbm_bo *) = NULL;
static union gbm_bo_handle (*real_gbm_bo_get_handle_for_plane)(struct gbm_bo *, int) = NULL;
static int (*real_gbm_bo_get_fd)(struct gbm_bo *) = NULL;
static int (*real_gbm_bo_get_fd_for_plane)(struct gbm_bo *, int) = NULL;
static struct gbm_device *(*real_gbm_bo_get_device)(struct gbm_bo *) = NULL;
static int (*real_gbm_device_get_fd)(struct gbm_device *) = NULL;

static void resolve_syms(void)
{
	if (!real_gbm_bo_get_handle)
		real_gbm_bo_get_handle = dlsym(RTLD_NEXT, "gbm_bo_get_handle");
	if (!real_gbm_bo_get_handle_for_plane)
		real_gbm_bo_get_handle_for_plane = dlsym(RTLD_NEXT, "gbm_bo_get_handle_for_plane");
	if (!real_gbm_bo_get_fd)
		real_gbm_bo_get_fd = dlsym(RTLD_NEXT, "gbm_bo_get_fd");
	if (!real_gbm_bo_get_fd_for_plane)
		real_gbm_bo_get_fd_for_plane = dlsym(RTLD_NEXT, "gbm_bo_get_fd_for_plane");
	if (!real_gbm_bo_get_device)
		real_gbm_bo_get_device = dlsym(RTLD_NEXT, "gbm_bo_get_device");
	if (!real_gbm_device_get_fd)
		real_gbm_device_get_fd = dlsym(RTLD_NEXT, "gbm_device_get_fd");
}

static uint32_t import_bo_to_drm(struct gbm_bo *bo, int plane)
{
	if (!bo || !real_gbm_bo_get_device || !real_gbm_device_get_fd)
		return 0;
	struct gbm_device *dev = real_gbm_bo_get_device(bo);
	if (!dev)
		return 0;
	int drm_fd = real_gbm_device_get_fd(dev);
	if (drm_fd < 0)
		return 0;

	int dmabuf_fd = -1;
	if (plane >= 0 && real_gbm_bo_get_fd_for_plane)
		dmabuf_fd = real_gbm_bo_get_fd_for_plane(bo, plane);
	else if (real_gbm_bo_get_fd)
		dmabuf_fd = real_gbm_bo_get_fd(bo);

	if (dmabuf_fd < 0)
		return 0;

	struct drm_prime_handle args = {
		.handle = 0,
		.flags = 0,
		.fd = dmabuf_fd,
	};
	int rc = ioctl(drm_fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &args);
	close(dmabuf_fd);
	if (rc != 0) {
		fprintf(stderr, "[beryl_kms_gbm] PRIME_FD_TO_HANDLE(drm=%d) failed: %m\n", drm_fd);
		return 0;
	}
	return args.handle;
}

__attribute__((visibility("default")))
union gbm_bo_handle gbm_bo_get_handle(struct gbm_bo *bo)
{
	resolve_syms();
	union gbm_bo_handle h = { .u64 = 0 };
	uint32_t prime_h = import_bo_to_drm(bo, -1);
	if (prime_h != 0) {
		h.u32 = prime_h;
		return h;
	}
	if (real_gbm_bo_get_handle)
		h = real_gbm_bo_get_handle(bo);
	return h;
}

__attribute__((visibility("default")))
union gbm_bo_handle gbm_bo_get_handle_for_plane(struct gbm_bo *bo, int plane)
{
	resolve_syms();
	union gbm_bo_handle h = { .u64 = 0 };
	uint32_t prime_h = import_bo_to_drm(bo, plane);
	if (prime_h != 0) {
		h.u32 = prime_h;
		return h;
	}
	if (real_gbm_bo_get_handle_for_plane)
		h = real_gbm_bo_get_handle_for_plane(bo, plane);
	return h;
}
