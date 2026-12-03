#include "vfxvsr.h"
#include "vfg.h"
#include "vkguard.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QLoggingCategory>

Q_DECLARE_LOGGING_CATEGORY(chiakiGui)

bool VfxVsrRunner::runtimeAvailable()
{
#ifdef _WIN32
    const QString root = VfgRunner::findRuntime();
    if (root.isEmpty() || !QFileInfo::exists(QDir(root).filePath(QStringLiteral("NVCVImage.dll"))))
        return false;
    QDirIterator it(root, { QStringLiteral("nvVFXVideoSuperRes.dll") }, QDir::Files, QDirIterator::Subdirectories);
    return it.hasNext();
#else
    return false;
#endif
}

#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vulkan/vulkan_win32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <type_traits>

namespace {

// CUDA driver ABI, as in vfg.cpp, so no CUDA toolkit is required to build.
namespace cu {
using Result = int;
using Device = int;
using DevicePtr = unsigned long long;
using Context = struct CUctx_st *;
using Stream = struct CUstream_st *;
using Event = struct CUevent_st *;
using ExternalMemory = struct CUextMemory_st *;
using ExternalSemaphore = struct CUextSemaphore_st *;
struct MemoryHandleDesc {
    int type;
    union { int fd; struct { void *handle; const void *name; } win32; const void *nvSciBufObject; } handle;
    unsigned long long size;
    unsigned flags;
    unsigned reserved[16];
};
struct MemoryBufferDesc { unsigned long long offset, size; unsigned flags; unsigned reserved[16]; };
struct SemaphoreHandleDesc {
    int type;
    union { int fd; struct { void *handle; const void *name; } win32; const void *nvSciSyncObj; } handle;
    unsigned flags;
    unsigned reserved[16];
};
struct SemaphoreSignalParams {
    struct {
        struct { unsigned long long value; } fence;
        union { void *fence; unsigned long long reserved; } nvSciSync;
        struct { unsigned long long key; } keyedMutex;
        unsigned reserved[12];
    } params;
    unsigned flags;
    unsigned reserved[16];
};
struct SemaphoreWaitParams {
    struct {
        struct { unsigned long long value; } fence;
        union { void *fence; unsigned long long reserved; } nvSciSync;
        struct { unsigned long long key; unsigned timeoutMs; } keyedMutex;
        unsigned reserved[10];
    } params;
    unsigned flags;
    unsigned reserved[16];
};
}

using NvCVStatus = int;
using NvVFXHandle = void *;
using NvCVImage = void;
constexpr uint64_t kWaitTimeoutNs = 2000000000ull;
constexpr VkDeviceSize kPitchAlign = 256;

} // namespace

struct VfxVsrRunner::Impl
{
    pl_vulkan vk = nullptr;
    PFN_vkGetDeviceProcAddr get_device_proc = nullptr;
    PFN_vkCreateBuffer vkCreateBuffer = nullptr;
    PFN_vkDestroyBuffer vkDestroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements = nullptr;
    PFN_vkAllocateMemory vkAllocateMemory = nullptr;
    PFN_vkFreeMemory vkFreeMemory = nullptr;
    PFN_vkBindBufferMemory vkBindBufferMemory = nullptr;
    PFN_vkGetMemoryWin32HandleKHR vkGetMemoryWin32HandleKHR = nullptr;
    PFN_vkCmdCopyImageToBuffer vkCmdCopyImageToBuffer = nullptr;
    PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage = nullptr;
    PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier = nullptr;
    PFN_vkGetDeviceQueue vkGetDeviceQueue = nullptr;
    PFN_vkCreateCommandPool vkCreateCommandPool = nullptr;
    PFN_vkDestroyCommandPool vkDestroyCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers = nullptr;
    PFN_vkResetCommandBuffer vkResetCommandBuffer = nullptr;
    PFN_vkBeginCommandBuffer vkBeginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer vkEndCommandBuffer = nullptr;
    PFN_vkQueueSubmit vkQueueSubmit = nullptr;
    PFN_vkWaitSemaphores vkWaitSemaphores = nullptr;
    VkPhysicalDeviceMemoryProperties memory_props = {};
    std::array<unsigned char, VK_LUID_SIZE> luid = {};
    unsigned node_mask = 0;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkSemaphore sem = VK_NULL_HANDLE, sem_in = VK_NULL_HANDLE, sem_out = VK_NULL_HANDLE;
    uint64_t value = 0, submitted_value = 0, in_value = 0, out_value = 0;

