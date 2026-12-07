#include "umbra/demux/caption_reorder.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/demux/demuxer.h"

namespace umbra::demux {
namespace {

constexpr penumbra::Rational kBase = penumbra::Rational::Of(1, 90000);

penumbra::Timestamp Ticks(int64_t value) {
  return penumbra::Timestamp{.value = value, .time_base = kBase};
}

TimedMetadataItem Item(int64_t pts, uint8_t tag) {
  TimedMetadataItem item;
  item.stream_id = 1;
  item.time = Ticks(pts);
  item.payload = penumbra::SharedBytes::Copy(std::vector<uint8_t>{tag});
  return item;
}

std::vector<int64_t> Times(const std::vector<TimedMetadataItem>& items) {
  std::vector<int64_t> times;
  times.reserve(items.size());
  for (const TimedMetadataItem& item : items) {
    times.push_back(item.time.value);
  }
  return times;
}

std::vector<uint8_t> Tags(const std::vector<TimedMetadataItem>& items) {
  std::vector<uint8_t> tags;
  tags.reserve(items.size());
  for (const TimedMetadataItem& item : items) {
    tags.push_back(item.payload.span()[0]);
  }
  return tags;
}

std::vector<TimedMetadataItem> One(TimedMetadataItem item) {
  std::vector<TimedMetadataItem> items;
  items.push_back(std::move(item));
  return items;
}

TEST(CaptionReorderQueueTest, ReleasesAtOnceWhenPresentationEqualsDecode) {
  CaptionReorderQueue queue;
  for (int64_t frame = 0; frame < 4; ++frame) {
    const auto released =
        queue.Push(One(Item(frame * 10, 0)), Ticks(frame * 10), false);
    ASSERT_EQ(released.size(), 1U);
    EXPECT_EQ(released[0].time.value, frame * 10);
  }
  EXPECT_EQ(queue.size(), 0U);
}

TEST(CaptionReorderQueueTest, ReordersAnIbbpDecodeOrder) {
  struct Frame {
    int64_t dts;
    int64_t pts;
  };
  const std::vector<Frame> decode_order = {
      {0, 20}, {10, 50}, {20, 30}, {30, 40}, {40, 80}, {50, 60}, {60, 70}};
  CaptionReorderQueue queue;
  std::vector<int64_t> presented;
  for (const Frame& frame : decode_order) {
    for (const TimedMetadataItem& item :
         queue.Push(One(Item(frame.pts, 0)), Ticks(frame.dts), false)) {
      presented.push_back(item.time.value);
    }
  }
  for (const TimedMetadataItem& item : queue.Drain()) {
    presented.push_back(item.time.value);
  }
  EXPECT_EQ(presented, (std::vector<int64_t>{20, 30, 40, 50, 60, 70, 80}));
  EXPECT_EQ(queue.size(), 0U);
}

TEST(CaptionReorderQueueTest, FramesWithoutCaptionsStillAdvanceTheWatermark) {
  CaptionReorderQueue queue;
  EXPECT_TRUE(queue.Push(One(Item(50, 1)), Ticks(10), false).empty());
  EXPECT_EQ(queue.size(), 1U);
  EXPECT_TRUE(queue.Push({}, Ticks(30), false).empty());
  EXPECT_TRUE(queue.Push({}, Ticks(49), false).empty());
  const auto released = queue.Push({}, Ticks(50), false);
  ASSERT_EQ(released.size(), 1U);
  EXPECT_EQ(released[0].time.value, 50);
  EXPECT_EQ(queue.size(), 0U);
}

TEST(CaptionReorderQueueTest, KeepsArrivalOrderForEqualPresentationTimes) {
  CaptionReorderQueue queue;
  std::vector<TimedMetadataItem> items;
  items.push_back(Item(40, 1));
  items.push_back(Item(40, 2));
  items.push_back(Item(40, 3));
  EXPECT_TRUE(queue.Push(std::move(items), Ticks(0), false).empty());
  EXPECT_EQ(Tags(queue.Drain()), (std::vector<uint8_t>{1, 2, 3}));
}

TEST(CaptionReorderQueueTest, SortsAllItemsOfOneSample) {
  CaptionReorderQueue queue;
  std::vector<TimedMetadataItem> items;
  items.push_back(Item(30, 1));
  items.push_back(Item(10, 2));
  items.push_back(Item(20, 3));
  const auto released = queue.Push(std::move(items), Ticks(25), false);
  EXPECT_EQ(Times(released), (std::vector<int64_t>{10, 20}));
  EXPECT_EQ(Tags(released), (std::vector<uint8_t>{2, 3}));
  EXPECT_EQ(queue.size(), 1U);
}

TEST(CaptionReorderQueueTest, ADiscontinuityDrainsEarlierItemsFirst) {
  CaptionReorderQueue queue;
  EXPECT_TRUE(queue.Push(One(Item(900, 1)), Ticks(100), false).empty());
  const auto released = queue.Push(One(Item(5, 2)), Ticks(0), true);
  EXPECT_EQ(Tags(released), (std::vector<uint8_t>{1}));
  EXPECT_EQ(queue.size(), 1U);
  EXPECT_EQ(Tags(queue.Drain()), (std::vector<uint8_t>{2}));
}

TEST(CaptionReorderQueueTest, ClearDropsPendingItems) {
  CaptionReorderQueue queue;
  EXPECT_TRUE(queue.Push(One(Item(900, 1)), Ticks(100), false).empty());
  queue.Clear();
  EXPECT_EQ(queue.size(), 0U);
  EXPECT_TRUE(queue.Drain().empty());
}

TEST(CaptionReorderQueueTest, UnknownDecodeTimeReleasesEverything) {
  CaptionReorderQueue queue;
  EXPECT_TRUE(queue.Push(One(Item(900, 1)), Ticks(100), false).empty());
  const auto released =
      queue.Push(One(Item(800, 2)), penumbra::Timestamp{}, false);
  EXPECT_EQ(Tags(released), (std::vector<uint8_t>{2, 1}));
}

TEST(CaptionReorderQueueTest, UnknownPresentationTimeFallsBackToDecodeTime) {
  CaptionReorderQueue queue;
  TimedMetadataItem item = Item(0, 1);
  item.time = penumbra::Timestamp{};
  const auto released = queue.Push(One(std::move(item)), Ticks(70), false);
  ASSERT_EQ(released.size(), 1U);
  EXPECT_EQ(released[0].time.value, 70);
}

TEST(CaptionReorderQueueTest, TheBacklogIsBounded) {
  CaptionReorderQueue queue;
  std::vector<int64_t> released;
  for (size_t index = 0; index < kMaxPendingCaptionItems * 3; ++index) {
    const int64_t pts = 1'000'000 - static_cast<int64_t>(index);
    for (const TimedMetadataItem& item :
         queue.Push(One(Item(pts, 0)), Ticks(0), false)) {
      released.push_back(item.time.value);
    }
    EXPECT_LE(queue.size(), kMaxPendingCaptionItems);
  }
  EXPECT_EQ(released.size(), kMaxPendingCaptionItems * 2);
}

}
}
