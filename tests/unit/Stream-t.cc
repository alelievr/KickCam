#include <gtest/gtest.h>

#include <array>
#include <deque>
#include <vector>

#include "common/helpers.h"
#include "kickcam/Stream.h"

using namespace kickcam;

namespace
{
    class ScriptedStream : public Stream
    {
    public:
        void queue(std::span<uint8_t> buffer) override
        {
            queued.push_back(buffer.data());
        }

        result<void> close() override
        {
            return {};
        }

        void add(std::span<uint8_t> buffer, FrameStatus status)
        {
            Frame frame{};
            frame.buffer = buffer;
            frame.status = status;
            script.emplace_back(frame);
        }

        std::deque<result<Frame>> script;
        std::vector<uint8_t*> queued;

    private:
        result<Frame> next_frame(nanoseconds) override
        {
            if (script.empty())
            {
                return make_unexpected(Errc::timeout);
            }
            result<Frame> next = script.front();
            script.pop_front();
            return next;
        }

        Readiness current_readiness() const override
        {
            return {};
        }
    };

    class NewestTest : public testing::Test
    {
    protected:
        std::span<uint8_t> at(std::size_t i)
        {
            return storage[i];
        }

        std::array<std::array<uint8_t, 4>, 4> storage{};
        ScriptedStream stream;
    };
}

TEST_F(NewestTest, ReturnsTheNewestCompleteFrameAndRequeuesTheOthers)
{
    stream.add(at(0), FrameStatus::complete);
    stream.add(at(1), FrameStatus::missing_packets);
    stream.add(at(2), FrameStatus::complete);
    stream.add(at(3), FrameStatus::aborted);
    auto frame = newest(stream, 8);
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->buffer.data(), at(2).data());
    EXPECT_EQ(stream.queued, (std::vector{at(1).data(), at(0).data(), at(3).data()}));

    StreamStatus const status = stream.status();
    EXPECT_EQ(status.frames_complete, 2u);
    EXPECT_EQ(status.frames_missing_packets, 1u);
    EXPECT_EQ(status.frames_aborted, 1u);
}

TEST_F(NewestTest, StopsAtTheFrameLimit)
{
    stream.add(at(0), FrameStatus::complete);
    stream.add(at(1), FrameStatus::complete);
    stream.add(at(2), FrameStatus::complete);
    auto frame = newest(stream, 2);
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->buffer.data(), at(1).data());
    EXPECT_EQ(stream.queued, (std::vector{at(0).data()}));
    EXPECT_EQ(stream.script.size(), 1u);
    EXPECT_EQ(error_of(newest(stream, 0)), Errc::timeout);
}

TEST_F(NewestTest, TimesOutWithoutACompleteFrame)
{
    EXPECT_EQ(error_of(newest(stream, 8)), Errc::timeout);
    stream.add(at(0), FrameStatus::too_large);
    EXPECT_EQ(error_of(newest(stream, 8)), Errc::timeout);
    EXPECT_EQ(stream.queued, (std::vector{at(0).data()}));
}

TEST_F(NewestTest, RequeuesTheFrameHeldOnAnotherError)
{
    stream.add(at(0), FrameStatus::complete);
    stream.script.emplace_back(make_unexpected(Errc::device_lost));
    stream.add(at(1), FrameStatus::complete);
    EXPECT_EQ(error_of(newest(stream, 8)), Errc::device_lost);
    EXPECT_EQ(stream.queued, (std::vector{at(0).data()}));
    EXPECT_EQ(stream.script.size(), 1u);
}

TEST(StreamCheck, PassesWithoutLimitsAndCountsOnlyTheWindow)
{
    StreamStatus const before{.frames_complete = 100, .frames_dropped = 50, .frames_missed = 50};
    StreamStatus const now{.frames_complete = 110, .frames_dropped = 50, .frames_missed = 50};
    EXPECT_TRUE(check(before, now, {}));
    EXPECT_TRUE(check(before, now, {.incomplete = 0.0, .missed = 0.0, .dropped = 0.0, .min_frames = 10}));
}

TEST(StreamCheck, AStalledStreamFailsTheMinimum)
{
    StreamStatus const status{.frames_complete = 3};
    auto checked = check(status, status, {.min_frames = 1});
    ASSERT_FALSE(checked);
    EXPECT_EQ(checked.error(), Errc::out_of_range);
    EXPECT_EQ(checked.error().detail, "0 frames, fewer than 1");
    EXPECT_TRUE(check(status, status, {}));
}

TEST(StreamCheck, NamesTheFirstShareOverItsLimit)
{
    StreamStatus const now{.frames_complete = 6, .frames_missing_packets = 1, .frames_too_large = 1,
                           .frames_aborted = 1, .frames_missed = 1};
    StreamLimits limits{.incomplete = 0.2, .missed = 0.05};
    auto checked = check({}, now, limits);
    ASSERT_FALSE(checked);
    EXPECT_EQ(checked.error().detail, "incomplete frames 3 of 10, over a share of 0.2");

    limits.incomplete = 0.3; // at the limit passes
    checked = check({}, now, limits);
    ASSERT_FALSE(checked);
    EXPECT_EQ(checked.error().detail, "missed frames 1 of 10, over a share of 0.05");

    limits.missed = 0.1;
    EXPECT_TRUE(check({}, now, limits));
    EXPECT_FALSE(check({}, StreamStatus{.frames_complete = 9, .frames_dropped = 1}, {.dropped = 0.0}));
}
