#include "vulkan_intro.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

namespace {

constexpr VkFormat kPixelFormat = VK_FORMAT_R8G8B8A8_UNORM;

#if defined(_WIN32)
using VulkanLibrary = HMODULE;
constexpr VulkanLibrary kNoLibrary = nullptr;
void closeVulkanLibrary(VulkanLibrary library) { FreeLibrary(library); }
#else
using VulkanLibrary = void*;
constexpr VulkanLibrary kNoLibrary = nullptr;
void closeVulkanLibrary(VulkanLibrary library) { dlclose(library); }
#endif

}  // namespace

struct VulkanIntro::State {
    int width = 0;
    int height = 0;
    std::size_t bufferSize = 0;
    VulkanLibrary library = kNoLibrary;

#define OVERKEY_VK_FUNCTIONS(X) \
    X(vkCreateInstance) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) \
    X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) \
    X(vkCreateDevice) X(vkDestroyDevice) X(vkGetDeviceProcAddr) X(vkGetDeviceQueue) \
    X(vkDeviceWaitIdle) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) \
    X(vkDestroyPipeline) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateImage) X(vkDestroyImage) \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkGetImageMemoryRequirements) \
    X(vkCreateBuffer) X(vkDestroyBuffer) \
    X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkBindImageMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch) \
    X(vkCmdCopyImageToBuffer) X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) \
    X(vkWaitForFences) X(vkQueueSubmit)

#define OVERKEY_VK_DECLARE(name) PFN_##name name = nullptr;
    OVERKEY_VK_FUNCTIONS(OVERKEY_VK_DECLARE)
#undef OVERKEY_VK_DECLARE
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;

    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkShaderModule shader = VK_NULL_HANDLE;
    VkDescriptorSetLayout descriptorLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkImageView imageView = VK_NULL_HANDLE;
    VkDeviceMemory imageMemory = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory bufferMemory = VK_NULL_HANDLE;
    unsigned char* mapped = nullptr;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool imageReady = false;

    explicit State(int w, int h) : width(w), height(h) {
        bufferSize = static_cast<std::size_t>(width) * height * 4;
    }

    ~State() {
        if (device && vkDeviceWaitIdle) vkDeviceWaitIdle(device);
        if (fence) vkDestroyFence(device, fence, nullptr);
        if (commandPool) vkDestroyCommandPool(device, commandPool, nullptr);
        if (descriptorPool) vkDestroyDescriptorPool(device, descriptorPool, nullptr);
        if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
        if (pipelineLayout) vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        if (descriptorLayout) vkDestroyDescriptorSetLayout(device, descriptorLayout, nullptr);
        if (shader) vkDestroyShaderModule(device, shader, nullptr);
        if (buffer) vkDestroyBuffer(device, buffer, nullptr);
        if (imageView && vkDestroyImageView) vkDestroyImageView(device, imageView, nullptr);
        if (image) vkDestroyImage(device, image, nullptr);
        if (bufferMemory) {
            if (mapped) vkUnmapMemory(device, bufferMemory);
            vkFreeMemory(device, bufferMemory, nullptr);
        }
        if (imageMemory) vkFreeMemory(device, imageMemory, nullptr);
        if (device) vkDestroyDevice(device, nullptr);
        if (instance) vkDestroyInstance(instance, nullptr);
        if (library) closeVulkanLibrary(library);
    }

    bool fail(const char* step) const {
        if (std::getenv("OVERKEY_VULKAN_DEBUG"))
            std::fprintf(stderr, "Vulkan startup disabled at %s\n", step);
        return false;
    }

    template <typename T>
    T instanceSymbol(const char* name) const {
        return reinterpret_cast<T>(vkGetInstanceProcAddr(instance, name));
    }

    template <typename T>
    T deviceSymbol(const char* name) const {
        return reinterpret_cast<T>(vkGetDeviceProcAddr(device, name));
    }

    uint32_t memoryType(uint32_t requiredBits, VkMemoryPropertyFlags required) const {
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(physical, &properties);
        for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
            if ((requiredBits & (1u << i)) &&
                (properties.memoryTypes[i].propertyFlags & required) == required)
                return i;
        }
        return UINT32_MAX;
    }

    bool openLoader() {
#if defined(_WIN32)
        library = LoadLibraryW(L"vulkan-1.dll");
        if (!library) return fail("LoadLibrary(vulkan-1)");
        vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            GetProcAddress(library, "vkGetInstanceProcAddr"));
