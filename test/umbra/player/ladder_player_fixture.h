#ifndef TEST_UMBRA_PLAYER_LADDER_PLAYER_FIXTURE_H_
#define TEST_UMBRA_PLAYER_LADDER_PLAYER_FIXTURE_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/time/time.h"
#include "fake_port.h"
#include "gtest/gtest.h"
#include "ladder_fixture.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "player_fixture.h"
#include "umbra/fetch/backoff.h"
#include "umbra/pipeline/adaptive_source.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/player.h"

namespace umbra::player::test {

inline constexpr uint32_t kLadderVideoTrack = 1;

class LadderPlayerTest : public PlayerFixture {
 protected:
  void SetUp() override {
    transport_ =
        std::make_shared<pipeline::test::LadderTransport>(SegmentBody());
    source_factory_ = [this](std::string_view) {
      pipeline::AdaptiveSourceConfig config;
      config.presentation = pipeline::test::MakeLadderPresentation(true);
      config.manifest_url = "https://cdn.example/manifest.mpd";
      config.transport = transport_;
      config.runner = sequence_runner_;
      config.clock = &env_.clock();
      config.jitter = std::make_shared<fetch::SeededJitter>(1);
      config.fetch.max_concurrent_requests = 1;
      config.buffer.forward_goal_ms = 60'000;
      config.settings = resolved_settings_.back();
      auto created = pipeline::AdaptiveSource::Create(std::move(config));
      EXPECT_TRUE(created.ok());
      return created.ok()
                 ? std::unique_ptr<pipeline::SampleSource>(std::move(*created))
                 : nullptr;
    };
    Create();
  }

  virtual std::vector<uint8_t> SegmentBody() {
    return pipeline::test::ReadLadderSegmentFixture();
  }

  void Start() {
    Do([this] {
      ASSERT_FALSE(player_->settings().Set("abr.default_bandwidth_bps",
                                           std::int64_t{1'000'000'000}));
    });
    SetSrc("https://cdn.example/manifest.mpd");
    for (int attempt = 0; attempt < 3 && Fake() == nullptr; ++attempt) {
      transport_->Pump();
      env_.RunUntilIdle();
    }
    ASSERT_NE(Fake(), nullptr);
    Preroll(1);
    Do([this] { Fake()->SetMediaTime(penumbra::MediaTime::Zero()); });
  }

  void SetOutput(std::int32_t width, std::int32_t height,
                 std::int32_t overload) {
    Do([this, width, height, overload] {
      Fake()->SetOutputConditions({.display_width = width,
                                   .display_height = height,
                                   .overload_height = overload});
    });
  }

  void Step() {
    Do([this] {
      static_cast<void>(Fake()->RequestData(kLadderVideoTrack, 50));
    });
    transport_->Pump();
    env_.RunUntilIdle();
    env_.FastForwardBy(absl::Seconds(4));
  }

  void Steps(int count) {
    for (int step = 0; step < count; ++step) {
      Step();
    }
  }

  [[nodiscard]] std::vector<std::string> Renditions() const {
    return pipeline::test::LadderRenditions(transport_->Urls());
  }

  [[nodiscard]] std::vector<std::string> Settled(std::size_t skip) const {
    const std::vector<std::string> all = Renditions();
    EXPECT_GT(all.size(), skip);
    return {
        all.begin() + static_cast<std::ptrdiff_t>(std::min(skip, all.size())),
        all.end()};
  }

  static void ExpectOnly(const std::vector<std::string>& renditions,
                         const std::string& id) {
    ASSERT_FALSE(renditions.empty());
    for (const std::string& rendition : renditions) {
      EXPECT_EQ(rendition, id);
    }
  }

  std::shared_ptr<pipeline::test::LadderTransport> transport_;
};

}

#endif
