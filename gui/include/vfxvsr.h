#ifndef CHIAKI_GUI_VFXVSR_H
#define CHIAKI_GUI_VFXVSR_H

#include <libplacebo/vulkan.h>

#include <memory>

// Optional Video Effects VideoSuperRes path. Like VFG, it shares device-local
// Vulkan buffers with CUDA on the same adapter. No frames pass through the CPU.
// The synchronous completion is deliberate: a failed SDK call cannot leave
// Vulkan waiting for a CUDA semaphore that will never be signalled.
class VfxVsrRunner
{
public:
    static bool runtimeAvailable();

    VfxVsrRunner(pl_vulkan vk, PFN_vkGetDeviceProcAddr get_device_proc);
    ~VfxVsrRunner();
    VfxVsrRunner(const VfxVsrRunner &) = delete;
    VfxVsrRunner &operator=(const VfxVsrRunner &) = delete;

    bool init();
    // Both textures must be RGBA8. Strength is the documented VFX Strength
    // parameter in percent, independent of the selected quality model.
    bool process(pl_tex input, pl_tex output, int quality, int strength);
    float gpuTimeMs() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

#endif // CHIAKI_GUI_VFXVSR_H