    HMODULE cuda_dll = nullptr, cv_dll = nullptr, vfx_dll = nullptr, feature_dll = nullptr;
    cu::Result (__stdcall *cuInit)(unsigned) = nullptr;
    cu::Result (__stdcall *cuDeviceGetCount)(int *) = nullptr;
    cu::Result (__stdcall *cuDeviceGet)(cu::Device *, int) = nullptr;
    cu::Result (__stdcall *cuDeviceGetLuid)(char *, unsigned *, cu::Device) = nullptr;
    cu::Result (__stdcall *cuDevicePrimaryCtxRetain)(cu::Context *, cu::Device) = nullptr;
    cu::Result (__stdcall *cuDevicePrimaryCtxRelease)(cu::Device) = nullptr;
    cu::Result (__stdcall *cuCtxPushCurrent)(cu::Context) = nullptr;
    cu::Result (__stdcall *cuCtxPopCurrent)(cu::Context *) = nullptr;
    cu::Result (__stdcall *cuStreamCreate)(cu::Stream *, unsigned) = nullptr;
    cu::Result (__stdcall *cuStreamDestroy)(cu::Stream) = nullptr;
    cu::Result (__stdcall *cuStreamSynchronize)(cu::Stream) = nullptr;
    cu::Result (__stdcall *cuImportExternalMemory)(cu::ExternalMemory *, const cu::MemoryHandleDesc *) = nullptr;
    cu::Result (__stdcall *cuExternalMemoryGetMappedBuffer)(cu::DevicePtr *, cu::ExternalMemory, const cu::MemoryBufferDesc *) = nullptr;
    cu::Result (__stdcall *cuDestroyExternalMemory)(cu::ExternalMemory) = nullptr;
    cu::Result (__stdcall *cuMemFree)(cu::DevicePtr) = nullptr;
    cu::Result (__stdcall *cuImportExternalSemaphore)(cu::ExternalSemaphore *, const cu::SemaphoreHandleDesc *) = nullptr;
    cu::Result (__stdcall *cuDestroyExternalSemaphore)(cu::ExternalSemaphore) = nullptr;
    cu::Result (__stdcall *cuWaitExternalSemaphoresAsync)(const cu::ExternalSemaphore *, const cu::SemaphoreWaitParams *, unsigned, cu::Stream) = nullptr;
    cu::Result (__stdcall *cuSignalExternalSemaphoresAsync)(const cu::ExternalSemaphore *, const cu::SemaphoreSignalParams *, unsigned, cu::Stream) = nullptr;
    cu::Result (__stdcall *cuEventCreate)(cu::Event *, unsigned) = nullptr;
    cu::Result (__stdcall *cuEventDestroy)(cu::Event) = nullptr;
    cu::Result (__stdcall *cuEventRecord)(cu::Event, cu::Stream) = nullptr;
    cu::Result (__stdcall *cuEventElapsedTime)(float *, cu::Event, cu::Event) = nullptr;
    cu::Result (__stdcall *cuGetErrorName)(cu::Result, const char **) = nullptr;
    cu::Device device = 0;
    cu::Context context = nullptr;
    cu::Stream stream = nullptr;
    cu::ExternalSemaphore cuda_sem = nullptr;
    std::array<cu::Event, 2> events = {};

    NvCVStatus (__cdecl *NvVFX_CreateEffect)(const char *, NvVFXHandle *) = nullptr;
    void (__cdecl *NvVFX_DestroyEffect)(NvVFXHandle) = nullptr;
    NvCVStatus (__cdecl *NvVFX_SetU32)(NvVFXHandle, const char *, unsigned) = nullptr;
    NvCVStatus (__cdecl *NvVFX_GetU32)(NvVFXHandle, const char *, unsigned *) = nullptr;
    NvCVStatus (__cdecl *NvVFX_SetF32)(NvVFXHandle, const char *, float) = nullptr;
    NvCVStatus (__cdecl *NvVFX_GetF32)(NvVFXHandle, const char *, float *) = nullptr;
    NvCVStatus (__cdecl *NvVFX_SetImage)(NvVFXHandle, const char *, NvCVImage *) = nullptr;
    NvCVStatus (__cdecl *NvVFX_SetCudaStream)(NvVFXHandle, const char *, cu::Stream) = nullptr;
    NvCVStatus (__cdecl *NvVFX_Load)(NvVFXHandle) = nullptr;
    NvCVStatus (__cdecl *NvVFX_Run)(NvVFXHandle, int) = nullptr;
    NvCVStatus (__cdecl *NvCVImage_Create)(unsigned, unsigned, int, int, unsigned, unsigned, unsigned, NvCVImage **) = nullptr;
    void (__cdecl *NvCVImage_Dealloc)(NvCVImage *) = nullptr;
    void (__cdecl *NvCVImage_Destroy)(NvCVImage *) = nullptr;
    NvCVStatus (__cdecl *NvCVImage_Init)(NvCVImage *, unsigned, unsigned, int, void *, int, int, unsigned, unsigned) = nullptr;
    NvCVStatus (__cdecl *NvCVImage_FromD3DFormat)(int, int *, int *, unsigned char *) = nullptr;
    const char *(__cdecl *NvCV_GetErrorStringFromCode)(NvCVStatus) = nullptr;
    int pixel_format = 0, component_type = 0;
    unsigned char layout = 0;
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        cu::ExternalMemory external = nullptr;
        cu::DevicePtr pointer = 0;
        NvCVImage *image = nullptr;
        int w = 0, h = 0;
        VkDeviceSize pitch = 0;
    } input, output;
    NvVFXHandle effect = nullptr;
    int quality = 0, strength = -1;
    bool dead = false, unsafe = false, context_retained = false;
    std::atomic<float> gpu_ms { 0.0f };

    struct Current {
        Impl &d;
        bool active;
        explicit Current(Impl &d_) : d(d_), active(d.context && d.cuCtxPushCurrent(d.context) == 0) {}
        ~Current() { if (active) { cu::Context popped = nullptr; d.cuCtxPopCurrent(&popped); } }
    };
    bool cuOk(cu::Result r, const char *what);
    bool cvOk(NvCVStatus r, const char *what);
    bool init();
    bool loadVulkan();
    bool loadRuntime(const QString &root);
    bool makeBuffer(Buffer &buf, int w, int h);
    void freeBuffer(Buffer &buf);
    void destroySized();
    bool ensureSize(int w, int h, int out_w, int out_h, int q, int s);
    bool begin();
    bool submit(bool upload, uint64_t wait_value, uint64_t signal_value);
    bool wait(uint64_t wait_value);
    void ownership(bool acquire);
    bool run(uint64_t wait_value, uint64_t signal_value);
    bool process(pl_tex src, pl_tex dst, int q, int s);
};

