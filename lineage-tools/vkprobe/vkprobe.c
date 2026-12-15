// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * vkprobe: one-shot Vulkan check for LineageOS on the Quest 1 (Adreno 540).
 *
 * Answers "can Monado's Vulkan compositor run here?" in one run, logging every step:
 *   1. properties and driver files the Android Vulkan loader uses to find the driver
 *   2. loader: instance version, layers, instance extensions, vkCreateInstance
 *   3. GPU: properties, features (samplerYcbcrConversion), memory, queues, device extensions,
 *      checked against Monado's required and optional Android device extension lists
 *      (src/xrt/compositor/main/comp_compositor.c, Monado 5654211e)
 *   4. vkCreateDevice with Monado's required set, and with no extensions
 *   5. a real GPU job: clear a 1440x1600 image, submit, wait on a fence
 *   6. the swapchain import path Monado uses on Android: an AHardwareBuffer imported as a
 *      VkImage, cleared on the GPU
 *   7. sync_fd export support for fences and semaphores
 *
 * Plain C, no NDK: started like a bionic program (own _start into __libc_init), libvulkan and
 * libnativewindow opened with dlopen. Build: build.sh. Run: adb push to /data/local/tmp, run
 * as shell, then as root, and save the output.
 */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#define VK_USE_PLATFORM_ANDROID_KHR 1
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>

/* ---- bionic functions we use (declared here: no NDK headers) ---- */
int snprintf(char *, size_t, const char *, ...);
int vsnprintf(char *, size_t, const char *, va_list);
long write(int, const void *, size_t);
int access(const char *, int);
void *dlopen(const char *, int);
void *dlsym(void *, const char *);
char *dlerror(void);
int __system_property_get(const char *, char *);
int strcmp(const char *, const char *);
size_t strlen(const char *);
void *memset(void *, int, size_t);
void *calloc(size_t, size_t);
void free(void *);
struct timespec_ { long tv_sec, tv_nsec; };
int clock_gettime(int, struct timespec_ *);
int getuid(void);
#define RTLD_NOW 2
#define CLOCK_MONOTONIC 1

/* ---- bionic process start (as Quest1-SteamOS src/q1track/q1trackd.c, MIT) ---- */
struct structors { void (**preinit_array)(void); void (**init_array)(void); void (**fini_array)(void); };
extern void __libc_init(void *, void (*)(void), int (*)(int, char **, char **), const struct structors *)
	__attribute__((noreturn));
int main(int argc, char **argv);
static int main3(int argc, char **argv, char **envp) { (void)envp; return main(argc, argv); }
static const struct structors no_structors;
__attribute__((used)) static void start_c(void *raw) { __libc_init(raw, 0, main3, &no_structors); }
__asm__(".text\n.global _start\n.type _start, %function\n_start:\n\tmov x0, sp\n\tb start_c\n");

/* ---- logging ---- */
static int fails;
static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void out(const char *fmt, ...)
{
	char b[1024];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(b, sizeof(b) - 1, fmt, ap);
	va_end(ap);
	if (n < 0) return;
	if (n > (int)sizeof(b) - 2) n = sizeof(b) - 2;
	b[n++] = '\n';
	write(1, b, n);
}
static double now_ms(void)
{
	struct timespec_ t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}
static const char *vkr(VkResult r)
{
	switch (r) {
#define C(x) case x: return #x;
	C(VK_SUCCESS) C(VK_NOT_READY) C(VK_TIMEOUT) C(VK_INCOMPLETE) C(VK_ERROR_OUT_OF_HOST_MEMORY)
	C(VK_ERROR_OUT_OF_DEVICE_MEMORY) C(VK_ERROR_INITIALIZATION_FAILED) C(VK_ERROR_DEVICE_LOST)
	C(VK_ERROR_MEMORY_MAP_FAILED) C(VK_ERROR_LAYER_NOT_PRESENT) C(VK_ERROR_EXTENSION_NOT_PRESENT)
	C(VK_ERROR_FEATURE_NOT_PRESENT) C(VK_ERROR_INCOMPATIBLE_DRIVER) C(VK_ERROR_TOO_MANY_OBJECTS)
	C(VK_ERROR_FORMAT_NOT_SUPPORTED) C(VK_ERROR_INVALID_EXTERNAL_HANDLE)
#undef C
	default: return "VK_(other)";
	}
}
#define CHECK(step, call)                                                                          \
	do {                                                                                           \
		VkResult r_ = (call);                                                                  \
		out("%-4s %s -> %s (%d)", r_ == VK_SUCCESS ? "OK" : "FAIL", step, vkr(r_), r_);        \
		if (r_ != VK_SUCCESS) { fails++; goto step_fail; }                                     \
	} while (0)

