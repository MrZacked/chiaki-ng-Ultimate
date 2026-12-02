// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#define VK_NO_PROTOTYPES
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <vulkan/vulkan.h>
#include <nvsdk_ngx_vk.h>
#include <cstdio>
#include <vector>
#include <string>
#include <cstring>
#include <cstdint>
#include <cwchar>
#include <algorithm>
#include <cmath>
#include <bcrypt.h>
#include <cstdlib>
#include <filesystem>

#define GLOBAL_VK(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties)
#define INSTANCE_VK(X) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkGetPhysicalDeviceMemoryProperties)
#define DEVICE_VK(X) X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkResetCommandBuffer) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCmdPipelineBarrier) X(vkCmdClearColorImage) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults)
#define DECLARE_VK(name) PFN_##name name = nullptr;
GLOBAL_VK(DECLARE_VK)
INSTANCE_VK(DECLARE_VK)
DEVICE_VK(DECLARE_VK)

static bool check(VkResult r, const char *name) { std::printf("%s: %d\n", name, r); std::fflush(stdout); return r == VK_SUCCESS; }
static bool ngx(NVSDK_NGX_Result r, const char *name) { std::printf("%s: 0x%08x\n", name, unsigned(r)); std::fflush(stdout); return !NVSDK_NGX_FAILED(r); }

struct Image { VkImage image = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; unsigned w = 0, h = 0; };
static uint32_t memoryType(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags flags)
{
    VkPhysicalDeviceMemoryProperties mp{}; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & flags) == flags) return i;
    return UINT32_MAX;
}
static bool makeImage(VkPhysicalDevice pd, VkDevice device, Image &i, unsigned w, unsigned h)
{
    i.w = w; i.h = h;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ci.extent = {w, h, 1}; ci.mipLevels = ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!check(vkCreateImage(device, &ci, nullptr, &i.image), "vkCreateImage")) return false;
    VkMemoryRequirements mr{}; vkGetImageMemoryRequirements(device, i.image, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = mr.size; ai.memoryTypeIndex = memoryType(pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX || !check(vkAllocateMemory(device, &ai, nullptr, &i.memory), "vkAllocateMemory image")) return false;
    if (!check(vkBindImageMemory(device, i.image, i.memory, 0), "vkBindImageMemory")) return false;
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = i.image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = ci.format;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; vi.subresourceRange.levelCount = vi.subresourceRange.layerCount = 1;
    return check(vkCreateImageView(device, &vi, nullptr, &i.view), "vkCreateImageView");
}
static NVSDK_NGX_Resource_VK resource(const Image &i, bool write)
{
    NVSDK_NGX_Resource_VK r{}; r.Type = NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW; r.ReadWrite = write;
    auto &v = r.Resource.ImageViewInfo; v.ImageView = i.view; v.Image = i.image; v.Format = VK_FORMAT_R8G8B8A8_UNORM; v.Width = i.w; v.Height = i.h;
    v.SubresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; v.SubresourceRange.levelCount = v.SubresourceRange.layerCount = 1;
    return r;
}
static void barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout oldLayout, VkImageLayout layout, VkAccessFlags src, VkAccessFlags dst)
{
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.srcAccessMask = src; b.dstAccessMask = dst; b.oldLayout = oldLayout; b.newLayout = layout;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = image;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.subresourceRange.levelCount = b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}


static std::string fileSha256(const wchar_t *path)
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return "unavailable";
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD objectBytes = 0, returned = 0;
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0;
    if (ok) ok = BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectBytes), sizeof(objectBytes), &returned, 0) >= 0;
    std::vector<unsigned char> object(objectBytes);
    if (ok) ok = BCryptCreateHash(alg, &hash, object.data(), objectBytes, nullptr, 0, 0) >= 0;
    unsigned char buffer[65536], digest[32];
    DWORD bytes = 0;
    while (ok) {
        if (!ReadFile(file, buffer, sizeof(buffer), &bytes, nullptr)) { ok = false; break; }
        if (!bytes) break;
        ok = BCryptHashData(hash, buffer, bytes, 0) >= 0;
    }
    if (ok) ok = BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0;
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(file);
    if (!ok) return "unavailable";
    char text[65];
    for (unsigned i = 0; i < sizeof(digest); ++i) sprintf_s(text + 2 * i, 3, "%02x", digest[i]);
    return text;
}