bool VfxVsrRunner::Impl::cuOk(cu::Result r, const char *what)
{
    if (r == 0) return true;
    const char *name = nullptr;
    if (cuGetErrorName) cuGetErrorName(r, &name);
    qCWarning(chiakiGui) << "[rtx-vsr] VFX:" << what << "failed:" << (name ? name : "?") << r;
    return false;
}

bool VfxVsrRunner::Impl::cvOk(NvCVStatus r, const char *what)
{
    if (r == 0) return true;
    const char *name = NvCV_GetErrorStringFromCode ? NvCV_GetErrorStringFromCode(r) : nullptr;
    qCWarning(chiakiGui) << "[rtx-vsr] VFX:" << what << "failed:" << (name ? name : "?") << r;
    return false;
}

bool VfxVsrRunner::Impl::loadVulkan()
{
#define VFX_VK(name_) \
    name_ = reinterpret_cast<PFN_##name_>(get_device_proc(vk->device, #name_)); \
    if (!name_) { qCWarning(chiakiGui) << "[rtx-vsr] VFX: missing" << #name_; return false; }
    VFX_VK(vkCreateBuffer)
    VFX_VK(vkDestroyBuffer)
    VFX_VK(vkGetBufferMemoryRequirements)
    VFX_VK(vkAllocateMemory)
    VFX_VK(vkFreeMemory)
    VFX_VK(vkBindBufferMemory)
    VFX_VK(vkGetMemoryWin32HandleKHR)
    VFX_VK(vkCmdCopyImageToBuffer)
    VFX_VK(vkCmdCopyBufferToImage)
    VFX_VK(vkCmdPipelineBarrier)
    VFX_VK(vkGetDeviceQueue)
    VFX_VK(vkCreateCommandPool)
    VFX_VK(vkDestroyCommandPool)
    VFX_VK(vkAllocateCommandBuffers)
    VFX_VK(vkResetCommandBuffer)
    VFX_VK(vkBeginCommandBuffer)
    VFX_VK(vkEndCommandBuffer)
    VFX_VK(vkQueueSubmit)
    VFX_VK(vkWaitSemaphores)
#undef VFX_VK
    auto get_memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(vk->get_proc_addr(vk->instance, "vkGetPhysicalDeviceMemoryProperties"));
    auto get_props = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(vk->get_proc_addr(vk->instance, "vkGetPhysicalDeviceProperties2"));
    if (!get_memory || !get_props || !(vk->gpu->export_caps.sync & PL_HANDLE_WIN32) || !(vk->gpu->export_caps.buf & PL_HANDLE_WIN32))
        return false;
    get_memory(vk->phys_device, &memory_props);
    VkPhysicalDeviceIDProperties id = {};
    id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    VkPhysicalDeviceProperties2 props = {};
    props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props.pNext = &id;
    get_props(vk->phys_device, &props);
    // Unlike a first-device fallback, requiring the LUID also makes hybrid-GPU
    // systems safe: CUDA must import memory from exactly this Vulkan adapter.
    if (props.properties.vendorID != 0x10de || !id.deviceLUIDValid)
        return false;
    std::memcpy(luid.data(), id.deviceLUID, luid.size());
    node_mask = id.deviceNodeMask;
    return true;
}

bool VfxVsrRunner::Impl::loadRuntime(const QString &root)
{
    cuda_dll = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!cuda_dll) return false;
    bool ok = true;
    auto bind = [&](HMODULE dll, auto &fn, const char *name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(GetProcAddress(dll, name));
        if (!fn) { qCWarning(chiakiGui) << "[rtx-vsr] VFX: missing runtime function" << name; ok = false; }
    };
#define VFX_CU(name_, symbol_) bind(cuda_dll, name_, symbol_)
    VFX_CU(cuInit, "cuInit");
    VFX_CU(cuDeviceGetCount, "cuDeviceGetCount");
    VFX_CU(cuDeviceGet, "cuDeviceGet");
    VFX_CU(cuDeviceGetLuid, "cuDeviceGetLuid");
    VFX_CU(cuDevicePrimaryCtxRetain, "cuDevicePrimaryCtxRetain");
    VFX_CU(cuDevicePrimaryCtxRelease, "cuDevicePrimaryCtxRelease_v2");
    VFX_CU(cuCtxPushCurrent, "cuCtxPushCurrent_v2");
    VFX_CU(cuCtxPopCurrent, "cuCtxPopCurrent_v2");
    VFX_CU(cuStreamCreate, "cuStreamCreate");
    VFX_CU(cuStreamDestroy, "cuStreamDestroy_v2");
    VFX_CU(cuStreamSynchronize, "cuStreamSynchronize");
    VFX_CU(cuImportExternalMemory, "cuImportExternalMemory");
    VFX_CU(cuExternalMemoryGetMappedBuffer, "cuExternalMemoryGetMappedBuffer");
    VFX_CU(cuDestroyExternalMemory, "cuDestroyExternalMemory");
    VFX_CU(cuMemFree, "cuMemFree_v2");
    VFX_CU(cuImportExternalSemaphore, "cuImportExternalSemaphore");
    VFX_CU(cuDestroyExternalSemaphore, "cuDestroyExternalSemaphore");
    VFX_CU(cuWaitExternalSemaphoresAsync, "cuWaitExternalSemaphoresAsync");
    VFX_CU(cuSignalExternalSemaphoresAsync, "cuSignalExternalSemaphoresAsync");
    VFX_CU(cuEventCreate, "cuEventCreate");
    VFX_CU(cuEventDestroy, "cuEventDestroy_v2");
    VFX_CU(cuEventRecord, "cuEventRecord");
    VFX_CU(cuEventElapsedTime, "cuEventElapsedTime");
    VFX_CU(cuGetErrorName, "cuGetErrorName");
#undef VFX_CU
    if (!ok || !cuOk(cuInit(0), "cuInit")) return false;
    int count = 0;
    if (!cuOk(cuDeviceGetCount(&count), "cuDeviceGetCount")) return false;
    bool matched = false;
    for (int i = 0; i < count; i++) {
        cu::Device candidate = 0;
        char candidate_luid[VK_LUID_SIZE] = {};
        unsigned candidate_node_mask = 0;
        if (cuDeviceGet(&candidate, i) == 0 && cuDeviceGetLuid(candidate_luid, &candidate_node_mask, candidate) == 0
                && std::memcmp(candidate_luid, luid.data(), luid.size()) == 0 && candidate_node_mask == node_mask) {
            device = candidate; matched = true; break;
        }
    }
    if (!matched) { qCWarning(chiakiGui) << "[rtx-vsr] VFX: no CUDA device matches the Vulkan LUID"; return false; }
    QDirIterator it(root, { QStringLiteral("nvVFXVideoSuperRes.dll") }, QDir::Files, QDirIterator::Subdirectories);
    if (!it.hasNext()) return false;
    const QString feature_path = QDir::toNativeSeparators(it.next());
    const QString feature = QDir::toNativeSeparators(QFileInfo(feature_path).absolutePath());
    // Match the existing VFG runtime discovery and feature lookup convention.
    if (qEnvironmentVariableIsEmpty("NV_VIDEO_EFFECTS_PATH")) qputenv("NV_VIDEO_EFFECTS_PATH", root.toUtf8());
    AddDllDirectory(reinterpret_cast<const wchar_t *>(root.utf16()));
    AddDllDirectory(reinterpret_cast<const wchar_t *>(feature.utf16()));
    constexpr DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
    const QString cv_path = QDir::toNativeSeparators(QDir(root).filePath(QStringLiteral("NVCVImage.dll")));
    const QString vfx_path = QDir::toNativeSeparators(QDir(root).filePath(QStringLiteral("NVVideoEffects.dll")));
    cv_dll = LoadLibraryExW(reinterpret_cast<const wchar_t *>(cv_path.utf16()), nullptr, flags);
    vfx_dll = LoadLibraryExW(reinterpret_cast<const wchar_t *>(vfx_path.utf16()), nullptr, flags);
    if (!cv_dll || !vfx_dll) return false;
    // The SDK may use legacy LoadLibrary internally. Preload this feature and
    // its adjacent nvngxruntime.dll explicitly, without changing the process's
    // default DLL search policy or relying on a developer SDK in PATH.
    feature_dll = LoadLibraryExW(reinterpret_cast<const wchar_t *>(feature_path.utf16()), nullptr, flags);
    if (!feature_dll) {
        qCWarning(chiakiGui) << "[rtx-vsr] VFX: could not load" << feature_path << "Windows error" << GetLastError();
        return false;
    }
#define VFX_API(name_) bind(vfx_dll, name_, #name_)
    VFX_API(NvVFX_CreateEffect); VFX_API(NvVFX_DestroyEffect);
    VFX_API(NvVFX_SetU32); VFX_API(NvVFX_GetU32);
    VFX_API(NvVFX_SetF32); VFX_API(NvVFX_GetF32);
    VFX_API(NvVFX_SetImage); VFX_API(NvVFX_SetCudaStream);
    VFX_API(NvVFX_Load); VFX_API(NvVFX_Run);
#undef VFX_API
#define VFX_IMAGE(name_) bind(cv_dll, name_, #name_)
    VFX_IMAGE(NvCVImage_Create); VFX_IMAGE(NvCVImage_Dealloc); VFX_IMAGE(NvCVImage_Destroy);
    VFX_IMAGE(NvCVImage_Init); VFX_IMAGE(NvCVImage_FromD3DFormat); VFX_IMAGE(NvCV_GetErrorStringFromCode);
#undef VFX_IMAGE
    return ok && cvOk(NvCVImage_FromD3DFormat(28 /* RGBA8 UNORM */, &pixel_format, &component_type, &layout), "RGBA8 format");
}

