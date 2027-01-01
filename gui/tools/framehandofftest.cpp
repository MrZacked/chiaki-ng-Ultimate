#include "latestframehandoff.h"
#include "repeatcadence.h"
#include "fgoutputqueue.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <thread>

static void check(bool condition, const char *message)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

struct Frame
{
    static std::atomic<int> live;
    static std::atomic<int> destroyed;
    int id;
    bool recovered;
    int64_t delivery_us;

    explicit Frame(int id, bool recovered = false)
        : id(id), recovered(recovered), delivery_us(id * 1000LL) { ++live; }
    ~Frame() { --live; ++destroyed; }
};

std::atomic<int> Frame::live{0};
std::atomic<int> Frame::destroyed{0};
using Handoff = LatestFrameHandoff<Frame>;

static Handoff::SubmitResult submit(Handoff &handoff, int id, bool recovered = false)
{
    return handoff.submit(std::make_unique<Frame>(id, recovered), [](Frame &next, const Frame &previous) {
        next.recovered = next.recovered || previous.recovered;
    });
}

static void stalledConsumer()
{
    Handoff handoff;
    int notifications = 0;
    const int destroyed_before = Frame::destroyed;
    std::thread producer([&]() {
        for (int i = 0; i < 120; ++i) {
            const auto result = submit(handoff, i, i == 3);
            if (result == Handoff::SubmitResult::Queued)
                ++notifications;
            else
                check(result == Handoff::SubmitResult::Replaced, "stalled frames replace the pending frame");
        }
    });
    producer.join(); // No consumer while the synthetic GUI is stalled.
    check(notifications == 1, "only one callback queued during GUI stall");
    check(Frame::live == 1 && Frame::destroyed - destroyed_before == 119, "replaced frames released immediately");
    auto newest = handoff.take();
    check(newest && newest->id == 119, "first GUI callback receives newest frame");
    check(newest->recovered, "recovery marker survives coalescing");
    check(newest->delivery_us == 119000, "newest decoder delivery timestamp retained");
    check(!handoff.take(), "notification cannot deliver a frame twice");
    check(submit(handoff, 120) == Handoff::SubmitResult::Queued, "producer rearms after consumption");
    handoff.close();
    check(handoff.isClosed(), "queued producer callbacks can guard a closed session");
    check(!handoff.take(), "close invalidates pending delivery");
    check(submit(handoff, 121) == Handoff::SubmitResult::Closed, "closed handoff rejects and releases incoming frame");
    newest.reset();
    check(Frame::live == 0 && Frame::destroyed - destroyed_before == 122, "every owned frame released exactly once");
}

static void cancelledAndReplacedSession()
{
    auto old_session = std::make_shared<Handoff>();
    check(submit(*old_session, 1) == Handoff::SubmitResult::Queued, "old session queues notification");
    auto cancelled_callback = [old_session]() { return old_session->take(); };
    old_session->close();
    auto new_session = std::make_shared<Handoff>();
    submit(*new_session, 2);
    check(!cancelled_callback(), "old callback cannot consume a replacement session frame");
    auto newest = new_session->take();
    check(newest && newest->id == 2, "replacement session retains its frame");
    newest.reset();
    submit(*new_session, 3);
    new_session.reset(); // Cancellation destroys an unconsumed owned frame.
    check(Frame::live == 0, "cancelled receiver/session does not leak a frame");
}

