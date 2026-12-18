#include "vk_context.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ignis::vk {

namespace {

VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT,
                                        const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
  if (sev & (VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)) {
    ++*static_cast<uint32_t*>(user);
    std::fprintf(stderr, "[vulkan %s] %s\n", (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ? "error" : "warn",
                 data->pMessage);
  }
  return VK_FALSE;
}

bool has_instance_ext(const std::vector<VkExtensionProperties>& v, const char* n) {
  return std::any_of(v.begin(), v.end(), [&](auto& e) { return !std::strcmp(e.extensionName, n); });
}

int score(const VkPhysicalDeviceProperties& p) {
  switch (p.deviceType) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 1000;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 500;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 300;
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return 100;
    default: return 1;
  }
}

}  // namespace

std::unique_ptr<Context> Context::create(const ContextDesc& desc) {
  std::unique_ptr<Context> ctx(new Context());
  try {
    if (volkInitialize() != VK_SUCCESS) throw std::runtime_error("no Vulkan loader found (libvulkan / vulkan-1.dll)");
    uint32_t inst_ver = volkGetInstanceVersion();
    if (inst_ver < VK_API_VERSION_1_3) throw std::runtime_error("Vulkan 1.3 instance required");

    // ---- instance ----
    uint32_t n = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> avail_ext(n);
    vkEnumerateInstanceExtensionProperties(nullptr, &n, avail_ext.data());

    std::vector<const char*> exts;
    for (auto& e : desc.instance_extensions) exts.push_back(e.c_str());

    bool want_validation = desc.validation;
    if (const char* env = std::getenv("IGNIS_VALIDATION")) want_validation = want_validation || env[0] == '1';
    std::vector<const char*> layers;
    if (want_validation) {
      uint32_t ln = 0;
      vkEnumerateInstanceLayerProperties(&ln, nullptr);
      std::vector<VkLayerProperties> lp(ln);
      vkEnumerateInstanceLayerProperties(&ln, lp.data());
      const char* kVal = "VK_LAYER_KHRONOS_validation";
      bool layer_ok = std::any_of(lp.begin(), lp.end(), [&](auto& l) { return !std::strcmp(l.layerName, kVal); });
      if (layer_ok && has_instance_ext(avail_ext, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
        // Also validate synchronization hazards (barriers, semaphores, cross-queue ordering).
        if (!std::getenv("VK_LAYER_ENABLES")) {
#ifdef _WIN32
          _putenv_s("VK_LAYER_ENABLES", "VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT");
#else
          setenv("VK_LAYER_ENABLES", "VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT", 0);
#endif
        }
        layers.push_back(kVal);
        exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        ctx->validation_active = true;
      } else {
        std::fprintf(stderr, "[ignis] validation requested but VK_LAYER_KHRONOS_validation is unavailable\n");
      }
    }

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = desc.app_name.c_str();
    app.pEngineName = "Ignis";
    app.apiVersion = VK_API_VERSION_1_3;

    VkDebugUtilsMessengerCreateInfoEXT dbg{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    dbg.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    dbg.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                      VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    dbg.pfnUserCallback = debug_cb;
    dbg.pUserData = ctx->validation_count_.get();

    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledLayerCount = static_cast<uint32_t>(layers.size());
    ici.ppEnabledLayerNames = layers.data();
    ici.enabledExtensionCount = static_cast<uint32_t>(exts.size());
    ici.ppEnabledExtensionNames = exts.data();
    if (ctx->validation_active) ici.pNext = &dbg;  // also covers instance create/destroy
    IGNIS_VK(vkCreateInstance(&ici, nullptr, &ctx->instance));
    volkLoadInstance(ctx->instance);
    if (ctx->validation_active) IGNIS_VK(vkCreateDebugUtilsMessengerEXT(ctx->instance, &dbg, nullptr, &ctx->messenger_));

    if (desc.create_surface) {
      ctx->surface = desc.create_surface(ctx->instance);
      if (ctx->surface == VK_NULL_HANDLE) throw std::runtime_error("window surface creation failed");
    }

    // ---- physical device ----
    uint32_t pn = 0;
    IGNIS_VK(vkEnumeratePhysicalDevices(ctx->instance, &pn, nullptr));
    if (pn == 0) throw std::runtime_error("no Vulkan physical devices");
    std::vector<VkPhysicalDevice> pds(pn);
    IGNIS_VK(vkEnumeratePhysicalDevices(ctx->instance, &pn, pds.data()));

    int best = -1;
    for (VkPhysicalDevice pd : pds) {
      VkPhysicalDeviceProperties props;
      vkGetPhysicalDeviceProperties(pd, &props);
      if (props.apiVersion < VK_API_VERSION_1_3) continue;

      VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
      VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &f12};
      VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
      vkGetPhysicalDeviceFeatures2(pd, &f2);
      if (!f13.dynamicRendering || !f13.synchronization2 || !f12.timelineSemaphore) continue;

      if (ctx->surface) {
        uint32_t en = 0;
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &en, nullptr);
        std::vector<VkExtensionProperties> de(en);
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &en, de.data());
        if (!has_instance_ext(de, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;
      }

      uint32_t qn = 0;
      vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
      std::vector<VkQueueFamilyProperties> qf(qn);
      vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qf.data());
      int family = -1;
      for (uint32_t i = 0; i < qn; ++i) {
        if (!(qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !(qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) continue;
        if (ctx->surface) {
          VkBool32 ok = VK_FALSE;
          vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, ctx->surface, &ok);
          if (!ok) continue;
        }
        family = static_cast<int>(i);
        break;
      }
      if (family < 0) continue;
      int s = score(props);
      if (s > best) {
        best = s;
        ctx->phys = pd;
        ctx->family = static_cast<uint32_t>(family);
        ctx->props = props;
      }
    }
    if (!ctx->phys) throw std::runtime_error("no suitable GPU (needs Vulkan 1.3 with dynamic rendering, synchronization2 and timeline semaphores)");

    // ---- queues: graphics + (ideally) a separate async-compute queue ----
    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(ctx->phys, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> qf(qn);
    vkGetPhysicalDeviceQueueFamilyProperties(ctx->phys, &qn, qf.data());
    ComputeMode mode = ComputeMode::Shared;
    uint32_t compute_family = ctx->family;
    const char* forced = std::getenv("IGNIS_COMPUTE_MODE");  // "shared" | "separate" | "dedicated" (tests / debugging)
    auto allowed = [&](const char* m) { return !forced || !std::strcmp(forced, m); };
    if (allowed("dedicated")) {
      for (uint32_t i = 0; i < qn; ++i)
        if ((qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && !(qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
          mode = ComputeMode::Dedicated;
          compute_family = i;
          break;
        }
    }
    if (mode == ComputeMode::Shared && allowed("separate") && qf[ctx->family].queueCount >= 2) mode = ComputeMode::SeparateQueue;
    ctx->compute_mode = mode;
    ctx->compute_family = compute_family;

    float prio[2] = {1.0f, 0.8f};
    std::vector<VkDeviceQueueCreateInfo> qcis;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = ctx->family;
    qci.queueCount = (mode == ComputeMode::SeparateQueue) ? 2 : 1;
    qci.pQueuePriorities = prio;
    qcis.push_back(qci);
    if (mode == ComputeMode::Dedicated) {
      VkDeviceQueueCreateInfo c = qci;
      c.queueFamilyIndex = compute_family;
      c.queueCount = 1;
      qcis.push_back(c);
    }

    // ---- logical device ----
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    {  // bindless needs descriptor indexing: enable it only if the whole set we use is supported
      VkPhysicalDeviceVulkan12Features sup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
      VkPhysicalDeviceFeatures2 sf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &sup};
      vkGetPhysicalDeviceFeatures2(ctx->phys, &sf);
      VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
      VkPhysicalDeviceProperties2 pp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &p12};
      vkGetPhysicalDeviceProperties2(ctx->phys, &pp);
      if (sup.descriptorIndexing && sup.runtimeDescriptorArray && sup.descriptorBindingPartiallyBound &&
          sup.descriptorBindingSampledImageUpdateAfterBind &&
          sup.descriptorBindingStorageBufferUpdateAfterBind &&
          sup.shaderSampledImageArrayNonUniformIndexing && sup.shaderStorageBufferArrayNonUniformIndexing) {
        f12.descriptorIndexing = f12.runtimeDescriptorArray = f12.descriptorBindingPartiallyBound = VK_TRUE;
        f12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        f12.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
        f12.shaderSampledImageArrayNonUniformIndexing = f12.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
        ctx->bindless_supported = true;
        ctx->bindless_max_images = p12.maxDescriptorSetUpdateAfterBindSampledImages;
        ctx->bindless_max_buffers = p12.maxDescriptorSetUpdateAfterBindStorageBuffers;
      }
    }
    {  // GPU-driven draws: vkCmdDrawIndexedIndirectCount
      VkPhysicalDeviceVulkan12Features sup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
      VkPhysicalDeviceFeatures2 sf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &sup};
      vkGetPhysicalDeviceFeatures2(ctx->phys, &sf);
      if (sup.drawIndirectCount && sf.features.multiDrawIndirect) {
        f12.drawIndirectCount = VK_TRUE;
        ctx->indirect_count_supported = true;
      }
    }
    {  // block-compressed textures (BC1-BC7); without them BC textures are decompressed at upload
      VkPhysicalDeviceFeatures sf{};
      vkGetPhysicalDeviceFeatures(ctx->phys, &sf);
      ctx->bc_supported = sf.textureCompressionBC == VK_TRUE;
    }
    f12.timelineSemaphore = VK_TRUE;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &f12};
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    f13.shaderDemoteToHelperInvocation = VK_TRUE;  // required by Vulkan 1.3; DXC turns discard into demote
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
    f2.features.multiDrawIndirect = ctx->indirect_count_supported ? VK_TRUE : VK_FALSE;
    f2.features.textureCompressionBC = ctx->bc_supported ? VK_TRUE : VK_FALSE;

    std::vector<const char*> dev_exts;
    if (ctx->surface) dev_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);

    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2};
    dci.queueCreateInfoCount = static_cast<uint32_t>(qcis.size());
    dci.pQueueCreateInfos = qcis.data();
    dci.enabledExtensionCount = static_cast<uint32_t>(dev_exts.size());
    dci.ppEnabledExtensionNames = dev_exts.data();
    IGNIS_VK(vkCreateDevice(ctx->phys, &dci, nullptr, &ctx->device));
    volkLoadDevice(ctx->device);
    vkGetDeviceQueue(ctx->device, ctx->family, 0, &ctx->queue);
    if (mode == ComputeMode::Dedicated) vkGetDeviceQueue(ctx->device, compute_family, 0, &ctx->compute_queue);
    else if (mode == ComputeMode::SeparateQueue) vkGetDeviceQueue(ctx->device, ctx->family, 1, &ctx->compute_queue);
    else ctx->compute_queue = ctx->queue;

    // ---- allocator ----
    VmaVulkanFunctions fns{};
    fns.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    fns.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    fns.vkGetPhysicalDeviceProperties = vkGetPhysicalDeviceProperties;
    fns.vkGetPhysicalDeviceMemoryProperties = vkGetPhysicalDeviceMemoryProperties;
    fns.vkAllocateMemory = vkAllocateMemory;
    fns.vkFreeMemory = vkFreeMemory;
    fns.vkMapMemory = vkMapMemory;
    fns.vkUnmapMemory = vkUnmapMemory;
    fns.vkFlushMappedMemoryRanges = vkFlushMappedMemoryRanges;
    fns.vkInvalidateMappedMemoryRanges = vkInvalidateMappedMemoryRanges;
    fns.vkBindBufferMemory = vkBindBufferMemory;
    fns.vkBindImageMemory = vkBindImageMemory;
    fns.vkGetBufferMemoryRequirements = vkGetBufferMemoryRequirements;
    fns.vkGetImageMemoryRequirements = vkGetImageMemoryRequirements;
    fns.vkCreateBuffer = vkCreateBuffer;
    fns.vkDestroyBuffer = vkDestroyBuffer;
    fns.vkCreateImage = vkCreateImage;
    fns.vkDestroyImage = vkDestroyImage;
    fns.vkCmdCopyBuffer = vkCmdCopyBuffer;
    fns.vkGetBufferMemoryRequirements2KHR = vkGetBufferMemoryRequirements2;
    fns.vkGetImageMemoryRequirements2KHR = vkGetImageMemoryRequirements2;
    fns.vkBindBufferMemory2KHR = vkBindBufferMemory2;
    fns.vkBindImageMemory2KHR = vkBindImageMemory2;
    fns.vkGetPhysicalDeviceMemoryProperties2KHR = vkGetPhysicalDeviceMemoryProperties2;
    fns.vkGetDeviceBufferMemoryRequirements = vkGetDeviceBufferMemoryRequirements;
    fns.vkGetDeviceImageMemoryRequirements = vkGetDeviceImageMemoryRequirements;
    VmaAllocatorCreateInfo aci{};
    aci.physicalDevice = ctx->phys;
    aci.device = ctx->device;
    aci.instance = ctx->instance;
    aci.vulkanApiVersion = VK_API_VERSION_1_3;
    aci.pVulkanFunctions = &fns;
    IGNIS_VK(vmaCreateAllocator(&aci, &ctx->vma));
  } catch (...) {
    // destructor cleans whatever exists
    throw;
  }
  return ctx;
}

Context::~Context() {
  if (device) vkDeviceWaitIdle(device);
  if (vma) vmaDestroyAllocator(vma);
  if (device) vkDestroyDevice(device, nullptr);
  if (surface) vkDestroySurfaceKHR(instance, surface, nullptr);
  if (messenger_) vkDestroyDebugUtilsMessengerEXT(instance, messenger_, nullptr);
  if (instance) vkDestroyInstance(instance, nullptr);
}

}  // namespace ignis::vk
