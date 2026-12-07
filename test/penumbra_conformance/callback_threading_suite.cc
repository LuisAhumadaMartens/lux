#include <chrono>
#include <cstddef>
#include <memory>
#include <thread>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::conformance {

TEST_P(CallbackThreadingConformance, EventsAreDeliveredInsideACallbackScope) {
  LUX_PORT_REQUIRE_GRANTS();
  auto raw = std::make_shared<RecordingReceiver>(Control());
  std::unique_ptr<Player> raw_player;
  PlayerConfig config = DefaultPlayerConfig();
  config.allow_preroll = config.allow_preroll || Has(Capability::kAsyncGrants);
  Run([&] {
    auto result = Harness().UnderTest().CreatePlayer(std::move(config), raw);
    ASSERT_TRUE(result.ok()) << result.status();
    raw_player = std::move(*result);
  });
  if (Has(Capability::kDataRequestHook)) {
    Run([&] {
      EXPECT_TRUE(Harness().RequestData(*raw_player, kVideoTrack, 1).ok());
      EXPECT_TRUE(Harness().RequestData(*raw_player, kAudioTrack, 1).ok());
    });
  } else {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (raw->Events().size() < 2U &&
           std::chrono::steady_clock::now() < deadline) {
      Settle();
      std::this_thread::yield();
    }
  }
  Run([&] {
    EXPECT_TRUE(raw_player->EndOfStream(1, kVideoTrack).ok());
    EXPECT_TRUE(raw_player->Stop().ok());
  });
  EXPECT_GE(raw->Events().size(), Has(Capability::kDataRequestHook) ? 3U : 2U);
  EXPECT_EQ(raw->OutsideCallbackScope(), 0U);
}

TEST_P(CallbackThreadingConformance, NoEventIsDeliveredAfterStop) {
  LUX_PORT_REQUIRE_GRANTS();
  auto raw = std::make_shared<RecordingReceiver>(Control());
  std::unique_ptr<Player> raw_player;
  PlayerConfig config = DefaultPlayerConfig();
  config.allow_preroll = config.allow_preroll || Has(Capability::kAsyncGrants);
  Run([&] {
    auto result = Harness().UnderTest().CreatePlayer(std::move(config), raw);
    ASSERT_TRUE(result.ok()) << result.status();
    raw_player = std::move(*result);
  });
  Settle();
  size_t events_at_stop = 0;
  Run([&] {
    EXPECT_TRUE(raw_player->Stop().ok());
    events_at_stop = raw->Events().size();
  });
  Run([&] {
    EXPECT_FALSE(Harness().RequestData(*raw_player, kVideoTrack, 1).ok());
    EXPECT_FALSE(raw_player->EndOfStream(1, kVideoTrack).ok());
  });
  Settle();
  EXPECT_EQ(raw->Events().size(), events_at_stop);
}

TEST_P(CallbackThreadingConformance, DispatchedEventsRunOnTheControlSequence) {
  LUX_PORT_REQUIRE_GRANTS();
  ASSERT_TRUE(Create().ok());
  ASSERT_TRUE(Grant(kVideoTrack));
  ASSERT_TRUE(Grant(kAudioTrack));
  Run([this] {
    EXPECT_TRUE(CurrentPlayer().EndOfStream(Ticket(), kVideoTrack).ok());
  });
  EXPECT_EQ(Receiver().OffControlSequence(), 0U);
  EXPECT_EQ(Receiver().OutsideCallbackScope(), 0U);
  EXPECT_TRUE(Dispatcher().GetDeliveryStatus().ok());
}

TEST_P(CallbackThreadingConformance, DeliveryFailureIsObservable) {
  LUX_PORT_REQUIRE(Capability::kDataRequestHook);
  class FailingReceiver final : public PlayerCallbacks {
   public:
    absl::Status OnEvent([[maybe_unused]] PlayerEvent event) override {
      return absl::AbortedError("receiver rejected the event");
    }
  };
  auto failing = std::make_shared<FailingReceiver>();
  std::unique_ptr<Player> failing_player;
  absl::Status status;
  Run([&] {
    auto result =
        Harness().UnderTest().CreatePlayer(DefaultPlayerConfig(), failing);
    ASSERT_TRUE(result.ok()) << result.status();
    failing_player = std::move(*result);
    status = Harness().RequestData(*failing_player, kVideoTrack, 1);
    EXPECT_TRUE(failing_player->Stop().ok());
  });
  EXPECT_EQ(status.code(), absl::StatusCode::kAborted);
}

}
