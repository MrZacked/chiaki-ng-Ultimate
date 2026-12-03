// Standalone Vulkan regression checks for the production generated-frame cleanup.
// No console, stream, frame-generation model or NVIDIA runtime is used.
#include "fgfixup.h"

#include <libplacebo/vulkan.h>
#include <QCoreApplication>
#include <QLoggingCategory>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

Q_LOGGING_CATEGORY(chiakiGui, "chiaki.gui", QtInfoMsg)

namespace {
constexpr int kWidth = 192;
constexpr int kHeight = 96;
using Image = std::vector<uint8_t>;

void logMessage(void *, pl_log_level level, const char *message)
{
    if (level <= PL_LOG_WARN)
        std::fprintf(stderr, "[placebo] %s\n", message);
}

struct Rig
{
    pl_log log = nullptr;
    pl_vulkan vk = nullptr;
    pl_gpu gpu = nullptr;
    pl_tex previous = nullptr, current = nullptr, generated = nullptr, motion = nullptr;

    ~Rig()
    {
        if (gpu) {
            for (pl_tex *tex : { &previous, &current, &generated, &motion })
                pl_tex_destroy(gpu, tex);
        }
        pl_vulkan_destroy(&vk);
        pl_log_destroy(&log);
    }

    bool init()
    {
        pl_log_params log_params = {};
        log_params.log_cb = logMessage;
        log_params.log_level = PL_LOG_WARN;
        log = pl_log_create(PL_API_VER, &log_params);
        vk = pl_vulkan_create(log, nullptr);
        if (!vk)
            return false;
        gpu = vk->gpu;
        for (pl_tex *tex : { &previous, &current, &generated, &motion }) {
            pl_tex_params params = {};
            params.w = kWidth;
            params.h = kHeight;
            params.format = pl_find_named_fmt(gpu, tex == &motion ? "rg16f" : "rgba8");
            params.sampleable = params.storable = params.host_readable = params.host_writable = true;
            if (!params.format || !(*tex = pl_tex_create(gpu, &params)))
                return false;
        }
        return true;
    }

    bool upload(pl_tex tex, const void *data, size_t row_pitch)
    {
        pl_tex_transfer_params params = {};
        params.tex = tex;
        params.ptr = const_cast<void *>(data);
        params.row_pitch = row_pitch;
        return pl_tex_upload(gpu, &params);
    }

