#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <vulkan/vulkan.h>

extern void *android_dlopen(const char *filename, int flag);
extern void *android_dlsym(void *handle, const char *symbol);

/* Minimal Android hardware.h / hwvulkan.h ABI structs */
struct hw_module_t;
struct hw_device_t;

struct hw_module_methods_t {
	int (*open)(const struct hw_module_t *module, const char *id, struct hw_device_t **device);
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

int main(void)
{
	setbuf(stdout, NULL);
	setenv("HYBRIS_LD_LIBRARY_PATH",
	       "/vendor/lib64/mt6855:/vendor/lib64/egl/mt6855:/vendor/lib64/hw/mt6855:"
	       "/vendor/lib64:/vendor/lib64/egl:/vendor/lib64/hw:/system/lib64:"
	       "/apex/com.android.runtime/lib64/bionic", 0);
	void *h = android_dlopen("vulkan.mtk.so", 2);
	if (!h) {
		fprintf(stderr, "android_dlopen(vulkan.mtk.so) failed\n");
		return 1;
	}
	struct hw_module_t *mod = android_dlsym(h, "HMI");
	if (!mod) {
		fprintf(stderr, "missing HMI symbol in vulkan.mtk.so\n");
		return 1;
	}
	printf("[VK HAL] id=%s | name=%s | author=%s\n",
	       mod->id ? mod->id : "(null)",
	       mod->name ? mod->name : "(null)",
	       mod->author ? mod->author : "(null)");

	struct hw_device_t *dev = NULL;
	int rc = mod->methods->open(mod, "vk0", &dev);
	if (rc != 0 || !dev) {
		fprintf(stderr, "HAL open(vk0) failed: %d\n", rc);
		return 1;
	}
	struct hwvulkan_device_t *vkdev = (struct hwvulkan_device_t *)dev;

	uint32_t iext_cnt = 0;
	if (vkdev->EnumerateInstanceExtensionProperties &&
	    vkdev->EnumerateInstanceExtensionProperties(NULL, &iext_cnt, NULL) == VK_SUCCESS && iext_cnt > 0) {
		VkExtensionProperties *iexts = calloc(iext_cnt, sizeof(*iexts));
		if (iexts && vkdev->EnumerateInstanceExtensionProperties(NULL, &iext_cnt, iexts) == VK_SUCCESS) {
			printf("[VK] Instance extensions (%u):", iext_cnt);
			for (uint32_t e = 0; e < iext_cnt; e++)
				printf(" %s", iexts[e].extensionName);
			printf("\n");
		}
		free(iexts);
	}

	VkApplicationInfo app = {
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
		.pApplicationName = "beryl-vulkan-info",
		.apiVersion = VK_API_VERSION_1_3,
	};
	VkInstanceCreateInfo ici = {
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pApplicationInfo = &app,
	};
	VkInstance inst = VK_NULL_HANDLE;
	VkResult res = vkdev->CreateInstance(&ici, NULL, &inst);
	printf("[VK] CreateInstance -> %d (inst=%p)\n", res, (void *)inst);
	if (res != VK_SUCCESS)
		return 1;

	PFN_vkEnumeratePhysicalDevices p_enum =
		(PFN_vkEnumeratePhysicalDevices)vkdev->GetInstanceProcAddr(inst, "vkEnumeratePhysicalDevices");
	PFN_vkGetPhysicalDeviceProperties p_props =
		(PFN_vkGetPhysicalDeviceProperties)vkdev->GetInstanceProcAddr(inst, "vkGetPhysicalDeviceProperties");
	PFN_vkGetPhysicalDeviceQueueFamilyProperties p_qprops =
		(PFN_vkGetPhysicalDeviceQueueFamilyProperties)vkdev->GetInstanceProcAddr(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
	PFN_vkEnumerateDeviceExtensionProperties p_dext =
		(PFN_vkEnumerateDeviceExtensionProperties)vkdev->GetInstanceProcAddr(inst, "vkEnumerateDeviceExtensionProperties");
	PFN_vkGetPhysicalDeviceImageFormatProperties2 p_ifp2 =
		(PFN_vkGetPhysicalDeviceImageFormatProperties2)vkdev->GetInstanceProcAddr(inst, "vkGetPhysicalDeviceImageFormatProperties2");
	PFN_vkCreateDevice p_cdev =
		(PFN_vkCreateDevice)vkdev->GetInstanceProcAddr(inst, "vkCreateDevice");
	PFN_vkDestroyDevice p_ddev =
		(PFN_vkDestroyDevice)vkdev->GetInstanceProcAddr(inst, "vkDestroyDevice");
	PFN_vkDestroyInstance p_dinst =
		(PFN_vkDestroyInstance)vkdev->GetInstanceProcAddr(inst, "vkDestroyInstance");

	uint32_t count = 0;
	res = p_enum(inst, &count, NULL);
	printf("[VK] Physical devices: %u (res=%d)\n", count, res);
	if (count == 0)
		return 1;

	VkPhysicalDevice gpus[4];
	if (count > 4) count = 4;
	p_enum(inst, &count, gpus);

	for (uint32_t i = 0; i < count; i++) {
		VkPhysicalDeviceProperties p;
		p_props(gpus[i], &p);
		printf("[VK] GPU[%u]: %s\n", i, p.deviceName);
		printf("     API Version: %u.%u.%u | Vendor: 0x%04x | Device: 0x%04x | Driver: 0x%x\n",
		       VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion),
		       p.vendorID, p.deviceID, p.driverVersion);

		uint32_t qcnt = 0;
		p_qprops(gpus[i], &qcnt, NULL);
		VkQueueFamilyProperties qf[8];
		if (qcnt > 8) qcnt = 8;
		p_qprops(gpus[i], &qcnt, qf);
		for (uint32_t q = 0; q < qcnt; q++) {
			printf("     QueueFamily[%u]: count=%u flags=0x%x (%s%s%s)\n",
			       q, qf[q].queueCount, qf[q].queueFlags,
			       (qf[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) ? "GRAPHICS " : "",
			       (qf[q].queueFlags & VK_QUEUE_COMPUTE_BIT) ? "COMPUTE " : "",
			       (qf[q].queueFlags & VK_QUEUE_TRANSFER_BIT) ? "TRANSFER" : "");
		}

		if (p_dext) {
			uint32_t dext_cnt = 0;
			if (p_dext(gpus[i], NULL, &dext_cnt, NULL) == VK_SUCCESS && dext_cnt > 0) {
				VkExtensionProperties *dexts = calloc(dext_cnt, sizeof(*dexts));
				if (dexts && p_dext(gpus[i], NULL, &dext_cnt, dexts) == VK_SUCCESS) {
					printf("     Device extensions (%u):\n", dext_cnt);
					for (uint32_t e = 0; e < dext_cnt; e++) {
						if (strstr(dexts[e].extensionName, "external") ||
						    strstr(dexts[e].extensionName, "dma_buf") ||
						    strstr(dexts[e].extensionName, "drm") ||
						    strstr(dexts[e].extensionName, "swapchain") ||
						    strstr(dexts[e].extensionName, "android") ||
						    strstr(dexts[e].extensionName, "sync") ||
						    strstr(dexts[e].extensionName, "ycbcr"))
							printf("       * %s (v%u)\n", dexts[e].extensionName, dexts[e].specVersion);
					}
				}
				free(dexts);
			}
		}

		if (p_ifp2) {
			const VkExternalMemoryHandleTypeFlagBits htypes[2] = {
				VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
				VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
			};
			const char *hnames[2] = { "DMA_BUF", "OPAQUE_FD" };
			const VkImageTiling tilings[2] = { VK_IMAGE_TILING_LINEAR, VK_IMAGE_TILING_OPTIMAL };
			const char *tnames[2] = { "LINEAR", "OPTIMAL" };
			for (int hi = 0; hi < 2; hi++) {
				for (int ti = 0; ti < 2; ti++) {
					VkPhysicalDeviceExternalImageFormatInfo efi = {
						.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
						.handleType = htypes[hi],
					};
					VkPhysicalDeviceImageFormatInfo2 ifi = {
						.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
						.pNext = &efi,
						.format = VK_FORMAT_B8G8R8A8_UNORM,
						.type = VK_IMAGE_TYPE_2D,
						.tiling = tilings[ti],
						.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
					};
					VkExternalImageFormatProperties efp = {
						.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES,
					};
					VkImageFormatProperties2 ifp = {
						.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
						.pNext = &efp,
					};
					VkResult er = p_ifp2(gpus[i], &ifi, &ifp);
					printf("     ExtImg[%s/%s]: res=%d features=0x%x (ded=%d exp=%d imp=%d) expTypes=0x%x compat=0x%x\n",
					       hnames[hi], tnames[ti], er,
					       efp.externalMemoryProperties.externalMemoryFeatures,
					       !!(efp.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT),
					       !!(efp.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT),
					       !!(efp.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT),
					       efp.externalMemoryProperties.exportFromImportedHandleTypes,
					       efp.externalMemoryProperties.compatibleHandleTypes);
				}
			}
		}

		float prio = 1.0f;
		VkDeviceQueueCreateInfo qci = {
			.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
			.queueFamilyIndex = 0,
			.queueCount = 1,
			.pQueuePriorities = &prio,
		};
		VkDeviceCreateInfo dci = {
			.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
			.queueCreateInfoCount = 1,
			.pQueueCreateInfos = &qci,
		};
		VkDevice ldev = VK_NULL_HANDLE;
		res = p_cdev(gpus[i], &dci, NULL, &ldev);
		printf("[VK] vkCreateDevice -> %d (dev=%p)\n", res, (void *)ldev);
		if (res == VK_SUCCESS && ldev) {
			p_ddev(ldev, NULL);
			printf("[VK] Logical device created & destroyed cleanly!\n");
		}
	}

	p_dinst(inst, NULL);
	dev->close(dev);
	return 0;
}
