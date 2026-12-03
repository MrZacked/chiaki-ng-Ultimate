#include "latestframehandoff.h"
#include "repeatcadence.h"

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

int main()
{
    stalledConsumer();
    cancelledAndReplacedSession();
    cadenceBeforeCoalescing();
    producerConsumerRace();
    check(Frame::live == 0, "no frame remains after all tests");
    std::puts("PASS: bounded notification/ownership, newest timing/recovery, close/cancel/session replacement, source cadence/counters, 20000-frame producer/consumer race");
    return 0;
}
