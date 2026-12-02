// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#define NOMINMAX
#include <windows.h>
#include <psapi.h>
// This older public header exports unused C++ NvCVImage convenience methods.
// We bind only its C functions dynamically; suppress export decoration here so
// unused convenience methods do not introduce static import-library dependencies.
#pragma push_macro("__declspec")
#define __declspec(attribute)
#include <nvVideoEffects.h>
#pragma pop_macro("__declspec")

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <string>
#include <type_traits>
#include <vector>

// CUDA driver ABI types used by the existing production VfgRunner. No toolkit
// installation is required: nvcuda.dll comes from the installed NVIDIA driver.
using CUcontext = struct CUctx_st *;
using CUevent = struct CUevent_st *;
using CUdeviceptr = unsigned long long;
using CUdevice = int;
using CUresult = int;

struct Api
{
    CUresult (__stdcall *cuInit)(unsigned) = nullptr;
    CUresult (__stdcall *cuDeviceGet)(CUdevice *, int) = nullptr;
    CUresult (__stdcall *cuDeviceGetName)(char *, int, CUdevice) = nullptr;
    CUresult (__stdcall *cuDriverGetVersion)(int *) = nullptr;
    CUresult (__stdcall *cuDevicePrimaryCtxRetain)(CUcontext *, CUdevice) = nullptr;
    CUresult (__stdcall *cuDevicePrimaryCtxRelease)(CUdevice) = nullptr;
    CUresult (__stdcall *cuCtxPushCurrent)(CUcontext) = nullptr;
    CUresult (__stdcall *cuCtxPopCurrent)(CUcontext *) = nullptr;
    CUresult (__stdcall *cuMemAlloc)(CUdeviceptr *, size_t) = nullptr;
    CUresult (__stdcall *cuMemFree)(CUdeviceptr) = nullptr;
    CUresult (__stdcall *cuMemcpyHtoD)(CUdeviceptr, const void *, size_t) = nullptr;
    CUresult (__stdcall *cuMemcpyDtoH)(void *, CUdeviceptr, size_t) = nullptr;
    CUresult (__stdcall *cuStreamCreate)(CUstream *, unsigned) = nullptr;
    CUresult (__stdcall *cuStreamDestroy)(CUstream) = nullptr;
    CUresult (__stdcall *cuStreamSynchronize)(CUstream) = nullptr;
    CUresult (__stdcall *cuEventCreate)(CUevent *, unsigned) = nullptr;
    CUresult (__stdcall *cuEventDestroy)(CUevent) = nullptr;
    CUresult (__stdcall *cuEventRecord)(CUevent, CUstream) = nullptr;
    CUresult (__stdcall *cuEventElapsedTime)(float *, CUevent, CUevent) = nullptr;
    CUresult (__stdcall *cuGetErrorName)(CUresult, const char **) = nullptr;

#define VFX_FUNCTIONS(X) X(NvVFX_CreateEffect) X(NvVFX_DestroyEffect) X(NvVFX_GetVersion) \
    X(NvVFX_SetU32) X(NvVFX_SetF32) X(NvVFX_GetU32) X(NvVFX_GetF32) X(NvVFX_SetImage) \
    X(NvVFX_SetCudaStream) X(NvVFX_Load) X(NvVFX_Run)
#define CV_FUNCTIONS(X) X(NvCVImage_Create) X(NvCVImage_Dealloc) X(NvCVImage_Init) X(NvCVImage_Destroy) X(NvCV_GetErrorStringFromCode)
#define DECLARE(name) decltype(&::name) name = nullptr;
    VFX_FUNCTIONS(DECLARE)
    CV_FUNCTIONS(DECLARE)
#undef DECLARE

