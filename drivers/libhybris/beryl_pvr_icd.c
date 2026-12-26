/*
 * beryl_pvr_icd.c - Standard Khronos Linux Vulkan ICD shim wrapping
 * Android's PowerVR Vulkan HAL (vulkan.mtk.so) via libhybris.
 *
 * Exposes PowerVR B-Series BXM-8-256 (Vulkan 1.3.303) to the standard Linux
 * Vulkan loader (libvulkan.so.1) and Mesa Zink.
 *
 * Bridges two gaps between Android's PowerVR Vulkan HAL and Mesa Zink/GBM:
 * 1. DMA-BUF <-> OPAQUE_FD translation:
 *    vulkan.mtk.so rejects VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT in
 *    image queries, while its OPAQUE_FD path is backed by real Linux dma_buf
 *    fds via pvrsrvkm's physmem_dmabuf.c.
 * 2. Linear-only VK_EXT_image_drm_format_modifier emulation:
 *    Maps DRM_FORMAT_MOD_LINEAR (0) <-> VK_IMAGE_TILING_LINEAR so Mesa Zink
 *    can allocate and export linear DMA-BUF scanout buffers for mediatek-drm.
 */

#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <vulkan/vulkan.h>

#ifndef DRM_FORMAT_MOD_LINEAR
#define DRM_FORMAT_MOD_LINEAR 0ULL
#endif

extern void *android_dlopen(const char *filename, int flag);
extern void *android_dlsym(void *handle, const char *symbol);

struct hw_module_t;
struct hw_device_t;

struct hw_module_methods_t {
	int (*open)(const struct hw_module_t *module, const char *id,
		    struct hw_device_t **device);
};

struct hw_module_t {
	uint32_t tag;
	uint16_t module_api_version;
	uint16_t hal_api_version;
	const char *id;
	const char *name;
	const char *author;
	struct hw_module_methods_t *methods;
	void *dso;
	uint64_t reserved[32 - 7];
};

struct hw_device_t {
	uint32_t tag;
	uint32_t version;
	struct hw_module_t *module;
	uint64_t reserved[12];
	int (*close)(struct hw_device_t *device);
};

struct hwvulkan_device_t {
	struct hw_device_t common;
	PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
	PFN_vkCreateInstance CreateInstance;
	PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
};

static pthread_once_t g_init_once = PTHREAD_ONCE_INIT;
static struct hwvulkan_device_t *g_vkdev = NULL;
static int g_debug = 0;

/* Real function pointers resolved lazily from vulkan.mtk.so */
static PFN_vkGetDeviceProcAddr g_real_GetDeviceProcAddr = NULL;
static PFN_vkEnumerateDeviceExtensionProperties g_real_EnumDevExtProps = NULL;
static PFN_vkCreateDevice g_real_CreateDevice = NULL;
static PFN_vkGetPhysicalDeviceFormatProperties2 g_real_GetPhysDevFmtProps2 = NULL;
static PFN_vkGetPhysicalDeviceProperties2 g_real_GetPhysDevProps2 = NULL;
static PFN_vkGetPhysicalDeviceImageFormatProperties2 g_real_GetPhysDevImgFmtProps2 = NULL;
static PFN_vkGetPhysicalDeviceExternalBufferProperties g_real_GetPhysDevExtBufProps = NULL;
static PFN_vkCreateImage g_real_CreateImage = NULL;
static PFN_vkCreateBuffer g_real_CreateBuffer = NULL;
static PFN_vkAllocateMemory g_real_AllocateMemory = NULL;
static PFN_vkFreeMemory g_real_FreeMemory = NULL;
static PFN_vkGetMemoryFdKHR g_real_GetMemoryFdKHR = NULL;
static PFN_vkGetMemoryFdPropertiesKHR g_real_GetMemoryFdPropertiesKHR = NULL;
static PFN_vkGetImageSubresourceLayout g_real_GetImageSubresourceLayout = NULL;

/* CMA dumb-buffer backing table for exportable scanout allocations */
#define MAX_CMA_ALLOCS 128
struct cma_alloc_entry {
	VkDeviceMemory mem;
	int dmabuf_fd;
	uint32_t dumb_handle;
};
static pthread_mutex_t g_cma_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_cma_drm_fd = -1;
static struct cma_alloc_entry g_cma_table[MAX_CMA_ALLOCS];

static int get_cma_drm_fd(void)
{
	if (g_cma_drm_fd < 0)
		g_cma_drm_fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	return g_cma_drm_fd;
}

