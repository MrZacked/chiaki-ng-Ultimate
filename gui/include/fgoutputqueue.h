#pragma once

#include <utility>
#include <vector>

// These frames borrow textures from FrameGen. Retire their references before
// changing the owner/session, and never resize the owner while they are queued.
template<class Frame>
class FgOutputQueue
{
public:
    enum class PipeStage {
        Idle,
        Taken,        // source mapped; work not started, deferred for resize, or failed
        NeuralRender, // neural rendering begun on the mapped source
        FrameGen,     // frame generation begun on the enhanced source
        Ready,        // completed frames are in ready
    };
    struct Selection {
        Frame frame = {};
        bool override = false;
        bool take = false;
        bool present = false;
        bool reprocess = false;
    };

    std::vector<Frame> pending;
    std::vector<Frame> ready;
    PipeStage stage = PipeStage::Idle;

    void cancelPipeline()
    {
        stage = PipeStage::Idle;
        ready.clear();
    }

    void discard()
    {
        pending.clear();
        cancelPipeline();
        width = height = 0;
    }

    // Called before advancing or selecting any borrowed output, including when
    // a session reset is still waiting to be consumed by the direct-frame map.
    bool prepare(bool stream_active, bool direct_mapping, bool reset_pending)
    {
        if (stream_active && direct_mapping && !reset_pending)
            return false;
        discard();
        return true;
    }

    void recordSize(int w, int h) { width = w; height = h; }
    bool canPipelineAt(int w, int h) const
    {
        return w > 0 && h > 0 && w == width && h == height;
    }

    // Presentation order is generated frames followed by their real frame.
    // While that sequence drains, a taken source may run on D3D12 in parallel.
    Selection select(bool incoming_waiting, bool pipe_allowed, bool pipe_enabled)
    {
        Selection result;
        if (!pending.empty()) {
            if (incoming_waiting && stage == PipeStage::Idle && pipe_allowed && pipe_enabled) {
                result.take = true;
                result.frame = pending.front();
                pending.erase(pending.begin());
            } else if (incoming_waiting && stage == PipeStage::Idle) {
                result.frame = pending.back();
                pending.clear();
            } else {
                result.frame = pending.front();
                pending.erase(pending.begin());
            }
            result.override = true;
        } else if (stage == PipeStage::Ready && !ready.empty()) {
            pending = std::move(ready);
            ready.clear();
            stage = PipeStage::Idle;
            result.frame = pending.front();
            pending.erase(pending.begin());
            result.present = result.override = true;
        } else if (stage != PipeStage::Idle) {
            // A failed pipeline's source goes through the normal path.
            cancelPipeline();
            result.reprocess = true;
        }
        return result;
    }

private:
    int width = 0;
    int height = 0;
};