/* ---- Monado's Android device extensions (comp_compositor.c) ---- */
static const char *req_dev[] = {
	"VK_KHR_swapchain", "VK_KHR_dedicated_allocation", "VK_KHR_external_fence",
	"VK_KHR_external_memory", "VK_KHR_external_semaphore", "VK_KHR_get_memory_requirements2",
	"VK_ANDROID_external_memory_android_hardware_buffer", "VK_KHR_sampler_ycbcr_conversion",
	"VK_KHR_maintenance1", "VK_KHR_bind_memory2", "VK_EXT_queue_family_foreign",
};
static const char *opt_dev[] = {
	"VK_GOOGLE_display_timing", "VK_EXT_global_priority", "VK_KHR_external_semaphore_fd",
	"VK_KHR_external_fence_fd", "VK_ANDROID_external_format_resolve", "VK_KHR_present_id",
	"VK_KHR_present_wait", "VK_KHR_format_feature_flags2", "VK_KHR_global_priority",
	"VK_KHR_image_format_list", "VK_KHR_maintenance2", "VK_KHR_timeline_semaphore",
	"VK_EXT_calibrated_timestamps", "VK_EXT_robustness2",
};
#define N(a) (sizeof(a) / sizeof((a)[0]))

/* ---- AHardwareBuffer (libnativewindow) ---- */
typedef struct { uint32_t width, height, layers, format; uint64_t usage; uint32_t stride, rfu0; uint64_t rfu1; } AHBDesc;
#define AHB_FORMAT_R8G8B8A8_UNORM 1
#define AHB_USAGE_GPU_SAMPLED_IMAGE (1ULL << 8)
#define AHB_USAGE_GPU_COLOR_OUTPUT (1ULL << 9)

static PFN_vkGetInstanceProcAddr gipa;
static VkInstance inst;
#define IFN(name) PFN_##name name = (PFN_##name)gipa(inst, #name)

static int has(const VkExtensionProperties *e, uint32_t n, const char *name)
{
	for (uint32_t i = 0; i < n; i++)
		if (!strcmp(e[i].extensionName, name)) return 1;
	return 0;
}

static void props(void)
{
	static const char *keys[] = {
		"ro.hardware.vulkan", "ro.board.platform", "ro.hardware", "ro.hardware.egl",
		"ro.build.version.sdk", "ro.lineage.version", "ro.vendor.build.fingerprint",
		"debug.hwui.renderer", "ro.hwui.use_vulkan", "ro.gfx.driver.0", "ro.gfx.driver.1",
		"persist.graphics.vulkan.disable", "ro.cpuvulkan.version", "ro.zygote", "debug.vulkan.layers",
	};
	char v[96];
	out("== 1. properties (uid %d)", getuid());
	for (unsigned i = 0; i < N(keys); i++) {
		v[0] = 0;
		__system_property_get(keys[i], v);
		out("prop %s=[%s]", keys[i], v);
	}
	static const char *files[] = {
		"/vendor/lib64/hw/vulkan.msm8998.so", "/vendor/lib64/hw/vulkan.adreno.so",
		"/system/lib64/libvulkan.so", "/vendor/lib64/libgsl.so", "/vendor/lib64/libllvm-qcom.so",
		"/vendor/lib64/libllvm-glnext.so", "/vendor/lib64/egl/libGLESv2_adreno.so",
		"/vendor/lib64/libEGL_adreno.so", "/dev/kgsl-3d0", "/data/vendor/gpu/qgl_config.txt",
		"/system/lib64/libnativewindow.so",
	};
	for (unsigned i = 0; i < N(files); i++)
		out("file %s readable=%s", files[i], access(files[i], 4) == 0 ? "yes" : "NO");
}