    bool cudaOk(CUresult value, const char *stage)
    {
        const char *name = "unknown";
        if (cuGetErrorName) cuGetErrorName(value, &name);
        std::printf("CUDA %s: %d (%s)\n", stage, value, name ? name : "unknown");
        std::fflush(stdout);
        return value == 0;
    }
    bool vfxOk(NvCV_Status value, const char *stage)
    {
        const char *name = NvCV_GetErrorStringFromCode ? NvCV_GetErrorStringFromCode(value) : nullptr;
        std::printf("VFX %s: %d (%s)\n", stage, int(value), name ? name : "unknown");
        std::fflush(stdout);
        return value == NVCV_SUCCESS;
    }
    template <class T> bool bind(HMODULE library, T &fn, const char *name)
    {
        fn = reinterpret_cast<T>(GetProcAddress(library, name));
        if (!fn) std::printf("Missing API: %s error=%lu\n", name, GetLastError());
        return fn != nullptr;
    }
    bool load(const std::filesystem::path &runtime)
    {
        HMODULE cuda = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!cuda) return false;
#define CUDA_BIND(name, entry) if (!bind(cuda, name, entry)) return false;
        CUDA_BIND(cuInit, "cuInit")
        CUDA_BIND(cuDeviceGet, "cuDeviceGet")
        CUDA_BIND(cuDeviceGetName, "cuDeviceGetName")
        CUDA_BIND(cuDriverGetVersion, "cuDriverGetVersion")
        CUDA_BIND(cuDevicePrimaryCtxRetain, "cuDevicePrimaryCtxRetain")
        CUDA_BIND(cuDevicePrimaryCtxRelease, "cuDevicePrimaryCtxRelease_v2")
        CUDA_BIND(cuCtxPushCurrent, "cuCtxPushCurrent_v2")
        CUDA_BIND(cuCtxPopCurrent, "cuCtxPopCurrent_v2")
        CUDA_BIND(cuMemAlloc, "cuMemAlloc_v2")
        CUDA_BIND(cuMemFree, "cuMemFree_v2")
        CUDA_BIND(cuMemcpyHtoD, "cuMemcpyHtoD_v2")
        CUDA_BIND(cuMemcpyDtoH, "cuMemcpyDtoH_v2")
        CUDA_BIND(cuStreamCreate, "cuStreamCreate")
        CUDA_BIND(cuStreamDestroy, "cuStreamDestroy_v2")
        CUDA_BIND(cuStreamSynchronize, "cuStreamSynchronize")
        CUDA_BIND(cuEventCreate, "cuEventCreate")
        CUDA_BIND(cuEventDestroy, "cuEventDestroy_v2")
        CUDA_BIND(cuEventRecord, "cuEventRecord")
        CUDA_BIND(cuEventElapsedTime, "cuEventElapsedTime")
        CUDA_BIND(cuGetErrorName, "cuGetErrorName")
#undef CUDA_BIND
        // Both settings affect this standalone process only.
        SetEnvironmentVariableW(L"NV_VIDEO_EFFECTS_PATH", runtime.c_str());
        SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_USER_DIRS);
        if (!AddDllDirectory(runtime.c_str())) return false;
        const DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
        HMODULE cv = LoadLibraryExW((runtime / L"NVCVImage.dll").c_str(), nullptr, flags);
        HMODULE vfx = LoadLibraryExW((runtime / L"NVVideoEffects.dll").c_str(), nullptr, flags);
        if (!cv || !vfx) { std::printf("Runtime load failed: %lu\n", GetLastError()); return false; }
#define VFX_BIND(name) if (!bind(vfx, name, #name)) return false;
        VFX_FUNCTIONS(VFX_BIND)
#undef VFX_BIND
#define CV_BIND(name) if (!bind(cv, name, #name)) return false;
        CV_FUNCTIONS(CV_BIND)
#undef CV_BIND
        return true;
    }
};

void printModules()
{
    HMODULE modules[1024]; DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return;
    for (unsigned i = 0; i < needed / sizeof(HMODULE) && i < 1024; i++) {
        wchar_t path[32768] = {};
        GetModuleFileNameW(modules[i], path, 32768);
        if (!std::wcsstr(path, L"nvngx") && !std::wcsstr(path, L"nvVFX") && !std::wcsstr(path, L"NVVideoEffects") && !std::wcsstr(path, L"NVCVImage")) continue;
        std::printf("LOADED %ls", path);
        DWORD unused = 0, size = GetFileVersionInfoSizeW(path, &unused);
        std::vector<unsigned char> data(size);
        if (size && GetFileVersionInfoW(path, 0, size, data.data())) {
            VS_FIXEDFILEINFO *v = nullptr; UINT length = 0;
            if (VerQueryValueW(data.data(), L"\\", reinterpret_cast<void **>(&v), &length) && v && length >= sizeof(*v))
                std::printf(" version=%u.%u.%u.%u", HIWORD(v->dwFileVersionMS), LOWORD(v->dwFileVersionMS), HIWORD(v->dwFileVersionLS), LOWORD(v->dwFileVersionLS));
        }
        std::puts("");
    }
}