static int cma_alloc_dmabuf(uint64_t size, int *out_fd, uint32_t *out_handle)
{
	int drm_fd = get_cma_drm_fd();
	if (drm_fd < 0)
		return -1;
	uint32_t pages = (uint32_t)((size + 4095ULL) / 4096ULL);
	if (pages == 0)
		pages = 1;
	struct drm_mode_create_dumb creq = {
		.width = 1024,
		.height = pages,
		.bpp = 32,
	};
	if (ioctl(drm_fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) != 0)
		return -1;
	struct drm_prime_handle preq = {
		.handle = creq.handle,
		.flags = DRM_CLOEXEC | DRM_RDWR,
		.fd = -1,
	};
	if (ioctl(drm_fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &preq) != 0 || preq.fd < 0) {
		struct drm_mode_destroy_dumb dreq = { .handle = creq.handle };
		ioctl(drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
		return -1;
	}
	*out_fd = preq.fd;
	*out_handle = creq.handle;
	return 0;
}

static void cma_destroy_dumb(uint32_t handle)
{
	if (g_cma_drm_fd >= 0 && handle) {
		struct drm_mode_destroy_dumb dreq = { .handle = handle };
		ioctl(g_cma_drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
	}
}

static inline VkExternalMemoryHandleTypeFlags
dmabuf_to_opaque(VkExternalMemoryHandleTypeFlags flags)
{
	if (flags & VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) {
		flags &= ~VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
		flags |= VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	}
	return flags;
}

/* Strip a single sType from a pNext chain in-place; returns removed node & prev link. */
static VkBaseOutStructure *
pnext_unlink(const void **head_pnext, VkStructureType target, VkBaseOutStructure ***out_prev)
{
	VkBaseOutStructure **pp = (VkBaseOutStructure **)head_pnext;
	while (*pp) {
		if ((*pp)->sType == target) {
			VkBaseOutStructure *node = *pp;
			*pp = node->pNext;
			*out_prev = pp;
			return node;
		}
		pp = &(*pp)->pNext;
	}
	*out_prev = NULL;
	return NULL;
}

static void pnext_relink(VkBaseOutStructure **prev, VkBaseOutStructure *node)
{
	if (prev && node) {
		node->pNext = *prev;
		*prev = node;
	}
}

/* --- Device extension list: inject VK_EXT_image_drm_format_modifier --- */

static VKAPI_ATTR VkResult VKAPI_CALL
hook_EnumDevExtProps(VkPhysicalDevice physicalDevice, const char *pLayerName,
		     uint32_t *pPropertyCount, VkExtensionProperties *pProperties)
{
	if (pLayerName != NULL)
		return g_real_EnumDevExtProps(physicalDevice, pLayerName, pPropertyCount, pProperties);

	uint32_t real_cnt = 0;
	VkResult res = g_real_EnumDevExtProps(physicalDevice, NULL, &real_cnt, NULL);
	if (res != VK_SUCCESS)
		return res;

	VkExtensionProperties *tmp = (VkExtensionProperties *)malloc(real_cnt * sizeof(*tmp));
	if (!tmp)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	res = g_real_EnumDevExtProps(physicalDevice, NULL, &real_cnt, tmp);
	if (res != VK_SUCCESS && res != VK_INCOMPLETE) {
		free(tmp);
		return res;
	}

	int has_mod = 0;
	for (uint32_t i = 0; i < real_cnt; i++) {
		if (strcmp(tmp[i].extensionName, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME) == 0) {
			has_mod = 1;
			break;
		}
	}

	uint32_t total = real_cnt + (has_mod ? 0 : 1);
	if (!pProperties) {
		*pPropertyCount = total;
		free(tmp);
		return VK_SUCCESS;
	}

	uint32_t to_copy = (*pPropertyCount < real_cnt) ? *pPropertyCount : real_cnt;
	memcpy(pProperties, tmp, to_copy * sizeof(*tmp));
	free(tmp);

	if (!has_mod && *pPropertyCount >= total) {
		memset(&pProperties[real_cnt], 0, sizeof(pProperties[real_cnt]));
		strncpy(pProperties[real_cnt].extensionName,
			VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
			VK_MAX_EXTENSION_NAME_SIZE - 1);
		pProperties[real_cnt].specVersion = 2;
		*pPropertyCount = total;
		return VK_SUCCESS;
	}
	if (*pPropertyCount < total)
		return VK_INCOMPLETE;
	*pPropertyCount = total;
	return VK_SUCCESS;
}

/* Strip synthetic VK_EXT_image_drm_format_modifier before passing to vulkan.mtk.so */
static VKAPI_ATTR VkResult VKAPI_CALL
hook_CreateDevice(VkPhysicalDevice physicalDevice,
		  const VkDeviceCreateInfo *pCreateInfo,
		  const VkAllocationCallbacks *pAllocator,
		  VkDevice *pDevice)
{
	VkDeviceCreateInfo ci = *pCreateInfo;
	const char **filtered = NULL;
	uint32_t fcnt = 0;

	if (ci.enabledExtensionCount > 0 && ci.ppEnabledExtensionNames) {
		filtered = (const char **)malloc(ci.enabledExtensionCount * sizeof(const char *));
		if (!filtered)
			return VK_ERROR_OUT_OF_HOST_MEMORY;
		for (uint32_t i = 0; i < ci.enabledExtensionCount; i++) {
			if (strcmp(ci.ppEnabledExtensionNames[i],
				   VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME) == 0)
				continue;
			filtered[fcnt++] = ci.ppEnabledExtensionNames[i];
		}
		ci.enabledExtensionCount = fcnt;
		ci.ppEnabledExtensionNames = filtered;
	}

	VkResult res = g_real_CreateDevice(physicalDevice, &ci, pAllocator, pDevice);
	free(filtered);
	return res;
}

/* --- Physical device properties: pair card0 (226:0) as primary DRM node --- */

static VKAPI_ATTR void VKAPI_CALL
hook_GetPhysDevProps2(VkPhysicalDevice physicalDevice,
		      VkPhysicalDeviceProperties2 *pProperties)
{
	g_real_GetPhysDevProps2(physicalDevice, pProperties);
	if (!pProperties)
		return;
	for (VkBaseOutStructure *n = (VkBaseOutStructure *)pProperties->pNext; n; n = n->pNext) {
		if (n->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT) {
			VkPhysicalDeviceDrmPropertiesEXT *drm = (VkPhysicalDeviceDrmPropertiesEXT *)n;
			if (!drm->hasPrimary) {
				drm->hasPrimary = VK_TRUE;
				drm->primaryMajor = 226;
				drm->primaryMinor = 0;
			}
		}
	}
}

/* --- Format properties: report DRM_FORMAT_MOD_LINEAR (0) --- */

static VKAPI_ATTR void VKAPI_CALL
hook_GetPhysDevFmtProps2(VkPhysicalDevice physicalDevice, VkFormat format,
			 VkFormatProperties2 *pFormatProperties)
{
	VkBaseOutStructure **prev1 = NULL, **prev2 = NULL;
	VkDrmFormatModifierPropertiesListEXT *list1 =
		(VkDrmFormatModifierPropertiesListEXT *)pnext_unlink(
			(const void **)&pFormatProperties->pNext,
			VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT,
			&prev1);
	VkDrmFormatModifierPropertiesList2EXT *list2 =
		(VkDrmFormatModifierPropertiesList2EXT *)pnext_unlink(
			(const void **)&pFormatProperties->pNext,
			VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_2_EXT,
			&prev2);

	g_real_GetPhysDevFmtProps2(physicalDevice, format, pFormatProperties);

	pnext_relink(prev2, (VkBaseOutStructure *)list2);
	pnext_relink(prev1, (VkBaseOutStructure *)list1);

	VkFormatFeatureFlags lin = pFormatProperties->formatProperties.linearTilingFeatures;
	VkFormatFeatureFlags opt = pFormatProperties->formatProperties.optimalTilingFeatures;
	if (lin & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)
		lin |= opt & (VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
			      VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
			      VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
			      VK_FORMAT_FEATURE_BLIT_SRC_BIT |
			      VK_FORMAT_FEATURE_BLIT_DST_BIT);
	if (list1) {
		if (lin != 0) {
			if (list1->pDrmFormatModifierProperties && list1->drmFormatModifierCount >= 1) {
				list1->pDrmFormatModifierProperties[0].drmFormatModifier = DRM_FORMAT_MOD_LINEAR;
				list1->pDrmFormatModifierProperties[0].drmFormatModifierPlaneCount = 1;
				list1->pDrmFormatModifierProperties[0].drmFormatModifierTilingFeatures = lin;
			}
			list1->drmFormatModifierCount = 1;
		} else {
			list1->drmFormatModifierCount = 0;
		}
	}
	if (list2) {
		if (lin != 0) {
			if (list2->pDrmFormatModifierProperties && list2->drmFormatModifierCount >= 1) {
				list2->pDrmFormatModifierProperties[0].drmFormatModifier = DRM_FORMAT_MOD_LINEAR;
				list2->pDrmFormatModifierProperties[0].drmFormatModifierPlaneCount = 1;
				list2->pDrmFormatModifierProperties[0].drmFormatModifierTilingFeatures = lin;
			}
			list2->drmFormatModifierCount = 1;
		} else {
			list2->drmFormatModifierCount = 0;
		}
	}
}

static VKAPI_ATTR VkResult VKAPI_CALL
hook_GetPhysDevImgFmtProps2(VkPhysicalDevice physicalDevice,
			     const VkPhysicalDeviceImageFormatInfo2 *pImageFormatInfo,
			     VkImageFormatProperties2 *pImageFormatProperties)
{
	VkPhysicalDeviceImageFormatInfo2 info = *pImageFormatInfo;
	VkBaseOutStructure **prev_mod = NULL;
	VkPhysicalDeviceImageDrmFormatModifierInfoEXT *mod_info =
		(VkPhysicalDeviceImageDrmFormatModifierInfoEXT *)pnext_unlink(
			&info.pNext,
			VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT,
			&prev_mod);

	if (info.tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT) {
		if (mod_info && mod_info->drmFormatModifier != DRM_FORMAT_MOD_LINEAR) {
			pnext_relink(prev_mod, (VkBaseOutStructure *)mod_info);
			return VK_ERROR_FORMAT_NOT_SUPPORTED;
		}
		info.tiling = VK_IMAGE_TILING_LINEAR;
	}

	VkPhysicalDeviceExternalImageFormatInfo *efi = NULL;
	VkExternalMemoryHandleTypeFlagBits saved = 0;
	for (VkBaseOutStructure *n = (VkBaseOutStructure *)info.pNext; n; n = n->pNext) {
		if (n->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO) {
			efi = (VkPhysicalDeviceExternalImageFormatInfo *)n;
			saved = efi->handleType;
			if (saved == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT)
				efi->handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
			break;
		}
	}

	VkResult res = g_real_GetPhysDevImgFmtProps2(physicalDevice, &info, pImageFormatProperties);
	if (res == VK_ERROR_FORMAT_NOT_SUPPORTED && info.tiling == VK_IMAGE_TILING_LINEAR) {
		VkPhysicalDeviceImageFormatInfo2 retry = info;
		retry.flags = 0;
		retry.usage &= (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
				VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
		if (retry.usage == 0)
			retry.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
		VkBaseOutStructure **prev_fl = NULL;
		VkBaseOutStructure *node_fl = pnext_unlink(
			&retry.pNext, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, &prev_fl);
		res = g_real_GetPhysDevImgFmtProps2(physicalDevice, &retry, pImageFormatProperties);
		pnext_relink(prev_fl, node_fl);
		if (g_debug)
			fprintf(stderr, "[beryl_pvr_icd] retry ImgFmtProps2(fmt=%d, flags=0x%x->0, usage=0x%x->0x%x) -> %d\n",
				info.format, info.flags, info.usage, retry.usage, res);
	}

	if (efi) {
		efi->handleType = saved;
		if (res == VK_SUCCESS && saved == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) {
			for (VkBaseOutStructure *n = (VkBaseOutStructure *)pImageFormatProperties->pNext; n; n = n->pNext) {
				if (n->sType == VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES) {
					VkExternalImageFormatProperties *efp = (VkExternalImageFormatProperties *)n;
					efp->externalMemoryProperties.compatibleHandleTypes |=
						VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
					if (efp->externalMemoryProperties.exportFromImportedHandleTypes &
					    VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT)
						efp->externalMemoryProperties.exportFromImportedHandleTypes |=
							VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
				}
			}
		}
	}

	pnext_relink(prev_mod, (VkBaseOutStructure *)mod_info);
	if (g_debug && (efi || mod_info))
		fprintf(stderr, "[beryl_pvr_icd] GetPhysDevImgFmtProps2(ext=0x%x, mod=%d, tiling=%d, fmt=%d) -> %d\n",
			saved, mod_info ? 1 : 0, pImageFormatInfo->tiling, pImageFormatInfo->format, res);
	return res;
}

static VKAPI_ATTR void VKAPI_CALL
hook_GetPhysDevExtBufProps(VkPhysicalDevice physicalDevice,
			   const VkPhysicalDeviceExternalBufferInfo *pExternalBufferInfo,
			   VkExternalBufferProperties *pExternalBufferProperties)
{
	VkPhysicalDeviceExternalBufferInfo info = *pExternalBufferInfo;
	int is_dmabuf = (info.handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);
	if (is_dmabuf)
		info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;

	g_real_GetPhysDevExtBufProps(physicalDevice, &info, pExternalBufferProperties);

	if (is_dmabuf && pExternalBufferProperties) {
		pExternalBufferProperties->externalMemoryProperties.compatibleHandleTypes |=
			VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
		if (pExternalBufferProperties->externalMemoryProperties.exportFromImportedHandleTypes &
		    VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT)
			pExternalBufferProperties->externalMemoryProperties.exportFromImportedHandleTypes |=
				VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
	}
}

static VKAPI_ATTR VkResult VKAPI_CALL
hook_CreateImage(VkDevice device, const VkImageCreateInfo *pCreateInfo,
		 const VkAllocationCallbacks *pAllocator, VkImage *pImage)
{
	VkImageCreateInfo ci = *pCreateInfo;
	VkBaseOutStructure **prev_list = NULL, **prev_exp = NULL;
	VkBaseOutStructure *node_list = pnext_unlink(
		&ci.pNext, VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT, &prev_list);
	VkBaseOutStructure *node_exp = pnext_unlink(
		&ci.pNext, VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT, &prev_exp);

	if (ci.tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT)
		ci.tiling = VK_IMAGE_TILING_LINEAR;
	/* The Android HAL ignores the explicit DRM pitch. A sampled linear
	 * image can otherwise wrap by a pixel per row on odd window widths.
	 * Only accept the small padding of a single 32-bit RGB plane. */
	if (node_exp && ci.usage == VK_IMAGE_USAGE_SAMPLED_BIT &&
	    (ci.format == VK_FORMAT_B8G8R8A8_UNORM || ci.format == VK_FORMAT_R8G8B8A8_UNORM)) {
		const VkImageDrmFormatModifierExplicitCreateInfoEXT *mod = (const void *)node_exp;
		if (mod->drmFormatModifier == DRM_FORMAT_MOD_LINEAR &&
		    mod->drmFormatModifierPlaneCount == 1 && mod->pPlaneLayouts) {
			VkDeviceSize pitch = mod->pPlaneLayouts[0].rowPitch;
			if (pitch == ((ci.extent.width + 7u) & ~7u) * 4ULL)
				ci.extent.width = pitch / 4;
		}
	}


	VkExternalMemoryImageCreateInfo *emci = NULL;
	VkExternalMemoryHandleTypeFlags saved = 0;
	for (VkBaseOutStructure *n = (VkBaseOutStructure *)ci.pNext; n; n = n->pNext) {
		if (n->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO) {
			emci = (VkExternalMemoryImageCreateInfo *)n;
			saved = emci->handleTypes;
			emci->handleTypes = dmabuf_to_opaque(saved);
			break;
		}
	}

	VkResult res = g_real_CreateImage(device, &ci, pAllocator, pImage);
	if (res != VK_SUCCESS &&
	    ci.tiling == VK_IMAGE_TILING_LINEAR &&
	    (ci.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) {
		ci.flags &= ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
		VkBaseOutStructure **prev_fl = NULL;
		VkBaseOutStructure *node_fl = pnext_unlink(
			&ci.pNext, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, &prev_fl);
		res = g_real_CreateImage(device, &ci, pAllocator, pImage);
		pnext_relink(prev_fl, node_fl);
	}

	if (emci)
		emci->handleTypes = saved;
	pnext_relink(prev_exp, node_exp);
	pnext_relink(prev_list, node_list);

	if (g_debug && (emci || node_list || node_exp || pCreateInfo->extent.width >= 1000))
		fprintf(stderr, "[beryl_pvr_icd] vkCreateImage(%ux%u, ext=0x%x, tiling=%d->%d, fmt=%d) -> %d\n",
			pCreateInfo->extent.width, pCreateInfo->extent.height,
			saved, pCreateInfo->tiling, ci.tiling, pCreateInfo->format, res);
	return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL
hook_GetImageDrmFormatModifierPropertiesEXT(VkDevice device, VkImage image,
					    VkImageDrmFormatModifierPropertiesEXT *pProperties)
{
	(void)device;
	(void)image;
	if (!pProperties)
		return VK_ERROR_INITIALIZATION_FAILED;
	pProperties->drmFormatModifier = DRM_FORMAT_MOD_LINEAR;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL
hook_GetImageSubresourceLayout(VkDevice device, VkImage image,
			       const VkImageSubresource *pSubresource,
			       VkSubresourceLayout *pLayout)
{
	VkImageSubresource sub = *pSubresource;
	if (sub.aspectMask == VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT)
		sub.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	g_real_GetImageSubresourceLayout(device, image, &sub, pLayout);
}

static VKAPI_ATTR VkResult VKAPI_CALL
hook_CreateBuffer(VkDevice device, const VkBufferCreateInfo *pCreateInfo,
		  const VkAllocationCallbacks *pAllocator, VkBuffer *pBuffer)
{
	VkExternalMemoryBufferCreateInfo *emci = NULL;
	VkExternalMemoryHandleTypeFlags saved = 0;

	for (VkBaseOutStructure *n = (VkBaseOutStructure *)pCreateInfo->pNext; n; n = n->pNext) {
		if (n->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO) {
			emci = (VkExternalMemoryBufferCreateInfo *)n;
			saved = emci->handleTypes;
			emci->handleTypes = dmabuf_to_opaque(saved);
			break;
		}
	}

	VkResult res = g_real_CreateBuffer(device, pCreateInfo, pAllocator, pBuffer);
	if (emci)
		emci->handleTypes = saved;
	return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL
hook_AllocateMemory(VkDevice device, const VkMemoryAllocateInfo *pAllocateInfo,
		    const VkAllocationCallbacks *pAllocator, VkDeviceMemory *pMemory)
{
	VkMemoryAllocateInfo ai = *pAllocateInfo;
	VkBaseOutStructure **prev_ex = NULL;
	VkExportMemoryAllocateInfo *ex = (VkExportMemoryAllocateInfo *)pnext_unlink(
		&ai.pNext, VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &prev_ex);

	VkImportMemoryFdInfoKHR *im = NULL;
	VkExternalMemoryHandleTypeFlagBits saved_im = 0;
	for (VkBaseOutStructure *n = (VkBaseOutStructure *)ai.pNext; n; n = n->pNext) {
		if (n->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR) {
			im = (VkImportMemoryFdInfoKHR *)n;
			saved_im = im->handleType;
			if (saved_im == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT)
				im->handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
		}
	}

	/* If this is an exportable allocation (not already an import), back it with
	 * a physically contiguous CMA dumb buffer from /dev/dri/card0 so mediatek-drm
	 * (which has no IOMMU) can scan it out zero-copy! */
	/* Wayland clients export to a GPU sampler, not to the display engine.
	 * Keep the small DMA32 CMA pool for actual KMS framebuffers. */
	const char *client = getenv("BERYL_PVR_CLIENT");
	if (!(client && !strcmp(client, "1")) && ex && !im && (ex->handleTypes & (VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT |
					     VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT))) {
		int cma_fd = -1;
		uint32_t dumb_handle = 0;
		pthread_mutex_lock(&g_cma_lock);
		int ok = cma_alloc_dmabuf(ai.allocationSize, &cma_fd, &dumb_handle);
		pthread_mutex_unlock(&g_cma_lock);
		if (ok == 0) {
			int imp_fd = dup(cma_fd);
			if (imp_fd >= 0) {
				VkImportMemoryFdInfoKHR imp = {
					.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
					.pNext = (void *)ai.pNext,
					.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
					.fd = imp_fd,
				};
				VkMemoryAllocateInfo imp_ai = ai;
				imp_ai.pNext = &imp;
				VkResult res = g_real_AllocateMemory(device, &imp_ai, pAllocator, pMemory);
				if (res == VK_SUCCESS && pMemory && *pMemory) {
					pthread_mutex_lock(&g_cma_lock);
					int stored = 0;
					for (int i = 0; i < MAX_CMA_ALLOCS; i++) {
						if (g_cma_table[i].mem == VK_NULL_HANDLE) {
							g_cma_table[i].mem = *pMemory;
							g_cma_table[i].dmabuf_fd = cma_fd;
							g_cma_table[i].dumb_handle = dumb_handle;
							stored = 1;
							break;
						}
					}
					pthread_mutex_unlock(&g_cma_lock);
					pnext_relink(prev_ex, (VkBaseOutStructure *)ex);
					if (g_debug)
						fprintf(stderr, "[beryl_pvr_icd] vkAllocateMemory CMA-backed(size=%llu, handle=%u, fd=%d, stored=%d) -> 0\n",
							(unsigned long long)ai.allocationSize, dumb_handle, cma_fd, stored);
					return VK_SUCCESS;
				}
				fprintf(stderr, "[beryl_pvr_icd] CMA import failed (res=%d, size=%llu), falling back\n",
					res, (unsigned long long)ai.allocationSize);
				close(imp_fd);
			}
			close(cma_fd);
			pthread_mutex_lock(&g_cma_lock);
			cma_destroy_dumb(dumb_handle);
			pthread_mutex_unlock(&g_cma_lock);
		}
	}

	/* Relink export info and translate DMA_BUF -> OPAQUE_FD for fallback path */
	int saved_imp_fd = -1;
	if (im && im->fd >= 0)
		saved_imp_fd = dup(im->fd);

	VkExternalMemoryHandleTypeFlags saved_ex = 0;
	if (ex) {
		pnext_relink(prev_ex, (VkBaseOutStructure *)ex);
		saved_ex = ex->handleTypes;
		ex->handleTypes = dmabuf_to_opaque(saved_ex);
	}

	VkResult res = g_real_AllocateMemory(device, &ai, pAllocator, pMemory);
	if (ex)
		ex->handleTypes = saved_ex;
	if (im)
		im->handleType = saved_im;

	if (res == VK_SUCCESS && saved_imp_fd >= 0 && pMemory && *pMemory) {
		pthread_mutex_lock(&g_cma_lock);
		int stored = 0;
		for (int i = 0; i < MAX_CMA_ALLOCS; i++) {
			if (g_cma_table[i].mem == VK_NULL_HANDLE) {
				g_cma_table[i].mem = *pMemory;
				g_cma_table[i].dmabuf_fd = saved_imp_fd;
				g_cma_table[i].dumb_handle = 0;
				stored = 1;
				break;
			}
		}
		pthread_mutex_unlock(&g_cma_lock);
		if (!stored)
			close(saved_imp_fd);
	} else if (saved_imp_fd >= 0) {
		close(saved_imp_fd);
	}

	if (g_debug && (ex || im || res != VK_SUCCESS))
		fprintf(stderr, "[beryl_pvr_icd] vkAllocateMemory(size=%llu, ex=0x%x, im=0x%x) -> %d\n",
			(unsigned long long)pAllocateInfo->allocationSize, saved_ex, saved_im, res);
	return res;
}

static VKAPI_ATTR void VKAPI_CALL
hook_FreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *pAllocator)
{
	int cma_fd = -1;
	uint32_t dumb_handle = 0;
	if (memory != VK_NULL_HANDLE) {
		pthread_mutex_lock(&g_cma_lock);
		for (int i = 0; i < MAX_CMA_ALLOCS; i++) {
			if (g_cma_table[i].mem == memory) {
				cma_fd = g_cma_table[i].dmabuf_fd;
				dumb_handle = g_cma_table[i].dumb_handle;
				g_cma_table[i].mem = VK_NULL_HANDLE;
				g_cma_table[i].dmabuf_fd = -1;
				g_cma_table[i].dumb_handle = 0;
				break;
			}
		}
		pthread_mutex_unlock(&g_cma_lock);
	}
	g_real_FreeMemory(device, memory, pAllocator);
	if (cma_fd >= 0)
		close(cma_fd);
	if (dumb_handle) {
		pthread_mutex_lock(&g_cma_lock);
		cma_destroy_dumb(dumb_handle);
		pthread_mutex_unlock(&g_cma_lock);
	}
}

static VKAPI_ATTR VkResult VKAPI_CALL
hook_GetMemoryFdKHR(VkDevice device, const VkMemoryGetFdInfoKHR *pGetFdInfo, int *pFd)
{
	if (pGetFdInfo && pFd) {
		int cma_fd = -1;
		pthread_mutex_lock(&g_cma_lock);
		for (int i = 0; i < MAX_CMA_ALLOCS; i++) {
			if (g_cma_table[i].mem == pGetFdInfo->memory && g_cma_table[i].dmabuf_fd >= 0) {
				cma_fd = dup(g_cma_table[i].dmabuf_fd);
				break;
			}
		}
		pthread_mutex_unlock(&g_cma_lock);
		if (cma_fd >= 0) {
			*pFd = cma_fd;
			if (g_debug)
				fprintf(stderr, "[beryl_pvr_icd] vkGetMemoryFdKHR CMA-backed -> 0 (fd=%d)\n", cma_fd);
			return VK_SUCCESS;
		}
	}

	VkMemoryGetFdInfoKHR info = *pGetFdInfo;
	if (info.handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT)
		info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;

	VkResult res = g_real_GetMemoryFdKHR(device, &info, pFd);
	if (g_debug || res != VK_SUCCESS)
		fprintf(stderr, "[beryl_pvr_icd] vkGetMemoryFdKHR(req=0x%x -> 0x%x) -> %d (fd=%d)\n",
			pGetFdInfo->handleType, info.handleType, res, pFd ? *pFd : -99);
	return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL
hook_GetMemoryFdPropertiesKHR(VkDevice device,
			      VkExternalMemoryHandleTypeFlagBits handleType,
			      int fd,
			      VkMemoryFdPropertiesKHR *pMemoryFdProperties)
{
	VkResult res = g_real_GetMemoryFdPropertiesKHR(device, handleType, fd, pMemoryFdProperties);
	if (res != VK_SUCCESS && handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) {
		res = g_real_GetMemoryFdPropertiesKHR(
			device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, fd, pMemoryFdProperties);
	}
	if (g_debug || res != VK_SUCCESS)
		fprintf(stderr, "[beryl_pvr_icd] vkGetMemoryFdPropertiesKHR(type=0x%x, fd=%d) -> %d (bits=0x%x)\n",
			handleType, fd, res, pMemoryFdProperties ? pMemoryFdProperties->memoryTypeBits : 0);
	return res;
}

static PFN_vkVoidFunction wrap_device_func(const char *pName, PFN_vkVoidFunction fn)
{
	if (!pName)
		return fn;
	if (strcmp(pName, "vkGetImageDrmFormatModifierPropertiesEXT") == 0)
		return (PFN_vkVoidFunction)hook_GetImageDrmFormatModifierPropertiesEXT;
	if (!fn)
		return NULL;
	if (strcmp(pName, "vkCreateImage") == 0) {
		g_real_CreateImage = (PFN_vkCreateImage)fn;
		return (PFN_vkVoidFunction)hook_CreateImage;
	}
	if (strcmp(pName, "vkCreateBuffer") == 0) {
		g_real_CreateBuffer = (PFN_vkCreateBuffer)fn;
		return (PFN_vkVoidFunction)hook_CreateBuffer;
	}
	if (strcmp(pName, "vkAllocateMemory") == 0) {
		g_real_AllocateMemory = (PFN_vkAllocateMemory)fn;
		return (PFN_vkVoidFunction)hook_AllocateMemory;
	}
	if (strcmp(pName, "vkFreeMemory") == 0) {
		g_real_FreeMemory = (PFN_vkFreeMemory)fn;
		return (PFN_vkVoidFunction)hook_FreeMemory;
	}
	if (strcmp(pName, "vkGetMemoryFdKHR") == 0) {
		g_real_GetMemoryFdKHR = (PFN_vkGetMemoryFdKHR)fn;
		return (PFN_vkVoidFunction)hook_GetMemoryFdKHR;
	}
	if (strcmp(pName, "vkGetMemoryFdPropertiesKHR") == 0) {
		g_real_GetMemoryFdPropertiesKHR = (PFN_vkGetMemoryFdPropertiesKHR)fn;
		return (PFN_vkVoidFunction)hook_GetMemoryFdPropertiesKHR;
	}
	if (strcmp(pName, "vkGetImageSubresourceLayout") == 0) {
		g_real_GetImageSubresourceLayout = (PFN_vkGetImageSubresourceLayout)fn;
		return (PFN_vkVoidFunction)hook_GetImageSubresourceLayout;
	}
	return fn;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
hook_GetDeviceProcAddr(VkDevice device, const char *pName);

static PFN_vkVoidFunction wrap_instance_func(const char *pName, PFN_vkVoidFunction fn)
{
	if (!pName)
		return fn;
	if (strcmp(pName, "vkGetImageDrmFormatModifierPropertiesEXT") == 0)
		return (PFN_vkVoidFunction)hook_GetImageDrmFormatModifierPropertiesEXT;
	if (!fn)
		return NULL;
	if (strcmp(pName, "vkGetDeviceProcAddr") == 0) {
		g_real_GetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)fn;
		return (PFN_vkVoidFunction)hook_GetDeviceProcAddr;
	}
	if (strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0) {
		g_real_EnumDevExtProps = (PFN_vkEnumerateDeviceExtensionProperties)fn;
		return (PFN_vkVoidFunction)hook_EnumDevExtProps;
	}
	if (strcmp(pName, "vkCreateDevice") == 0) {
		g_real_CreateDevice = (PFN_vkCreateDevice)fn;
		return (PFN_vkVoidFunction)hook_CreateDevice;
	}
	if (strcmp(pName, "vkGetPhysicalDeviceProperties2") == 0 ||
	    strcmp(pName, "vkGetPhysicalDeviceProperties2KHR") == 0) {
		g_real_GetPhysDevProps2 = (PFN_vkGetPhysicalDeviceProperties2)fn;
		return (PFN_vkVoidFunction)hook_GetPhysDevProps2;
	}
	if (strcmp(pName, "vkGetPhysicalDeviceFormatProperties2") == 0 ||
	    strcmp(pName, "vkGetPhysicalDeviceFormatProperties2KHR") == 0) {
		g_real_GetPhysDevFmtProps2 = (PFN_vkGetPhysicalDeviceFormatProperties2)fn;
		return (PFN_vkVoidFunction)hook_GetPhysDevFmtProps2;
	}
	if (strcmp(pName, "vkGetPhysicalDeviceImageFormatProperties2") == 0 ||
	    strcmp(pName, "vkGetPhysicalDeviceImageFormatProperties2KHR") == 0) {
		g_real_GetPhysDevImgFmtProps2 = (PFN_vkGetPhysicalDeviceImageFormatProperties2)fn;
		return (PFN_vkVoidFunction)hook_GetPhysDevImgFmtProps2;
	}
	if (strcmp(pName, "vkGetPhysicalDeviceExternalBufferProperties") == 0 ||
	    strcmp(pName, "vkGetPhysicalDeviceExternalBufferPropertiesKHR") == 0) {
		g_real_GetPhysDevExtBufProps = (PFN_vkGetPhysicalDeviceExternalBufferProperties)fn;
		return (PFN_vkVoidFunction)hook_GetPhysDevExtBufProps;
	}
	return wrap_device_func(pName, fn);
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
hook_GetDeviceProcAddr(VkDevice device, const char *pName)
{
	PFN_vkVoidFunction fn = g_real_GetDeviceProcAddr ? g_real_GetDeviceProcAddr(device, pName) : NULL;
	return wrap_device_func(pName, fn);
}

static void beryl_icd_init_once(void)
{
	const char *dbg = getenv("BERYL_VK_DEBUG");
	g_debug = (dbg && dbg[0] && dbg[0] != '0');

	setenv("HYBRIS_LD_LIBRARY_PATH",
	       "/vendor/lib64/mt6855:/vendor/lib64/egl/mt6855:/vendor/lib64/hw/mt6855:"
	       "/vendor/lib64:/vendor/lib64/egl:/vendor/lib64/hw:/system/lib64:"
	       "/apex/com.android.runtime/lib64/bionic",
	       0);

	void *h = android_dlopen("vulkan.mtk.so", 2 /* RTLD_NOW */);
	if (!h) {
		fprintf(stderr, "[beryl_pvr_icd] android_dlopen(vulkan.mtk.so) failed\n");
		return;
	}

	struct hw_module_t *mod = (struct hw_module_t *)android_dlsym(h, "HMI");
	if (!mod || !mod->methods || !mod->methods->open) {
		fprintf(stderr, "[beryl_pvr_icd] missing HMI in vulkan.mtk.so\n");
		return;
	}

	struct hw_device_t *dev = NULL;
	int rc = mod->methods->open(mod, "vk0", &dev);
	if (rc != 0 || !dev) {
		fprintf(stderr, "[beryl_pvr_icd] HAL open(vk0) failed: %d\n", rc);
		return;
	}

	g_vkdev = (struct hwvulkan_device_t *)dev;
}

static struct hwvulkan_device_t *get_vkdev(void)
{
	pthread_once(&g_init_once, beryl_icd_init_once);
	return g_vkdev;
}

static VKAPI_ATTR VkResult VKAPI_CALL
icd_CreateInstance(const VkInstanceCreateInfo *pCreateInfo,
		   const VkAllocationCallbacks *pAllocator,
		   VkInstance *pInstance)
{
	struct hwvulkan_device_t *dev = get_vkdev();
	if (!dev || !dev->CreateInstance)
		return VK_ERROR_INITIALIZATION_FAILED;
	return dev->CreateInstance(pCreateInfo, pAllocator, pInstance);
}

static VKAPI_ATTR VkResult VKAPI_CALL
icd_EnumerateInstanceExtensionProperties(const char *pLayerName,
					 uint32_t *pPropertyCount,
					 VkExtensionProperties *pProperties)
{
	if (pLayerName != NULL)
		return VK_ERROR_LAYER_NOT_PRESENT;
	struct hwvulkan_device_t *dev = get_vkdev();
	if (!dev || !dev->EnumerateInstanceExtensionProperties)
		return VK_ERROR_INITIALIZATION_FAILED;
	return dev->EnumerateInstanceExtensionProperties(NULL, pPropertyCount, pProperties);
}

static VKAPI_ATTR VkResult VKAPI_CALL
icd_EnumerateInstanceLayerProperties(uint32_t *pPropertyCount,
				     VkLayerProperties *pProperties)
{
	(void)pProperties;
	if (pPropertyCount)
		*pPropertyCount = 0;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
icd_EnumerateInstanceVersion(uint32_t *pApiVersion)
{
	if (!pApiVersion)
		return VK_ERROR_INITIALIZATION_FAILED;
	struct hwvulkan_device_t *dev = get_vkdev();
	if (dev && dev->GetInstanceProcAddr) {
		PFN_vkEnumerateInstanceVersion fn =
			(PFN_vkEnumerateInstanceVersion)dev->GetInstanceProcAddr(
				VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
		if (fn)
			return fn(pApiVersion);
	}
	*pApiVersion = VK_MAKE_API_VERSION(0, 1, 3, 303);
	return VK_SUCCESS;
}

__attribute__((visibility("default")))
VKAPI_ATTR VkResult VKAPI_CALL
vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *pSupportedVersion)
{
	if (!pSupportedVersion)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (!get_vkdev())
		return VK_ERROR_INCOMPATIBLE_DRIVER;
	if (*pSupportedVersion > 5)
		*pSupportedVersion = 5;
	return VK_SUCCESS;
}

__attribute__((visibility("default")))
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance instance, const char *pName)
{
	struct hwvulkan_device_t *dev = get_vkdev();
	if (!dev || !pName)
		return NULL;

	if (instance == VK_NULL_HANDLE) {
		if (strcmp(pName, "vkCreateInstance") == 0)
			return (PFN_vkVoidFunction)icd_CreateInstance;
		if (strcmp(pName, "vkEnumerateInstanceExtensionProperties") == 0)
			return (PFN_vkVoidFunction)icd_EnumerateInstanceExtensionProperties;
		if (strcmp(pName, "vkEnumerateInstanceLayerProperties") == 0)
			return (PFN_vkVoidFunction)icd_EnumerateInstanceLayerProperties;
		if (strcmp(pName, "vkEnumerateInstanceVersion") == 0)
			return (PFN_vkVoidFunction)icd_EnumerateInstanceVersion;
		if (strcmp(pName, "vkGetInstanceProcAddr") == 0)
			return (PFN_vkVoidFunction)vk_icdGetInstanceProcAddr;
	}

	PFN_vkVoidFunction fn = dev->GetInstanceProcAddr ? dev->GetInstanceProcAddr(instance, pName) : NULL;
	if (instance != VK_NULL_HANDLE)
		return wrap_instance_func(pName, fn);
	return fn;
}

__attribute__((visibility("default")))
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetPhysicalDeviceProcAddr(VkInstance instance, const char *pName)
{
	struct hwvulkan_device_t *dev = get_vkdev();
	if (!dev || !dev->GetInstanceProcAddr || !pName)
		return NULL;
	PFN_vkVoidFunction fn = dev->GetInstanceProcAddr(instance, pName);
	return wrap_instance_func(pName, fn);
}
