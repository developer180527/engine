/* vulkan_smoke — the Vulkan lane's test, before there is a Vulkan backend (WO-058).
 *
 * The backend must be tested from its first commit, and CI runners have no
 * GPU. This program is what the lane runs today: real Vulkan work on whatever
 * driver the loader gives it (Mesa's lavapipe in CI), under the Khronos
 * validation layer, with every validation message counted. When G2 lands, the
 * backend's tests run in the same lane under the same rules.
 *
 *   vulkan_smoke [--validation] [--require-tier-l] [--expect-software]
 *                [--misuse [--expect-report]]
 *
 *   --validation       enable VK_LAYER_KHRONOS_validation (synchronisation
 *                      validation too) and fail if it is not installed
 *   --require-tier-l   fail unless the device offers what the RHI's tier L
 *                      needs of Vulkan (design-axioms.md "Tiers"): 1.3,
 *                      descriptor indexing for bindless, buffer device
 *                      address, timeline semaphores, synchronization2 and
 *                      dynamic rendering
 *   --expect-software  fail unless the device is a CPU implementation, so a
 *                      lane meant for lavapipe cannot quietly run on something
 *                      else (or on nothing)
 *   --misuse           make one deliberate API mistake: a buffer left alive at
 *                      vkDestroyDevice. On its own, the run then fails like
 *                      any run with a validation message (ctest expects that:
 *                      a message is red)
 *   --expect-report    with --misuse: succeed ONLY if validation reported
 *                      that mistake by name (validation is really running).
 *                      Together, the lane's mutation check, on every run
 *
 * The work: two host-visible buffers, a pattern written to one, copied to the
 * other by a command buffer on a queue, waited on with a fence, read back
 * and compared. Exit 0 when it all worked and validation said nothing (or,
 * with --misuse, said something). Any message of warning severity or above
 * counts. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>

static int g_messages = 0;
static int g_vuids = 0;
static int g_expected = 0; /* --misuse: messages about vkDestroyDevice */

static VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                 VkDebugUtilsMessageTypeFlagsEXT types,
                                                 const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    (void)types;
    (void)user;
    if (severity < VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) return VK_FALSE;
    ++g_messages;
    if (data && data->pMessageIdName && strstr(data->pMessageIdName, "VUID-")) ++g_vuids;
    if (data && ((data->pMessageIdName && strstr(data->pMessageIdName, "vkDestroyDevice")) ||
                 (data->pMessage && strstr(data->pMessage, "vkDestroyDevice"))))
        ++g_expected;
    printf("  validation: %s\n", data && data->pMessage ? data->pMessage : "(no message)");
    return VK_FALSE;
}

static int has_layer(const char* name) {
    uint32_t n = 0, i;
    VkLayerProperties* props;
    int found = 0;
    vkEnumerateInstanceLayerProperties(&n, NULL);
    props = (VkLayerProperties*)calloc(n ? n : 1, sizeof *props);
    vkEnumerateInstanceLayerProperties(&n, props);
    for (i = 0; i < n; ++i) found |= strcmp(props[i].layerName, name) == 0;
    free(props);
    return found;
}

static int has_instance_ext(const char* name) {
    uint32_t n = 0, i;
    VkExtensionProperties* props;
    int found = 0;
    vkEnumerateInstanceExtensionProperties(NULL, &n, NULL);
    props = (VkExtensionProperties*)calloc(n ? n : 1, sizeof *props);
    vkEnumerateInstanceExtensionProperties(NULL, &n, props);
    for (i = 0; i < n; ++i) found |= strcmp(props[i].extensionName, name) == 0;
    free(props);
    return found;
}

static int has_device_ext(VkPhysicalDevice pd, const char* name) {
    uint32_t n = 0, i;
    VkExtensionProperties* props;
    int found = 0;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n, NULL);
    props = (VkExtensionProperties*)calloc(n ? n : 1, sizeof *props);
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n, props);
    for (i = 0; i < n; ++i) found |= strcmp(props[i].extensionName, name) == 0;
    free(props);
    return found;
}

