#include <format>
#include <optional>

#include "kickcam/Stream.h"

namespace kickcam
{
    result<Frame> Stream::wait(nanoseconds timeout)
    {
        auto frame = next_frame(timeout);
        if (not frame)
        {
            if (frame.error() == Errc::device_lost)
            {
                lost_ = true;
            }
            return frame;
        }
        switch (frame->status)
        {
            case FrameStatus::complete:        { ++frames_complete_;        break; }
            case FrameStatus::missing_packets: { ++frames_missing_packets_; break; }
            case FrameStatus::too_large:       { ++frames_too_large_;       break; }
            case FrameStatus::aborted:         { ++frames_aborted_;         break; }
        }
        return frame;
    }

    StreamStatus Stream::status() const
    {
        StreamStatus status = current_status();
        status.frames_complete += frames_complete_;
        status.frames_missing_packets += frames_missing_packets_;
        status.frames_too_large += frames_too_large_;
        status.frames_aborted += frames_aborted_;
        return status;
    }

    bool Stream::lost() const
    {
        return lost_;
    }

    StreamStatus Stream::current_status() const
    {
        return {};
    }

    result<void> check(StreamStatus const& before, StreamStatus const& now, StreamLimits const& limits)
    {
        auto incomplete_of = [](StreamStatus const& status)
        {
            return status.frames_missing_packets + status.frames_too_large + status.frames_aborted;
        };
        uint64_t const incomplete = incomplete_of(now) - incomplete_of(before);
        uint64_t const missed = now.frames_missed - before.frames_missed;
        uint64_t const dropped = now.frames_dropped - before.frames_dropped;
        uint64_t const frames = now.frames_complete - before.frames_complete + incomplete + missed + dropped;
        if (frames < limits.min_frames)
        {
            return make_unexpected(Errc::out_of_range, std::format("{} frames, fewer than {}", frames, limits.min_frames));
        }

        struct Share
        {
            char const* name;
            uint64_t count;
            double limit;
        };
        for (Share const& share : {Share{"incomplete", incomplete, limits.incomplete}, Share{"missed", missed, limits.missed},
                                   Share{"dropped", dropped, limits.dropped}})
        {
            if (static_cast<double>(share.count) > share.limit * static_cast<double>(frames))
            {
                return make_unexpected(Errc::out_of_range, std::format("{} frames {} of {}, over a share of {}", share.name,
                                                                       share.count, frames, share.limit));
            }
        }
        return {};
    }

    result<Frame> newest(Stream& stream, std::size_t max_frames)
    {
        std::optional<Frame> held;
        for (std::size_t i = 0; i < max_frames; ++i)
        {
            auto frame = stream.wait(0ns);
            if (not frame and frame.error() == Errc::timeout)
            {
                break;
            }
            if (not frame)
            {
                if (held)
                {
                    stream.queue(held->buffer);
                }
                return frame;
            }
            if (frame->status != FrameStatus::complete)
            {
                stream.queue(frame->buffer);
                continue;
            }
            if (held)
            {
                stream.queue(held->buffer);
            }
            held = *frame;
        }
        if (not held)
        {
            return make_unexpected(Errc::timeout);
        }
        return *held;
    }
}