bool VfxVsrRunner::Impl::makeBuffer(Buffer &buf, int w, int h)
{
    buf.w = w; buf.h = h;
    buf.pitch = (static_cast<VkDeviceSize>(w) * 4 + kPitchAlign - 1) / kPitchAlign * kPitchAlign;
    const VkDeviceSize size = buf.pitch * h;
    VkExternalMemoryBufferCreateInfo external = {};
    external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    VkBufferCreateInfo create = {};
    create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    create.pNext = &external;
    create.size = size;
    create.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk->device, &create, nullptr, &buf.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements reqs = {};
    vkGetBufferMemoryRequirements(vk->device, buf.buffer, &reqs);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < memory_props.memoryTypeCount; i++) {
        if ((reqs.memoryTypeBits & (1u << i)) && (memory_props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) { type = i; break; }
    }
    if (type == UINT32_MAX) return false;
    VkMemoryDedicatedAllocateInfo dedicated = {};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.buffer = buf.buffer;
    VkExportMemoryAllocateInfo export_info = {};
    export_info.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
    export_info.pNext = &dedicated;
    export_info.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    VkMemoryAllocateInfo alloc = {};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.pNext = &export_info;
    alloc.allocationSize = reqs.size;
    alloc.memoryTypeIndex = type;
    if (vkAllocateMemory(vk->device, &alloc, nullptr, &buf.memory) != VK_SUCCESS || vkBindBufferMemory(vk->device, buf.buffer, buf.memory, 0) != VK_SUCCESS) return false;
    VkMemoryGetWin32HandleInfoKHR handle_info = {};
    handle_info.sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
    handle_info.memory = buf.memory;
    handle_info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    HANDLE handle = nullptr;
    if (vkGetMemoryWin32HandleKHR(vk->device, &handle_info, &handle) != VK_SUCCESS || !handle) return false;
    cu::MemoryHandleDesc desc = {};
    desc.type = 2; // CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32
    desc.handle.win32.handle = handle;
    desc.size = reqs.size;
    desc.flags = 1; // CUDA_EXTERNAL_MEMORY_DEDICATED
    const bool imported = cuOk(cuImportExternalMemory(&buf.external, &desc), "cuImportExternalMemory");
    CloseHandle(handle);
    if (!imported) return false;
    cu::MemoryBufferDesc map = {};
    map.size = size;
    if (!cuOk(cuExternalMemoryGetMappedBuffer(&buf.pointer, buf.external, &map), "cuExternalMemoryGetMappedBuffer")) return false;
    if (!cvOk(NvCVImage_Create(1, 1, pixel_format, component_type, layout, 0, 1, &buf.image), "NvCVImage_Create")) return false;
    NvCVImage_Dealloc(buf.image);
    return cvOk(NvCVImage_Init(buf.image, w, h, static_cast<int>(buf.pitch), reinterpret_cast<void *>(buf.pointer), pixel_format, component_type, layout, 1 /* NVCV_GPU */), "NvCVImage_Init");
}