int main(int argc, char **argv)
{
	(void)argc; (void)argv;
	out("vkprobe 1 (Quest 1 LineageOS Vulkan check)");
	props();

	out("== 2. loader");
	void *lib = dlopen("libvulkan.so", RTLD_NOW);
	if (!lib) { out("FAIL dlopen libvulkan.so: %s", dlerror()); return 1; }
	gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
	if (!gipa) { out("FAIL dlsym vkGetInstanceProcAddr"); return 1; }

	PFN_vkEnumerateInstanceVersion eiv = (PFN_vkEnumerateInstanceVersion)gipa(0, "vkEnumerateInstanceVersion");
	uint32_t iver = VK_API_VERSION_1_0;
	if (eiv) eiv(&iver);
	out("instance version %u.%u.%u", VK_VERSION_MAJOR(iver), VK_VERSION_MINOR(iver), VK_VERSION_PATCH(iver));

	PFN_vkEnumerateInstanceLayerProperties eil = (PFN_vkEnumerateInstanceLayerProperties)gipa(0, "vkEnumerateInstanceLayerProperties");
	uint32_t nl = 0;
	if (eil) eil(&nl, 0);
	out("instance layers: %u", nl);

	PFN_vkEnumerateInstanceExtensionProperties eie = (PFN_vkEnumerateInstanceExtensionProperties)gipa(0, "vkEnumerateInstanceExtensionProperties");
	uint32_t nie = 0;
	VkResult r = eie(0, &nie, 0);
	VkExtensionProperties *ie = calloc(nie + 1, sizeof(*ie));
	eie(0, &nie, ie);
	out("instance extensions (%u, %s):", nie, vkr(r));
	for (uint32_t i = 0; i < nie; i++) out("  iext %s v%u", ie[i].extensionName, ie[i].specVersion);

	const char *want_ie[] = {"VK_KHR_surface", "VK_KHR_android_surface", "VK_KHR_get_physical_device_properties2",
				 "VK_KHR_external_memory_capabilities", "VK_KHR_external_fence_capabilities",
				 "VK_KHR_external_semaphore_capabilities", "VK_KHR_get_surface_capabilities2"};
	const char *use_ie[N(want_ie)];
	uint32_t nuse = 0;
	for (unsigned i = 0; i < N(want_ie); i++) {
		if (has(ie, nie, want_ie[i])) use_ie[nuse++] = want_ie[i];
		else out("MISSING instance extension %s", want_ie[i]);
	}
	VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "vkprobe",
				 .apiVersion = iver >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0};
	VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
				    .enabledExtensionCount = nuse, .ppEnabledExtensionNames = use_ie};
	PFN_vkCreateInstance ci = (PFN_vkCreateInstance)gipa(0, "vkCreateInstance");
	{
		/* 2b: Monado's exact instance extension list, then each name alone (apiVersion 1.0 as Monado Android) */
		const char *mon[] = {"VK_KHR_android_surface", "VK_KHR_external_fence_capabilities",
				     "VK_KHR_external_memory_capabilities", "VK_KHR_external_semaphore_capabilities",
				     "VK_KHR_get_physical_device_properties2", "VK_KHR_get_surface_capabilities2",
				     "VK_KHR_surface", "VK_EXT_debug_report", "VK_EXT_debug_utils",
				     "VK_EXT_swapchain_colorspace"};
		VkApplicationInfo a2 = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "Monado Compositor",
					.pEngineName = "Monado", .apiVersion = VK_API_VERSION_1_0};
		VkInstanceCreateInfo i2 = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &a2,
					   .enabledExtensionCount = N(mon), .ppEnabledExtensionNames = mon};
		VkInstance t = 0;
		out("== 2b Monado's list as one instance: %s", vkr(ci(&i2, 0, &t)));
		for (unsigned i = 0; i < N(mon); i++) {
			VkInstanceCreateInfo i3 = i2;
			i3.enabledExtensionCount = 1;
			i3.ppEnabledExtensionNames = &mon[i];
			t = 0;
			out("   alone %-44s %s", mon[i], vkr(ci(&i3, 0, &t)));
		}
		a2.apiVersion = VK_API_VERSION_1_1;
		t = 0;
		out("   list with apiVersion 1.1: %s", vkr(ci(&i2, 0, &t)));
	}
	CHECK("vkCreateInstance", ci(&ici, 0, &inst));

	IFN(vkEnumeratePhysicalDevices);
	IFN(vkGetPhysicalDeviceProperties);
	IFN(vkGetPhysicalDeviceFeatures2);
	IFN(vkGetPhysicalDeviceMemoryProperties);
	IFN(vkGetPhysicalDeviceQueueFamilyProperties);
	IFN(vkEnumerateDeviceExtensionProperties);
	IFN(vkCreateDevice);
	IFN(vkGetPhysicalDeviceExternalFenceProperties);
	IFN(vkGetPhysicalDeviceExternalSemaphoreProperties);

	out("== 3. GPU");
	uint32_t npd = 0;
	CHECK("vkEnumeratePhysicalDevices", vkEnumeratePhysicalDevices(inst, &npd, 0));
	out("physical devices: %u", npd);
	if (!npd) { fails++; goto step_fail; }
	VkPhysicalDevice pd;
	npd = 1;
	vkEnumeratePhysicalDevices(inst, &npd, &pd);
	VkPhysicalDeviceProperties pp;
	vkGetPhysicalDeviceProperties(pd, &pp);
	out("gpu \"%s\" api %u.%u.%u driver 0x%x vendor 0x%x device 0x%x type %d", pp.deviceName,
	    VK_VERSION_MAJOR(pp.apiVersion), VK_VERSION_MINOR(pp.apiVersion), VK_VERSION_PATCH(pp.apiVersion),
	    pp.driverVersion, pp.vendorID, pp.deviceID, pp.deviceType);
	out("limits maxImageDimension2D %u maxSamplerAnisotropy %.0f timestampPeriod %.2f",
	    pp.limits.maxImageDimension2D, pp.limits.maxSamplerAnisotropy, pp.limits.timestampPeriod);

	VkPhysicalDeviceSamplerYcbcrConversionFeatures ycbcr = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES};
	VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &ycbcr};
	if (vkGetPhysicalDeviceFeatures2) vkGetPhysicalDeviceFeatures2(pd, &f2);
	else out("NOTE vkGetPhysicalDeviceFeatures2 missing (instance is 1.0?)");
	out("features samplerYcbcrConversion=%u shaderStorageImageWriteWithoutFormat=%u multiViewport=%u samplerAnisotropy=%u",
	    ycbcr.samplerYcbcrConversion, f2.features.shaderStorageImageWriteWithoutFormat, f2.features.multiViewport,
	    f2.features.samplerAnisotropy);

	VkPhysicalDeviceMemoryProperties mp;
	vkGetPhysicalDeviceMemoryProperties(pd, &mp);
	for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
		out("memtype %u heap %u flags 0x%x", i, mp.memoryTypes[i].heapIndex, mp.memoryTypes[i].propertyFlags);
	for (uint32_t i = 0; i < mp.memoryHeapCount; i++)
		out("heap %u size %llu MB flags 0x%x", i, (unsigned long long)(mp.memoryHeaps[i].size >> 20), mp.memoryHeaps[i].flags);

	uint32_t nq = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, 0);
	VkQueueFamilyProperties qf[8];
	if (nq > 8) nq = 8;
	vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
	uint32_t qfam = 0;
	for (uint32_t i = 0; i < nq; i++) {
		out("queue family %u flags 0x%x count %u", i, qf[i].queueFlags, qf[i].queueCount);
		if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) qfam = i;
	}

	uint32_t nde = 0;
	vkEnumerateDeviceExtensionProperties(pd, 0, &nde, 0);
	VkExtensionProperties *de = calloc(nde + 1, sizeof(*de));
	vkEnumerateDeviceExtensionProperties(pd, 0, &nde, de);
	out("device extensions (%u):", nde);
	for (uint32_t i = 0; i < nde; i++) out("  dext %s v%u", de[i].extensionName, de[i].specVersion);
	const char *use_de[N(req_dev)];
	uint32_t nuse_de = 0, missing_req = 0;
	for (unsigned i = 0; i < N(req_dev); i++) {
		if (has(de, nde, req_dev[i])) { use_de[nuse_de++] = req_dev[i]; out("monado required  %-52s present", req_dev[i]); }
		else { missing_req++; out("monado required  %-52s MISSING", req_dev[i]); }
	}
	for (unsigned i = 0; i < N(opt_dev); i++)
		out("monado optional  %-52s %s", opt_dev[i], has(de, nde, opt_dev[i]) ? "present" : "missing");
	if (missing_req) { out("FAIL %u Monado-required device extension(s) missing", missing_req); fails++; }

	out("== 7. external sync (sync_fd)");
	if (vkGetPhysicalDeviceExternalFenceProperties) {
		VkPhysicalDeviceExternalFenceInfo fi = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO,
							.handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT};
		VkExternalFenceProperties fp = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES};
		vkGetPhysicalDeviceExternalFenceProperties(pd, &fi, &fp);
		out("fence sync_fd features 0x%x (1 export, 2 import)", fp.externalFenceFeatures);
	}
	if (vkGetPhysicalDeviceExternalSemaphoreProperties) {
		VkPhysicalDeviceExternalSemaphoreInfo si = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,
							    .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
		VkExternalSemaphoreProperties sp = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
		vkGetPhysicalDeviceExternalSemaphoreProperties(pd, &si, &sp);
		out("semaphore sync_fd features 0x%x (1 export, 2 import)", sp.externalSemaphoreFeatures);
	}

	out("== 4. vkCreateDevice");
	float prio = 1.0f;
	VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam,
				       .queueCount = 1, .pQueuePriorities = &prio};
	VkDevice dev = 0;
	{ /* bare device first: tells driver trouble apart from extension trouble */
		VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci};
		VkDevice d0 = 0;
		double t = now_ms();
		r = vkCreateDevice(pd, &dci, 0, &d0);
		out("%-4s vkCreateDevice (no extensions) -> %s (%.1f ms)", r ? "FAIL" : "OK", vkr(r), now_ms() - t);
		if (r) fails++;
		if (d0) ((PFN_vkDestroyDevice)gipa(inst, "vkDestroyDevice"))(d0, 0);
	}
	VkPhysicalDeviceSamplerYcbcrConversionFeatures ycbcr_on = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES,
								   .samplerYcbcrConversion = ycbcr.samplerYcbcrConversion};
	VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &ycbcr_on, .queueCreateInfoCount = 1,
				  .pQueueCreateInfos = &qci, .enabledExtensionCount = nuse_de, .ppEnabledExtensionNames = use_de};
	out("creating device with %u of %u Monado-required extensions", nuse_de, (unsigned)N(req_dev));
	CHECK("vkCreateDevice (Monado required set)", vkCreateDevice(pd, &dci, 0, &dev));