struct Options {
    std::wstring input, output;
    unsigned width = 0, height = 0, outWidth = 0, outHeight = 0, quality = 0;
};

static bool parseOptions(int argc, wchar_t **argv, Options &o)
{
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 >= argc) return false;
        const std::wstring key = argv[i];
        if (key == L"--input") o.input = argv[i + 1];
        else if (key == L"--output") o.output = argv[i + 1];
        else {
            wchar_t *end = nullptr;
            const unsigned long value = std::wcstoul(argv[i + 1], &end, 10);
            if (!end || *end) return false;
            if (key == L"--width") o.width = value;
            else if (key == L"--height") o.height = value;
            else if (key == L"--out-width") o.outWidth = value;
            else if (key == L"--out-height") o.outHeight = value;
            else if (key == L"--quality") o.quality = value;
            else return false;
        }
    }
    const bool qualityValid = (o.quality >= 1 && o.quality <= 4) || (o.quality >= 8 && o.quality <= 11) || o.quality == 19 || o.quality == 21 || o.quality == 23;
    return !o.input.empty() && !o.output.empty() && o.input != o.output && qualityValid &&
        o.width && o.height && o.outWidth >= o.width && o.outHeight >= o.height &&
        o.outWidth <= 4096 && o.outHeight <= 4096 && o.outWidth <= 4 * o.width && o.outHeight <= 4 * o.height;
}

static DWORD WINAPI watchdog(void *)
{
    Sleep(60000);
    std::fputs("LAB_TIMEOUT: 60 seconds\n", stderr);
    TerminateProcess(GetCurrentProcess(), 124);
    return 0;
}

static void printModules()
{
    HMODULE modules[1024]; DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return;
    for (unsigned n = 0; n < needed / sizeof(HMODULE) && n < 1024; ++n) {
        wchar_t modulePath[32768] = {};
        GetModuleFileNameW(modules[n], modulePath, 32768);
        if (std::wcsstr(modulePath, L"nvngx") || std::wcsstr(modulePath, L"nvVFX")) {
            std::printf("loaded module: %ls", modulePath);
            DWORD ignored = 0, size = GetFileVersionInfoSizeW(modulePath, &ignored);
            std::vector<unsigned char> data(size);
            if (size && GetFileVersionInfoW(modulePath, 0, size, data.data())) {
                VS_FIXEDFILEINFO *version = nullptr; UINT length = 0;
                if (VerQueryValueW(data.data(), L"\\", reinterpret_cast<void **>(&version), &length) && version && length >= sizeof(*version))
                    std::printf(" version=%u.%u.%u.%u", HIWORD(version->dwFileVersionMS), LOWORD(version->dwFileVersionMS), HIWORD(version->dwFileVersionLS), LOWORD(version->dwFileVersionLS));
            }
            std::printf(" sha256=%s\n", fileSha256(modulePath).c_str());
        }
    }
}

int wmain(int argc, wchar_t **argv)
{
    Options options;
    if (!parseOptions(argc, argv, options)) {
        std::fputs("Usage: vsr-ngx-lab --input RGBA8 --width W --height H --out-width W --out-height H --quality Q --output RGBA8\n", stderr);
        return 64;
    }
    std::error_code pathError;
    if (std::filesystem::equivalent(options.input, options.output, pathError)) {
        std::fputs("Input and output must be different files\n", stderr);
        return 64;
    }
    HANDLE guard = CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr);
    if (!guard) return 65;
    CloseHandle(guard);
    FILE *inputFile = nullptr;
    if (_wfopen_s(&inputFile, options.input.c_str(), L"rb") || !inputFile) return 66;
    const size_t inputBytes = size_t(options.width) * options.height * 4;
    std::vector<unsigned char> inputPixels(inputBytes);
    const size_t readBytes = std::fread(inputPixels.data(), 1, inputBytes, inputFile);
    const int extra = std::fgetc(inputFile);
    std::fclose(inputFile);
    if (readBytes != inputBytes || extra != EOF) {
        std::fputs("Input must contain exactly width*height*4 packed, top-down RGBA8 bytes\n", stderr);
        return 66;
    }
    std::printf("LAB inputSha256=%s qualityParameter=VSR.QualityLevel quality=%u warmup=10 measured=10\n", fileSha256(options.input.c_str()).c_str(), options.quality);
    std::puts("LAB API=NGX_VULKAN feature=Reserved16 colorInterpretation=RGBA8_UNORM no-cached-frame-reuse no-strength-parameter");
    HMODULE loader = LoadLibraryW(L"vulkan-1.dll");
    if (!loader) { std::puts("Vulkan loader unavailable"); return 1; }
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
    if (!gipa) return 1;