void VfxVsrRunner::Impl::freeBuffer(Buffer &buf)
{
    if (buf.image) NvCVImage_Destroy(buf.image);
    if (buf.pointer) cuMemFree(buf.pointer);
    if (buf.external) cuDestroyExternalMemory(buf.external);
    if (buf.buffer) vkDestroyBuffer(vk->device, buf.buffer, nullptr);
    if (buf.memory) vkFreeMemory(vk->device, buf.memory, nullptr);
    buf = Buffer();
}

void VfxVsrRunner::Impl::destroySized()
{
    if (effect) NvVFX_DestroyEffect(effect);
    effect = nullptr;
    freeBuffer(input); freeBuffer(output);
    quality = 0; strength = -1;
}

bool VfxVsrRunner::Impl::ensureSize(int w, int h, int out_w, int out_h, int q, int s)
{
    if (effect && input.w == w && input.h == h && output.w == out_w && output.h == out_h && quality == q && strength == s) return true;
    destroySized();
    if (!makeBuffer(input, w, h) || !makeBuffer(output, out_w, out_h)
            || !cvOk(NvVFX_CreateEffect("VideoSuperRes", &effect), "CreateEffect VideoSuperRes")
            || !cvOk(NvVFX_SetCudaStream(effect, "CudaStream", stream), "SetCudaStream")
            || !cvOk(NvVFX_SetU32(effect, "QualityLevel", q), "QualityLevel")
            || !cvOk(NvVFX_SetF32(effect, "Strength", s / 100.0f), "Strength")
            || !cvOk(NvVFX_SetU32(effect, "ImageEncodingMode", 0), "ImageEncodingMode")
            || !cvOk(NvVFX_SetImage(effect, "SrcImage0", input.image), "SrcImage0")
            || !cvOk(NvVFX_SetImage(effect, "DstImage0", output.image), "DstImage0")
            || !cvOk(NvVFX_Load(effect), "Load VideoSuperRes")) return false;
    float effective = -1.0f;
    unsigned effective_quality = 0;
    if (!cvOk(NvVFX_GetF32(effect, "Strength", &effective), "Get Strength")
            || !cvOk(NvVFX_GetU32(effect, "QualityLevel", &effective_quality), "Get QualityLevel")
            || std::abs(effective - s / 100.0f) > 0.0001f || effective_quality != static_cast<unsigned>(q)) return false;
    quality = q; strength = s;
    qCInfo(chiakiGui) << "[rtx-vsr] VFX VideoSuperRes:" << w << "x" << h << "->" << out_w << "x" << out_h << "quality" << q << "strength" << s;
    return true;
}