#elif defined(__APPLE__)
        library = dlopen("libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
        if (!library) library = dlopen("libMoltenVK.dylib", RTLD_NOW | RTLD_LOCAL);
        if (!library) return fail("dlopen(Vulkan/MoltenVK)");
        vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            dlsym(library, "vkGetInstanceProcAddr"));
#else
        library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!library) library = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
        if (!library) return fail("dlopen(libvulkan)");
        vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            dlsym(library, "vkGetInstanceProcAddr"));
#endif
        if (!vkGetInstanceProcAddr) return fail("vkGetInstanceProcAddr");
        vkCreateInstance = instanceSymbol<PFN_vkCreateInstance>("vkCreateInstance");
        return vkCreateInstance != nullptr;
    }

    bool createInstance() {
        VkApplicationInfo application{};
        application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        application.pApplicationName = "OverKey intro";
        application.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
        application.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        info.pApplicationInfo = &application;
        if (vkCreateInstance(&info, nullptr, &instance) != VK_SUCCESS)
            return fail("vkCreateInstance");
        // 先載入 deviceSymbol 所需的入口；其餘 instance 函式逐一檢查。
        vkGetDeviceProcAddr = instanceSymbol<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
        if (!vkGetDeviceProcAddr) return fail("vkGetDeviceProcAddr");
#define OVERKEY_VK_LOAD_REQUIRED_INSTANCE(name) \
        name = instanceSymbol<PFN_##name>(#name); \
        if (!name) return fail(#name);
        OVERKEY_VK_LOAD_REQUIRED_INSTANCE(vkDestroyInstance)
        OVERKEY_VK_LOAD_REQUIRED_INSTANCE(vkEnumeratePhysicalDevices)
        OVERKEY_VK_LOAD_REQUIRED_INSTANCE(vkGetPhysicalDeviceProperties)
        OVERKEY_VK_LOAD_REQUIRED_INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties)
        OVERKEY_VK_LOAD_REQUIRED_INSTANCE(vkGetPhysicalDeviceMemoryProperties)
        OVERKEY_VK_LOAD_REQUIRED_INSTANCE(vkGetPhysicalDeviceFormatProperties)
        OVERKEY_VK_LOAD_REQUIRED_INSTANCE(vkCreateDevice)
#undef OVERKEY_VK_LOAD_REQUIRED_INSTANCE
        return true;
    }

    bool selectDevice() {
        uint32_t count = 0;
        if (vkEnumeratePhysicalDevices(instance, &count, nullptr) != VK_SUCCESS || count == 0)
            return fail("vkEnumeratePhysicalDevices");
        std::vector<VkPhysicalDevice> devices(count);
        if (vkEnumeratePhysicalDevices(instance, &count, devices.data()) != VK_SUCCESS)
            return fail("vkEnumeratePhysicalDevices(list)");
        int bestScore = -1;
        for (VkPhysicalDevice candidate : devices) {
            VkFormatProperties format{};
            vkGetPhysicalDeviceFormatProperties(candidate, kPixelFormat, &format);
            if (!(format.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) continue;
            uint32_t familyCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, nullptr);
            std::vector<VkQueueFamilyProperties> families(familyCount);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, families.data());
            for (uint32_t i = 0; i < familyCount; ++i) {
                if (!(families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) || families[i].queueCount == 0)
                    continue;
                VkPhysicalDeviceProperties properties{};
                vkGetPhysicalDeviceProperties(candidate, &properties);
                int score = 1;
                if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score = 100;
                if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score = 50;
                if (score > bestScore) {
                    bestScore = score;
                    physical = candidate;
                    queueFamily = i;
                    if (std::getenv("OVERKEY_VULKAN_DEBUG"))
                        std::fprintf(stderr, "Vulkan startup: %s\n", properties.deviceName);
                }
                break;
            }
        }
        if (!physical) return fail("compute-capable physical device");
        float priority = 1.0f;
        VkDeviceQueueCreateInfo queueInfo{};
        queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueInfo.queueFamilyIndex = queueFamily;
        queueInfo.queueCount = 1;
        queueInfo.pQueuePriorities = &priority;
        VkDeviceCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        info.queueCreateInfoCount = 1;
        info.pQueueCreateInfos = &queueInfo;
        if (vkCreateDevice(physical, &info, nullptr, &device) != VK_SUCCESS)
            return fail("vkCreateDevice");
