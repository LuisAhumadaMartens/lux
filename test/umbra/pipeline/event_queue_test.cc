#include "umbra/pipeline/event_queue.h"

#include <cstddef>
#include <optional>
#include <variant>
#include <vector>

#include "gtest/gtest.h"
#include "umbra/pipeline/media_events.h"

namespace umbra::pipeline {
namespace {

MediaEvent Event(MediaEventType type) {
  return {.type = type, .state = {}, .detail = std::nullopt, .track_id = {}};
}

TEST(EventQueueTest, NotifiesOnceWhenTheQueueBecomesNonEmpty) {
  EventQueue queue;
  int notifications = 0;
  queue.SetNotifyHook([&notifications] { ++notifications; });
  queue.Push(Event(MediaEventType::kPlay));
  queue.Push(Event(MediaEventType::kPlaying));
  EXPECT_EQ(notifications, 1);
  EXPECT_EQ(queue.Drain().size(), 2);
  queue.Push(Event(MediaEventType::kPause));
  EXPECT_EQ(notifications, 2);
}

TEST(EventQueueTest, WakeNotifiesWithoutQueueingAnEvent) {
  EventQueue queue;
  int notifications = 0;
  queue.SetNotifyHook([&notifications] { ++notifications; });
  queue.Wake();
  queue.Wake();
  EXPECT_EQ(notifications, 2);
  EXPECT_TRUE(queue.empty());
}

TEST(EventQueueTest, WakeIsSilentWhileDeliveryIsPaused) {
  EventQueue queue;
  int notifications = 0;
  queue.SetNotifyHook([&notifications] { ++notifications; });
  queue.SetDeliveryPaused(true);
  queue.Wake();
  queue.SetDeliveryPaused(false);
  EXPECT_EQ(notifications, 0);
}

TEST(EventQueueTest, WakeWithoutAHookIsHarmless) {
  EventQueue queue;
  queue.Wake();
  EXPECT_TRUE(queue.empty());
}

TEST(EventQueueTest, ResumingDeliveryNotifiesAfterAnEarlyPull) {
  EventQueue queue;
  int notifications = 0;
  queue.SetNotifyHook([&notifications] { ++notifications; });
  queue.Push(Event(MediaEventType::kEmptied));
  queue.SetDeliveryPaused(true);
  queue.Push(Event(MediaEventType::kVolumeChange));
  EXPECT_TRUE(queue.Drain().empty());
  EXPECT_EQ(notifications, 1);
  queue.Push(Event(MediaEventType::kLoadStart));
  queue.SetDeliveryPaused(false);
  queue.SetDeliveryPaused(false);
  EXPECT_EQ(notifications, 2);
  const auto events = queue.Drain();
  ASSERT_EQ(events.size(), 3U);
  EXPECT_EQ(std::get<MediaEvent>(events[0]).type, MediaEventType::kEmptied);
  EXPECT_EQ(std::get<MediaEvent>(events[1]).type,
            MediaEventType::kVolumeChange);
  EXPECT_EQ(std::get<MediaEvent>(events[2]).type, MediaEventType::kLoadStart);
}

TEST(EventQueueTest, ResumingDeliveryKeepsAnOutstandingNotification) {
  EventQueue queue;
  int notifications = 0;
  queue.SetNotifyHook([&notifications] { ++notifications; });
  queue.Push(Event(MediaEventType::kEmptied));
  queue.SetDeliveryPaused(true);
  queue.Push(Event(MediaEventType::kLoadStart));
  queue.SetDeliveryPaused(false);
  EXPECT_EQ(notifications, 1);
  EXPECT_EQ(queue.Drain().size(), 2U);
}

TEST(EventQueueTest, PausedPushOntoAnEmptyQueueNotifiesOnResume) {
  EventQueue queue;
  int notifications = 0;
  queue.SetNotifyHook([&notifications] { ++notifications; });
  queue.SetDeliveryPaused(true);
  queue.SetDeliveryPaused(true);
  queue.Push(Event(MediaEventType::kVolumeChange));
  queue.Push(Event(MediaEventType::kLoadStart));
  EXPECT_EQ(notifications, 0);
  EXPECT_FALSE(queue.empty());
  EXPECT_TRUE(queue.HasPending(MediaEventType::kLoadStart));
  queue.SetDeliveryPaused(false);
  EXPECT_EQ(notifications, 1);
  EXPECT_EQ(queue.Drain().size(), 2U);
  queue.Push(Event(MediaEventType::kPlay));
  EXPECT_EQ(notifications, 2);
}

TEST(EventQueueTest, ResumingAnEmptyQueueDoesNotNotify) {
  EventQueue queue;
  int notifications = 0;
  queue.SetNotifyHook([&notifications] { ++notifications; });
  queue.SetDeliveryPaused(true);
  EXPECT_TRUE(queue.Drain().empty());
  queue.Push(Event(MediaEventType::kVolumeChange));
  queue.DropEvents();
  queue.SetDeliveryPaused(false);
  EXPECT_EQ(notifications, 0);
  queue.Push(Event(MediaEventType::kPlay));
  EXPECT_EQ(notifications, 1);
}

TEST(EventQueueTest, APausedQueueKeepsPlayCompletionsWhenEventsAreDropped) {
  EventQueue queue;
  int notifications = 0;
  queue.SetNotifyHook([&notifications] { ++notifications; });
  queue.SetDeliveryPaused(true);
  queue.Push(Event(MediaEventType::kPlay));
  queue.Push(PlayCompletion{
      .callback = nullptr,
      .result = {.code = PlayResultCode::kAbort, .detail = std::nullopt}});
  queue.DropEvents();
  queue.SetDeliveryPaused(false);
  EXPECT_EQ(notifications, 1);
  const auto entries = queue.Drain();
  ASSERT_EQ(entries.size(), 1U);
  EXPECT_TRUE(std::holds_alternative<PlayCompletion>(entries[0]));
}

TEST(EventQueueTest, DrainPreservesOrderAndEmptiesTheQueue) {
  EventQueue queue;
  queue.Push(Event(MediaEventType::kLoadStart));
  queue.Push(Event(MediaEventType::kLoadedMetadata));
  auto drained = queue.Drain();
  ASSERT_EQ(drained.size(), 2);
  EXPECT_EQ(std::get<MediaEvent>(drained[0]).type, MediaEventType::kLoadStart);
  EXPECT_EQ(std::get<MediaEvent>(drained[1]).type,
            MediaEventType::kLoadedMetadata);
  EXPECT_TRUE(queue.empty());
}

TEST(EventQueueTest, DropEventsKeepsPlayCompletions) {
  EventQueue queue;
  queue.Push(Event(MediaEventType::kTimeUpdate));
  queue.Push(PlayCompletion{.callback = {}, .result = {}});
  queue.Push(Event(MediaEventType::kPause));
  queue.DropEvents();
  auto drained = queue.Drain();
  ASSERT_EQ(drained.size(), 1);
  EXPECT_TRUE(std::holds_alternative<PlayCompletion>(drained[0]));
}

TEST(EventQueueTest, HookMayDrainWithoutDeadlock) {
  EventQueue queue;
  size_t drained = 0;
  queue.SetNotifyHook([&] { drained += queue.Drain().size(); });
  queue.Push(Event(MediaEventType::kPlay));
  EXPECT_EQ(drained, 1);
  EXPECT_TRUE(queue.empty());
}

TEST(EventQueueTest, ReportsWhetherAnEventOfATypeIsPending) {
  EventQueue queue;
  EXPECT_FALSE(queue.HasPending(MediaEventType::kTimeUpdate));
  queue.Push(Event(MediaEventType::kPlay));
  queue.Push(PlayCompletion{.callback = {}, .result = {}});
  EXPECT_FALSE(queue.HasPending(MediaEventType::kTimeUpdate));
  queue.Push(Event(MediaEventType::kTimeUpdate));
  EXPECT_TRUE(queue.HasPending(MediaEventType::kTimeUpdate));
  static_cast<void>(queue.Drain());
  EXPECT_FALSE(queue.HasPending(MediaEventType::kTimeUpdate));
}

}
}