bool VfxVsrRunner::Impl::begin()
{
    VkCommandBufferBeginInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    return vkResetCommandBuffer(cmd, 0) == VK_SUCCESS && vkBeginCommandBuffer(cmd, &info) == VK_SUCCESS;
}

bool VfxVsrRunner::Impl::submit(bool upload, uint64_t wait_value, uint64_t signal_value)
{
    if (vkEndCommandBuffer(cmd) != VK_SUCCESS) return false;
    const VkSemaphore waits[] = { upload ? sem_in : sem, sem_out };
    const uint64_t values[] = { upload ? in_value : wait_value, out_value };
    const VkPipelineStageFlags stages[] = { VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT };
    VkTimelineSemaphoreSubmitInfo timeline = {};
    timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    timeline.waitSemaphoreValueCount = upload ? 2 : 1;
    timeline.pWaitSemaphoreValues = values;
    timeline.signalSemaphoreValueCount = 1;
    timeline.pSignalSemaphoreValues = &signal_value;
    VkSubmitInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    info.pNext = &timeline;
    info.waitSemaphoreCount = timeline.waitSemaphoreValueCount;
    info.pWaitSemaphores = waits;
    info.pWaitDstStageMask = stages;
    info.commandBufferCount = 1;
    info.pCommandBuffers = &cmd;
    info.signalSemaphoreCount = 1;
    info.pSignalSemaphores = &sem;
    vk->lock_queue(vk, vk->queue_graphics.index, 0);
    const auto result = vkQueueSubmit(queue, 1, &info, VK_NULL_HANDLE);
    vk->unlock_queue(vk, vk->queue_graphics.index, 0);
    if (result != VK_SUCCESS) return false;
    value = submitted_value = signal_value;
    return true;
}

bool VfxVsrRunner::Impl::wait(uint64_t wait_value)
{
    if (!wait_value) return true;
    VkSemaphoreWaitInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    info.semaphoreCount = 1;
    info.pSemaphores = &sem;
    info.pValues = &wait_value;
    return vkWaitSemaphores(vk->device, &info, kWaitTimeoutNs) == VK_SUCCESS;
}

void VfxVsrRunner::Impl::ownership(bool acquire)
{
    std::array<VkBufferMemoryBarrier, 2> barriers = {};
    for (size_t i = 0; i < barriers.size(); i++) {
        auto &barrier = barriers[i];
        barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_EXTERNAL : vk->queue_graphics.index;
        barrier.dstQueueFamilyIndex = acquire ? vk->queue_graphics.index : VK_QUEUE_FAMILY_EXTERNAL;
        barrier.srcAccessMask = acquire ? 0 : (i ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT);
        barrier.dstAccessMask = acquire ? (i ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT) : 0;
        barrier.buffer = i ? output.buffer : input.buffer;
        barrier.size = VK_WHOLE_SIZE;
    }
    vkCmdPipelineBarrier(cmd, acquire ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
                        acquire ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                        0, 0, nullptr, static_cast<uint32_t>(barriers.size()), barriers.data(), 0, nullptr);
}

bool VfxVsrRunner::Impl::run(uint64_t wait_value, uint64_t signal_value)
{
    cu::SemaphoreWaitParams wait_params = {};
    wait_params.params.fence.value = wait_value;
    if (!cuOk(cuWaitExternalSemaphoresAsync(&cuda_sem, &wait_params, 1, stream), "cuWaitExternalSemaphoresAsync")) return false;
    bool ok = cuOk(cuEventRecord(events[0], stream), "cuEventRecord begin")
        && cvOk(NvVFX_Run(effect, 1), "Run VideoSuperRes")
        && cuOk(cuEventRecord(events[1], stream), "cuEventRecord end");
    cu::SemaphoreSignalParams signal = {};
    signal.params.fence.value = signal_value;
    ok = cuOk(cuSignalExternalSemaphoresAsync(&cuda_sem, &signal, 1, stream), "cuSignalExternalSemaphoresAsync") && ok;
    // No Vulkan wait is submitted until this succeeds. An SDK error therefore
    // cannot strand libplacebo behind an unsignalled CUDA timeline value.
    if (!cuOk(cuStreamSynchronize(stream), "cuStreamSynchronize")) { unsafe = true; return false; }
    if (!ok) return false;
    float ms = 0.0f;
    if (cuOk(cuEventElapsedTime(&ms, events[0], events[1]), "cuEventElapsedTime")) {
        const float previous = gpu_ms.load();
        gpu_ms.store(previous > 0.0f ? previous * 0.9f + ms * 0.1f : ms);
    }
    value = signal_value;
    return true;
}