#define OVERKEY_VK_LOAD_DEVICE(name) \
        name = deviceSymbol<PFN_##name>(#name); \
        if (!name) return fail(#name);
        OVERKEY_VK_LOAD_DEVICE(vkDestroyDevice)
        OVERKEY_VK_LOAD_DEVICE(vkGetDeviceQueue)
        OVERKEY_VK_LOAD_DEVICE(vkDeviceWaitIdle)
        OVERKEY_VK_LOAD_DEVICE(vkCreateShaderModule)
        OVERKEY_VK_LOAD_DEVICE(vkDestroyShaderModule)
        OVERKEY_VK_LOAD_DEVICE(vkCreateDescriptorSetLayout)
        OVERKEY_VK_LOAD_DEVICE(vkDestroyDescriptorSetLayout)
        OVERKEY_VK_LOAD_DEVICE(vkCreatePipelineLayout)
        OVERKEY_VK_LOAD_DEVICE(vkDestroyPipelineLayout)
        OVERKEY_VK_LOAD_DEVICE(vkCreateComputePipelines)
        OVERKEY_VK_LOAD_DEVICE(vkDestroyPipeline)
        OVERKEY_VK_LOAD_DEVICE(vkCreateDescriptorPool)
        OVERKEY_VK_LOAD_DEVICE(vkDestroyDescriptorPool)
        OVERKEY_VK_LOAD_DEVICE(vkAllocateDescriptorSets)
        OVERKEY_VK_LOAD_DEVICE(vkUpdateDescriptorSets)
        OVERKEY_VK_LOAD_DEVICE(vkCreateImage)
        OVERKEY_VK_LOAD_DEVICE(vkDestroyImage)
        OVERKEY_VK_LOAD_DEVICE(vkCreateImageView)
        OVERKEY_VK_LOAD_DEVICE(vkDestroyImageView)
        OVERKEY_VK_LOAD_DEVICE(vkGetImageMemoryRequirements)
        OVERKEY_VK_LOAD_DEVICE(vkCreateBuffer)
        OVERKEY_VK_LOAD_DEVICE(vkDestroyBuffer)
        OVERKEY_VK_LOAD_DEVICE(vkGetBufferMemoryRequirements)
        OVERKEY_VK_LOAD_DEVICE(vkAllocateMemory)
        OVERKEY_VK_LOAD_DEVICE(vkFreeMemory)
        OVERKEY_VK_LOAD_DEVICE(vkBindImageMemory)
        OVERKEY_VK_LOAD_DEVICE(vkBindBufferMemory)
        OVERKEY_VK_LOAD_DEVICE(vkMapMemory)
        OVERKEY_VK_LOAD_DEVICE(vkUnmapMemory)
        OVERKEY_VK_LOAD_DEVICE(vkCreateCommandPool)
        OVERKEY_VK_LOAD_DEVICE(vkDestroyCommandPool)
        OVERKEY_VK_LOAD_DEVICE(vkAllocateCommandBuffers)
        OVERKEY_VK_LOAD_DEVICE(vkBeginCommandBuffer)
        OVERKEY_VK_LOAD_DEVICE(vkEndCommandBuffer)
        OVERKEY_VK_LOAD_DEVICE(vkCmdPipelineBarrier)
        OVERKEY_VK_LOAD_DEVICE(vkCmdBindPipeline)
        OVERKEY_VK_LOAD_DEVICE(vkCmdBindDescriptorSets)
        OVERKEY_VK_LOAD_DEVICE(vkCmdPushConstants)
        OVERKEY_VK_LOAD_DEVICE(vkCmdDispatch)
        OVERKEY_VK_LOAD_DEVICE(vkCmdCopyImageToBuffer)
        OVERKEY_VK_LOAD_DEVICE(vkCreateFence)
        OVERKEY_VK_LOAD_DEVICE(vkDestroyFence)
        OVERKEY_VK_LOAD_DEVICE(vkResetFences)
        OVERKEY_VK_LOAD_DEVICE(vkWaitForFences)
        OVERKEY_VK_LOAD_DEVICE(vkQueueSubmit)
#undef OVERKEY_VK_LOAD_DEVICE
        vkGetDeviceQueue(device, queueFamily, 0, &queue);
        return queue != VK_NULL_HANDLE;
    }

    bool createPipeline() {
        static const uint32_t shaderCode[] =
#include "intro_shader.h"
        ;
        VkShaderModuleCreateInfo shaderInfo{};
        shaderInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        shaderInfo.codeSize = sizeof(shaderCode);
        shaderInfo.pCode = shaderCode;
        if (vkCreateShaderModule(device, &shaderInfo, nullptr, &shader) != VK_SUCCESS)
            return fail("vkCreateShaderModule");

        VkDescriptorSetLayoutBinding binding{};
        binding.binding = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        binding.descriptorCount = 1;
        binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = 1;
        layoutInfo.pBindings = &binding;
        if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &descriptorLayout) != VK_SUCCESS)
            return fail("vkCreateDescriptorSetLayout");

        VkPushConstantRange push{};
        push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        push.size = sizeof(float);
        VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
        pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &descriptorLayout;
        pipelineLayoutInfo.pushConstantRangeCount = 1;
        pipelineLayoutInfo.pPushConstantRanges = &push;
        if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
            return fail("vkCreatePipelineLayout");

        VkComputePipelineCreateInfo pipelineInfo{};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pipelineInfo.stage.module = shader;
        pipelineInfo.stage.pName = "main";
        pipelineInfo.layout = pipelineLayout;
        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline) !=
            VK_SUCCESS)
            return fail("vkCreateComputePipelines");

        VkDescriptorPoolSize poolSize{};
        poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        poolSize.descriptorCount = 1;
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &descriptorPool) != VK_SUCCESS)
            return fail("vkCreateDescriptorPool");
        VkDescriptorSetAllocateInfo allocate{};
        allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocate.descriptorPool = descriptorPool;
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &descriptorLayout;
        return vkAllocateDescriptorSets(device, &allocate, &descriptorSet) == VK_SUCCESS ||
               fail("vkAllocateDescriptorSets");
    }

    bool createImages() {
        VkImageCreateInfo imageInfo{};
        imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        imageInfo.imageType = VK_IMAGE_TYPE_2D;
        imageInfo.format = kPixelFormat;
        imageInfo.extent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
        imageInfo.mipLevels = 1;
        imageInfo.arrayLayers = 1;
        imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
        imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
        imageInfo.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(device, &imageInfo, nullptr, &image) != VK_SUCCESS)
            return fail("vkCreateImage");
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, image, &requirements);
        VkMemoryAllocateInfo allocate{};
        allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = memoryType(requirements.memoryTypeBits,
                                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (allocate.memoryTypeIndex == UINT32_MAX ||
            vkAllocateMemory(device, &allocate, nullptr, &imageMemory) != VK_SUCCESS ||
            vkBindImageMemory(device, image, imageMemory, 0) != VK_SUCCESS)
            return fail("image memory");

        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = bufferSize;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device, &bufferInfo, nullptr, &buffer) != VK_SUCCESS)
            return fail("vkCreateBuffer");
        vkGetBufferMemoryRequirements(device, buffer, &requirements);
        allocate.allocationSize = requirements.size;
        // ReBAR 的 HOST_VISIBLE VRAM 常是 write-combining；GPU copy 沒問題，但
        // PNG encoder 對它做多次單byte讀取會慢近十倍。優先選一般 host-cached RAM。
        allocate.memoryTypeIndex = memoryType(requirements.memoryTypeBits,
                                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                                  VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (allocate.memoryTypeIndex == UINT32_MAX)
            allocate.memoryTypeIndex = memoryType(requirements.memoryTypeBits,
                                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (allocate.memoryTypeIndex == UINT32_MAX ||
            vkAllocateMemory(device, &allocate, nullptr, &bufferMemory) != VK_SUCCESS ||
            vkBindBufferMemory(device, buffer, bufferMemory, 0) != VK_SUCCESS ||
            vkMapMemory(device, bufferMemory, 0, bufferSize, 0,
                        reinterpret_cast<void**>(&mapped)) != VK_SUCCESS)
            return fail("readback memory");

        return true;
    }

    bool init() {
        if (!openLoader() || !createInstance() || !selectDevice() || !createPipeline() ||
            !createImages())
            return false;

        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = kPixelFormat;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.layerCount = 1;
        if (vkCreateImageView(device, &viewInfo, nullptr, &imageView) != VK_SUCCESS)
            return fail("vkCreateImageView");

        VkDescriptorImageInfo descriptorImage{};
        descriptorImage.imageView = imageView;
        descriptorImage.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = descriptorSet;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        write.pImageInfo = &descriptorImage;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = queueFamily;
        if (vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool) != VK_SUCCESS)
            return fail("vkCreateCommandPool");
        VkCommandBufferAllocateInfo allocate{};
        allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate.commandPool = commandPool;
        allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(device, &allocate, &commandBuffer) != VK_SUCCESS)
            return fail("vkAllocateCommandBuffers");
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        return vkCreateFence(device, &fenceInfo, nullptr, &fence) == VK_SUCCESS ||
               fail("vkCreateFence");
    }

    bool render(float seconds) {
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vkBeginCommandBuffer(commandBuffer, &begin) != VK_SUCCESS) return false;

        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.image = image;
        barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.levelCount = 1;
        barrier.subresourceRange.layerCount = 1;
        if (!imageReady) {
            barrier.srcAccessMask = 0;
            barrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                                 0, nullptr, 1, &barrier);
            imageReady = true;
        }
        vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout,
                                0, 1, &descriptorSet, 0, nullptr);
        vkCmdPushConstants(commandBuffer, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
                           0, sizeof(seconds), &seconds);
        vkCmdDispatch(commandBuffer, (width + 7) / 8, (height + 7) / 8, 1);

        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                             1, &barrier);
        VkBufferImageCopy copy{};
        copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.imageSubresource.layerCount = 1;
        copy.imageExtent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
        vkCmdCopyImageToBuffer(commandBuffer, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               buffer, 1, &copy);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &barrier);
        if (vkEndCommandBuffer(commandBuffer) != VK_SUCCESS ||
            vkResetFences(device, 1, &fence) != VK_SUCCESS)
            return false;
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commandBuffer;
        if (vkQueueSubmit(queue, 1, &submit, fence) != VK_SUCCESS ||
            vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
            return false;
        return true;
    }
};

#undef OVERKEY_VK_FUNCTIONS

VulkanIntro::VulkanIntro(std::unique_ptr<State> state) : state_(std::move(state)) {}
VulkanIntro::~VulkanIntro() = default;

std::unique_ptr<VulkanIntro> VulkanIntro::create(int width, int height) {
    // Shader 的座標常數是原生 UHD；其他尺寸一律走 CPU，避免輸出錯誤比例。
    if (width != 3840 || height != 2160) return nullptr;
    auto state = std::make_unique<State>(width, height);
    if (!state->init()) return nullptr;
    return std::unique_ptr<VulkanIntro>(new VulkanIntro(std::move(state)));
}

bool VulkanIntro::render(float seconds) { return state_->render(seconds); }
const unsigned char* VulkanIntro::pixels() const { return state_->mapped; }
std::size_t VulkanIntro::byteSize() const { return state_->bufferSize; }