    bool read(Image &image)
    {
        image.resize(kWidth * kHeight * 4);
        pl_tex_transfer_params params = {};
        params.tex = generated;
        params.ptr = image.data();
        params.row_pitch = kWidth * 4;
        return pl_tex_download(gpu, &params);
    }
};

Image picture(int dx, int dy)
{
    Image image(kWidth * kHeight * 4);
    for (int y = 0; y < kHeight; y++) {
        for (int x = 0; x < kWidth; x++) {
            const bool object = x >= 64 + dx && x < 128 + dx && y >= 32 + dy && y < 64 + dy;
            const int u = object ? x - dx : x;
            const int v = object ? y - dy : y;
            const int i = (y * kWidth + x) * 4;
            for (int c = 0; c < 3; c++)
                image[i + c] = static_cast<uint8_t>((object ? 100 : 24) +
                    (u * (3 + c * 2) + v * (11 - c * 2)) % (object ? 145 : 53));
            image[i + 3] = 173; // The cleanup must preserve alpha too.
        }
    }
    return image;
}

bool movingEdge(Rig &rig, int dx, int dy, float t, bool have_motion)
{
    const Image prev = picture(0, 0), cur = picture(dx, dy);
    // All translations at these fractions are integral: this is an exact
    // intermediate frame, not the output of another interpolation algorithm.
    const Image expected = picture(static_cast<int>(dx * t), static_cast<int>(dy * t));
    std::vector<float> motion(kWidth * kHeight * 2, 0.0f);
    for (int y = 32 + dy; y < 64 + dy; y++) {
        for (int x = 64 + dx; x < 128 + dx; x++) {
            motion[(y * kWidth + x) * 2] = static_cast<float>(-dx);
            motion[(y * kWidth + x) * 2 + 1] = static_cast<float>(-dy);
        }
    }
    if (!rig.upload(rig.previous, prev.data(), kWidth * 4) ||
        !rig.upload(rig.current, cur.data(), kWidth * 4) ||
        !rig.upload(rig.generated, expected.data(), kWidth * 4) ||
        !rig.upload(rig.motion, motion.data(), kWidth * 2 * sizeof(float)))
        return false;
    FgFixup fixup(rig.log, rig.gpu);
    pl_tex mv = have_motion ? rig.motion : nullptr;
    Image actual;
    if (!fixup.init() || !fixup.before(rig.previous, rig.current, mv) ||
        !fixup.after(rig.previous, rig.current, mv, rig.generated, t, true, true) || !rig.read(actual))
        return false;
    size_t changed = 0;
    for (size_t i = 0; i < actual.size(); i++)
        changed += actual[i] != expected[i];
    std::printf("moving-edge dx=%d dy=%d t=%.2f motion=%d changed_bytes=%llu %s\n",
                dx, dy, t, int(have_motion), static_cast<unsigned long long>(changed), changed ? "FAIL" : "PASS");
    return !changed;
}

bool validMotionDetail(Rig &rig)
{
    Image prev(kWidth * kHeight * 4), cur = prev, expected = prev, smeared = prev;
    // One consistent translating surface. A blue-channel source artifact
    // makes the endpoints disagree; cleanup should still choose the clean
    // current sample, rather than disable all detail correction.
    for (int y = 0; y < kHeight; y++) {
        for (int x = 0; x < kWidth; x++) {
            for (int c = 0; c < 4; c++) {
                const auto value = [y, c](int u) -> uint8_t {
                    return c == 3 ? 173 : static_cast<uint8_t>(35 +
                        ((u + kWidth) * (3 + c * 2) + y * (11 - c * 2)) % 140);
                };
                const int i = (y * kWidth + x) * 4 + c;
                prev[i] = value(x) + (c == 2 ? 40 : 0);
                cur[i] = value(x - 8);
                expected[i] = value(x - 4);
                smeared[i] = expected[i] + (c == 2 ? 16 : 0);
            }
        }
    }
    std::vector<float> motion(kWidth * kHeight * 2, 0.0f);
    for (size_t i = 0; i < motion.size(); i += 2)
        motion[i] = -8.0f;
    if (!rig.upload(rig.previous, prev.data(), kWidth * 4) ||
        !rig.upload(rig.current, cur.data(), kWidth * 4) ||
        !rig.upload(rig.generated, smeared.data(), kWidth * 4) ||
        !rig.upload(rig.motion, motion.data(), kWidth * 2 * sizeof(float)))
        return false;
    FgFixup fixup(rig.log, rig.gpu);
    Image actual;
    if (!fixup.init() || !fixup.before(rig.previous, rig.current, rig.motion) ||
        !fixup.after(rig.previous, rig.current, rig.motion, rig.generated, 0.5f, true, true) || !rig.read(actual))
        return false;
    size_t changed = 0;
    for (int y = 4; y < kHeight - 4; y++)
        for (int x = 16; x < kWidth - 16; x++)
            for (int c = 0; c < 4; c++) {
                const int i = (y * kWidth + x) * 4 + c;
                changed += actual[i] != expected[i];
            }
    std::printf("valid-motion detail correction %s\n", changed ? "FAIL" : "PASS");
    return !changed;
}

bool sceneCut(Rig &rig)
{
    const Image prev = picture(0, 0);
    Image cur = prev;
    for (size_t i = 0; i < cur.size(); i++)
        if (i % 4 != 3)
            cur[i] = 255 - cur[i];
    std::vector<float> motion(kWidth * kHeight * 2, 0.0f);
    if (!rig.upload(rig.previous, prev.data(), kWidth * 4) ||
        !rig.upload(rig.current, cur.data(), kWidth * 4) ||
        !rig.upload(rig.generated, cur.data(), kWidth * 4) ||
        !rig.upload(rig.motion, motion.data(), kWidth * 2 * sizeof(float)))
        return false;
    FgFixup fixup(rig.log, rig.gpu);
    Image actual;
    if (!fixup.init() || !fixup.before(rig.previous, rig.current, rig.motion) ||
        !fixup.after(rig.previous, rig.current, rig.motion, rig.generated, 0.5f, true, true) || !rig.read(actual))
        return false;
    const bool preserved = actual == cur;
    std::printf("scene-cut current output %s\n", preserved ? "PASS" : "FAIL");
    return preserved;
}

bool staticText(Rig &rig)
{
    Image expected(kWidth * kHeight * 4, 255), damaged = expected;
    for (int y = 0; y < kHeight; y++) {
        for (int x = 0; x < kWidth; x++) {
            for (int c = 0; c < 3; c++) {
                expected[(y * kWidth + x) * 4 + c] = ((x ^ y) & 1) ? 240 : 16;
                damaged[(y * kWidth + x) * 4 + c] = 128;
            }
        }
    }
    std::vector<float> motion(kWidth * kHeight * 2, 0.0f);
    if (!rig.upload(rig.previous, expected.data(), kWidth * 4) ||
        !rig.upload(rig.current, expected.data(), kWidth * 4) ||
        !rig.upload(rig.generated, damaged.data(), kWidth * 4) ||
        !rig.upload(rig.motion, motion.data(), kWidth * 2 * sizeof(float)))
        return false;
    FgFixup fixup(rig.log, rig.gpu);
    if (!fixup.init())
        return false;
    for (int i = 0; i < 6; i++)
        if (!fixup.before(rig.previous, rig.current, rig.motion))
            return false;
    Image actual;
    if (!fixup.after(rig.previous, rig.current, rig.motion, rig.generated, 0.5f, true, true) || !rig.read(actual))
        return false;
    const bool repaired = actual == expected;
    // Invalidation must discard the static classification at a new sequence.
    fixup.invalidate();
    if (!rig.upload(rig.generated, damaged.data(), kWidth * 4) ||
        !fixup.before(rig.previous, rig.current, rig.motion) ||
        !fixup.after(rig.previous, rig.current, nullptr, rig.generated, 0.5f, true, true) || !rig.read(actual))
        return false;
    const bool cleared = actual == damaged;
    std::printf("static-text repair=%s invalidate=%s\n", repaired ? "PASS" : "FAIL", cleared ? "PASS" : "FAIL");
    return repaired && cleared;
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    Rig rig;
    if (!rig.init()) {
        std::fprintf(stderr, "A Vulkan compute device with rgba8/rg16f textures is required.\n");
        return 2;
    }
    bool passed = true;
    for (const auto &delta : { std::pair<int, int>{8, 0}, {32, 0}, {-32, 0}, {0, 16}, {16, -16} }) {
        for (float t : {0.25f, 0.5f, 0.75f})
            passed = movingEdge(rig, delta.first, delta.second, t, true) && passed;
    }
    passed = movingEdge(rig, 0, 0, 0.5f, true) && passed;
    passed = movingEdge(rig, 32, 0, 0.5f, false) && passed;
    passed = validMotionDetail(rig) && passed;
    passed = sceneCut(rig) && passed;
    passed = staticText(rig) && passed;
    return passed ? 0 : 1;
}