bool VfxVsrRunner::Impl::process(pl_tex src, pl_tex dst, int q, int s)
{
    Current current(*this);
    if (!current.active) return false;
    unsigned long code = 0;
    if (!guardedCall([&]() { return ensureSize(src->params.w, src->params.h, dst->params.w, dst->params.h, q, s); }, &code)) {
        unsafe = unsafe || code != 0;
        return false;
    }
    VkFormat in_format = VK_FORMAT_UNDEFINED, out_format = VK_FORMAT_UNDEFINED;
    const VkImage in_image = pl_vulkan_unwrap(vk->gpu, src, &in_format, nullptr);
    const VkImage out_image = pl_vulkan_unwrap(vk->gpu, dst, &out_format, nullptr);
    if (!in_image || !out_image || in_format != VK_FORMAT_R8G8B8A8_UNORM || out_format != in_format) return false;
    pl_vulkan_hold_params hold = {};
    hold.tex = src; hold.layout = VK_IMAGE_LAYOUT_GENERAL; hold.qf = VK_QUEUE_FAMILY_IGNORED;
    hold.semaphore = { sem_in, in_value + 1 };
    if (!pl_vulkan_hold_ex(vk->gpu, &hold)) return false;
    in_value++;
    auto release = [&](pl_tex tex, VkSemaphore semaphore, uint64_t done) {
        pl_vulkan_release_params info = {};
        info.tex = tex; info.layout = VK_IMAGE_LAYOUT_GENERAL; info.qf = VK_QUEUE_FAMILY_IGNORED;
        info.semaphore = { semaphore, done };
        pl_vulkan_release_ex(vk->gpu, &info);
    };
    hold.tex = dst; hold.semaphore = { sem_out, out_value + 1 };
    if (!pl_vulkan_hold_ex(vk->gpu, &hold)) { release(src, sem_in, in_value); return false; }
    out_value++;
    uint64_t image_done = 0;
    bool ok = begin();
    if (ok) {
        VkBufferImageCopy region = {};
        region.bufferRowLength = static_cast<uint32_t>(input.pitch / 4);
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageExtent = { static_cast<uint32_t>(input.w), static_cast<uint32_t>(input.h), 1 };
        vkCmdCopyImageToBuffer(cmd, in_image, VK_IMAGE_LAYOUT_GENERAL, input.buffer, 1, &region);
        ownership(false);
        ok = submit(true, 0, value + 1);
        if (ok) { image_done = value; ok = wait(value); }
    }
    if (ok) {
        ok = guardedCall([&]() { return run(value, value + 1); }, &code);
        unsafe = unsafe || code != 0;
    }
    if (ok) {
        ok = begin();
        if (ok) {
            ownership(true);
            VkBufferImageCopy region = {};
            region.bufferRowLength = static_cast<uint32_t>(output.pitch / 4);
            region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.imageSubresource.layerCount = 1;
            region.imageExtent = { static_cast<uint32_t>(output.w), static_cast<uint32_t>(output.h), 1 };
            vkCmdCopyBufferToImage(cmd, output.buffer, out_image, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
            ok = submit(false, value, value + 1);
            if (ok) { image_done = value; ok = wait(value); }
        }
    }
    // On an error only submitted Vulkan work may refer to these textures.
    // CUDA refers exclusively to our private shared buffers, never the images.
    release(src, image_done ? sem : sem_in, image_done ? image_done : in_value);
    release(dst, image_done ? sem : sem_out, image_done ? image_done : out_value);
    return ok;
}

VfxVsrRunner::VfxVsrRunner(pl_vulkan vk, PFN_vkGetDeviceProcAddr get_device_proc)
    : impl(std::make_unique<Impl>())
{
    impl->vk = vk; impl->get_device_proc = get_device_proc;
}

VfxVsrRunner::~VfxVsrRunner()
{
    Impl &d = *impl;
    // A crashed CUDA context or an unfinished Vulkan submission must retain its
    // allocations until device/process teardown. Never free in-use memory.
    if (d.unsafe || (d.submitted_value && !d.wait(d.submitted_value))) return;
    {
        Impl::Current current(d);
        if (d.context && !current.active) return;
        unsigned long code = 0;
        const bool clean = guardedCall([&]() {
            if (d.stream && !d.cuOk(d.cuStreamSynchronize(d.stream), "shutdown cuStreamSynchronize")) return false;
            d.destroySized();
            for (auto event : d.events) if (event) d.cuEventDestroy(event);
            if (d.cuda_sem) d.cuDestroyExternalSemaphore(d.cuda_sem);
            if (d.stream) d.cuStreamDestroy(d.stream);
            return true;
        }, &code);
        if (!clean || code) return;
    }
    if (d.context_retained) d.cuDevicePrimaryCtxRelease(d.device);
    if (d.pool) d.vkDestroyCommandPool(d.vk->device, d.pool, nullptr);
    pl_vulkan_sem_destroy(d.vk->gpu, &d.sem);
    pl_vulkan_sem_destroy(d.vk->gpu, &d.sem_in);
    pl_vulkan_sem_destroy(d.vk->gpu, &d.sem_out);
    // As in VFG, keep the runtime DLLs loaded for the rest of the process.
}

bool VfxVsrRunner::Impl::init()
{
    Impl &d = *this;
    // Preserve legacy-stream dependencies, as in the validated SDK probe.
    // With VFX1.3 a nonblocking stream returned the previous picture even
    // after cuStreamSynchronize, including a black first picture on resize.
    if (!d.cuOk(d.cuStreamCreate(&d.stream, 0), "cuStreamCreate")) return false;
    for (auto &event : d.events) if (!d.cuOk(d.cuEventCreate(&event, 0), "cuEventCreate")) return false;
    union pl_handle handle = {};
    pl_vulkan_sem_params params = {};
    params.type = VK_SEMAPHORE_TYPE_TIMELINE;
    params.export_handle = PL_HANDLE_WIN32; params.out_handle = &handle;
    d.sem = pl_vulkan_sem_create(d.vk->gpu, &params);
    if (!d.sem || !handle.handle) return false;
    cu::SemaphoreHandleDesc desc = {};
    desc.type = 10; // CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_TIMELINE_SEMAPHORE_WIN32
    desc.handle.win32.handle = handle.handle;
    const bool imported = d.cuOk(d.cuImportExternalSemaphore(&d.cuda_sem, &desc), "cuImportExternalSemaphore");
    CloseHandle(handle.handle);
    if (!imported) return false;
    params = {};
    params.type = VK_SEMAPHORE_TYPE_TIMELINE;
    d.sem_in = pl_vulkan_sem_create(d.vk->gpu, &params); d.sem_out = pl_vulkan_sem_create(d.vk->gpu, &params);
    if (!d.sem_in || !d.sem_out) return false;
    d.vkGetDeviceQueue(d.vk->device, d.vk->queue_graphics.index, 0, &d.queue);
    VkCommandPoolCreateInfo pool = {};
    pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = d.vk->queue_graphics.index;
    if (!d.queue || d.vkCreateCommandPool(d.vk->device, &pool, nullptr, &d.pool) != VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo alloc = {};
    alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = d.pool; alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; alloc.commandBufferCount = 1;
    return d.vkAllocateCommandBuffers(d.vk->device, &alloc, &d.cmd) == VK_SUCCESS;
}

bool VfxVsrRunner::init()
{
    Impl &d = *impl;
    unsigned long code = 0;
    bool ok = guardedCall([&]() {
        const QString root = VfgRunner::findRuntime();
        if (root.isEmpty() || !d.loadVulkan() || !d.loadRuntime(root)
                || !d.cuOk(d.cuDevicePrimaryCtxRetain(&d.context, d.device), "cuDevicePrimaryCtxRetain")) return false;
        d.context_retained = true;
        return true;
    }, &code);
    if (!ok) { d.dead = true; d.unsafe = code != 0; return false; }
    // /EHsc does not unwind C++ destructors across a caught SEH exception.
    // Keep this scope outside the guard so a failed native initialization still
    // pops the render thread's CUDA context before NGX fallback resumes.
    Impl::Current current(d);
    if (!current.active) { d.dead = true; return false; }
    ok = guardedCall([&]() { return d.init(); }, &code);
    d.dead = !ok;
    d.unsafe = code != 0;
    return ok && !code;
}

bool VfxVsrRunner::process(pl_tex input, pl_tex output, int quality, int strength)
{
    Impl &d = *impl;
    if (d.dead || !input || !output || !((quality >= 1 && quality <= 4) || quality == 19) || strength < 0 || strength > 100) return false;
    const bool ok = d.process(input, output, quality, strength);
    if (!ok) {
        d.dead = true;
        qCWarning(chiakiGui) << "[rtx-vsr] VFX strength unavailable until chiaki-ng restarts, reverting to NGX at 100%";
    }
    return ok;
}

float VfxVsrRunner::gpuTimeMs() const { return impl->gpu_ms.load(); }

#else

struct VfxVsrRunner::Impl {};
VfxVsrRunner::VfxVsrRunner(pl_vulkan, PFN_vkGetDeviceProcAddr) {}
VfxVsrRunner::~VfxVsrRunner() = default;
bool VfxVsrRunner::init() { return false; }
bool VfxVsrRunner::process(pl_tex, pl_tex, int, int) { return false; }
float VfxVsrRunner::gpuTimeMs() const { return 0.0f; }

#endif // _WIN32