static void cadenceBeforeCoalescing()
{
    Handoff handoff;
    RepeatCadenceDetector reference, actual;
    int source_frames = 0, lost_frames = 0, coalesced = 0, repeats = 0, notifications = 0;
    for (int i = 0; i < 120; ++i) {
        const size_t packet_size = (i % 2) ? 8000 : 90000;
        const bool expected_repeat = reference.feed(packet_size);
        const bool repeat = actual.feed(packet_size);
        ++source_frames;
        lost_frames += (i % 7 == 0) ? 2 : 0;
        check(repeat == expected_repeat && actual.cadence() == reference.cadence(), "every source frame feeds cadence before any drop");
        if (repeat) { // Existing FG behavior: repeats do not replace a new picture.
            ++repeats;
            continue;
        }
        const auto result = submit(handoff, i);
        if (result == Handoff::SubmitResult::Queued)
            ++notifications;
        else if (result == Handoff::SubmitResult::Replaced)
            ++coalesced;
    }
    check(actual.cadence() == 2 && repeats > 0, "alternating source locks repeated-picture cadence during GUI stall");
    check(source_frames == 120 && lost_frames == 36, "coalescing retains source/loss accounting");
    check(notifications == 1 && coalesced + repeats + 1 == source_frames, "only replaced nonrepeat frames count as coalesced drops");
    auto newest = handoff.take();
    check(newest && newest->id == 118, "FG keeps newest new picture instead of replacing it with a repeat");
    actual.reset();
    check(actual.cadence() == 1 && !actual.feed(8000), "new session resets cadence history");
}

static void cadenceAfterComplexityChange()
{
    RepeatCadenceDetector detector;
    for (int i = 0; i < 24; ++i)
        detector.feed(i % 2 ? 300 : 80000);
    check(detector.cadence() == 2, "paired input establishes half-rate lock");
    for (int i = 0; i < 20; ++i) {
        check(!detector.feed(640) && detector.feed(510), "low-detail pairs retain their phase");
        check(!detector.feed(120) && detector.feed(120), "identical holds retain their phase");
    }
    for (int i = 0; i < 3; ++i)
        check(!detector.feed(540) && detector.feed(610), "isolated ambiguous pairs preserve phase");
    check(!detector.feed(900) && detector.feed(100), "clear contrast interrupts the ambiguous run");
    for (int i = 0; i < 3; ++i)
        check(!detector.feed(530) && detector.feed(600), "fresh evidence needed after clear pair");
    check(!detector.feed(530) && !detector.feed(600) && detector.cadence() == 1,
          "keep the current picture as sustained size contrast disappears");
    for (int i = 0; i < 60; ++i)
        check(!detector.feed(600 + i), "full-rate motion stays unlocked after scene complexity falls");
    for (int i = 0; i < 12; ++i)
        detector.feed(i % 2 ? 100 : 80000);
    check(detector.cadence() == 2, "genuine alternation can lock again");
}

static void producerConsumerRace()
{
    Handoff handoff;
    std::mutex mutex;
    std::condition_variable ready;
    int queued = 0, maximum_queued = 0, delivered = 0, last = -1;
    bool finished = false;
    std::thread producer([&]() {
        for (int i = 0; i < 20000; ++i) {
            if (submit(handoff, i) == Handoff::SubmitResult::Queued) {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    ++queued;
                    if (queued > maximum_queued)
                        maximum_queued = queued;
                }
                ready.notify_one();
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            finished = true;
        }
        ready.notify_one();
    });
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex);
            ready.wait(lock, [&]() { return queued || finished; });
            if (!queued && finished)
                break;
            --queued; // Callback is now running, rather than queued.
        }
        auto newest = handoff.take();
        check(newest && newest->id > last, "concurrent delivery is monotonic and never duplicated");
        last = newest->id;
        ++delivered;
    }
    producer.join();
    handoff.close();
    check(maximum_queued == 1 && last == 19999 && delivered > 0, "threaded handoff has one notification and eventually delivers the newest frame");
    check(Frame::live == 0, "threaded replacement/consumption releases every frame");
}