#define LOAD_GLOBAL(name) name = reinterpret_cast<PFN_##name>(gipa(VK_NULL_HANDLE, #name)); if (!name) return 1;
    GLOBAL_VK(LOAD_GLOBAL)
    unsigned int ni = 0, nd = 0;
    const char **ie = nullptr, **de = nullptr;
    if (!ngx(NVSDK_NGX_VULKAN_RequiredExtensions(&ni, &ie, &nd, &de), "NGX RequiredExtensions")) return 2;
    for (unsigned i = 0; i < ni; ++i) std::printf("instance extension: %s\n", ie[i]);
    for (unsigned i = 0; i < nd; ++i) std::printf("device extension: %s\n", de[i]);
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Standalone file-input NGX comparison lab";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app; ici.enabledExtensionCount = ni; ici.ppEnabledExtensionNames = ie;
    VkInstance instance = VK_NULL_HANDLE;
    if (!check(vkCreateInstance(&ici, nullptr, &instance), "vkCreateInstance")) return 3;
#define LOAD_INSTANCE(name) name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); if (!name) return 3;
    INSTANCE_VK(LOAD_INSTANCE)
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    double timestampPeriod = 0;
    for (auto d : devices) {
        VkPhysicalDeviceProperties p{};
        vkGetPhysicalDeviceProperties(d, &p);
        std::printf("GPU: %s vendor=0x%x\n", p.deviceName, p.vendorID);
        if (p.vendorID == 0x10de) { pd = d; timestampPeriod = p.limits.timestampPeriod; }
    }
    if (!pd) return 4;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &count, families.data());
    uint32_t qf = 0;
    while (qf < count && !(families[qf].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++qf;
    if (qf == count) return 4;
    uint32_t timestampBits = families[qf].timestampValidBits;
    std::printf("timestampPeriodNs=%g timestampValidBits=%u\n", timestampPeriod, timestampBits);
    if (timestampPeriod <= 0 || timestampBits == 0) return 4;
    float priority = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = qf; qci.queueCount = 1; qci.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2}; f2.pNext = &f12;
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &f2; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = nd; dci.ppEnabledExtensionNames = de;
    VkDevice device = VK_NULL_HANDLE;
    if (!check(vkCreateDevice(pd, &dci, nullptr, &device), "vkCreateDevice")) return 5;
#define LOAD_DEVICE(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); if (!name) return 5;
    DEVICE_VK(LOAD_DEVICE)
    wchar_t path[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) return 6;
    wchar_t *lastSlash = std::wcsrchr(path, wchar_t(92));
    if (!lastSlash) return 6;
    *lastSlash = 0;
    const wchar_t *paths[] = {path};
    NVSDK_NGX_FeatureCommonInfo info{}; info.PathListInfo.Path = paths; info.PathListInfo.Length = 1;
    if (!ngx(NVSDK_NGX_VULKAN_Init_with_ProjectID("5c9a8e0e-3c0b-4c1f-9b55-6b1f6c0a7c21", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", path, instance, pd, device, gipa, vkGetDeviceProcAddr, &info, NVSDK_NGX_Version_API), "NGX Init")) return 6;
    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pci.queueFamilyIndex = qf; pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool = VK_NULL_HANDLE;
    if (!check(vkCreateCommandPool(device, &pci, nullptr, &pool), "vkCreateCommandPool")) return 7;
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (!check(vkAllocateCommandBuffers(device, &ai, &cmd), "vkAllocateCommandBuffers")) return 7;
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer")) return 7;
    NVSDK_NGX_Parameter *params = nullptr;
    NVSDK_NGX_Handle *feature = nullptr;
    if (!ngx(NVSDK_NGX_VULKAN_AllocateParameters(&params), "NGX AllocateParameters")) return 8;
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_CreationNodeMask, 1);
    NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_VisibilityNodeMask, 1);
    if (!ngx(NVSDK_NGX_VULKAN_CreateFeature1(device, cmd, NVSDK_NGX_Feature_Reserved16, params, &feature), "NGX CreateFeature Reserved16")) return 9;
    printModules();
    if (!check(vkEndCommandBuffer(cmd), "creation vkEndCommandBuffer")) return 10;
    VkQueue queue = VK_NULL_HANDLE; vkGetDeviceQueue(device, qf, 0, &queue);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
    if (!check(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit")) return 10;
    if (!check(vkQueueWaitIdle(queue), "vkQueueWaitIdle")) return 10;

    unsigned ow = options.outWidth;
    unsigned oh = options.outHeight;
    Image input, output;
    if (!makeImage(pd, device, input, options.width, options.height) || !makeImage(pd, device, output, ow, oh)) return 11;
    std::printf("input=%ux%u output=%ux%u warmupFrames=10 timedFrames=10\n", input.w, input.h, output.w, output.h);
    VkQueryPoolCreateInfo queryInfo = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO}; queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP; queryInfo.queryCount = 2;
    VkQueryPool queryPool = VK_NULL_HANDLE;
    if (!check(vkCreateQueryPool(device, &queryInfo, nullptr, &queryPool), "vkCreateQueryPool")) return 11;
    VkDeviceSize bytes = VkDeviceSize(output.w) * output.h * 4;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bci.size = bytes; bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    if (!check(vkCreateBuffer(device, &bci, nullptr, &buffer), "vkCreateBuffer")) return 11;
    VkMemoryRequirements mr{}; vkGetBufferMemoryRequirements(device, buffer, &mr);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; mai.allocationSize = mr.size; mai.memoryTypeIndex = memoryType(pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (mai.memoryTypeIndex == UINT32_MAX || !check(vkAllocateMemory(device, &mai, nullptr, &memory), "vkAllocateMemory buffer")) return 11;
    if (!check(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory")) return 11;
    unsigned char *mapped = nullptr;
    if (!check(vkMapMemory(device, memory, 0, bytes, 0, reinterpret_cast<void **>(&mapped)), "vkMapMemory")) return 11;
    std::memcpy(mapped, inputPixels.data(), inputBytes);
    if (!check(vkResetCommandBuffer(cmd, 0), "upload vkResetCommandBuffer") || !check(vkBeginCommandBuffer(cmd, &bi), "upload vkBeginCommandBuffer")) return 11;
    VkBufferMemoryBarrier hostWrite = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER}; hostWrite.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT; hostWrite.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    hostWrite.srcQueueFamilyIndex = hostWrite.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; hostWrite.buffer = buffer; hostWrite.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &hostWrite, 0, nullptr);
    barrier(cmd, input.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferImageCopy copy{}; copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; copy.imageSubresource.layerCount = 1; copy.imageExtent = {input.w, input.h, 1};
    vkCmdCopyBufferToImage(cmd, buffer, input.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    barrier(cmd, input.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
    barrier(cmd, output.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT);
    if (!check(vkEndCommandBuffer(cmd), "upload vkEndCommandBuffer") || !check(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "upload vkQueueSubmit") || !check(vkQueueWaitIdle(queue), "upload vkQueueWaitIdle")) return 11;
    auto in = resource(input, false), out = resource(output, true);
    NVSDK_NGX_Parameter_SetVoidPointer(params, NVSDK_NGX_Parameter_Input1, &in);
    NVSDK_NGX_Parameter_SetVoidPointer(params, NVSDK_NGX_Parameter_Output, &out);
    for (const char *key : {"Rect.X", "Rect.Y", "OutRect.X", "OutRect.Y"}) NVSDK_NGX_Parameter_SetUI(params, key, 0);
    NVSDK_NGX_Parameter_SetUI(params, "Rect.W", input.w); NVSDK_NGX_Parameter_SetUI(params, "Rect.H", input.h);
    NVSDK_NGX_Parameter_SetUI(params, "OutRect.W", output.w); NVSDK_NGX_Parameter_SetUI(params, "OutRect.H", output.h);
    bool all_ok = true;
    const std::vector<unsigned> qualities = {options.quality};
    for (unsigned quality : qualities) {
        NVSDK_NGX_Parameter_SetUI(params, "VSR.QualityLevel", quality);
        std::vector<double> measuredMs;
        for (unsigned frame = 0; frame < 20; ++frame) {
            if (!check(vkResetCommandBuffer(cmd, 0), "evaluation vkResetCommandBuffer") || !check(vkBeginCommandBuffer(cmd, &bi), "evaluation vkBeginCommandBuffer")) return 12;
            barrier(cmd, output.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_WRITE_BIT);
            vkCmdResetQueryPool(cmd, queryPool, 0, 2);
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queryPool, 0);
            auto result = NVSDK_NGX_VULKAN_EvaluateFeature_C(cmd, feature, params, nullptr);
            std::printf("quality=%u frame=%u EvaluateFeature: 0x%08x\n", quality, frame, unsigned(result)); std::fflush(stdout);
            if (NVSDK_NGX_FAILED(result)) { all_ok = false; check(vkEndCommandBuffer(cmd), "failed evaluation vkEndCommandBuffer"); break; }
            vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queryPool, 1);
            if (frame == 19) {
            barrier(cmd, output.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            copy.imageExtent = {output.w, output.h, 1};
            vkCmdCopyImageToBuffer(cmd, output.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
            VkBufferMemoryBarrier hostRead = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER}; hostRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; hostRead.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            hostRead.srcQueueFamilyIndex = hostRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; hostRead.buffer = buffer; hostRead.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hostRead, 0, nullptr);
            barrier(cmd, output.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT);
            }
            if (!check(vkEndCommandBuffer(cmd), "evaluation vkEndCommandBuffer")) return 12;
            if (!check(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "evaluation vkQueueSubmit") || !check(vkQueueWaitIdle(queue), "evaluation vkQueueWaitIdle")) return 12;
            uint64_t queryData[4] = {};
            if (!check(vkGetQueryPoolResults(device, queryPool, 0, 2, sizeof(queryData), queryData, 2 * sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT), "vkGetQueryPoolResults")) return 12;
            if (!queryData[1] || !queryData[3]) { std::puts("Timestamp unavailable"); return 12; }
            uint64_t mask = timestampBits >= 64 ? UINT64_MAX : ((uint64_t(1) << timestampBits) - 1);
            uint64_t ticks = (queryData[2] - queryData[0]) & mask;
            double gpuMs = double(ticks) * timestampPeriod / 1000000.0;
            std::printf("GPU_SAMPLE quality=%u frame=%u warmup=%u ticks=%llu gpuMs=%.6f\n", quality, frame, frame < 10 ? 1 : 0, (unsigned long long)ticks, gpuMs);
            if (frame >= 10) measuredMs.push_back(gpuMs);
            if (frame != 19) continue;
            uint64_t hash = 14695981039346656037ull, sum = 0;
            for (size_t n = 0; n < size_t(bytes); ++n) { hash = (hash ^ mapped[n]) * 1099511628211ull; sum += mapped[n]; }
            std::printf("quality=%u frame=%u outputBytes=%llu sum=%llu fnv1a=%016llx\n", quality, frame, (unsigned long long)bytes, (unsigned long long)sum, (unsigned long long)hash);
            if (frame == 19) {
                FILE *file = nullptr;
                if (_wfopen_s(&file, options.output.c_str(), L"wb") || !file) return 14;
                const size_t written = std::fwrite(mapped, 1, size_t(bytes), file);
                const int closed = std::fclose(file);
                if (written != size_t(bytes) || closed) return 14;
                std::printf("LAB outputSha256=%s\n", fileSha256(options.output.c_str()).c_str());
            }
        }
        if (measuredMs.size() == 10) {
            std::sort(measuredMs.begin(), measuredMs.end());
            double median = (measuredMs[4] + measuredMs[5]) / 2;
            double p95 = measuredMs[size_t(std::ceil(.95 * measuredMs.size())) - 1];
            std::printf("GPU_RESULT quality=%u input=%ux%u output=%ux%u samples=%zu medianMs=%.6f p95Ms=%.6f\n", quality, input.w, input.h, output.w, output.h, measuredMs.size(), median, p95);
        } else all_ok = false;
    }
    vkDestroyQueryPool(device, queryPool, nullptr);
    printModules();
    vkUnmapMemory(device, memory); vkDestroyBuffer(device, buffer, nullptr); vkFreeMemory(device, memory, nullptr);
    for (Image *i : {&input, &output}) { vkDestroyImageView(device, i->view, nullptr); vkDestroyImage(device, i->image, nullptr); vkFreeMemory(device, i->memory, nullptr); }
    NVSDK_NGX_VULKAN_ReleaseFeature(feature);
    NVSDK_NGX_VULKAN_DestroyParameters(params);
    NVSDK_NGX_VULKAN_Shutdown1(device);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyDevice(device, nullptr); vkDestroyInstance(instance, nullptr);
    return all_ok ? 0 : 13;
}
