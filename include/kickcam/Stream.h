#ifndef KICKCAM_STREAM_H
#define KICKCAM_STREAM_H

#include <cstddef>
#include <cstdint>
#include <span>

#include "kickcam/Error.h"
#include "kickcam/Frame.h"
#include "kickcam/Readiness.h"
#include "kickcam/duration.h"

namespace kickcam
{
    enum class CaptureMode
    {
        zero_copy, // the driver or transfers write frames into the caller's buffers
        copy,      // each frame is copied into the caller's buffer from a driver mapping or received packets
    };

    // The most buffers every backend holds queued at once: GigE Vision takes more.
    constexpr std::size_t MAX_QUEUED_BUFFERS = 32;

    // Counters are cumulative since the stream opened. A field the backend does not have stays 0.
    struct StreamStatus
    {
        CaptureMode capture_mode{CaptureMode::zero_copy};
        uint16_t packet_size{0};       // GVSP packet size in use, with IP and UDP headers
        int receive_buffer{0};         // the socket receive buffer granted: Linux caps it at net.core.rmem_max
        uint64_t frames_complete{0};
        uint64_t frames_missing_packets{0}; // also frames the backend discarded half-received
        uint64_t frames_too_large{0};
        uint64_t frames_aborted{0};
        uint64_t frames_dropped{0}; // received by the backend without a queued buffer
        uint64_t frames_missed{0};  // skipped in the device's frame numbering: never received
    };

    // The caller owns the buffers. The device must outlive the stream. When ready, drain with wait(0ns) up to a frame
    // limit. Remaining frames keep the stream ready.
    class Stream
    {
    public:
        virtual ~Stream() = default;

        // Keep the buffer alive until wait() returns it or the stream releases it. Queuing more than MAX_QUEUED_BUFFERS
        // at once asserts, except on GigE Vision. Zero-copy V4L2 drivers may need it aligned: a FrameBuffer is. A V4L2
        // stream whose driver refuses the first buffer switches to copy.
        virtual void queue(std::span<uint8_t> buffer) = 0;

        // Returns frames in device order or Errc::timeout if none arrived by the deadline. After the deadline,
        // processes only frames already received. Even wait(0ns) may run due control transfers up to the backend's
        // documented limit. Returns Errc::timeout at once when no frame can arrive yet: stopped, or before a timed
        // step that readiness() schedules.
        result<Frame> wait(nanoseconds timeout);

        virtual result<void> close() = 0;

        StreamStatus status() const;

        // A wait() returned Errc::device_lost.
        bool lost() const;

        friend Readiness readiness(Stream const& stream);

    private:
        virtual result<Frame> next_frame(nanoseconds timeout) = 0;
        // Counts only the frames the backend never returns: status() adds the frames wait() returned.
        virtual StreamStatus current_status() const;
        virtual Readiness current_readiness() const = 0;

        uint64_t frames_complete_{0};
        uint64_t frames_missing_packets_{0};
        uint64_t frames_too_large_{0};
        uint64_t frames_aborted_{0};
        bool lost_{false};
    };

    // Shares of all frames in the window: complete, incomplete, dropped and missed. 1 sets no limit.
    struct StreamLimits
    {
        double incomplete{1.0};
        double missed{1.0};
        double dropped{1.0};
        uint64_t min_frames{0}; // fewer frames in the window fails: a stalled stream
    };

    // Compares two snapshots of one stream. Errc::out_of_range names the first limit exceeded, min_frames first. A
    // counter the backend does not fill stays 0 and passes.
    result<void> check(StreamStatus const& before, StreamStatus const& now, StreamLimits const& limits);

    // Drains up to max_frames with wait(0ns): returns the newest complete frame and requeues the others, or
    // Errc::timeout when none is complete. On another error, requeues the frame it held and returns the error. Each
    // wait(0ns) may run due control transfers. Errc::timeout alone does not tell an empty stream from a failing one:
    // judge with check().
    result<Frame> newest(Stream& stream, std::size_t max_frames);
}

#endif