static void generatedOutputLifetime()
{
    struct Texture { bool alive = true; int session = 1; };
    struct BorrowedFrame { Texture *texture; int id; };
    using Outputs = FgOutputQueue<BorrowedFrame>;
    using Stage = Outputs::PipeStage;
    Texture old_texture, new_texture;
    new_texture.session = 2;
    Outputs outputs;

    // NR activation replaces the FG backend. Retire all borrowed references
    // before destroying that owner, including a completed pipeline's outputs.
    outputs.pending = {{&old_texture, 1}};
    outputs.ready = {{&old_texture, 2}};
    outputs.stage = Stage::Ready;
    outputs.recordSize(1920, 1080);
    outputs.discard();
    old_texture.alive = false;
    auto selected = outputs.select(false, false, true);
    check(!selected.override && outputs.pending.empty() && outputs.ready.empty(), "backend replacement retires every borrowed output before selection");
    check(!outputs.canPipelineAt(1920, 1080), "replacement backend cannot inherit the old allocation dimensions");

    // A reset may be pending while a previous session still has generated
    // frames to show. Those outputs must never delay or bypass the reset.
    for (int boundary = 0; boundary < 3; ++boundary) {
        outputs.pending = {{&old_texture, 3}};
        outputs.ready = {{&old_texture, 4}};
        outputs.stage = Stage::NeuralRender;
        outputs.recordSize(1920, 1080);
        check(outputs.prepare(boundary != 0, boundary != 1, boundary == 2), "stop, mapping change and pending session reset retire outputs");
        selected = outputs.select(true, true, true);
        check(!selected.override && !selected.take && !selected.reprocess && outputs.stage == Stage::Idle,
              "a boundary cannot advance, present or retry the previous session's pipeline");
    }

    outputs.pending = {{&new_texture, 5}, {&new_texture, 6}};
    outputs.recordSize(1920, 1080);
    check(!outputs.prepare(true, true, false), "ordinary playback retains its pending outputs");
    selected = outputs.select(true, true, true);
    check(selected.take && selected.override && selected.frame.id == 5 && selected.frame.texture->alive,
          "ordinary pipeline starts a source while presenting the oldest live output");
    outputs.stage = Stage::Taken;
    check(outputs.canPipelineAt(1920, 1080) && !outputs.canPipelineAt(2560, 1440),
          "a pipeline may reuse its allocation but cannot resize queued textures");
    selected = outputs.select(true, true, true);
    check(selected.override && selected.frame.id == 6 && selected.frame.texture->alive && !selected.take,
          "resize leaves the source Taken while the remaining live output drains");
    selected = outputs.select(true, true, true);
    check(selected.reprocess && !selected.override && outputs.stage == Stage::Idle,
          "after the last old output the taken source resumes the normal resize path");
    new_texture.alive = false; // Reallocation is safe only after that drain.
    outputs.recordSize(2560, 1440);
    check(outputs.canPipelineAt(2560, 1440), "successful normal processing records the replacement allocation");

    Texture current_texture;
    outputs.pending = {{&current_texture, 7}, {&current_texture, 8}};
    selected = outputs.select(true, false, true);
    check(selected.override && selected.frame.id == 8 && outputs.pending.empty(), "unpipelined arrival still keeps the last real frame");
    outputs.ready = {{&current_texture, 9}, {&current_texture, 10}};
    outputs.stage = Stage::Ready;
    selected = outputs.select(false, true, true);
    check(selected.override && selected.present && selected.frame.id == 9 && outputs.pending.size() == 1,
          "completed pipeline keeps generated-before-real presentation order");
    selected = outputs.select(false, true, true);
    check(selected.override && selected.frame.id == 10 && outputs.pending.empty(), "completed pipeline presents its real frame last");
}

int main()
{
    stalledConsumer();
    cancelledAndReplacedSession();
    cadenceBeforeCoalescing();
    cadenceAfterComplexityChange();
    producerConsumerRace();
    generatedOutputLifetime();
    check(Frame::live == 0, "no frame remains after all tests");
    std::puts("PASS: bounded notification/ownership, newest timing/recovery, close/cancel/session replacement, source cadence/counters, 20000-frame producer/consumer race, FG output lifetime/backend/session/resize boundaries");
    return 0;
}