static int find_memory(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    uint32_t i;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (i = 0; i < mp.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

typedef struct Buf {
    VkBuffer buffer;
    VkDeviceMemory memory;
} Buf;

static int make_buffer(VkPhysicalDevice pd, VkDevice dev, VkDeviceSize size, VkBufferUsageFlags usage, Buf* out) {
    VkBufferCreateInfo bci;
    VkMemoryRequirements req;
    VkMemoryAllocateInfo mai;
    int type;
    memset(&bci, 0, sizeof bci);
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = size;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(dev, &bci, NULL, &out->buffer) != VK_SUCCESS) return 0;
    vkGetBufferMemoryRequirements(dev, out->buffer, &req);
    type = find_memory(pd, req.memoryTypeBits,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (type < 0) return 0;
    memset(&mai, 0, sizeof mai);
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (uint32_t)type;
    if (vkAllocateMemory(dev, &mai, NULL, &out->memory) != VK_SUCCESS) return 0;
    return vkBindBufferMemory(dev, out->buffer, out->memory, 0) == VK_SUCCESS;
}

static void free_buffer(VkDevice dev, Buf* b) {
    vkDestroyBuffer(dev, b->buffer, NULL);
    vkFreeMemory(dev, b->memory, NULL);
}

#define FAIL(...)                       \
    do {                                \
        printf("  FAIL  " __VA_ARGS__); \
        printf("\n");                   \
        return 1;                       \
    } while (0)

/* What tier L asks of a Vulkan device, each by name so a missing one is
 * reported as itself. */
static int check_tier_l(VkPhysicalDevice pd, uint32_t api) {
    VkPhysicalDeviceVulkan12Features f12;
    VkPhysicalDeviceVulkan13Features f13;
    VkPhysicalDeviceFeatures2 f2;
    int ok = 1;
    if (api < VK_API_VERSION_1_3) {
        printf("  FAIL  tier L needs Vulkan 1.3; the device reports %u.%u\n", VK_API_VERSION_MAJOR(api),
               VK_API_VERSION_MINOR(api));
        return 0;
    }
    memset(&f12, 0, sizeof f12);
    memset(&f13, 0, sizeof f13);
    memset(&f2, 0, sizeof f2);
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f12.pNext = &f13;
    f2.pNext = &f12;
    vkGetPhysicalDeviceFeatures2(pd, &f2);
#define NEED(cond, name)                                       \
    do {                                                       \
        if (cond) printf("  ok    %s\n", name);                \
        else { printf("  FAIL  %s\n", name); ok = 0; }         \
    } while (0)
    NEED(f12.descriptorIndexing, "descriptorIndexing");
    NEED(f12.runtimeDescriptorArray, "runtimeDescriptorArray");
    NEED(f12.descriptorBindingPartiallyBound, "descriptorBindingPartiallyBound");
    NEED(f12.descriptorBindingVariableDescriptorCount, "descriptorBindingVariableDescriptorCount");
    NEED(f12.shaderSampledImageArrayNonUniformIndexing, "shaderSampledImageArrayNonUniformIndexing");
    NEED(f12.descriptorBindingSampledImageUpdateAfterBind, "descriptorBindingSampledImageUpdateAfterBind");
    NEED(f12.bufferDeviceAddress, "bufferDeviceAddress");
    NEED(f12.timelineSemaphore, "timelineSemaphore");
    NEED(f13.synchronization2, "synchronization2");
    NEED(f13.dynamicRendering, "dynamicRendering");
#undef NEED
    return ok;
}

int main(int argc, char** argv) {
    int validation = 0, tier_l = 0, software = 0, misuse = 0, expect_report = 0, i;
    const char* layers[1] = {"VK_LAYER_KHRONOS_validation"};
    const char* inst_exts[2];
    uint32_t n_inst_exts = 0;
    const char* dev_exts[1];
    uint32_t n_dev_exts = 0;
    VkInstance instance;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDevice pd, *pds;
    VkPhysicalDeviceProperties props;
    uint32_t n_pd = 0, n_qf = 0, qf, family = UINT32_MAX;
    VkQueueFamilyProperties* qfs;
    VkDevice dev;
    VkQueue queue;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    Buf src, dst, leak;
    enum { kWords = 4096 };
    const VkDeviceSize size = kWords * sizeof(uint32_t);
    uint32_t* p;
    uint32_t mismatches = 0, w;
    int portability = 0;

    for (i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--validation")) validation = 1;
        else if (!strcmp(argv[i], "--require-tier-l")) tier_l = 1;
        else if (!strcmp(argv[i], "--expect-software")) software = 1;
        else if (!strcmp(argv[i], "--misuse")) misuse = 1;
        else if (!strcmp(argv[i], "--expect-report")) expect_report = 1;
        else {
            printf("vulkan_smoke: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("vulkan_smoke%s%s%s%s%s\n", validation ? " --validation" : "", tier_l ? " --require-tier-l" : "",
           software ? " --expect-software" : "", misuse ? " --misuse" : "", expect_report ? " --expect-report" : "");
    if (expect_report && !(misuse && validation)) FAIL("--expect-report needs --misuse and --validation");

    /* ── The instance, the layer and the messenger ───────────────────────── */
    if (validation && !has_layer(layers[0])) FAIL("%s is not installed", layers[0]);
    if (validation) inst_exts[n_inst_exts++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    /* MoltenVK (a developer's Mac) is a portability implementation; the loader
     * hides it unless asked. lavapipe does not need this. */
    if (has_instance_ext(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        inst_exts[n_inst_exts++] = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
        portability = 1;
    }
    {
        VkApplicationInfo app;
        VkInstanceCreateInfo ici;
        VkDebugUtilsMessengerCreateInfoEXT mci;
        VkValidationFeatureEnableEXT enables[1] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
        VkValidationFeaturesEXT vf;
        memset(&app, 0, sizeof app);
        memset(&ici, 0, sizeof ici);
        memset(&mci, 0, sizeof mci);
        memset(&vf, 0, sizeof vf);
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName = "vulkan_smoke";
        app.apiVersion = VK_API_VERSION_1_3;
        mci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        mci.pfnUserCallback = on_message;
        vf.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
        vf.enabledValidationFeatureCount = 1;
        vf.pEnabledValidationFeatures = enables;
        mci.pNext = &vf; /* messages from vkCreateInstance itself are counted too */
        ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ici.pApplicationInfo = &app;
        ici.enabledExtensionCount = n_inst_exts;
        ici.ppEnabledExtensionNames = inst_exts;
        if (portability) ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        if (validation) {
            ici.enabledLayerCount = 1;
            ici.ppEnabledLayerNames = layers;
            ici.pNext = &mci;
        }
        if (vkCreateInstance(&ici, NULL, &instance) != VK_SUCCESS) FAIL("vkCreateInstance");
        if (validation) {
            PFN_vkCreateDebugUtilsMessengerEXT create =
                (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");
            mci.pNext = NULL;
            if (!create || create(instance, &mci, NULL, &messenger) != VK_SUCCESS) FAIL("the debug messenger");
        }
    }

    /* ── The device ───────────────────────────────────────────────────────── */
    vkEnumeratePhysicalDevices(instance, &n_pd, NULL);
    if (!n_pd) FAIL("no Vulkan device (is a driver installed? lavapipe: mesa-vulkan-drivers)");
    pds = (VkPhysicalDevice*)calloc(n_pd, sizeof *pds);
    vkEnumeratePhysicalDevices(instance, &n_pd, pds);
    pd = pds[0];
    free(pds);
    vkGetPhysicalDeviceProperties(pd, &props);
    printf("  device: %s (%s), Vulkan %u.%u.%u\n", props.deviceName,
           props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? "CPU" : "not CPU", VK_API_VERSION_MAJOR(props.apiVersion),
           VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion));
    if (software && props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU)
        FAIL("--expect-software: %s is not a CPU implementation", props.deviceName);
    if (tier_l && !check_tier_l(pd, props.apiVersion)) FAIL("the device does not offer tier L");

    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n_qf, NULL);
    qfs = (VkQueueFamilyProperties*)calloc(n_qf ? n_qf : 1, sizeof *qfs);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n_qf, qfs);
    for (qf = 0; qf < n_qf && family == UINT32_MAX; ++qf)
        if (qfs[qf].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT)) family = qf;
    free(qfs);
    if (family == UINT32_MAX) FAIL("no queue family can copy");
    if (has_device_ext(pd, "VK_KHR_portability_subset")) dev_exts[n_dev_exts++] = "VK_KHR_portability_subset";
    {
        const float priority = 1.0f;
        VkDeviceQueueCreateInfo qci;
        VkDeviceCreateInfo dci;
        memset(&qci, 0, sizeof qci);
        memset(&dci, 0, sizeof dci);
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = family;
        qci.queueCount = 1;
        qci.pQueuePriorities = &priority;
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = n_dev_exts;
        dci.ppEnabledExtensionNames = dev_exts;
        if (vkCreateDevice(pd, &dci, NULL, &dev) != VK_SUCCESS) FAIL("vkCreateDevice");
    }
    vkGetDeviceQueue(dev, family, 0, &queue);

    /* ── The work: write, copy on the queue, wait, read back ─────────────── */
    if (!make_buffer(pd, dev, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src) ||
        !make_buffer(pd, dev, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst))
        FAIL("host-visible buffers");
    if (misuse && !make_buffer(pd, dev, 256, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &leak)) FAIL("the misuse buffer");
    vkMapMemory(dev, src.memory, 0, size, 0, (void**)&p);
    for (w = 0; w < kWords; ++w) p[w] = w * 2654435761u;
    vkUnmapMemory(dev, src.memory);
    vkMapMemory(dev, dst.memory, 0, size, 0, (void**)&p);
    memset(p, 0, (size_t)size);
    vkUnmapMemory(dev, dst.memory);
    {
        VkCommandPoolCreateInfo pci;
        VkCommandBufferAllocateInfo cai;
        VkCommandBufferBeginInfo bi;
        VkBufferCopy region;
        VkFenceCreateInfo fci;
        VkSubmitInfo si;
        memset(&pci, 0, sizeof pci);
        memset(&cai, 0, sizeof cai);
        memset(&bi, 0, sizeof bi);
        memset(&fci, 0, sizeof fci);
        memset(&si, 0, sizeof si);
        pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pci.queueFamilyIndex = family;
        if (vkCreateCommandPool(dev, &pci, NULL, &pool) != VK_SUCCESS) FAIL("vkCreateCommandPool");
        cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(dev, &cai, &cmd) != VK_SUCCESS) FAIL("vkAllocateCommandBuffers");
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &bi);
        region.srcOffset = 0;
        region.dstOffset = 0;
        region.size = size;
        vkCmdCopyBuffer(cmd, src.buffer, dst.buffer, 1, &region);
        {
            /* The host reads dst after the fence: make the transfer's write
             * visible to it. */
            VkMemoryBarrier mb;
            memset(&mb, 0, sizeof mb);
            mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL,
                                 0, NULL);
        }
        if (vkEndCommandBuffer(cmd) != VK_SUCCESS) FAIL("vkEndCommandBuffer");
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (vkCreateFence(dev, &fci, NULL, &fence) != VK_SUCCESS) FAIL("vkCreateFence");
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        if (vkQueueSubmit(queue, 1, &si, fence) != VK_SUCCESS) FAIL("vkQueueSubmit");
        if (vkWaitForFences(dev, 1, &fence, VK_TRUE, 10ull * 1000 * 1000 * 1000) != VK_SUCCESS)
            FAIL("the copy did not finish in 10 s");
    }
    vkMapMemory(dev, dst.memory, 0, size, 0, (void**)&p);
    for (w = 0; w < kWords; ++w) mismatches += p[w] != w * 2654435761u;
    vkUnmapMemory(dev, dst.memory);
    printf("  %s  the queue copied %u words (%u wrong)\n", mismatches ? "FAIL" : "ok  ", (unsigned)kWords,
           (unsigned)mismatches);

    /* ── Teardown, in order; --misuse leaves one buffer alive ─────────────── */
    vkDestroyFence(dev, fence, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    free_buffer(dev, &src);
    free_buffer(dev, &dst);
    if (misuse) vkFreeMemory(dev, leak.memory, NULL); /* the buffer itself is the mistake */
    vkDestroyDevice(dev, NULL);
    if (messenger) {
        PFN_vkDestroyDebugUtilsMessengerEXT destroy =
            (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT");
        if (destroy) destroy(instance, messenger, NULL);
    }
    vkDestroyInstance(instance, NULL);

    printf("vulkan_smoke: %d validation message(s), %d naming a VUID\n", g_messages, g_vuids);
    if (mismatches) return 1;
    if (expect_report) {
        if (g_expected) {
            printf("vulkan_smoke: the deliberate misuse was reported, as it must be\n");
            return 0;
        }
        printf("  FAIL  the deliberate misuse (a buffer alive at vkDestroyDevice) was NOT reported: "
               "validation is not running\n");
        return 1;
    }
    return g_messages ? 1 : 0;
}