static int usage()
{
    std::fputs("Usage: vfx-strength-probe --runtime DIR --input RGBA8 --output RGBA8 "
               "[--quality 1..4|19 --strength 0..1 --width W --height H --out-width W --out-height H --warmup N --frames N --sequence N]\n", stderr);
    return 64;
}

static DWORD WINAPI watchdog(void *)
{
    Sleep(60000);
    std::fputs("Probe timed out after 60 seconds\n", stderr);
    TerminateProcess(GetCurrentProcess(), 124);
    return 0;
}

int wmain(int argc, wchar_t **argv)
{
    unsigned quality = 4, width = 640, height = 360, outWidth = 1280, outHeight = 720, warmup = 3, frames = 10, sequence = 0;
    float strength = 1;
    std::filesystem::path input, output, runtime;
    for (int i = 1; i < argc; i++) {
        if (i + 1 >= argc) return usage();
        const std::wstring key = argv[i++]; const wchar_t *value = argv[i];
        if (key == L"--input") input = value;
        else if (key == L"--output") output = value;
        else if (key == L"--runtime") runtime = value;
        else {
            wchar_t *end = nullptr;
            if (key == L"--strength") {
                strength = float(std::wcstod(value, &end));
            } else {
                if (*value == L'-') return usage();
                const unsigned parsed = unsigned(std::wcstoul(value, &end, 10));
                if (key == L"--quality") quality = parsed;
                else if (key == L"--width") width = parsed;
                else if (key == L"--height") height = parsed;
                else if (key == L"--out-width") outWidth = parsed;
                else if (key == L"--out-height") outHeight = parsed;
                else if (key == L"--warmup") warmup = parsed;
                else if (key == L"--frames") frames = parsed;
                else if (key == L"--sequence") sequence = parsed;
                else return usage();
            }
            if (end == value || !end || *end) return usage();
        }
    }
    if (input.empty() || output.empty() || runtime.empty() ||
        !((quality >= 1 && quality <= 4) || quality == 19) || !std::isfinite(strength) || strength < 0 || strength > 1 ||
        width < 1 || height < 1 || outWidth < width || outHeight < height || width > 4096 || height > 4096 ||
        outWidth > 8192 || outHeight > 8192 || frames < 1 || frames > 1000 || warmup > 100 || sequence > 1000) return usage();
    if (sequence) {
        if (sequence <= warmup) return usage();
        frames = sequence - warmup;
    }
    std::error_code pathError;
    if (std::filesystem::equivalent(input, output, pathError)) return usage();
    std::vector<unsigned char> source(size_t(width) * height * 4), result(size_t(outWidth) * outHeight * 4);
    std::ifstream inputFile(input, std::ios::binary | std::ios::ate);
    if (!inputFile || inputFile.tellg() != std::streamoff(source.size() * (sequence ? sequence : 1))) {
        std::puts("Input must be exact packed RGBA8 frame or sequence size"); return 2;
    }
    inputFile.seekg(0); inputFile.read(reinterpret_cast<char *>(source.data()), source.size()); if (!inputFile) return 2;
    HANDLE guard = CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr);
    if (!guard) return 3;
    CloseHandle(guard);
    Api a;
    if (!a.load(runtime)) return 3;
    if (!a.cudaOk(a.cuInit(0), "cuInit")) return 4;
    CUdevice device = 0; CUcontext context = nullptr; CUstream stream = nullptr;
    if (!a.cudaOk(a.cuDeviceGet(&device, 0), "cuDeviceGet") || !a.cudaOk(a.cuDevicePrimaryCtxRetain(&context, device), "cuDevicePrimaryCtxRetain") || !a.cudaOk(a.cuCtxPushCurrent(context), "cuCtxPushCurrent") || !a.cudaOk(a.cuStreamCreate(&stream, 0), "cuStreamCreate")) return 4;
    char gpu[256] = {}; int driver = 0;
    a.cuDeviceGetName(gpu, sizeof(gpu), device); a.cuDriverGetVersion(&driver);
    unsigned version = 0; if (!a.vfxOk(a.NvVFX_GetVersion(&version), "GetVersion")) return 5;
    std::printf("DEVICE %s cudaDriverApi=%d VfxVersion=%u.%u.%u quality=%u strength=%.8f input=%ux%u output=%ux%u\n", gpu, driver, version >> 24, (version >> 16) & 255, (version >> 8) & 255, quality, strength, width, height, outWidth, outHeight);
    CUdeviceptr src = 0, dst = 0;
    if (!a.cudaOk(a.cuMemAlloc(&src, source.size()), "cuMemAlloc input") || !a.cudaOk(a.cuMemAlloc(&dst, result.size()), "cuMemAlloc output") || !a.cudaOk(a.cuMemcpyHtoD(src, source.data(), source.size()), "cuMemcpyHtoD")) return 5;
    NvCVImage *inImage = nullptr, *outImage = nullptr;
    if (!a.vfxOk(a.NvCVImage_Create(1, 1, NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_CPU, 1, &inImage), "Create input descriptor") || !a.vfxOk(a.NvCVImage_Create(1, 1, NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_CPU, 1, &outImage), "Create output descriptor")) return 5;
    a.NvCVImage_Dealloc(inImage); a.NvCVImage_Dealloc(outImage);
    if (!a.vfxOk(a.NvCVImage_Init(inImage, width, height, width * 4, reinterpret_cast<void *>(src), NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU), "Init input image") || !a.vfxOk(a.NvCVImage_Init(outImage, outWidth, outHeight, outWidth * 4, reinterpret_cast<void *>(dst), NVCV_RGBA, NVCV_U8, NVCV_CHUNKY, NVCV_GPU), "Init output image")) return 5;
    NvVFX_Handle effect = nullptr;
    if (!a.vfxOk(a.NvVFX_CreateEffect("VideoSuperRes", &effect), "CreateEffect VideoSuperRes")) { printModules(); return 6; }
    if (!a.vfxOk(a.NvVFX_SetCudaStream(effect, NVVFX_CUDA_STREAM, stream), "SetCudaStream") || !a.vfxOk(a.NvVFX_SetU32(effect, "QualityLevel", quality), "Set QualityLevel") || !a.vfxOk(a.NvVFX_SetF32(effect, NVVFX_STRENGTH, strength), "Set Strength") || !a.vfxOk(a.NvVFX_SetU32(effect, "ImageEncodingMode", 0), "Set ImageEncodingMode RGB8") || !a.vfxOk(a.NvVFX_SetImage(effect, NVVFX_INPUT_IMAGE_0, inImage), "Set SrcImage0") || !a.vfxOk(a.NvVFX_SetImage(effect, NVVFX_OUTPUT_IMAGE_0, outImage), "Set DstImage0")) return 6;
    float effective = -1; unsigned effectiveQuality = 0;
    const auto getStrength = a.NvVFX_GetF32(effect, NVVFX_STRENGTH, &effective);
    const auto getQuality = a.NvVFX_GetU32(effect, "QualityLevel", &effectiveQuality);
    std::printf("PARAMETERS_BEFORE_LOAD strengthStatus=%d strength=%.8f qualityStatus=%d quality=%u\n", int(getStrength), effective, int(getQuality), effectiveQuality);
    if (!a.vfxOk(a.NvVFX_Load(effect), "Load VideoSuperRes")) { printModules(); return 7; }
    CUevent begin = nullptr, end = nullptr;
    if (!a.cudaOk(a.cuEventCreate(&begin, 0), "cuEventCreate begin") || !a.cudaOk(a.cuEventCreate(&end, 0), "cuEventCreate end")) return 8;
    std::vector<double> gpuTimes, hostTimes;
    std::ofstream sequenceFile;
    if (sequence) {
        sequenceFile.open(output, std::ios::binary);
        if (!sequenceFile) return 9;
    }
    for (unsigned frame = 0; frame < warmup + frames; frame++) {
        // Preserve one effect while processing every picture in order. Initial
        // real pictures warm the effect; only later pictures contribute timings.
        // Transfers are outside the GPU timing interval.
        if (sequence) {
            if (frame > 0) {
                inputFile.read(reinterpret_cast<char *>(source.data()), source.size());
                if (!inputFile) return 2;
            }
            if (!a.cudaOk(a.cuMemcpyHtoD(src, source.data(), source.size()), "cuMemcpyHtoD sequence")) return 5;
        }
        const auto beginStatus = a.cuEventRecord(begin, stream);
        if (beginStatus != 0) { a.cudaOk(beginStatus, "cuEventRecord begin"); return 8; }
        const auto started = std::chrono::steady_clock::now();
        const auto runStatus = a.NvVFX_Run(effect, 1);
        const auto endStatus = a.cuEventRecord(end, stream);
        const auto syncStatus = a.cuStreamSynchronize(stream);
        const double hostMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        if (!a.vfxOk(runStatus, "Run VideoSuperRes") || !a.cudaOk(endStatus, "cuEventRecord end") || !a.cudaOk(syncStatus, "cuStreamSynchronize")) return 8;
        float gpuMs = 0;
        if (!a.cudaOk(a.cuEventElapsedTime(&gpuMs, begin, end), "cuEventElapsedTime")) return 8;
        std::printf("SAMPLE frame=%u warmup=%u gpuMs=%.6f synchronizedHostMs=%.6f\n", frame, frame < warmup, gpuMs, hostMs);
        if (frame >= warmup) { gpuTimes.push_back(gpuMs); hostTimes.push_back(hostMs); }
        if (sequence) {
            if (!a.cudaOk(a.cuMemcpyDtoH(result.data(), dst, result.size()), "cuMemcpyDtoH sequence")) return 9;
            sequenceFile.write(reinterpret_cast<const char *>(result.data()), result.size());
            if (!sequenceFile) return 9;
        }
    }
    if (sequence) {
        sequenceFile.close();
        if (!sequenceFile) return 9;
    } else {
        if (!a.cudaOk(a.cuMemcpyDtoH(result.data(), dst, result.size()), "cuMemcpyDtoH")) return 9;
        std::ofstream file(output, std::ios::binary); file.write(reinterpret_cast<const char *>(result.data()), result.size()); file.close(); if (!file) return 9;
    }
    uint64_t hash = 14695981039346656037ull;
    for (auto b : result) hash = (hash ^ b) * 1099511628211ull;
    effective = -1; effectiveQuality = 0;
    const auto finalStrength = a.NvVFX_GetF32(effect, NVVFX_STRENGTH, &effective);
    const auto finalQuality = a.NvVFX_GetU32(effect, "QualityLevel", &effectiveQuality);
    std::sort(gpuTimes.begin(), gpuTimes.end()); std::sort(hostTimes.begin(), hostTimes.end());
    auto median = [](const std::vector<double> &v) { return v.size() % 2 ? v[v.size() / 2] : (v[v.size() / 2 - 1] + v[v.size() / 2]) / 2; };
    auto p95 = [](const std::vector<double> &v) { return v[size_t(std::ceil(.95 * v.size())) - 1]; };
    std::printf("RESULT quality=%u strength=%.8f effectiveStrengthStatus=%d effectiveStrength=%.8f effectiveQualityStatus=%d effectiveQuality=%u samples=%zu gpuMedianMs=%.6f gpuP95Ms=%.6f hostMedianMs=%.6f hostP95Ms=%.6f outputBytes=%zu fnv1a=%016llx\n", quality, strength, int(finalStrength), effective, int(finalQuality), effectiveQuality, gpuTimes.size(), median(gpuTimes), p95(gpuTimes), median(hostTimes), p95(hostTimes), result.size(), static_cast<unsigned long long>(hash));
    printModules();
    std::printf("SEQUENCE frames=%u outputBytes=%llu warmup=%u timingExcludesTransfers=1\n", sequence,
                static_cast<unsigned long long>(result.size()) * (sequence ? sequence : 1), warmup);
    a.NvVFX_DestroyEffect(effect); a.NvCVImage_Destroy(inImage); a.NvCVImage_Destroy(outImage);
    a.cuEventDestroy(begin); a.cuEventDestroy(end); a.cuMemFree(src); a.cuMemFree(dst); a.cuStreamDestroy(stream);
    CUcontext previous = nullptr; a.cuCtxPopCurrent(&previous); a.cuDevicePrimaryCtxRelease(device);
    return 0;
}