#define DFN(name) PFN_##name name = (PFN_##name)((PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr"))(dev, #name)
	DFN(vkGetDeviceQueue); DFN(vkCreateCommandPool); DFN(vkAllocateCommandBuffers); DFN(vkBeginCommandBuffer);
	DFN(vkEndCommandBuffer); DFN(vkCmdPipelineBarrier); DFN(vkCmdClearColorImage); DFN(vkQueueSubmit);
	DFN(vkCreateFence); DFN(vkWaitForFences); DFN(vkResetFences); DFN(vkCreateImage); DFN(vkGetImageMemoryRequirements);
	DFN(vkAllocateMemory); DFN(vkBindImageMemory); DFN(vkResetCommandBuffer);
	DFN(vkGetAndroidHardwareBufferPropertiesANDROID);

	out("== 5. GPU job");
	VkQueue q;
	vkGetDeviceQueue(dev, qfam, 0, &q);
	VkCommandPool pool;
	VkCommandPoolCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qfam,
				       .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
	CHECK("vkCreateCommandPool", vkCreateCommandPool(dev, &cpi, 0, &pool));
	VkCommandBuffer cb;
	VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
					   .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
	CHECK("vkAllocateCommandBuffers", vkAllocateCommandBuffers(dev, &cai, &cb));
	VkFence fence;
	VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	CHECK("vkCreateFence", vkCreateFence(dev, &fci, 0, &fence));

	for (int pass = 0; pass < 2; pass++) { /* pass 0: plain image; pass 1: AHardwareBuffer import (step 6) */
		VkImage img;
		VkDeviceMemory mem;
		VkExternalMemoryImageCreateInfo emi = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
						       .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
		VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
					.format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {1440, 1600, 1}, .mipLevels = 1,
					.arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
					.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
						 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
		void *ahb = 0;
		if (pass == 1) {
			out("== 6. AHardwareBuffer import (Monado's Android swapchain path)");
			void *nw = dlopen("libnativewindow.so", RTLD_NOW);
			int (*ahb_alloc)(const AHBDesc *, void **) = nw ? (int (*)(const AHBDesc *, void **))dlsym(nw, "AHardwareBuffer_allocate") : 0;
			if (!ahb_alloc) { out("FAIL libnativewindow AHardwareBuffer_allocate: %s", dlerror()); fails++; break; }
			AHBDesc d = {.width = 1440, .height = 1600, .layers = 1, .format = AHB_FORMAT_R8G8B8A8_UNORM,
				     .usage = AHB_USAGE_GPU_SAMPLED_IMAGE | AHB_USAGE_GPU_COLOR_OUTPUT};
			int ar = ahb_alloc(&d, &ahb);
			out("%-4s AHardwareBuffer_allocate 1440x1600 RGBA8 -> %d", ar ? "FAIL" : "OK", ar);
			if (ar) { fails++; break; }
			if (!vkGetAndroidHardwareBufferPropertiesANDROID) { out("FAIL no vkGetAndroidHardwareBufferPropertiesANDROID"); fails++; break; }
			VkAndroidHardwareBufferFormatPropertiesANDROID afp = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID};
			VkAndroidHardwareBufferPropertiesANDROID ap = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID, .pNext = &afp};
			CHECK("vkGetAndroidHardwareBufferPropertiesANDROID",
			      vkGetAndroidHardwareBufferPropertiesANDROID(dev, (struct AHardwareBuffer *)ahb, &ap));
			out("ahb allocationSize %llu memoryTypeBits 0x%x format %d formatFeatures 0x%x",
			    (unsigned long long)ap.allocationSize, ap.memoryTypeBits, afp.format, afp.formatFeatures);
			ii.pNext = &emi;
			CHECK("vkCreateImage (external AHB)", vkCreateImage(dev, &ii, 0, &img));
			uint32_t mt = 0;
			while (mt < 32 && !(ap.memoryTypeBits & (1u << mt))) mt++;
			VkImportAndroidHardwareBufferInfoANDROID imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
									 .buffer = (struct AHardwareBuffer *)ahb};
			VkMemoryDedicatedAllocateInfo ded = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .pNext = &imp, .image = img};
			VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ded,
						    .allocationSize = ap.allocationSize, .memoryTypeIndex = mt};
			CHECK("vkAllocateMemory (import AHB)", vkAllocateMemory(dev, &mai, 0, &mem));
		} else {
			CHECK("vkCreateImage 1440x1600 RGBA8", vkCreateImage(dev, &ii, 0, &img));
			VkMemoryRequirements mr;
			vkGetImageMemoryRequirements(dev, img, &mr);
			uint32_t mt = 0;
			while (mt < mp.memoryTypeCount && !((mr.memoryTypeBits & (1u << mt)) &&
							    (mp.memoryTypes[mt].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))) mt++;
			VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
			CHECK("vkAllocateMemory", vkAllocateMemory(dev, &mai, 0, &mem));
		}
		CHECK("vkBindImageMemory", vkBindImageMemory(dev, img, mem, 0));

		vkResetCommandBuffer(cb, 0);
		VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
		CHECK("vkBeginCommandBuffer", vkBeginCommandBuffer(cb, &bi));
		VkImageSubresourceRange rng = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
					  .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
					  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
					  .image = img, .subresourceRange = rng};
		vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, 0, 0, 0, 1, &b);
		VkClearColorValue col = {.float32 = {0.1f, 0.4f, 0.8f, 1.0f}};
		vkCmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &col, 1, &rng);
		CHECK("vkEndCommandBuffer", vkEndCommandBuffer(cb));
		VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
		vkResetFences(dev, 1, &fence);
		double t = now_ms();
		CHECK(pass ? "vkQueueSubmit (clear AHB image)" : "vkQueueSubmit (clear image)", vkQueueSubmit(q, 1, &si, fence));
		CHECK("vkWaitForFences (2 s timeout)", vkWaitForFences(dev, 1, &fence, VK_TRUE, 2000000000ULL));
		out("GPU clear of 1440x1600 took %.2f ms (submit to fence)", now_ms() - t);
	}

step_fail:
	out("== RESULT: %s (%d failed step%s)", fails ? "FAIL" : "PASS: Monado's Vulkan needs are met", fails, fails == 1 ? "" : "s");
	return fails ? 1 : 0;
}
