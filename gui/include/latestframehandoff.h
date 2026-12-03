#pragma once

#include <memory>
#include <mutex>
#include <utility>

// One owned frame and one outstanding notification at the decoder/GUI boundary.
// Frame destruction releases its resources, including when a notification is
// cancelled or an old session is closed before the GUI consumes it.
template<class Frame>
class LatestFrameHandoff
{
public:
    enum class SubmitResult { Closed, Queued, Replaced };

    template<class Merge>
    SubmitResult submit(std::unique_ptr<Frame> frame, Merge merge)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (closed)
            return SubmitResult::Closed;
        if (pending) {
            merge(*frame, *pending);
            pending = std::move(frame);
            return SubmitResult::Replaced;
        }
        pending = std::move(frame);
        return SubmitResult::Queued;
    }

    // The sole queued GUI callback takes the newest frame. A later submission
    // can then queue the next callback, even while this delivery is rendering.
    std::unique_ptr<Frame> take()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return std::move(pending);
    }

    void close()
    {
        std::lock_guard<std::mutex> lock(mutex);
        closed = true;
        pending.reset();
    }

    bool isClosed()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return closed;
    }

private:
    std::mutex mutex;
    std::unique_ptr<Frame> pending;
    bool closed = false;
};
