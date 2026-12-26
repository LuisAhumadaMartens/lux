#include "umbra/c_api/c_api.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "ad_timeline_fixture.h"
#include "c_api_test_support.h"
#include "fake_network.h"
#include "fake_port.h"
#include "fake_sample_source.h"
#include "gtest/gtest.h"
#ifdef LUX_C_API_DESKTOP_PLAYBACK
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/crypto_provider.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#endif
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/testing.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/pipeline/live_timeline.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/events.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/source_router.h"
#include "umbra/player/text_track.h"
#include "umbra/player/timed_metadata.h"
#include "umbra/player/tracks.h"
#ifdef LUX_C_API_DESKTOP_PLAYBACK
#include "umbra/settings/store.h"
#include "umbra/source/file_url.h"
#endif

extern "C" int RunCConsumerBegin(void);
extern "C" int RunCConsumerFinish(void);
extern "C" int RunCLegacyConfig(void);
extern "C" int RunCPlaybackStart(const char* source, lux_handle* player);
extern "C" int RunCPlaybackPoll(lux_handle player, uint8_t* playing_event,
                                uint8_t* ended_event, uint8_t* error_event,
                                uint8_t* ended_state, double* duration,
                                double* current_time);
extern "C" int RunCPlaybackFinish(lux_handle player);

namespace {

#ifdef LUX_C_API_DESKTOP_PLAYBACK
struct PlaybackConsumption {
  std::atomic<std::size_t> audio_bytes = 0;
  std::atomic<std::size_t> non_silent_samples = 0;
};

class CApiAudioSink final : public penumbra::AudioSink {
 public:
  explicit CApiAudioSink(std::shared_ptr<PlaybackConsumption> consumption)
      : consumption_(std::move(consumption)) {}
  CApiAudioSink(const CApiAudioSink&) = delete;
  CApiAudioSink& operator=(const CApiAudioSink&) = delete;
  CApiAudioSink(CApiAudioSink&&) = delete;
  CApiAudioSink& operator=(CApiAudioSink&&) = delete;

  ~CApiAudioSink() override { static_cast<void>(Stop()); }

  absl::Status Start(penumbra::AudioInfo format,
                     std::shared_ptr<penumbra::AudioSource> audio) override {
    if (audio == nullptr || worker_.joinable() ||
        format.sample_format != penumbra::SampleFormat::kF32 ||
        format.channel_count <= 0) {
      return absl::InvalidArgumentError("invalid test audio source");
    }
    audio_ = std::move(audio);
    stopping_.store(false);
    worker_ = std::thread([this] {
      std::vector<uint8_t> buffer(8192);
      while (!stopping_.load()) {
        const std::size_t bytes_read = audio_->Read(buffer);
        consumption_->audio_bytes.fetch_add(bytes_read);
        const std::span<const uint8_t> samples(buffer.data(), bytes_read);
        for (std::size_t offset = 0; offset + sizeof(float) <= bytes_read;
             offset += sizeof(float)) {
          float sample = 0.0F;
          std::memcpy(&sample, samples.subspan(offset, sizeof(sample)).data(),
                      sizeof(sample));
          if (std::isfinite(sample) && std::abs(sample) > 1e-6F) {
            consumption_->non_silent_samples.fetch_add(1);
          }
        }
        if (bytes_read == 0) {
          std::this_thread::yield();
        }
      }
    });
    return absl::OkStatus();
  }

  absl::StatusOr<penumbra::TimeDelta> GetOutputLatency() const override {
    return penumbra::TimeDelta::Zero();
  }

  absl::Status Stop() override {
    stopping_.store(true);
    if (worker_.joinable()) {
      worker_.join();
    }
    audio_.reset();
    return absl::OkStatus();
  }

 private:
  std::shared_ptr<PlaybackConsumption> consumption_;
  std::shared_ptr<penumbra::AudioSource> audio_;
  std::atomic<bool> stopping_ = false;
  std::thread worker_;
};

class DesktopAudioSinkFactoryReset final {
 public:
  DesktopAudioSinkFactoryReset() = default;
  DesktopAudioSinkFactoryReset(const DesktopAudioSinkFactoryReset&) = delete;
  DesktopAudioSinkFactoryReset& operator=(const DesktopAudioSinkFactoryReset&) =
      delete;

  ~DesktopAudioSinkFactoryReset() {
    penumbra::desktop::SetDefaultAudioSinkFactoryForTesting({});
    umbra::c_api::testing::SetPlayerCreator({});
  }
};
#endif

class FakeSource final : public umbra::pipeline::SampleSource {
 public:
  void Open(std::shared_ptr<umbra::pipeline::SampleSink> sink) override {
    umbra::pipeline::SourceDescription description;
    description.duration = penumbra::MediaTime::FromMilliseconds(3000);
    penumbra::StreamConfig stream;
    stream.info.track_id = 7;
    stream.info.codec = penumbra::CodecId::kH264;
    stream.info.codec_string = "avc1.64001f";
    stream.info.time_base = penumbra::Rational::Of(1, 1000);
    penumbra::VideoInfo video;
    video.coded_width = 640;
    video.coded_height = 360;
    video.display_width = 640;
    video.display_height = 360;
    stream.info.format = video;
    description.streams.push_back(std::move(stream));
    sink->OnOpened(std::move(description));
  }

  void RequestSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                      size_t max_samples) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
    static_cast<void>(max_samples);
  }
  [[nodiscard]] umbra::pipeline::SeekPoint ResolveSeek(
      penumbra::MediaTime position,
      [[maybe_unused]] umbra::pipeline::SeekMode mode,
      [[maybe_unused]] umbra::pipeline::FastSeekSnap snap) const override {
    return {.presentation_time = position, .decode_time = position};
  }
  void Seek(penumbra::SeekTicket ticket,
            penumbra::MediaTime position) override {
    static_cast<void>(ticket);
    static_cast<void>(position);
  }
  void Close() override {}
};

TEST(CApiConsumerTest, HeadlessConfigIsOptionalAndPropagated) {
  std::shared_ptr<penumbra::test::FakePort> port;
  std::vector<bool> headless_values;
  struct ResetCreator {
    ResetCreator() = default;
    ResetCreator(const ResetCreator&) = delete;
    ResetCreator& operator=(const ResetCreator&) = delete;
    ResetCreator(ResetCreator&&) = delete;
    ResetCreator& operator=(ResetCreator&&) = delete;
    ~ResetCreator() { umbra::c_api::testing::SetPlayerCreator({}); }
  };
  const ResetCreator reset_creator;
  umbra::c_api::testing::SetPlayerCreator(
      [&port, &headless_values](umbra::player::PlayerOptions options) {
        headless_values.push_back(options.headless);
        auto control = std::make_shared<lux::test::OptionsRunner>(options);
        port = std::make_shared<penumbra::test::FakePort>(control);
        umbra::player::internal::PlayerDependencies dependencies;
        dependencies.factory = lux::test::BorrowFactory(*port);
        dependencies.capabilities = lux::test::BorrowCapabilities(*port);
        return umbra::player::internal::PlayerAccess::Create(
            std::move(options), control, std::move(dependencies));
      });

  EXPECT_EQ(RunCLegacyConfig(), 0);
  ASSERT_EQ(headless_values.size(), 1U);
  EXPECT_FALSE(headless_values.back());

  lux_player_config config{};
  config.headless = 2;
  for (std::size_t size = offsetof(lux_player_config, headless);
       size < offsetof(lux_player_config, headless) + sizeof(config.headless);
       ++size) {
    config.struct_size = static_cast<uint32_t>(size);
    lux_handle player = 0;
    ASSERT_EQ(lux_player_create(&config, &player), LUX_STATUS_OK);
    ASSERT_NE(player, 0U);
    EXPECT_FALSE(headless_values.back());
    EXPECT_EQ(lux_player_destroy(player), LUX_STATUS_OK);
  }

  config.struct_size = static_cast<uint32_t>(
      offsetof(lux_player_config, headless) + sizeof(config.headless));
  lux_handle player = 123;
  const auto count = headless_values.size();
  EXPECT_EQ(lux_player_create(&config, &player), LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(player, 0U);
  EXPECT_EQ(headless_values.size(), count);

  for (const uint32_t value : {0U, 1U}) {
    config.headless = value;
    player = 0;
    ASSERT_EQ(lux_player_create(&config, &player), LUX_STATUS_OK);
    ASSERT_NE(player, 0U);
    EXPECT_EQ(headless_values.back(), value == 1U);
    EXPECT_EQ(lux_player_destroy(player), LUX_STATUS_OK);
  }
}

class CApiTextCueTest : public ::testing::Test {
 protected:
  void SetUp() override {
    umbra::c_api::testing::SetPlayerCreator([this](umbra::player::PlayerOptions
                                                       options) {
      options.allow_playback = [this] { return allow_playback_; };
      auto control = std::make_shared<lux::test::OptionsRunner>(options);
      port_ = std::make_shared<penumbra::test::FakePort>(control);
      umbra::player::internal::PlayerDependencies dependencies;
      dependencies.factory = lux::test::BorrowFactory(*port_);
      dependencies.capabilities = lux::test::BorrowCapabilities(*port_);
      if (crypto_) {
        port_->SetCryptoProvider(crypto_);
        dependencies.port = port_;
      }
      if (install_text_loader_) {
        dependencies.load_text_track =
            [this](std::string url, size_t max_bytes,
                   umbra::player::internal::TextPayloadCallback done) {
              loaded_urls_.push_back(std::move(url));
              loaded_max_bytes_ = max_bytes;
              text_done_ = std::move(done);
            };
      }
      dependencies.resolve_source =
          [this](
              std::string_view, umbra::player::TextTrackList*,
              const umbra::player::internal::TextTrackRoutingOptions& routing,
              const std::vector<std::string>&, bool,
              const umbra::pipeline::CmcdOptions&, std::size_t,
              const std::optional<umbra::settings::Snapshot>&) {
            timed_metadata_ = routing.timed_metadata;
            return std::make_unique<umbra::pipeline::test::FakeSampleSource>(
                source_);
          };
      auto player = umbra::player::internal::PlayerAccess::Create(
          std::move(options), control, std::move(dependencies));
      player_ = player.get();
      return player;
    });
    lux_player_config config{};
    config.struct_size = sizeof(config);
    config.notify = [](void* data) { ++*static_cast<int*>(data); };
    config.user_data = &notifications_;
    ASSERT_EQ(lux_player_create(&config, &handle_), LUX_STATUS_OK);
    ASSERT_EQ(lux_player_add_text_track(handle_, LUX_TEXT_TRACK_SUBTITLES,
                                        "English", 7, "en", 2, &track_),
              LUX_STATUS_OK);
    text_track_ = player_->text_tracks().item(0);
    ASSERT_NE(text_track_, nullptr);
    lux_queue_entry entry{};
    entry.struct_size = sizeof(entry);
    uint8_t available = 0;
    do {
      ASSERT_EQ(lux_player_poll_entry(handle_, &entry, &available),
                LUX_STATUS_OK);
    } while (available != 0);
  }

  void TearDown() override {
    if (handle_ != 0) {
      EXPECT_EQ(lux_player_destroy(handle_), LUX_STATUS_OK);
    }
    umbra::c_api::testing::SetPlayerCreator({});
  }

  bool install_text_loader_ = true;
  std::shared_ptr<penumbra::CryptoProvider> crypto_;
  std::vector<std::string> loaded_urls_;
  size_t loaded_max_bytes_ = 0;
  umbra::player::internal::TextPayloadCallback text_done_;
  std::shared_ptr<penumbra::test::FakePort> port_;
  umbra::player::Player* player_ = nullptr;
  std::shared_ptr<umbra::player::TextTrack> text_track_;
  lux_handle handle_ = 0;
  lux_track_handle track_ = 0;
  bool allow_playback_ = true;
  int notifications_ = 0;
  std::function<void(umbra::player::TimedMetadata)> timed_metadata_;
  std::shared_ptr<umbra::pipeline::test::SourceControl> source_ =
      std::make_shared<umbra::pipeline::test::SourceControl>();
};

TEST_F(CApiTextCueTest, PlayResultsStayOrderedWithEventsAndLegacyPolling) {
  ASSERT_EQ(lux_player_play_with_id(handle_, 17), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_pause(handle_), LUX_STATUS_OK);
  allow_playback_ = false;
  ASSERT_EQ(lux_player_play_with_id(handle_, 18), LUX_STATUS_OK);
  lux_queue_entry entry{};
  entry.struct_size = sizeof(entry);
  uint8_t available = 0;
  std::vector<uint32_t> events;
  std::vector<std::pair<uint64_t, uint32_t>> results;
  for (;;) {
    ASSERT_EQ(lux_player_poll_entry(handle_, &entry, &available),
              LUX_STATUS_OK);
    if (available == 0) {
      break;
    }
    if (entry.kind == LUX_QUEUE_EVENT) {
      events.push_back(entry.event.type);
    } else {
      if (entry.request_id == 17) {
        ASSERT_FALSE(events.empty());
        EXPECT_EQ(events.back(), LUX_EVENT_PAUSE);
      }
      results.emplace_back(entry.request_id, entry.play_result);
    }
  }
  ASSERT_EQ(results.size(), 2U);
  EXPECT_EQ(results[0], std::make_pair(uint64_t{17}, uint32_t{LUX_PLAY_ABORT}));
  EXPECT_EQ(results[1],
            std::make_pair(uint64_t{18}, uint32_t{LUX_PLAY_NOT_ALLOWED}));

  const int notifications_before = notifications_;
  ASSERT_EQ(lux_player_play_with_id(handle_, 19), LUX_STATUS_OK);
  EXPECT_GT(notifications_, notifications_before);
  ASSERT_EQ(lux_player_set_volume(handle_, 0.5), LUX_STATUS_OK);
  lux_event legacy{};
  legacy.struct_size = sizeof(legacy);
  ASSERT_EQ(lux_player_poll_event(handle_, &legacy, &available), LUX_STATUS_OK);
  ASSERT_EQ(available, 1);
  EXPECT_EQ(legacy.type, LUX_EVENT_VOLUMECHANGE);
  ASSERT_EQ(lux_player_poll_event(handle_, &legacy, &available), LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
  ASSERT_EQ(lux_player_poll_entry(handle_, &entry, &available), LUX_STATUS_OK);
  ASSERT_EQ(available, 1);
  EXPECT_EQ(entry.request_id, 19U);
  EXPECT_EQ(entry.play_result, LUX_PLAY_NOT_ALLOWED);
  EXPECT_EQ(lux_player_play(handle_), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_poll_entry(handle_, &entry, &available), LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
}

TEST_F(CApiTextCueTest, LoadAbortsOutstandingPlay) {
  ASSERT_EQ(lux_player_play_with_id(handle_, 77), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_load(handle_), LUX_STATUS_OK);
  lux_queue_entry entry{};
  entry.struct_size = sizeof(entry);
  uint8_t available = 0;
  bool found = false;
  do {
    ASSERT_EQ(lux_player_poll_entry(handle_, &entry, &available),
              LUX_STATUS_OK);
    if (available != 0 && entry.kind == LUX_QUEUE_PLAY_RESULT) {
      EXPECT_EQ(entry.request_id, 77U);
      EXPECT_EQ(entry.play_result, LUX_PLAY_ABORT);
      found = true;
    }
  } while (available != 0);
  EXPECT_TRUE(found);
}

TEST_F(CApiTextCueTest, LoadAndSourceChangeDropBufferedEventsNotCompletions) {
  for (const bool change_source : {false, true}) {
    allow_playback_ = false;
    ASSERT_EQ(lux_player_play_with_id(handle_, 91), LUX_STATUS_OK);
    ASSERT_EQ(lux_player_play_with_id(handle_, 92), LUX_STATUS_OK);
    ASSERT_EQ(lux_player_set_volume(handle_, change_source ? 0.3 : 0.4),
              LUX_STATUS_OK);
    lux_queue_entry entry{};
    entry.struct_size = sizeof(entry);
    uint8_t available = 0;
    ASSERT_EQ(lux_player_poll_entry(handle_, &entry, &available),
              LUX_STATUS_OK);
    ASSERT_EQ(available, 1);
    ASSERT_EQ(entry.kind, LUX_QUEUE_PLAY_RESULT);
    EXPECT_EQ(entry.request_id, 91U);
    if (change_source) {
      const std::string url = "https://example.test/a.mp4";
      ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
                LUX_STATUS_OK);
    } else {
      ASSERT_EQ(lux_player_load(handle_), LUX_STATUS_OK);
    }
    ASSERT_EQ(lux_player_poll_entry(handle_, &entry, &available),
              LUX_STATUS_OK);
    ASSERT_EQ(available, 1);
    EXPECT_EQ(entry.kind, LUX_QUEUE_PLAY_RESULT);
    EXPECT_EQ(entry.request_id, 92U);
    do {
      ASSERT_EQ(lux_player_poll_entry(handle_, &entry, &available),
                LUX_STATUS_OK);
      if (available != 0 && entry.kind == LUX_QUEUE_EVENT) {
        EXPECT_NE(entry.event.type, LUX_EVENT_VOLUMECHANGE);
      }
    } while (available != 0);
  }
}

TEST_F(CApiTextCueTest, PlayDiagnosticSurvivesLoadAndBufferRetry) {
  const std::string url = "https://example.test/a.mp4";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  ASSERT_NE(source_->sink, nullptr);
  ASSERT_EQ(lux_player_play_with_id(handle_, 81), LUX_STATUS_OK);
  const auto cause = std::make_shared<umbra::base::ErrorDetail>(
      umbra::base::ErrorCode::kManifestInvalid,
      umbra::base::ErrorCategory::kManifest, umbra::base::ErrorSeverity::kFatal,
      false, std::map<std::string, std::string>{{"reason", "inner"}}, nullptr);
  source_->FailOpen({umbra::base::ErrorCode::kSourceTypeUnsupported,
                     umbra::base::ErrorCategory::kDemux,
                     umbra::base::ErrorSeverity::kFatal,
                     false,
                     {{"reason", "bad \"format\""},
                      {"bad_utf8", std::string("\xff", 1)},
                      {"overlong", std::string("\xc0\xaf", 2)},
                      {"valid_utf8", std::string("\xf0\x9f\x8e\xac", 4)},
                      {"url", "https://example.test/a?token=secret"}},
                     cause});
  ASSERT_EQ(lux_player_load(handle_), LUX_STATUS_OK);
  lux_error_info error{};
  error.struct_size = sizeof(error);
  size_t error_size = 0;
  ASSERT_EQ(lux_player_get_error(handle_, &error, nullptr, &error_size),
            LUX_STATUS_OK);
  EXPECT_EQ(error.code, 0U);
  lux_queue_entry entry{};
  entry.struct_size = sizeof(entry);
  uint8_t available = 0;
  bool found = false;
  for (;;) {
    size_t size = 0;
    const lux_status status = lux_player_poll_entry_with_detail(
        handle_, &entry, nullptr, &size, &available);
    if (status == LUX_STATUS_BUFFER_TOO_SMALL) {
      std::string detail(size, '\0');
      ASSERT_EQ(lux_player_poll_entry_with_detail(
                    handle_, &entry, detail.data(), &size, &available),
                LUX_STATUS_OK);
      ASSERT_EQ(entry.kind, LUX_QUEUE_PLAY_RESULT);
      EXPECT_EQ(entry.request_id, 81U);
      EXPECT_EQ(entry.play_result, LUX_PLAY_NOT_SUPPORTED);
      EXPECT_NE(detail.find("\"mediaCode\":4"), std::string::npos);
      EXPECT_NE(detail.find("\"code\":3002"), std::string::npos);
      EXPECT_NE(detail.find("LUX-3002:"), std::string::npos);
      EXPECT_NE(detail.find("bad \\\"format\\\""), std::string::npos);
      EXPECT_NE(detail.find("\\ufffd"), std::string::npos);
      EXPECT_NE(detail.find("\\ufffd\\ufffd"), std::string::npos);
      EXPECT_NE(detail.find(std::string("\xf0\x9f\x8e\xac", 4)),
                std::string::npos);
      EXPECT_NE(detail.find("\"code\":2001"), std::string::npos);
      EXPECT_EQ(detail.find("secret"), std::string::npos);
      found = true;
    } else {
      ASSERT_EQ(status, LUX_STATUS_OK);
      if (available == 0) {
        break;
      }
    }
  }
  EXPECT_TRUE(found);
}

TEST_F(CApiTextCueTest, NetworkPlayFailureRetainsNetworkMediaCode) {
  const std::string url = "https://example.test/a.mp4";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  ASSERT_NE(source_->sink, nullptr);
  ASSERT_EQ(lux_player_play_with_id(handle_, 82), LUX_STATUS_OK);
  source_->FailOpen({umbra::base::ErrorCode::kNetworkRequestFailed,
                     umbra::base::ErrorCategory::kNetwork,
                     umbra::base::ErrorSeverity::kFatal,
                     false,
                     {},
                     nullptr});
  ASSERT_EQ(lux_player_load(handle_), LUX_STATUS_OK);
  lux_queue_entry entry{};
  entry.struct_size = sizeof(entry);
  uint8_t available = 0;
  bool found = false;
  for (;;) {
    size_t size = 0;
    const lux_status status = lux_player_poll_entry_with_detail(
        handle_, &entry, nullptr, &size, &available);
    if (status == LUX_STATUS_BUFFER_TOO_SMALL) {
      std::string detail(size, '\0');
      ASSERT_EQ(lux_player_poll_entry_with_detail(
                    handle_, &entry, detail.data(), &size, &available),
                LUX_STATUS_OK);
      EXPECT_EQ(entry.request_id, 82U);
      EXPECT_EQ(entry.play_result, LUX_PLAY_NOT_SUPPORTED);
      EXPECT_NE(detail.find("\"mediaCode\":2"), std::string::npos);
      EXPECT_NE(detail.find("\"code\":1003"), std::string::npos);
      EXPECT_NE(detail.find("LUX-1003:"), std::string::npos);
      found = true;
    } else {
      ASSERT_EQ(status, LUX_STATUS_OK);
      if (available == 0) {
        break;
      }
    }
  }
  EXPECT_TRUE(found);
}

class CApiCatalogueMediaCodeTest
    : public CApiTextCueTest,
      public ::testing::WithParamInterface<umbra::base::ErrorCatalogueEntry> {};

TEST_P(CApiCatalogueMediaCodeTest, PlayDiagnosticCarriesTheDeclaredMediaCode) {
  const umbra::base::ErrorCatalogueEntry& entry = GetParam();
  const std::string url = "https://example.test/a.mp4";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  ASSERT_NE(source_->sink, nullptr);
  ASSERT_EQ(lux_player_play_with_id(handle_, 91), LUX_STATUS_OK);
  source_->FailOpen({entry.code,
                     entry.category,
                     entry.severity,
                     entry.retryable,
                     {},
                     nullptr});
  ASSERT_EQ(lux_player_load(handle_), LUX_STATUS_OK);
  lux_queue_entry queue_entry{};
  queue_entry.struct_size = sizeof(queue_entry);
  uint8_t available = 0;
  bool found = false;
  while (!found) {
    size_t size = 0;
    const lux_status status = lux_player_poll_entry_with_detail(
        handle_, &queue_entry, nullptr, &size, &available);
    if (status == LUX_STATUS_BUFFER_TOO_SMALL) {
      std::string detail(size, '\0');
      ASSERT_EQ(lux_player_poll_entry_with_detail(
                    handle_, &queue_entry, detail.data(), &size, &available),
                LUX_STATUS_OK);
      EXPECT_EQ(queue_entry.request_id, 91U);
      EXPECT_NE(detail.find(
                    "\"mediaCode\":" + std::to_string(entry.media_error) + ","),
                std::string::npos)
          << entry.name << ": " << detail;
      EXPECT_NE(detail.find("\"code\":" +
                            std::to_string(static_cast<uint32_t>(entry.code))),
                std::string::npos)
          << entry.name;
      found = true;
    } else {
      ASSERT_EQ(status, LUX_STATUS_OK);
      if (available == 0) {
        break;
      }
    }
  }
  EXPECT_TRUE(found) << entry.name;
}

INSTANTIATE_TEST_SUITE_P(
    EveryEntry, CApiCatalogueMediaCodeTest,
    ::testing::ValuesIn(umbra::base::kErrorCatalogue),
    [](const ::testing::TestParamInfo<umbra::base::ErrorCatalogueEntry>& info) {
      return std::string(info.param.name);
    });

TEST(CApiConsumerTest, PlayWhilePlayingDeliversCompletionWithoutEvent) {
  std::shared_ptr<penumbra::test::FakePort> port;
  const auto source = std::make_shared<umbra::pipeline::test::SourceControl>();
  penumbra::StreamConfig stream;
  stream.info.track_id = 7;
  stream.info.codec = penumbra::CodecId::kH264;
  stream.info.codec_string = "avc1.64001f";
  stream.info.time_base = penumbra::Rational::Of(1, 1000);
  penumbra::VideoInfo video;
  video.coded_width = video.display_width = 640;
  video.coded_height = video.display_height = 360;
  stream.info.format = video;
  source->description.streams.push_back(stream);
  source->description.duration = penumbra::MediaTime::FromMilliseconds(3000);
  struct ResetCreator {
    ResetCreator() = default;
    ResetCreator(const ResetCreator&) = delete;
    ResetCreator& operator=(const ResetCreator&) = delete;
    ResetCreator(ResetCreator&&) = delete;
    ResetCreator& operator=(ResetCreator&&) = delete;
    ~ResetCreator() { umbra::c_api::testing::SetPlayerCreator({}); }
  };
  const ResetCreator reset;
  umbra::c_api::testing::SetPlayerCreator(
      [&port, &source](umbra::player::PlayerOptions options) {
        options.preroll_ms = 200;
        auto control = std::make_shared<lux::test::OptionsRunner>(options);
        port = std::make_shared<penumbra::test::FakePort>(control);
        umbra::player::internal::PlayerDependencies dependencies;
        dependencies.factory = lux::test::BorrowFactory(*port);
        dependencies.capabilities = lux::test::BorrowCapabilities(*port);
        dependencies.resolve_source =
            [source](std::string_view, umbra::player::TextTrackList*,
                     const umbra::player::internal::TextTrackRoutingOptions&,
                     const std::vector<std::string>&, bool,
                     const umbra::pipeline::CmcdOptions&, std::size_t,
                     const std::optional<umbra::settings::Snapshot>&) {
              return std::make_unique<umbra::pipeline::test::FakeSampleSource>(
                  source);
            };
        return umbra::player::internal::PlayerAccess::Create(
            std::move(options), control, std::move(dependencies));
      });
  lux_player_config config{};
  config.struct_size = sizeof(config);
  lux_handle handle = 0;
  ASSERT_EQ(lux_player_create(&config, &handle), LUX_STATUS_OK);
  struct DestroyHandle {
    lux_handle handle;
    explicit DestroyHandle(lux_handle value) : handle(value) {}
    DestroyHandle(const DestroyHandle&) = delete;
    DestroyHandle& operator=(const DestroyHandle&) = delete;
    DestroyHandle(DestroyHandle&&) = delete;
    DestroyHandle& operator=(DestroyHandle&&) = delete;
    ~DestroyHandle() { EXPECT_EQ(lux_player_destroy(handle), LUX_STATUS_OK); }
  };
  const DestroyHandle destroy{handle};
  ASSERT_EQ(lux_settings_set(handle, "buffer.start_threshold_ms", 25, "200", 3),
            LUX_STATUS_OK);
  ASSERT_EQ(lux_player_set_source(handle, "https://example.test/a.mp4", 26),
            LUX_STATUS_OK);
  source->CompleteOpen();
  lux_queue_entry entry{};
  entry.struct_size = sizeof(entry);
  uint8_t available = 0;
  ASSERT_EQ(lux_player_poll_entry(handle, &entry, &available), LUX_STATUS_OK);
  ASSERT_NE(port->LatestPlayer(), nullptr);
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(port->LatestPlayer()->RequestData(7, 1).ok());
    ASSERT_EQ(lux_player_poll_entry(handle, &entry, &available), LUX_STATUS_OK);
  }
  ASSERT_TRUE(
      port->LatestPlayer()->EmitState(penumbra::PlayerState::kReady).ok());
  ASSERT_EQ(lux_player_play_with_id(handle, 42), LUX_STATUS_OK);
  bool playing = false;
  bool completed = false;
  do {
    ASSERT_EQ(lux_player_poll_entry(handle, &entry, &available), LUX_STATUS_OK);
    if (available != 0 && entry.kind == LUX_QUEUE_EVENT &&
        entry.event.type == LUX_EVENT_PLAYING) {
      playing = true;
    }
    if (available != 0 && entry.kind == LUX_QUEUE_PLAY_RESULT) {
      EXPECT_TRUE(playing);
      EXPECT_EQ(entry.request_id, 42U);
      EXPECT_EQ(entry.play_result, LUX_PLAY_OK);
      completed = true;
    }
  } while (available != 0);
  ASSERT_TRUE(completed);
  ASSERT_EQ(lux_player_play_with_id(handle, 43), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_poll_entry(handle, &entry, &available), LUX_STATUS_OK);
  ASSERT_EQ(available, 1);
  EXPECT_EQ(entry.kind, LUX_QUEUE_PLAY_RESULT);
  EXPECT_EQ(entry.request_id, 43U);
  EXPECT_EQ(entry.play_result, LUX_PLAY_OK);
  ASSERT_EQ(lux_player_poll_entry(handle, &entry, &available), LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
}

TEST_F(CApiTextCueTest, CopiesOrderedCueMetadataAndTextWithoutOwningCues) {
  umbra::player::TextCue later;
  later.id = UINT64_MAX;
  later.start_time = 1.25;
  later.end_time = 3.5;
  umbra::player::StyledTextRun first_run;
  first_run.text = "Hé";
  first_run.bold = true;
  umbra::player::StyledTextRun second_run;
  second_run.text = std::string("\0\nworld", 7);
  second_run.italic = true;
  later.runs = {std::move(first_run), std::move(second_run)};
  ASSERT_TRUE(text_track_->AddCue(std::move(later)));
  umbra::player::TextCue earlier;
  earlier.id = 42;
  earlier.start_time = 0.5;
  earlier.end_time = 2.0;
  ASSERT_TRUE(text_track_->AddCue(std::move(earlier)));
  text_track_->Update(1.25);
  size_t count = 99;
  EXPECT_EQ(lux_text_track_active_cue_count(track_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 0U);
  ASSERT_EQ(lux_text_track_set_mode(track_, LUX_TEXT_TRACK_HIDDEN),
            LUX_STATUS_OK);
  EXPECT_EQ(lux_text_track_active_cue_count(track_, &count), LUX_STATUS_OK);
  ASSERT_EQ(count, 2U);
  lux_text_cue cue{};
  cue.struct_size = sizeof(cue);
  size_t size = 0;
  ASSERT_EQ(lux_text_track_active_cue_at(track_, 0, &cue, nullptr, &size),
            LUX_STATUS_OK);
  EXPECT_EQ(cue.id, 42U);
  EXPECT_DOUBLE_EQ(cue.start_time, 0.5);
  EXPECT_DOUBLE_EQ(cue.end_time, 2.0);
  EXPECT_EQ(size, 0U);
  ASSERT_EQ(lux_text_track_active_cue_at(track_, 1, &cue, nullptr, &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(cue.id, UINT64_MAX);
  EXPECT_DOUBLE_EQ(cue.start_time, 1.25);
  EXPECT_DOUBLE_EQ(cue.end_time, 3.5);
  const std::string expected = std::string("Hé") + std::string("\0\nworld", 7);
  ASSERT_EQ(size, expected.size());
  std::vector<char> text(size + 1, '!');
  size_t capacity = size - 1;
  EXPECT_EQ(
      lux_text_track_active_cue_at(track_, 1, &cue, text.data(), &capacity),
      LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(capacity, size);
  EXPECT_EQ(text, std::vector<char>(size + 1, '!'));
  capacity = size;
  ASSERT_EQ(
      lux_text_track_active_cue_at(track_, 1, &cue, text.data(), &capacity),
      LUX_STATUS_OK);
  EXPECT_EQ(std::string(text.data(), capacity), expected);
  EXPECT_EQ(text.back(), '!');
  text_track_->Update(2.0);
  ASSERT_EQ(lux_text_track_active_cue_count(track_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 1U);
  text_track_->Update(3.5);
  EXPECT_EQ(lux_text_track_active_cue_count(track_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 0U);
  text_track_->Update(2.0);
  text_track_->RemoveCue(UINT64_MAX);
  EXPECT_EQ(lux_text_track_active_cue_count(track_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 0U);
  ASSERT_EQ(lux_text_track_release(track_), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_destroy(handle_), LUX_STATUS_OK);
  handle_ = 0;
  EXPECT_EQ(std::string(text.data(), capacity), expected);
  EXPECT_EQ(cue.id, UINT64_MAX);
}

penumbra::StreamConfig VideoStreamConfig() {
  penumbra::StreamConfig stream;
  stream.info.track_id = 7;
  stream.info.codec = penumbra::CodecId::kH264;
  stream.info.codec_string = "avc1.64001f";
  stream.info.time_base = penumbra::Rational::Of(1, 1000);
  penumbra::VideoInfo video;
  video.coded_width = 640;
  video.coded_height = 360;
  video.display_width = 640;
  video.display_height = 360;
  stream.info.format = video;
  return stream;
}

void DrainEntries(lux_handle player) {
  lux_queue_entry entry{};
  entry.struct_size = sizeof(entry);
  uint8_t available = 0;
  do {
    ASSERT_EQ(lux_player_poll_entry(player, &entry, &available), LUX_STATUS_OK);
  } while (available != 0);
}

std::vector<uint32_t> DrainEventTypes(lux_handle player) {
  std::vector<uint32_t> types;
  lux_queue_entry entry{};
  entry.struct_size = sizeof(entry);
  uint8_t available = 0;
  for (;;) {
    EXPECT_EQ(lux_player_poll_entry(player, &entry, &available), LUX_STATUS_OK);
    if (available == 0) {
      return types;
    }
    if (entry.kind == LUX_QUEUE_EVENT) {
      types.push_back(entry.event.type);
    }
  }
}

void DescribeLiveSource(umbra::pipeline::test::SourceControl& source) {
  source.description.streams = {VideoStreamConfig()};
  source.description.duration = penumbra::MediaTime::Infinite();
  source.description.live = umbra::pipeline::LiveTimeline{
      .window_start = penumbra::MediaTime::FromSeconds(0),
      .edge = penumbra::MediaTime::FromSeconds(20),
      .target_latency = penumbra::TimeDelta::FromSeconds(6),
      .min_latency = penumbra::TimeDelta::FromSeconds(3),
      .max_latency = penumbra::TimeDelta::FromSeconds(12),
      .min_rate = 0.97,
      .max_rate = 1.03,
      .edge_step = penumbra::TimeDelta::FromSeconds(2),
      .segment_duration = penumbra::TimeDelta::FromSeconds(2),
      .clock_position = std::nullopt};
  source.description.start_position = penumbra::MediaTime::FromSeconds(14);
  source.first_sample_ms = 14000;
}

TEST_F(CApiTextCueTest, StatisticsReportThePlaybackPathOfTheLoad) {
  lux_statistics statistics{};
  statistics.struct_size = sizeof(statistics);
  ASSERT_EQ(lux_player_get_statistics(handle_, &statistics), LUX_STATUS_OK);
  EXPECT_EQ(
      statistics.present_mask & (uint64_t{1} << LUX_STATISTIC_PLAYBACK_PATH),
      0U);
  const std::string url = "https://example.test/a.mp4";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  statistics = {};
  statistics.struct_size = sizeof(statistics);
  ASSERT_EQ(lux_player_get_statistics(handle_, &statistics), LUX_STATUS_OK);
  const uint64_t path_bits =
      (uint64_t{1} << LUX_STATISTIC_PLAYBACK_PATH) |
      (uint64_t{1} << LUX_STATISTIC_PLAYBACK_PATH_REASON);
  EXPECT_EQ(statistics.present_mask & path_bits, path_bits);
  EXPECT_EQ(statistics.playback_path, uint32_t{LUX_PLAYBACK_PATH_PIPELINE});
  EXPECT_EQ(statistics.playback_path_reason,
            uint32_t{LUX_PLAYBACK_PATH_REASON_DEFAULT});
}

TEST_F(CApiTextCueTest, LiveAttributesFollowALiveSource) {
  DescribeLiveSource(*source_);
  const std::string url = "https://example.test/live.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  const std::vector<uint32_t> opened = DrainEventTypes(handle_);
  EXPECT_NE(std::ranges::find(opened, uint32_t{LUX_EVENT_LIVEEDGECHANGE}),
            opened.end());
  uint8_t flag = 7;
  ASSERT_EQ(lux_player_is_at_live_edge(handle_, &flag), LUX_STATUS_OK);
  EXPECT_EQ(flag, 1);
  double seconds = -1.0;
  uint8_t available = 7;
  ASSERT_EQ(lux_player_get_live_latency(handle_, &seconds, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 1);
  EXPECT_DOUBLE_EQ(seconds, 6.0);
  seconds = -1.0;
  available = 7;
  ASSERT_EQ(lux_player_get_target_latency(handle_, &seconds, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 1);
  EXPECT_DOUBLE_EQ(seconds, 6.0);

  ASSERT_EQ(lux_player_set_current_time(handle_, 2.0), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_is_at_live_edge(handle_, &flag), LUX_STATUS_OK);
  EXPECT_EQ(flag, 0);
  ASSERT_EQ(lux_player_get_live_latency(handle_, &seconds, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 1);
  EXPECT_DOUBLE_EQ(seconds, 18.0);
  ASSERT_EQ(lux_player_get_target_latency(handle_, &seconds, &available),
            LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 6.0);

  DrainEventTypes(handle_);
  flag = 7;
  ASSERT_EQ(lux_player_seek_to_live(handle_, &flag), LUX_STATUS_OK);
  EXPECT_EQ(flag, 1);
  ASSERT_EQ(lux_player_is_at_live_edge(handle_, &flag), LUX_STATUS_OK);
  EXPECT_EQ(flag, 1);
  double current = 0.0;
  ASSERT_EQ(lux_player_get_current_time(handle_, &current), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(current, 14.0);
  const std::vector<uint32_t> after = DrainEventTypes(handle_);
  EXPECT_NE(std::ranges::find(after, uint32_t{LUX_EVENT_LIVEEDGECHANGE}),
            after.end());
}

TEST_F(CApiTextCueTest, LiveAttributesAreAbsentForOnDemandSource) {
  uint8_t flag = 7;
  double seconds = -1.0;
  uint8_t available = 7;
  const auto expect_absent = [&] {
    flag = 7;
    ASSERT_EQ(lux_player_seek_to_live(handle_, &flag), LUX_STATUS_OK);
    EXPECT_EQ(flag, 0);
    flag = 7;
    ASSERT_EQ(lux_player_is_at_live_edge(handle_, &flag), LUX_STATUS_OK);
    EXPECT_EQ(flag, 0);
    seconds = -1.0;
    available = 7;
    ASSERT_EQ(lux_player_get_live_latency(handle_, &seconds, &available),
              LUX_STATUS_OK);
    EXPECT_EQ(available, 0);
    EXPECT_EQ(seconds, 0.0);
    seconds = -1.0;
    available = 7;
    ASSERT_EQ(lux_player_get_target_latency(handle_, &seconds, &available),
              LUX_STATUS_OK);
    EXPECT_EQ(available, 0);
    EXPECT_EQ(seconds, 0.0);
  };
  expect_absent();
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(10);
  const std::string url = "https://example.test/clip.mp4";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  const std::vector<uint32_t> opened = DrainEventTypes(handle_);
  EXPECT_EQ(std::ranges::find(opened, uint32_t{LUX_EVENT_LIVEEDGECHANGE}),
            opened.end());
  expect_absent();
}

TEST_F(CApiTextCueTest, LiveEntryPointsRejectInvalidArgumentsAndThreads) {
  uint8_t flag = 9;
  double seconds = 5.0;
  uint8_t available = 9;
  EXPECT_EQ(lux_player_seek_to_live(0, &flag), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_is_at_live_edge(0, &flag), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_get_live_latency(0, &seconds, &available),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_get_target_latency(0, &seconds, &available),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_seek_to_live(handle_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_is_at_live_edge(handle_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_get_live_latency(handle_, nullptr, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_get_live_latency(handle_, &seconds, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_get_target_latency(handle_, nullptr, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_get_target_latency(handle_, &seconds, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  std::vector<lux_status> statuses;
  std::thread other([&] {
    statuses.push_back(lux_player_seek_to_live(handle_, &flag));
    statuses.push_back(lux_player_is_at_live_edge(handle_, &flag));
    statuses.push_back(
        lux_player_get_live_latency(handle_, &seconds, &available));
    statuses.push_back(
        lux_player_get_target_latency(handle_, &seconds, &available));
  });
  other.join();
  EXPECT_EQ(statuses, std::vector<lux_status>(4, LUX_STATUS_WRONG_THREAD));
  EXPECT_EQ(flag, 9);
  EXPECT_EQ(seconds, 5.0);
  EXPECT_EQ(available, 9);
}

lux_stitched_ad_break StitchedBreak(size_t id_size, double start,
                                    double duration) {
  return {.struct_size = sizeof(lux_stitched_ad_break),
          .id_size = static_cast<uint32_t>(id_size),
          .start = start,
          .duration = duration,
          .skip_control_offset = 0.0,
          .skip_control_duration = 0.0,
          .has_skip_control_offset = 0,
          .has_skip_control_duration = 0,
          .restrict_skip = 0,
          .restrict_jump = 0};
}

lux_server_guided_ad_break InterstitialBreak(size_t id_size,
                                             double content_start,
                                             double duration,
                                             std::optional<double> resume) {
  return {.struct_size = sizeof(lux_server_guided_ad_break),
          .id_size = static_cast<uint32_t>(id_size),
          .content_start = content_start,
          .duration = duration,
          .resume_offset = resume.value_or(0.0),
          .has_resume_offset = static_cast<uint8_t>(resume.has_value() ? 1 : 0),
          .skip_control_offset = 0.0,
          .skip_control_duration = 0.0,
          .has_skip_control_offset = 0,
          .has_skip_control_duration = 0,
          .restrict_skip = 0,
          .restrict_jump = 0};
}

lux_client_side_ad_break ClientSideBreak(size_t id_size, double content_start) {
  return {.struct_size = sizeof(lux_client_side_ad_break),
          .id_size = static_cast<uint32_t>(id_size),
          .content_start = content_start};
}

struct ReadAdBreak {
  lux_ad_break record{};
  std::string id;
};

ReadAdBreak ReadBreakAt(lux_handle handle, size_t index) {
  ReadAdBreak result;
  result.record.struct_size = sizeof(lux_ad_break);
  size_t size = 0;
  const lux_status probe =
      lux_player_ad_break_at(handle, index, &result.record, nullptr, &size);
  EXPECT_TRUE(probe == LUX_STATUS_OK || probe == LUX_STATUS_BUFFER_TOO_SMALL);
  result.id.resize(size);
  EXPECT_EQ(lux_player_ad_break_at(handle, index, &result.record,
                                   result.id.data(), &size),
            LUX_STATUS_OK);
  return result;
}

TEST_F(CApiTextCueTest, StitchedAdBreaksReportContentTimeAndTheCurrentBreak) {
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  const std::string url = "https://example.test/stitched.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEventTypes(handle_);

  const std::string ids = "premid";
  const std::array<lux_stitched_ad_break, 2> breaks{
      StitchedBreak(3, 0.0, 10.0), StitchedBreak(3, 30.0, 15.0)};
  uint8_t accepted = 7;
  ASSERT_EQ(
      lux_player_set_stitched_ad_breaks(handle_, breaks.data(), breaks.size(),
                                        ids.data(), ids.size(), &accepted),
      LUX_STATUS_OK);
  EXPECT_EQ(accepted, 1);

  size_t count = 0;
  ASSERT_EQ(lux_player_ad_break_count(handle_, &count), LUX_STATUS_OK);
  ASSERT_EQ(count, 2U);
  const ReadAdBreak mid = ReadBreakAt(handle_, 1);
  EXPECT_EQ(mid.id, "mid");
  EXPECT_DOUBLE_EQ(mid.record.start, 30.0);
  EXPECT_DOUBLE_EQ(mid.record.end, 45.0);
  EXPECT_DOUBLE_EQ(mid.record.content_start, 20.0);
  EXPECT_DOUBLE_EQ(mid.record.content_resume, 20.0);
  EXPECT_EQ(mid.record.id_size, 3U);

  ASSERT_EQ(lux_player_set_current_time(handle_, 40.0), LUX_STATUS_OK);
  double seconds = 0.0;
  ASSERT_EQ(lux_player_get_content_time(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 20.0);
  ASSERT_EQ(lux_player_get_current_ad_break_time(handle_, &seconds),
            LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 10.0);
  lux_ad_break current{};
  current.struct_size = sizeof(lux_ad_break);
  std::string id(8, '\0');
  size_t id_size = id.size();
  uint8_t available = 7;
  ASSERT_EQ(lux_player_get_current_ad_break(handle_, &current, id.data(),
                                            &id_size, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 1);
  EXPECT_EQ(id.substr(0, id_size), "mid");
  EXPECT_DOUBLE_EQ(current.start, 30.0);

  ASSERT_EQ(lux_player_set_current_time(handle_, 50.0), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_get_content_time(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 25.0);
  ASSERT_EQ(lux_player_get_current_ad_break_time(handle_, &seconds),
            LUX_STATUS_OK);
  EXPECT_TRUE(std::isnan(seconds));
  id_size = id.size();
  available = 7;
  ASSERT_EQ(lux_player_get_current_ad_break(handle_, &current, id.data(),
                                            &id_size, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
  EXPECT_EQ(id_size, 0U);

  const std::array<lux_stitched_ad_break, 2> overlapping{
      StitchedBreak(1, 5.0, 10.0), StitchedBreak(1, 10.0, 10.0)};
  accepted = 7;
  ASSERT_EQ(
      lux_player_set_stitched_ad_breaks(handle_, overlapping.data(),
                                        overlapping.size(), "ab", 2, &accepted),
      LUX_STATUS_OK);
  EXPECT_EQ(accepted, 0);
  ASSERT_EQ(lux_player_ad_break_count(handle_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 2U);

  ASSERT_EQ(lux_player_set_stitched_ad_breaks(handle_, nullptr, 0, nullptr, 0,
                                              &accepted),
            LUX_STATUS_OK);
  EXPECT_EQ(accepted, 1);
  ASSERT_EQ(lux_player_ad_break_count(handle_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 0U);
}

TEST_F(CApiTextCueTest, AdBreakEntryPointsRejectInvalidArgumentsAndThreads) {
  double seconds = 5.0;
  size_t count = 9;
  uint8_t accepted = 9;
  lux_ad_break record{};
  record.struct_size = sizeof(lux_ad_break);
  size_t id_size = 0;
  uint8_t available = 9;
  const lux_stitched_ad_break one = StitchedBreak(2, 0.0, 5.0);
  EXPECT_EQ(lux_player_get_content_time(0, &seconds),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_ad_break_count(0, &count), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_get_content_time(handle_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_get_current_ad_break_time(handle_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_ad_break_count(handle_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(
      lux_player_set_stitched_ad_breaks(handle_, &one, 1, "ab", 2, nullptr),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_set_stitched_ad_breaks(handle_, nullptr, 1, "ab", 2,
                                              &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(
      lux_player_set_stitched_ad_breaks(handle_, &one, 1, "a", 1, &accepted),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(
      lux_player_set_stitched_ad_breaks(handle_, &one, 1, "abc", 3, &accepted),
      LUX_STATUS_INVALID_ARGUMENT);
  lux_stitched_ad_break small = one;
  small.struct_size = 4;
  EXPECT_EQ(
      lux_player_set_stitched_ad_breaks(handle_, &small, 1, "ab", 2, &accepted),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(accepted, 9);
  EXPECT_EQ(lux_player_ad_break_at(handle_, 0, &record, nullptr, &id_size),
            LUX_STATUS_INVALID_ARGUMENT);
  record.struct_size = 4;
  EXPECT_EQ(lux_player_get_current_ad_break(handle_, &record, nullptr, &id_size,
                                            &available),
            LUX_STATUS_INVALID_ARGUMENT);
  record.struct_size = sizeof(lux_ad_break);
  EXPECT_EQ(lux_player_get_current_ad_break(handle_, &record, nullptr, &id_size,
                                            nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  std::vector<lux_status> statuses;
  std::thread other([&] {
    statuses.push_back(lux_player_get_content_time(handle_, &seconds));
    statuses.push_back(lux_player_get_current_ad_break_time(handle_, &seconds));
    statuses.push_back(lux_player_ad_break_count(handle_, &count));
    statuses.push_back(lux_player_set_stitched_ad_breaks(handle_, &one, 1, "ab",
                                                         2, &accepted));
    statuses.push_back(lux_player_get_current_ad_break(
        handle_, &record, nullptr, &id_size, &available));
  });
  other.join();
  EXPECT_EQ(statuses, std::vector<lux_status>(5, LUX_STATUS_WRONG_THREAD));
  EXPECT_EQ(seconds, 5.0);
  EXPECT_EQ(count, 9U);
  EXPECT_EQ(accepted, 9);
  EXPECT_EQ(available, 9);
}

TEST_F(CApiTextCueTest, ContentTimeSeeksMapThroughTheStitchedBreaks) {
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  const std::string url = "https://example.test/stitched.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEventTypes(handle_);
  const std::string ids = "premid";
  const std::array<lux_stitched_ad_break, 2> breaks{
      StitchedBreak(3, 0.0, 10.0), StitchedBreak(3, 30.0, 15.0)};
  uint8_t accepted = 0;
  ASSERT_EQ(
      lux_player_set_stitched_ad_breaks(handle_, breaks.data(), breaks.size(),
                                        ids.data(), ids.size(), &accepted),
      LUX_STATUS_OK);
  ASSERT_EQ(accepted, 1);

  uint8_t seeked = 7;
  ASSERT_EQ(lux_player_seek_to_content_time(handle_, 25.0, &seeked),
            LUX_STATUS_OK);
  EXPECT_EQ(seeked, 1);
  double seconds = 0.0;
  ASSERT_EQ(lux_player_get_current_time(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 50.0);
  ASSERT_EQ(lux_player_get_content_time(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 25.0);

  seeked = 7;
  ASSERT_EQ(lux_player_seek_to_content_time(handle_, 5.0, &seeked),
            LUX_STATUS_OK);
  EXPECT_EQ(seeked, 1);
  ASSERT_EQ(lux_player_get_current_time(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 15.0);
  ASSERT_EQ(lux_player_get_content_time(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 5.0);
}

TEST_F(CApiTextCueTest, ContentTimeSeeksRejectInvalidArgumentsAndThreads) {
  uint8_t seeked = 9;
  EXPECT_EQ(lux_player_seek_to_content_time(0, 1.0, &seeked),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_seek_to_content_time(handle_, 1.0, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_seek_to_content_time(
                handle_, std::numeric_limits<double>::quiet_NaN(), &seeked),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_seek_to_content_time(
                handle_, std::numeric_limits<double>::infinity(), &seeked),
            LUX_STATUS_INVALID_ARGUMENT);
  lux_status status = LUX_STATUS_OK;
  std::thread other(
      [&] { status = lux_player_seek_to_content_time(handle_, 1.0, &seeked); });
  other.join();
  EXPECT_EQ(status, LUX_STATUS_WRONG_THREAD);
  EXPECT_EQ(seeked, 9);
}

std::vector<std::filesystem::path> AdTimelineFixtureFiles() {
  std::vector<std::filesystem::path> files;
  for (const auto& entry :
       std::filesystem::directory_iterator(LUX_AD_TIMELINE_DIRECTORY)) {
    if (entry.path().extension() == ".timeline") {
      files.push_back(entry.path());
    }
  }
  std::ranges::sort(files);
  return files;
}

std::string AdTimelineFixtureName(
    const ::testing::TestParamInfo<std::filesystem::path>& info) {
  std::string name = info.param.stem().string();
  std::ranges::replace(name, '-', '_');
  return name;
}

uint8_t SetFixtureBreaks(
    lux_handle handle,
    const umbra::player::conformance::AdTimelineFixture& fixture) {
  using umbra::player::conformance::AdTimelineBreak;
  using umbra::player::conformance::AdTimelineModel;
  std::string ids;
  for (const AdTimelineBreak& ad_break : fixture.breaks) {
    ids += ad_break.id;
  }
  uint8_t accepted = 0;
  lux_status status = LUX_STATUS_INVALID_ARGUMENT;
  switch (fixture.model) {
    case AdTimelineModel::kStitched:
    case AdTimelineModel::kStitchedLive: {
      std::vector<lux_stitched_ad_break> breaks;
      breaks.reserve(fixture.breaks.size());
      for (const AdTimelineBreak& ad_break : fixture.breaks) {
        breaks.push_back(StitchedBreak(ad_break.id.size(), ad_break.start,
                                       ad_break.duration));
      }
      status = lux_player_set_stitched_ad_breaks(handle, breaks.data(),
                                                 breaks.size(), ids.data(),
                                                 ids.size(), &accepted);
      break;
    }
    case AdTimelineModel::kServerGuided: {
      std::vector<lux_server_guided_ad_break> breaks;
      breaks.reserve(fixture.breaks.size());
      for (const AdTimelineBreak& ad_break : fixture.breaks) {
        breaks.push_back(
            InterstitialBreak(ad_break.id.size(), ad_break.content_start,
                              ad_break.duration, ad_break.resume_offset));
      }
      status = lux_player_set_server_guided_ad_breaks(handle, breaks.data(),
                                                      breaks.size(), ids.data(),
                                                      ids.size(), &accepted);
      break;
    }
    case AdTimelineModel::kClientSide: {
      std::vector<lux_client_side_ad_break> breaks;
      breaks.reserve(fixture.breaks.size());
      for (const AdTimelineBreak& ad_break : fixture.breaks) {
        breaks.push_back(
            ClientSideBreak(ad_break.id.size(), ad_break.content_start));
      }
      status = lux_player_set_client_side_ad_breaks(handle, breaks.data(),
                                                    breaks.size(), ids.data(),
                                                    ids.size(), &accepted);
      break;
    }
  }
  EXPECT_EQ(status, LUX_STATUS_OK);
  return accepted;
}

class CApiAdTimelineTest
    : public CApiTextCueTest,
      public ::testing::WithParamInterface<std::filesystem::path> {};

TEST_P(CApiAdTimelineTest, ReportsTheSharedFixtureTimeline) {
  umbra::player::conformance::AdTimelineFixture fixture;
  std::string error;
  std::ifstream stream(GetParam());
  const std::string text{std::istreambuf_iterator<char>(stream),
                         std::istreambuf_iterator<char>()};
  ASSERT_TRUE(
      umbra::player::conformance::ParseAdTimelineFixture(text, fixture, error))
      << error;
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(120);
  if (fixture.model ==
      umbra::player::conformance::AdTimelineModel::kStitchedLive) {
    source_->description.duration = penumbra::MediaTime::Infinite();
    source_->description.live = umbra::pipeline::LiveTimeline{
        .window_start = penumbra::MediaTime::FromSeconds(0),
        .edge = penumbra::MediaTime::FromSeconds(120),
        .target_latency = penumbra::TimeDelta::FromSeconds(6),
        .min_latency = penumbra::TimeDelta::FromSeconds(3),
        .max_latency = penumbra::TimeDelta::FromSeconds(12),
        .min_rate = 1.0,
        .max_rate = 1.0,
        .edge_step = penumbra::TimeDelta::FromSeconds(2),
        .segment_duration = penumbra::TimeDelta::FromSeconds(2),
        .clock_position = std::nullopt};
    source_->description.start_position = penumbra::MediaTime::FromSeconds(0);
  }
  const std::string url = "https://example.test/timeline.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEventTypes(handle_);
  ASSERT_EQ(SetFixtureBreaks(handle_, fixture), 1);

  size_t count = 0;
  ASSERT_EQ(lux_player_ad_break_count(handle_, &count), LUX_STATUS_OK);
  ASSERT_EQ(count, fixture.expected_breaks.size());
  for (size_t index = 0; index < count; ++index) {
    const auto& expected = fixture.expected_breaks[index];
    SCOPED_TRACE(expected.id);
    const ReadAdBreak actual = ReadBreakAt(handle_, index);
    EXPECT_EQ(actual.id, expected.id);
    EXPECT_DOUBLE_EQ(actual.record.start, expected.start);
    EXPECT_DOUBLE_EQ(actual.record.end, expected.end);
    EXPECT_DOUBLE_EQ(actual.record.content_start, expected.content_start);
    EXPECT_DOUBLE_EQ(actual.record.content_resume, expected.content_resume);
  }

  for (const auto& expected : fixture.expected_seeks) {
    SCOPED_TRACE(expected.target);
    ASSERT_EQ(lux_player_set_current_time(handle_, expected.target),
              LUX_STATUS_OK);
    double seconds = 0.0;
    ASSERT_EQ(lux_player_get_current_time(handle_, &seconds), LUX_STATUS_OK);
    EXPECT_DOUBLE_EQ(seconds, expected.current_time);
    ASSERT_EQ(lux_player_get_content_time(handle_, &seconds), LUX_STATUS_OK);
    EXPECT_DOUBLE_EQ(seconds, expected.content_time);
    DrainEventTypes(handle_);
  }
}

INSTANTIATE_TEST_SUITE_P(Fixtures, CApiAdTimelineTest,
                         ::testing::ValuesIn(AdTimelineFixtureFiles()),
                         AdTimelineFixtureName);

struct LegacyStitchedAdBreak {
  uint32_t struct_size;
  uint32_t id_size;
  double start;
  double duration;
};

struct LegacyAdBreak {
  uint32_t struct_size;
  uint32_t id_size;
  double start;
  double end;
  double content_start;
  double content_resume;
};

struct PolledRestriction {
  lux_ad_restriction record{};
  std::string id;
  uint8_t available = 0;
};

PolledRestriction PollRestriction(lux_handle handle) {
  PolledRestriction result;
  result.record.struct_size = sizeof(lux_ad_restriction);
  std::array<char, 16> id{};
  size_t id_size = id.size();
  EXPECT_EQ(lux_player_poll_ad_restriction(handle, &result.record, id.data(),
                                           &id_size, &result.available),
            LUX_STATUS_OK);
  result.id.assign(id.data(), id_size);
  return result;
}

TEST_F(CApiTextCueTest, StitchedBreaksCarryTheirRulesAndSkipControl) {
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  const std::string url = "https://example.test/stitched.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEventTypes(handle_);

  std::array<lux_stitched_ad_break, 2> breaks{StitchedBreak(1, 30.0, 15.0),
                                              StitchedBreak(1, 50.0, 5.0)};
  breaks[0].skip_control_offset = 5.0;
  breaks[0].has_skip_control_offset = 1;
  breaks[0].restrict_jump = 1;
  breaks[1].restrict_skip = 1;
  uint8_t accepted = 7;
  ASSERT_EQ(lux_player_set_stitched_ad_breaks(
                handle_, breaks.data(), breaks.size(), "ab", 2, &accepted),
            LUX_STATUS_OK);
  ASSERT_EQ(accepted, 1);
  const ReadAdBreak first = ReadBreakAt(handle_, 0);
  EXPECT_EQ(first.record.struct_size, sizeof(lux_ad_break));
  EXPECT_EQ(first.record.has_skip_control_offset, 1);
  EXPECT_DOUBLE_EQ(first.record.skip_control_offset, 5.0);
  EXPECT_EQ(first.record.has_skip_control_duration, 0);
  EXPECT_EQ(first.record.restrict_skip, 0);
  EXPECT_EQ(first.record.restrict_jump, 1);
  const ReadAdBreak second = ReadBreakAt(handle_, 1);
  EXPECT_EQ(second.record.has_skip_control_offset, 0);
  EXPECT_EQ(second.record.restrict_skip, 1);
  EXPECT_EQ(second.record.restrict_jump, 0);

  ASSERT_EQ(lux_player_set_ad_restrictions_enabled(handle_, 1), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_set_current_time(handle_, 30.0), LUX_STATUS_OK);
  uint8_t can_skip = 7;
  ASSERT_EQ(lux_player_can_skip_ad_break(handle_, &can_skip), LUX_STATUS_OK);
  EXPECT_EQ(can_skip, 0);
  uint8_t skipped = 7;
  ASSERT_EQ(lux_player_skip_ad_break(handle_, &skipped), LUX_STATUS_OK);
  EXPECT_EQ(skipped, 0);
  ASSERT_EQ(lux_player_set_current_time(handle_, 36.0), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_can_skip_ad_break(handle_, &can_skip), LUX_STATUS_OK);
  EXPECT_EQ(can_skip, 1);
  ASSERT_EQ(lux_player_skip_ad_break(handle_, &skipped), LUX_STATUS_OK);
  EXPECT_EQ(skipped, 1);
  double seconds = 0.0;
  ASSERT_EQ(lux_player_get_current_time(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 45.0);

  ASSERT_EQ(lux_player_set_current_time(handle_, 50.0), LUX_STATUS_OK);
  EXPECT_EQ(lux_player_set_current_time(handle_, 54.0),
            LUX_STATUS_INVALID_ARGUMENT);
  ASSERT_EQ(lux_player_get_current_time(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 50.0);
  EXPECT_EQ(lux_player_set_playback_rate(handle_, 2.0),
            LUX_STATUS_INVALID_ARGUMENT);
  ASSERT_EQ(lux_player_get_playback_rate(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 1.0);

  std::array<char, 1> tiny{};
  size_t id_size = 0;
  lux_ad_restriction record{};
  record.struct_size = sizeof(record);
  uint8_t available = 7;
  ASSERT_EQ(lux_player_poll_ad_restriction(handle_, &record, tiny.data(),
                                           &id_size, &available),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(available, 1);
  EXPECT_EQ(id_size, 1U);
  const PolledRestriction seek = PollRestriction(handle_);
  ASSERT_EQ(seek.available, 1);
  EXPECT_EQ(seek.record.kind, LUX_AD_RESTRICTION_SEEK);
  EXPECT_EQ(seek.id, "b");
  EXPECT_EQ(seek.record.break_id_size, 1U);
  EXPECT_DOUBLE_EQ(seek.record.requested, 54.0);
  const PolledRestriction rate = PollRestriction(handle_);
  ASSERT_EQ(rate.available, 1);
  EXPECT_EQ(rate.record.kind, LUX_AD_RESTRICTION_PLAYBACK_RATE);
  EXPECT_DOUBLE_EQ(rate.record.requested, 2.0);
  EXPECT_EQ(PollRestriction(handle_).available, 0);

  ASSERT_EQ(lux_player_set_ad_restrictions_enabled(handle_, 0), LUX_STATUS_OK);
  EXPECT_EQ(lux_player_set_current_time(handle_, 54.0),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(PollRestriction(handle_).available, 0);
}

TEST_F(CApiTextCueTest, AdBreakRecordsFromOlderCallersStillWork) {
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  const std::string url = "https://example.test/stitched.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEventTypes(handle_);

  const std::array<LegacyStitchedAdBreak, 2> legacy{
      LegacyStitchedAdBreak{.struct_size = sizeof(LegacyStitchedAdBreak),
                            .id_size = 1,
                            .start = 0.0,
                            .duration = 10.0},
      LegacyStitchedAdBreak{.struct_size = sizeof(LegacyStitchedAdBreak),
                            .id_size = 1,
                            .start = 30.0,
                            .duration = 15.0}};
  uint8_t accepted = 7;
  ASSERT_EQ(lux_player_set_stitched_ad_breaks(
                handle_,
                reinterpret_cast<const lux_stitched_ad_break*>(legacy.data()),
                legacy.size(), "ab", 2, &accepted),
            LUX_STATUS_OK);
  ASSERT_EQ(accepted, 1);

  lux_ad_break full{};
  std::memset(&full, 0xAB, sizeof(full));
  full.struct_size = sizeof(LegacyAdBreak);
  std::array<char, 4> id{};
  size_t id_size = id.size();
  ASSERT_EQ(lux_player_ad_break_at(handle_, 1, &full, id.data(), &id_size),
            LUX_STATUS_OK);
  EXPECT_EQ(full.struct_size, sizeof(LegacyAdBreak));
  EXPECT_EQ(std::string(id.data(), id_size), "b");
  EXPECT_DOUBLE_EQ(full.start, 30.0);
  EXPECT_DOUBLE_EQ(full.end, 45.0);
  EXPECT_DOUBLE_EQ(full.content_start, 20.0);
  EXPECT_EQ(full.has_skip_control_offset, 0xAB);
  EXPECT_EQ(full.restrict_jump, 0xAB);
}

TEST_F(CApiTextCueTest, AdBreakRecordsWithoutTailPaddingAreReadAtTheirStride) {
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  const std::string url = "https://example.test/stitched.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEventTypes(handle_);

  std::array<lux_stitched_ad_break, 2> breaks{StitchedBreak(1, 0.0, 10.0),
                                              StitchedBreak(1, 30.0, 15.0)};
  for (lux_stitched_ad_break& record : breaks) {
    record.struct_size =
        static_cast<uint32_t>(offsetof(lux_stitched_ad_break, restrict_jump) +
                              sizeof(record.restrict_jump));
  }
  breaks[1].restrict_jump = 1;
  uint8_t accepted = 7;
  ASSERT_EQ(lux_player_set_stitched_ad_breaks(
                handle_, breaks.data(), breaks.size(), "ab", 2, &accepted),
            LUX_STATUS_OK);
  ASSERT_EQ(accepted, 1);
  const ReadAdBreak second = ReadBreakAt(handle_, 1);
  EXPECT_EQ(second.id, "b");
  EXPECT_DOUBLE_EQ(second.record.start, 30.0);
  EXPECT_EQ(second.record.restrict_jump, 1);
}

TEST_F(CApiTextCueTest, AdRuleEntryPointsRejectInvalidArgumentsAndThreads) {
  uint8_t accepted = 9;
  std::array<lux_stitched_ad_break, 2> breaks{StitchedBreak(1, 0.0, 5.0),
                                              StitchedBreak(1, 10.0, 5.0)};
  breaks[1].restrict_skip = 2;
  EXPECT_EQ(lux_player_set_stitched_ad_breaks(handle_, breaks.data(), 2, "ab",
                                              2, &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  breaks[1].restrict_skip = 0;
  breaks[1].struct_size = sizeof(LegacyStitchedAdBreak);
  EXPECT_EQ(lux_player_set_stitched_ad_breaks(handle_, breaks.data(), 2, "ab",
                                              2, &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  breaks[0].struct_size = sizeof(LegacyStitchedAdBreak) - 8;
  EXPECT_EQ(lux_player_set_stitched_ad_breaks(handle_, breaks.data(), 1, "a", 1,
                                              &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  lux_server_guided_ad_break interstitial =
      InterstitialBreak(1, 0.0, 5.0, std::nullopt);
  interstitial.has_skip_control_duration = 3;
  EXPECT_EQ(lux_player_set_server_guided_ad_breaks(handle_, &interstitial, 1,
                                                   "a", 1, &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(accepted, 9);

  uint8_t flag = 9;
  lux_ad_restriction record{};
  record.struct_size = sizeof(record);
  size_t id_size = 0;
  uint8_t available = 9;
  EXPECT_EQ(lux_player_can_skip_ad_break(0, &flag), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_skip_ad_break(0, &flag), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_set_ad_restrictions_enabled(0, 1),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(
      lux_player_poll_ad_restriction(0, &record, nullptr, &id_size, &available),
      LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_can_skip_ad_break(handle_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_skip_ad_break(handle_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_poll_ad_restriction(handle_, nullptr, nullptr, &id_size,
                                           &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_poll_ad_restriction(handle_, &record, nullptr, nullptr,
                                           &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_poll_ad_restriction(handle_, &record, nullptr, &id_size,
                                           nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  id_size = 1;
  EXPECT_EQ(lux_player_poll_ad_restriction(handle_, &record, nullptr, &id_size,
                                           &available),
            LUX_STATUS_INVALID_ARGUMENT);
  id_size = 0;
  record.struct_size = sizeof(record) - 1;
  EXPECT_EQ(lux_player_poll_ad_restriction(handle_, &record, nullptr, &id_size,
                                           &available),
            LUX_STATUS_INVALID_ARGUMENT);
  record.struct_size = sizeof(record);
  std::vector<lux_status> statuses;
  std::thread([&] {
    statuses.push_back(lux_player_can_skip_ad_break(handle_, &flag));
    statuses.push_back(lux_player_skip_ad_break(handle_, &flag));
    statuses.push_back(lux_player_set_ad_restrictions_enabled(handle_, 1));
    statuses.push_back(lux_player_poll_ad_restriction(handle_, &record, nullptr,
                                                      &id_size, &available));
  }).join();
  EXPECT_EQ(statuses, std::vector<lux_status>(4, LUX_STATUS_WRONG_THREAD));
  EXPECT_EQ(flag, 9);
  EXPECT_EQ(available, 9);
}

struct ProviderMapping {
  uint8_t has_mapping = 1;
  std::string break_id = "dai";
  int releases = 0;
};

ProviderMapping* MappingOf(void* user_data) {
  return static_cast<ProviderMapping*>(user_data);
}

lux_ad_time_mapping ProviderMappingRecord(ProviderMapping& state) {
  lux_ad_time_mapping mapping{};
  mapping.struct_size = sizeof(lux_ad_time_mapping);
  mapping.user_data = &state;
  mapping.has_mapping = [](void* user_data) -> uint8_t {
    return MappingOf(user_data)->has_mapping;
  };
  mapping.content_time_for_stream_time = [](void*, double stream_time) {
    if (stream_time < 20.0) {
      return stream_time;
    }
    return stream_time < 30.0 ? 20.0 : stream_time - 10.0;
  };
  mapping.stream_time_for_content_time = [](void*, double content_time) {
    return content_time < 20.0 ? content_time : content_time + 10.0;
  };
  mapping.previous_break_for_stream_time =
      [](void* user_data, double stream_time, lux_ad_break* ad_break, char* id,
         size_t id_capacity) -> uint8_t {
    const std::string& break_id = MappingOf(user_data)->break_id;
    if (stream_time < 20.0) {
      return 0;
    }
    ad_break->id_size = static_cast<uint32_t>(break_id.size());
    std::copy_n(break_id.data(), std::min(break_id.size(), id_capacity), id);
    ad_break->start = 20.0;
    ad_break->end = 30.0;
    ad_break->content_start = 20.0;
    ad_break->content_resume = 20.0;
    return 1;
  };
  mapping.release = [](void* user_data) { ++MappingOf(user_data)->releases; };
  return mapping;
}

std::optional<std::string> CurrentBreakId(lux_handle handle) {
  lux_ad_break current{};
  current.struct_size = sizeof(lux_ad_break);
  std::string id(16, '\0');
  size_t id_size = id.size();
  uint8_t available = 7;
  EXPECT_EQ(lux_player_get_current_ad_break(handle, &current, id.data(),
                                            &id_size, &available),
            LUX_STATUS_OK);
  if (available == 0) {
    return std::nullopt;
  }
  return id.substr(0, id_size);
}

double ContentTime(lux_handle handle) {
  double seconds = -1.0;
  EXPECT_EQ(lux_player_get_content_time(handle, &seconds), LUX_STATUS_OK);
  return seconds;
}

TEST_F(CApiTextCueTest, AProviderTimeMappingAnswersContentTimeAndSnapsBack) {
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  const std::string url = "https://example.test/dai.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEventTypes(handle_);

  ProviderMapping state;
  const lux_ad_time_mapping mapping = ProviderMappingRecord(state);
  ASSERT_EQ(lux_player_set_ad_time_mapping(handle_, &mapping), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_set_current_time(handle_, 25.0), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(ContentTime(handle_), 20.0);
  EXPECT_EQ(CurrentBreakId(handle_), "dai");
  double break_time = 0.0;
  ASSERT_EQ(lux_player_get_current_ad_break_time(handle_, &break_time),
            LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(break_time, 0.0);
  double current_time = 0.0;
  ASSERT_EQ(lux_player_get_current_time(handle_, &current_time), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(current_time, 20.0);

  ASSERT_EQ(lux_player_set_current_time(handle_, 40.0), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(ContentTime(handle_), 30.0);
  EXPECT_EQ(CurrentBreakId(handle_), std::nullopt);

  state.has_mapping = 0;
  EXPECT_DOUBLE_EQ(ContentTime(handle_), 40.0);
  state.has_mapping = 1;
  state.break_id = std::string(300, 'x');
  ASSERT_EQ(lux_player_set_current_time(handle_, 25.0), LUX_STATUS_OK);
  EXPECT_EQ(CurrentBreakId(handle_), std::nullopt);
  EXPECT_EQ(state.releases, 0);

  ASSERT_EQ(lux_player_set_ad_time_mapping(handle_, nullptr), LUX_STATUS_OK);
  EXPECT_EQ(state.releases, 1);
  EXPECT_DOUBLE_EQ(ContentTime(handle_), 25.0);

  ProviderMapping replaced;
  const lux_ad_time_mapping second = ProviderMappingRecord(replaced);
  ASSERT_EQ(lux_player_set_ad_time_mapping(handle_, &second), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_set_ad_time_mapping(handle_, &mapping), LUX_STATUS_OK);
  EXPECT_EQ(replaced.releases, 1);
  ASSERT_EQ(lux_player_destroy(handle_), LUX_STATUS_OK);
  handle_ = 0;
  EXPECT_EQ(state.releases, 2);
}

TEST_F(CApiTextCueTest, AdTimeMappingRejectsInvalidRecordsAndThreads) {
  ProviderMapping state;
  lux_ad_time_mapping mapping = ProviderMappingRecord(state);
  EXPECT_EQ(lux_player_set_ad_time_mapping(0, &mapping),
            LUX_STATUS_INVALID_HANDLE);
  mapping.struct_size = sizeof(lux_ad_time_mapping) - 1;
  EXPECT_EQ(lux_player_set_ad_time_mapping(handle_, &mapping),
            LUX_STATUS_INVALID_ARGUMENT);
  mapping = ProviderMappingRecord(state);
  mapping.previous_break_for_stream_time = nullptr;
  EXPECT_EQ(lux_player_set_ad_time_mapping(handle_, &mapping),
            LUX_STATUS_INVALID_ARGUMENT);
  mapping = ProviderMappingRecord(state);
  mapping.has_mapping = nullptr;
  EXPECT_EQ(lux_player_set_ad_time_mapping(handle_, &mapping),
            LUX_STATUS_INVALID_ARGUMENT);
  mapping = ProviderMappingRecord(state);
  lux_status status = LUX_STATUS_OK;
  std::thread([&] {
    status = lux_player_set_ad_time_mapping(handle_, &mapping);
  }).join();
  EXPECT_EQ(status, LUX_STATUS_WRONG_THREAD);
  EXPECT_EQ(state.releases, 0);
  mapping.release = nullptr;
  ASSERT_EQ(lux_player_set_ad_time_mapping(handle_, &mapping), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_set_ad_time_mapping(handle_, nullptr), LUX_STATUS_OK);
  EXPECT_EQ(state.releases, 0);
}

TEST_F(CApiTextCueTest, ServerGuidedAdBreaksReportContentTime) {
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  const std::string url = "https://example.test/interstitials.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEventTypes(handle_);

  const std::string ids = "premid";
  const std::array<lux_server_guided_ad_break, 2> breaks{
      InterstitialBreak(3, 0.0, 10.0, 0.0),
      InterstitialBreak(3, 20.0, 15.0, std::nullopt)};
  uint8_t accepted = 7;
  ASSERT_EQ(lux_player_set_server_guided_ad_breaks(handle_, breaks.data(),
                                                   breaks.size(), ids.data(),
                                                   ids.size(), &accepted),
            LUX_STATUS_OK);
  EXPECT_EQ(accepted, 1);

  double seconds = 0.0;
  ASSERT_EQ(lux_player_get_duration(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 50.0);
  size_t count = 0;
  ASSERT_EQ(lux_player_ad_break_count(handle_, &count), LUX_STATUS_OK);
  ASSERT_EQ(count, 2U);
  const ReadAdBreak mid = ReadBreakAt(handle_, 1);
  EXPECT_EQ(mid.id, "mid");
  EXPECT_DOUBLE_EQ(mid.record.start, 30.0);
  EXPECT_DOUBLE_EQ(mid.record.end, 45.0);
  EXPECT_DOUBLE_EQ(mid.record.content_start, 20.0);
  EXPECT_DOUBLE_EQ(mid.record.content_resume, 35.0);

  ASSERT_EQ(lux_player_set_current_time(handle_, 40.0), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_get_current_time(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 40.0);
  ASSERT_EQ(lux_player_get_content_time(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 40.0);

  const std::array<lux_server_guided_ad_break, 1> backwards{
      InterstitialBreak(1, 5.0, 5.0, -1.0)};
  accepted = 7;
  ASSERT_EQ(lux_player_set_server_guided_ad_breaks(
                handle_, backwards.data(), backwards.size(), "a", 1, &accepted),
            LUX_STATUS_OK);
  EXPECT_EQ(accepted, 0);
  ASSERT_EQ(lux_player_ad_break_count(handle_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 2U);

  ASSERT_EQ(lux_player_set_server_guided_ad_breaks(handle_, nullptr, 0, nullptr,
                                                   0, &accepted),
            LUX_STATUS_OK);
  EXPECT_EQ(accepted, 1);
  ASSERT_EQ(lux_player_get_duration(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 60.0);
}

TEST_F(CApiTextCueTest, ClientSideAdBreaksReportTheBreakThatPlays) {
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  const std::string url = "https://example.test/content.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEventTypes(handle_);

  const std::string ids = "postpre";
  const std::array<lux_client_side_ad_break, 2> breaks{
      ClientSideBreak(4, std::numeric_limits<double>::infinity()),
      ClientSideBreak(3, 0.0)};
  uint8_t accepted = 7;
  ASSERT_EQ(lux_player_set_client_side_ad_breaks(handle_, breaks.data(),
                                                 breaks.size(), ids.data(),
                                                 ids.size(), &accepted),
            LUX_STATUS_OK);
  EXPECT_EQ(accepted, 1);
  size_t count = 0;
  ASSERT_EQ(lux_player_ad_break_count(handle_, &count), LUX_STATUS_OK);
  ASSERT_EQ(count, 2U);
  EXPECT_EQ(ReadBreakAt(handle_, 0).id, "pre");
  const ReadAdBreak post = ReadBreakAt(handle_, 1);
  EXPECT_EQ(post.id, "post");
  EXPECT_TRUE(std::isinf(post.record.content_start));
  double seconds = 0.0;
  ASSERT_EQ(lux_player_get_duration(handle_, &seconds), LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 60.0);

  ASSERT_EQ(
      lux_player_report_client_side_ad_break(handle_, "pre", 3, 2.5, &accepted),
      LUX_STATUS_OK);
  EXPECT_EQ(accepted, 1);
  ASSERT_EQ(lux_player_get_current_ad_break_time(handle_, &seconds),
            LUX_STATUS_OK);
  EXPECT_DOUBLE_EQ(seconds, 2.5);
  lux_ad_break current{};
  current.struct_size = sizeof(lux_ad_break);
  std::string id(8, '\0');
  size_t id_size = id.size();
  uint8_t available = 7;
  ASSERT_EQ(lux_player_get_current_ad_break(handle_, &current, id.data(),
                                            &id_size, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 1);
  EXPECT_EQ(id.substr(0, id_size), "pre");

  ASSERT_EQ(
      lux_player_report_client_side_ad_break(handle_, "mid", 3, 1.0, &accepted),
      LUX_STATUS_OK);
  EXPECT_EQ(accepted, 0);
  ASSERT_EQ(lux_player_end_client_side_ad_break(handle_), LUX_STATUS_OK);
  id_size = id.size();
  ASSERT_EQ(lux_player_get_current_ad_break(handle_, &current, id.data(),
                                            &id_size, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 0);

  const std::array<lux_client_side_ad_break, 2> repeated{
      ClientSideBreak(1, 5.0), ClientSideBreak(1, 10.0)};
  ASSERT_EQ(lux_player_set_client_side_ad_breaks(
                handle_, repeated.data(), repeated.size(), "aa", 2, &accepted),
            LUX_STATUS_OK);
  EXPECT_EQ(accepted, 0);
  ASSERT_EQ(lux_player_ad_break_count(handle_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 2U);
}

TEST_F(CApiTextCueTest, AdModelEntryPointsRejectInvalidArgumentsAndThreads) {
  uint8_t accepted = 9;
  const lux_server_guided_ad_break guided =
      InterstitialBreak(2, 0.0, 5.0, std::nullopt);
  const lux_client_side_ad_break client = ClientSideBreak(2, 0.0);
  EXPECT_EQ(
      lux_player_set_server_guided_ad_breaks(0, &guided, 1, "ab", 2, &accepted),
      LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(
      lux_player_set_client_side_ad_breaks(0, &client, 1, "ab", 2, &accepted),
      LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_report_client_side_ad_break(0, "ab", 2, 0.0, &accepted),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_end_client_side_ad_break(0), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_set_server_guided_ad_breaks(handle_, &guided, 1, "ab", 2,
                                                   nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_set_server_guided_ad_breaks(handle_, nullptr, 1, "ab", 2,
                                                   &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_set_server_guided_ad_breaks(handle_, &guided, 1, "abc",
                                                   3, &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  lux_server_guided_ad_break flagged = guided;
  flagged.has_resume_offset = 2;
  EXPECT_EQ(lux_player_set_server_guided_ad_breaks(handle_, &flagged, 1, "ab",
                                                   2, &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  lux_server_guided_ad_break small_guided = guided;
  small_guided.struct_size = 4;
  EXPECT_EQ(lux_player_set_server_guided_ad_breaks(handle_, &small_guided, 1,
                                                   "ab", 2, &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_set_client_side_ad_breaks(handle_, &client, 1, "ab", 2,
                                                 nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_set_client_side_ad_breaks(handle_, &client, 1, "a", 1,
                                                 &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  lux_client_side_ad_break small_client = client;
  small_client.struct_size = 4;
  EXPECT_EQ(lux_player_set_client_side_ad_breaks(handle_, &small_client, 1,
                                                 "ab", 2, &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_report_client_side_ad_break(handle_, nullptr, 2, 0.0,
                                                   &accepted),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(
      lux_player_report_client_side_ad_break(handle_, "ab", 2, 0.0, nullptr),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(accepted, 9);
  std::vector<lux_status> statuses;
  std::thread other([&] {
    statuses.push_back(lux_player_set_server_guided_ad_breaks(
        handle_, &guided, 1, "ab", 2, &accepted));
    statuses.push_back(lux_player_set_client_side_ad_breaks(
        handle_, &client, 1, "ab", 2, &accepted));
    statuses.push_back(lux_player_report_client_side_ad_break(handle_, "ab", 2,
                                                              0.0, &accepted));
    statuses.push_back(lux_player_end_client_side_ad_break(handle_));
  });
  other.join();
  EXPECT_EQ(statuses, std::vector<lux_status>(4, LUX_STATUS_WRONG_THREAD));
  EXPECT_EQ(accepted, 9);
}

TEST_F(CApiTextCueTest, DatesReportWallClockMappingInMilliseconds) {
  int64_t milliseconds = 123;
  uint8_t available = 7;
  ASSERT_EQ(lux_player_get_start_date(handle_, &milliseconds, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
  EXPECT_EQ(milliseconds, 0);
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(10);
  source_->timeline_start = absl::FromUnixMillis(1'704'067'200'375);
  const std::string url = "https://example.test/live.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEntries(handle_);
  milliseconds = 123;
  ASSERT_EQ(lux_player_get_start_date(handle_, &milliseconds, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 1);
  EXPECT_EQ(milliseconds, 1'704'067'200'375);
  ASSERT_EQ(lux_player_date_at(handle_, 2.625, &milliseconds, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 1);
  EXPECT_EQ(milliseconds, 1'704'067'203'000);
  ASSERT_EQ(lux_player_date_at(handle_, -1.0, &milliseconds, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
  EXPECT_EQ(milliseconds, 0);
  ASSERT_EQ(
      lux_player_date_at(handle_, std::nan(""), &milliseconds, &available),
      LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
  source_->timeline_start.reset();
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEntries(handle_);
  ASSERT_EQ(lux_player_get_start_date(handle_, &milliseconds, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
}

TEST_F(CApiTextCueTest, TimedMetadataReachesTheCallerOnceEnabled) {
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(10);
  const std::string url = "https://example.test/live.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEntries(handle_);
  ASSERT_TRUE(static_cast<bool>(timed_metadata_));
  umbra::player::TimedMetadata emsg;
  emsg.kind = umbra::player::TimedMetadataKind::kEmsg;
  emsg.scheme = "urn:example:ads";
  emsg.value = "7";
  emsg.id = 98;
  emsg.start_time = 0.0;
  emsg.duration = 2.0;
  emsg.payload = {1, 2, 3};
  timed_metadata_(emsg);
  lux_timed_metadata metadata{};
  metadata.struct_size = sizeof(metadata);
  std::array<uint8_t, 64> data{};
  size_t data_size = data.size();
  uint8_t available = 9;
  ASSERT_EQ(lux_player_poll_timed_metadata(handle_, &metadata, data.data(),
                                           &data_size, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
  ASSERT_EQ(lux_player_set_timed_metadata_enabled(handle_, 1), LUX_STATUS_OK);
  ASSERT_EQ(lux_player_set_timed_metadata_enabled(handle_, 1), LUX_STATUS_OK);
  emsg.id = 99;
  timed_metadata_(emsg);
  umbra::player::TimedMetadata id3;
  id3.kind = umbra::player::TimedMetadataKind::kId3;
  id3.start_time = std::nan("");
  id3.payload = {'I', 'D', '3'};
  timed_metadata_(id3);
  data_size = 0;
  ASSERT_EQ(lux_player_poll_timed_metadata(handle_, &metadata, nullptr,
                                           &data_size, &available),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(available, 1);
  EXPECT_EQ(data_size, 3U);
  data_size = data.size();
  ASSERT_EQ(lux_player_poll_timed_metadata(handle_, &metadata, data.data(),
                                           &data_size, &available),
            LUX_STATUS_OK);
  ASSERT_EQ(available, 1);
  EXPECT_EQ(metadata.struct_size, sizeof(metadata));
  EXPECT_EQ(metadata.kind, LUX_TIMED_METADATA_ID3);
  EXPECT_EQ(metadata.scheme_size, 0U);
  EXPECT_EQ(metadata.value_size, 0U);
  EXPECT_EQ(metadata.payload_size, 3U);
  EXPECT_TRUE(std::isnan(metadata.start_time));
  EXPECT_TRUE(std::isnan(metadata.duration));
  EXPECT_EQ(std::string(data.begin(), std::next(data.begin(), 3)), "ID3");
  data_size = data.size();
  ASSERT_EQ(lux_player_poll_timed_metadata(handle_, &metadata, data.data(),
                                           &data_size, &available),
            LUX_STATUS_OK);
  ASSERT_EQ(available, 1);
  EXPECT_EQ(metadata.kind, LUX_TIMED_METADATA_EMSG);
  EXPECT_EQ(metadata.id, 99U);
  EXPECT_EQ(metadata.scheme_size, 15U);
  EXPECT_EQ(metadata.value_size, 1U);
  EXPECT_EQ(metadata.payload_size, 3U);
  EXPECT_EQ(metadata.start_time, 0.0);
  EXPECT_EQ(metadata.duration, 2.0);
  EXPECT_EQ(data_size, 19U);
  EXPECT_EQ(std::string(data.begin(), std::next(data.begin(), 16)),
            "urn:example:ads7");
  EXPECT_EQ(data[16], 1);
  EXPECT_EQ(data[18], 3);
  data_size = data.size();
  ASSERT_EQ(lux_player_poll_timed_metadata(handle_, &metadata, data.data(),
                                           &data_size, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
  EXPECT_EQ(data_size, 0U);
  ASSERT_EQ(lux_player_set_timed_metadata_enabled(handle_, 0), LUX_STATUS_OK);
  id3.start_time = 0.0;
  timed_metadata_(id3);
  data_size = data.size();
  ASSERT_EQ(lux_player_poll_timed_metadata(handle_, &metadata, data.data(),
                                           &data_size, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
}

TEST_F(CApiTextCueTest, TimedMetadataEntryPointsRejectInvalidArguments) {
  lux_timed_metadata metadata{};
  metadata.struct_size = sizeof(metadata);
  std::array<uint8_t, 4> data{};
  size_t data_size = data.size();
  uint8_t available = 0;
  EXPECT_EQ(lux_player_set_timed_metadata_enabled(0, 1),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_poll_timed_metadata(0, &metadata, data.data(),
                                           &data_size, &available),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_poll_timed_metadata(handle_, nullptr, data.data(),
                                           &data_size, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_poll_timed_metadata(handle_, &metadata, nullptr,
                                           &data_size, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_poll_timed_metadata(handle_, &metadata, data.data(),
                                           nullptr, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_poll_timed_metadata(handle_, &metadata, data.data(),
                                           &data_size, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  metadata.struct_size = sizeof(metadata) - 1;
  EXPECT_EQ(lux_player_poll_timed_metadata(handle_, &metadata, data.data(),
                                           &data_size, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  metadata.struct_size = sizeof(metadata);
  lux_status enable_status = LUX_STATUS_OK;
  lux_status poll_status = LUX_STATUS_OK;
  std::thread([&] {
    enable_status = lux_player_set_timed_metadata_enabled(handle_, 1);
    poll_status = lux_player_poll_timed_metadata(
        handle_, &metadata, data.data(), &data_size, &available);
  }).join();
  EXPECT_EQ(enable_status, LUX_STATUS_WRONG_THREAD);
  EXPECT_EQ(poll_status, LUX_STATUS_WRONG_THREAD);
}

TEST_F(CApiTextCueTest, DatesRoundTowardsEarlierMilliseconds) {
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(10);
  source_->timeline_start = absl::FromUnixMicros(-1'500);
  const std::string url = "https://example.test/live.m3u8";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  DrainEntries(handle_);
  int64_t milliseconds = 0;
  uint8_t available = 0;
  ASSERT_EQ(lux_player_get_start_date(handle_, &milliseconds, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 1);
  EXPECT_EQ(milliseconds, -2);
}

TEST_F(CApiTextCueTest, DateEntryPointsRejectInvalidArgumentsAndThreads) {
  int64_t milliseconds = 55;
  uint8_t available = 9;
  EXPECT_EQ(lux_player_get_start_date(0, &milliseconds, &available),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_date_at(0, 0.0, &milliseconds, &available),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_get_start_date(handle_, nullptr, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_get_start_date(handle_, &milliseconds, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_date_at(handle_, 0.0, nullptr, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_date_at(handle_, 0.0, &milliseconds, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  lux_status start_status = LUX_STATUS_OK;
  lux_status date_status = LUX_STATUS_OK;
  std::thread other([&] {
    start_status =
        lux_player_get_start_date(handle_, &milliseconds, &available);
    date_status = lux_player_date_at(handle_, 0.0, &milliseconds, &available);
  });
  other.join();
  EXPECT_EQ(start_status, LUX_STATUS_WRONG_THREAD);
  EXPECT_EQ(date_status, LUX_STATUS_WRONG_THREAD);
  EXPECT_EQ(milliseconds, 55);
  EXPECT_EQ(available, 9);
}

TEST_F(CApiTextCueTest, AddsATextTrackFromAUrlAndFillsItWhenTheDownloadEnds) {
  const std::string url = "https://example.test/subtitles.srt";
  lux_track_handle added = 0;
  ASSERT_EQ(lux_player_add_text_track_from_url(handle_, LUX_TEXT_TRACK_CAPTIONS,
                                               url.data(), url.size(),
                                               "Deutsch", 7, "de", 2, &added),
            LUX_STATUS_OK);
  ASSERT_NE(added, 0U);
  EXPECT_EQ(loaded_urls_, std::vector<std::string>{url});
  EXPECT_GT(loaded_max_bytes_, 0U);
  uint32_t kind = 99;
  ASSERT_EQ(lux_text_track_get_kind(added, &kind), LUX_STATUS_OK);
  EXPECT_EQ(kind, static_cast<uint32_t>(LUX_TEXT_TRACK_CAPTIONS));
  size_t count = 0;
  ASSERT_EQ(lux_player_text_track_count(handle_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 2U);
  const auto loaded = player_->text_tracks().item(1);
  ASSERT_NE(loaded, nullptr);
  EXPECT_EQ(loaded->label(), "Deutsch");
  EXPECT_EQ(loaded->language(), "de");
  EXPECT_TRUE(loaded->cues().empty());
  ASSERT_TRUE(static_cast<bool>(text_done_));
  text_done_(std::string("1\n00:00:01,000 --> 00:00:02,000\nHallo\n"));
  ASSERT_EQ(lux_player_pause(handle_), LUX_STATUS_OK);
  ASSERT_EQ(loaded->cues().size(), 1U);
  EXPECT_EQ(loaded->cues().front().runs.front().text, "Hallo");
  EXPECT_EQ(lux_text_track_release(added), LUX_STATUS_OK);
}

TEST_F(CApiTextCueTest, ARejectedDownloadRemovesTheUrlTrack) {
  const std::string url = "https://example.test/missing.srt";
  lux_track_handle added = 0;
  ASSERT_EQ(lux_player_add_text_track_from_url(
                handle_, LUX_TEXT_TRACK_SUBTITLES, url.data(), url.size(), "",
                0, "", 0, &added),
            LUX_STATUS_OK);
  size_t count = 0;
  ASSERT_EQ(lux_player_text_track_count(handle_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 2U);
  text_done_(absl::NotFoundError("missing"));
  ASSERT_EQ(lux_player_text_track_count(handle_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 1U);
  lux_track_handle remaining = 0;
  ASSERT_EQ(lux_player_text_track_at(handle_, 0, &remaining), LUX_STATUS_OK);
  EXPECT_EQ(lux_text_track_release(remaining), LUX_STATUS_OK);
  EXPECT_EQ(lux_player_text_track_at(handle_, 1, &remaining),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_text_track_release(added), LUX_STATUS_OK);
}

TEST_F(CApiTextCueTest, AddingAUrlTrackRejectsInvalidArguments) {
  const std::string url = "https://example.test/subtitles.vtt";
  lux_track_handle added = 77;
  EXPECT_EQ(lux_player_add_text_track_from_url(0, LUX_TEXT_TRACK_SUBTITLES,
                                               url.data(), url.size(), "", 0,
                                               "", 0, &added),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_add_text_track_from_url(
                handle_, LUX_TEXT_TRACK_METADATA + 1, url.data(), url.size(),
                "", 0, "", 0, &added),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(
      lux_player_add_text_track_from_url(handle_, LUX_TEXT_TRACK_SUBTITLES,
                                         nullptr, 0, "", 0, "", 0, &added),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(
      lux_player_add_text_track_from_url(handle_, LUX_TEXT_TRACK_SUBTITLES,
                                         url.data(), 0, "", 0, "", 0, &added),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_add_text_track_from_url(
                handle_, LUX_TEXT_TRACK_SUBTITLES, url.data(), url.size(),
                nullptr, 0, "", 0, &added),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_add_text_track_from_url(
                handle_, LUX_TEXT_TRACK_SUBTITLES, url.data(), url.size(), "",
                0, nullptr, 0, &added),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_add_text_track_from_url(
                handle_, LUX_TEXT_TRACK_SUBTITLES, url.data(), url.size(), "",
                0, "", 0, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(added, 77U);
  size_t count = 0;
  ASSERT_EQ(lux_player_text_track_count(handle_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 1U);
  EXPECT_TRUE(loaded_urls_.empty());
}

struct QueuedEvent {
  uint32_t type = 0;
  std::string detail;
};

std::vector<QueuedEvent> DrainEventsWithDetail(lux_handle player) {
  std::vector<QueuedEvent> events;
  lux_queue_entry entry{};
  entry.struct_size = sizeof(entry);
  for (;;) {
    uint8_t available = 0;
    size_t size = 0;
    std::string detail;
    lux_status status = lux_player_poll_entry_with_detail(
        player, &entry, nullptr, &size, &available);
    if (status == LUX_STATUS_BUFFER_TOO_SMALL) {
      detail.resize(size);
      status = lux_player_poll_entry_with_detail(player, &entry, detail.data(),
                                                 &size, &available);
    }
    EXPECT_EQ(status, LUX_STATUS_OK);
    if (status != LUX_STATUS_OK || available == 0) {
      return events;
    }
    if (entry.kind == LUX_QUEUE_EVENT) {
      events.push_back({.type = entry.event.type, .detail = std::move(detail)});
    }
  }
}

std::vector<std::string> EventDetails(const std::vector<QueuedEvent>& events,
                                      uint32_t type) {
  std::vector<std::string> details;
  for (const QueuedEvent& event : events) {
    if (event.type == type) {
      details.push_back(event.detail);
    }
  }
  return details;
}

void DescribeTwoRenditions(umbra::pipeline::test::SourceControl& source) {
  source.description.streams = {VideoStreamConfig()};
  source.description.audio_tracks = {
      {.id = "audio-en",
       .kind = umbra::player::AudioTrackKind::kMain,
       .label = "English",
       .language = "en",
       .enabled = true},
      {.id = "audio-es",
       .kind = umbra::player::AudioTrackKind::kDub,
       .label = "Español",
       .language = "es",
       .enabled = false}};
  source.description.video_tracks = {
      {.id = "video-low",
       .kind = umbra::player::VideoTrackKind::kMain,
       .label = "",
       .language = "",
       .selected = true,
       .height = 360,
       .bitrate_bps = 800000,
       .codec = "avc1.64001e"},
      {.id = "video-high",
       .kind = umbra::player::VideoTrackKind::kAlternative,
       .label = "HD",
       .language = "en",
       .selected = false,
       .height = 720,
       .bitrate_bps = 5000000000,
       .codec = "avc1.64001f"}};
}

void OpenTwoRenditions(lux_handle player,
                       umbra::pipeline::test::SourceControl& source) {
  DescribeTwoRenditions(source);
  const std::string url = "https://example.test/manifest.mpd";
  ASSERT_EQ(lux_player_set_source(player, url.data(), url.size()),
            LUX_STATUS_OK);
  source.CompleteOpen();
}

class CopyCipher final : public penumbra::Aes128Cipher {
 public:
  bool DecryptCtr(std::span<const uint8_t> counter,
                  std::span<const uint8_t> input,
                  std::span<uint8_t> output) override {
    static_cast<void>(counter);
    std::ranges::copy(input, output.begin());
    return true;
  }
  bool DecryptCbc(std::span<const uint8_t> iv, std::span<const uint8_t> input,
                  std::span<uint8_t> output) override {
    static_cast<void>(iv);
    std::ranges::copy(input, output.begin());
    return true;
  }
};

class CopyProvider final : public penumbra::CryptoProvider {
 public:
  std::unique_ptr<penumbra::Aes128CbcDecryptor> CreateAes128CbcDecryptor(
      std::span<const uint8_t> key, std::span<const uint8_t> iv) override {
    static_cast<void>(key);
    static_cast<void>(iv);
    return nullptr;
  }
  std::unique_ptr<penumbra::Aes128Cipher> CreateAes128Cipher(
      std::span<const uint8_t> key) override {
    return key.size() == 16 ? std::make_unique<CopyCipher>() : nullptr;
  }
};

class CApiDrmEventTest : public CApiTextCueTest {
 protected:
  CApiDrmEventTest() { crypto_ = std::make_shared<CopyProvider>(); }
};

TEST_F(CApiDrmEventTest, DrmEventsCarryTheSessionAsJsonDetail) {
  const std::array<uint8_t, 16> key_id = {0, 1, 2,  3,  4,  5,  6,  7,
                                          8, 9, 10, 11, 12, 13, 14, 15};
  const std::string licence =
      R"({"keys":[{"kty":"oct","kid":"AAECAwQFBgcICQoLDA0ODw",)"
      R"("k":"CQkJCQkJCQkJCQkJCQkJCQ"}],"type":"temporary"})";
  penumbra::test::HttpScript script;
  script.chunks.push_back(
      {.data = penumbra::SharedBytes::Copy(
           std::vector<uint8_t>(licence.begin(), licence.end())),
       .arrival_time = absl::ZeroDuration()});
  ASSERT_TRUE(port_->Http().SetScript(std::move(script)).ok());
  const std::string server = "https://license.test/clearkey";
  ASSERT_EQ(lux_settings_set(handle_, "drm.servers.org_w3_clearkey", 27,
                             server.data(), server.size()),
            LUX_STATUS_OK);
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromMilliseconds(3000);
  source_->encryption =
      penumbra::EncryptionInfo{.scheme = penumbra::EncryptionScheme::kCenc,
                               .key_id = key_id,
                               .iv = std::vector<uint8_t>(8, 1),
                               .subsamples = {},
                               .pattern = std::nullopt};
  const std::string url = "https://example.test/encrypted.mp4";
  ASSERT_EQ(lux_player_set_source(handle_, url.data(), url.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  std::vector<QueuedEvent> events = DrainEventsWithDetail(handle_);
  ASSERT_NE(port_->LatestPlayer(), nullptr);
  for (int i = 0; i < 4; ++i) {
    static_cast<void>(port_->LatestPlayer()->RequestData(7, 1));
    std::ranges::move(DrainEventsWithDetail(handle_),
                      std::back_inserter(events));
  }
  static_cast<void>(
      port_->LatestPlayer()->EmitState(penumbra::PlayerState::kReady));
  std::ranges::move(DrainEventsWithDetail(handle_), std::back_inserter(events));
  EXPECT_TRUE(EventDetails(events, LUX_EVENT_DRMSESSIONUPDATE).empty());
  for (int i = 0; i < 8; ++i) {
    std::ranges::move(DrainEventsWithDetail(handle_),
                      std::back_inserter(events));
    static_cast<void>(port_->Http().Pump());
    std::ranges::move(DrainEventsWithDetail(handle_),
                      std::back_inserter(events));
  }
  const std::vector<std::string> updates =
      EventDetails(events, LUX_EVENT_DRMSESSIONUPDATE);
  ASSERT_EQ(updates.size(), 1U);
  const std::string prefix = R"({"keySystem":"org.w3.clearkey","sessionId":")";
  const std::string suffix =
      R"(","keyStatuses":[{"keyId":"000102030405060708090a0b0c0d0e0f",)"
      R"("status":"usable"}]})";
  ASSERT_GT(updates[0].size(), prefix.size() + suffix.size());
  EXPECT_TRUE(updates[0].starts_with(prefix)) << updates[0];
  EXPECT_TRUE(updates[0].ends_with(suffix)) << updates[0];
  const std::vector<std::string> statuses =
      EventDetails(events, LUX_EVENT_KEYSTATUSCHANGE);
  ASSERT_FALSE(statuses.empty());
  EXPECT_EQ(statuses.back(), updates[0]);
}

TEST_F(CApiTextCueTest, ClearStreamsQueueNoDrmEvents) {
  OpenTwoRenditions(handle_, *source_);
  const std::vector<QueuedEvent> events = DrainEventsWithDetail(handle_);
  EXPECT_TRUE(EventDetails(events, LUX_EVENT_DRMSESSIONUPDATE).empty());
  EXPECT_TRUE(EventDetails(events, LUX_EVENT_KEYSTATUSCHANGE).empty());
}

TEST_F(CApiTextCueTest, TrackListEventsCarryTheTrackIdentifierAsDetail) {
  lux_track_handle captions = 0;
  ASSERT_EQ(lux_player_add_text_track(handle_, LUX_TEXT_TRACK_CAPTIONS, "", 0,
                                      "", 0, &captions),
            LUX_STATUS_OK);
  const std::vector<QueuedEvent> created = DrainEventsWithDetail(handle_);
  EXPECT_EQ(EventDetails(created, LUX_EVENT_TEXTTRACKADD),
            (std::vector<std::string>{""}));
  OpenTwoRenditions(handle_, *source_);
  const std::vector<QueuedEvent> opened = DrainEventsWithDetail(handle_);
  EXPECT_EQ(EventDetails(opened, LUX_EVENT_AUDIOTRACKADD),
            (std::vector<std::string>{"audio-en", "audio-es"}));
  EXPECT_EQ(EventDetails(opened, LUX_EVENT_VIDEOTRACKADD),
            (std::vector<std::string>{"video-low", "video-high"}));
  EXPECT_EQ(EventDetails(opened, LUX_EVENT_AUDIOTRACKSCHANGE).size(), 1U);
  EXPECT_EQ(EventDetails(opened, LUX_EVENT_VIDEOTRACKSCHANGE).size(), 1U);

  uint8_t selected = 7;
  ASSERT_EQ(lux_player_select_audio_track(handle_, "audio-es", 8, &selected),
            LUX_STATUS_OK);
  EXPECT_EQ(selected, 1);
  const std::vector<QueuedEvent> changed = DrainEventsWithDetail(handle_);
  EXPECT_EQ(EventDetails(changed, LUX_EVENT_AUDIOTRACKSCHANGE),
            (std::vector<std::string>{""}));

  source_->description.audio_tracks.pop_back();
  const std::string next = "https://example.test/next.mpd";
  ASSERT_EQ(lux_player_set_source(handle_, next.data(), next.size()),
            LUX_STATUS_OK);
  source_->CompleteOpen();
  const std::vector<QueuedEvent> reopened = DrainEventsWithDetail(handle_);
  EXPECT_EQ(EventDetails(reopened, LUX_EVENT_AUDIOTRACKREMOVE),
            (std::vector<std::string>{"audio-es"}));
  EXPECT_TRUE(EventDetails(reopened, LUX_EVENT_VIDEOTRACKREMOVE).empty());
}

TEST_F(CApiTextCueTest, TextTrackModeChangesFireOneListChange) {
  lux_track_handle added = 0;
  ASSERT_EQ(lux_player_add_text_track(handle_, LUX_TEXT_TRACK_CAPTIONS, "", 0,
                                      "", 0, &added),
            LUX_STATUS_OK);
  static_cast<void>(DrainEventTypes(handle_));
  const auto changes_after = [this, added](uint32_t mode) {
    EXPECT_EQ(lux_text_track_set_mode(added, mode), LUX_STATUS_OK);
    return std::ranges::count(DrainEventTypes(handle_),
                              uint32_t{LUX_EVENT_TEXTTRACKSCHANGE});
  };
  EXPECT_EQ(changes_after(LUX_TEXT_TRACK_DISABLED), 0);
  EXPECT_EQ(changes_after(LUX_TEXT_TRACK_SHOWING), 1);
  EXPECT_EQ(changes_after(LUX_TEXT_TRACK_SHOWING), 0);
  EXPECT_EQ(changes_after(LUX_TEXT_TRACK_HIDDEN), 1);
  EXPECT_EQ(changes_after(LUX_TEXT_TRACK_DISABLED), 1);
}

TEST_F(CApiTextCueTest, TextTrackListEventsReachThePlainEventPoll) {
  lux_track_handle added = 0;
  ASSERT_EQ(lux_player_add_text_track(handle_, LUX_TEXT_TRACK_CAPTIONS, "", 0,
                                      "", 0, &added),
            LUX_STATUS_OK);
  ASSERT_EQ(lux_text_track_set_mode(added, LUX_TEXT_TRACK_SHOWING),
            LUX_STATUS_OK);
  std::vector<uint32_t> types;
  lux_event event{};
  event.struct_size = sizeof(event);
  uint8_t available = 0;
  for (;;) {
    ASSERT_EQ(lux_player_poll_event(handle_, &event, &available),
              LUX_STATUS_OK);
    if (available == 0) {
      break;
    }
    types.push_back(event.type);
  }
  EXPECT_EQ(std::ranges::count(types, uint32_t{LUX_EVENT_TEXTTRACKADD}), 1);
  EXPECT_GE(std::ranges::count(types, uint32_t{LUX_EVENT_TEXTTRACKSCHANGE}), 1);
  ASSERT_TRUE(player_->text_tracks().Remove(text_track_->id()));
  types = DrainEventTypes(handle_);
  EXPECT_EQ(std::ranges::count(types, uint32_t{LUX_EVENT_TEXTTRACKREMOVE}), 1);
}

TEST_F(CApiTextCueTest, EnumeratesAudioAndVideoTracksWithTheirStrings) {
  size_t count = 9;
  ASSERT_EQ(lux_player_audio_track_count(handle_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 0U);
  ASSERT_EQ(lux_player_video_track_count(handle_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 0U);
  OpenTwoRenditions(handle_, *source_);
  DrainEntries(handle_);
  ASSERT_EQ(lux_player_audio_track_count(handle_, &count), LUX_STATUS_OK);
  ASSERT_EQ(count, 2U);
  lux_audio_track audio{};
  audio.struct_size = sizeof(audio);
  size_t size = 0;
  ASSERT_EQ(lux_player_audio_track_at(handle_, 1, &audio, nullptr, &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  const std::string spanish = "audio-esEspañoles";
  ASSERT_EQ(size, spanish.size());
  EXPECT_EQ(audio.kind, uint32_t{LUX_AUDIO_TRACK_DUB});
  EXPECT_EQ(audio.enabled, 0U);
  EXPECT_EQ(audio.id_size, 8U);
  EXPECT_EQ(audio.label_size, 8U);
  EXPECT_EQ(audio.language_size, 2U);
  std::string strings(size + 1, '!');
  size_t capacity = size - 1;
  EXPECT_EQ(
      lux_player_audio_track_at(handle_, 1, &audio, strings.data(), &capacity),
      LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(capacity, size);
  EXPECT_EQ(strings, std::string(size + 1, '!'));
  ASSERT_EQ(
      lux_player_audio_track_at(handle_, 1, &audio, strings.data(), &capacity),
      LUX_STATUS_OK);
  EXPECT_EQ(strings, spanish + "!");
  ASSERT_EQ(
      lux_player_audio_track_at(handle_, 0, &audio, strings.data(), &size),
      LUX_STATUS_OK);
  EXPECT_EQ(strings.substr(0, size), "audio-enEnglishen");
  EXPECT_EQ(audio.kind, uint32_t{LUX_AUDIO_TRACK_MAIN});
  EXPECT_EQ(audio.enabled, 1U);

  ASSERT_EQ(lux_player_video_track_count(handle_, &count), LUX_STATUS_OK);
  ASSERT_EQ(count, 2U);
  lux_video_track video{};
  video.struct_size = sizeof(video);
  size = 0;
  ASSERT_EQ(lux_player_video_track_at(handle_, 1, &video, nullptr, &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  strings.assign(size, '!');
  ASSERT_EQ(
      lux_player_video_track_at(handle_, 1, &video, strings.data(), &size),
      LUX_STATUS_OK);
  EXPECT_EQ(strings, "video-highHDenavc1.64001f");
  EXPECT_EQ(video.kind, uint32_t{LUX_VIDEO_TRACK_ALTERNATIVE});
  EXPECT_EQ(video.selected, 0U);
  EXPECT_EQ(video.height, 720);
  EXPECT_EQ(video.bitrate_bps, 5000000000);
  EXPECT_EQ(video.id_size, 10U);
  EXPECT_EQ(video.label_size, 2U);
  EXPECT_EQ(video.language_size, 2U);
  EXPECT_EQ(video.codec_size, 11U);
  size = 0;
  ASSERT_EQ(lux_player_video_track_at(handle_, 0, &video, nullptr, &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(video.selected, 1U);
  EXPECT_EQ(video.label_size, 0U);
}

TEST_F(CApiTextCueTest, SelectsAudioAndVideoTracksAndClearsThePin) {
  OpenTwoRenditions(handle_, *source_);
  DrainEntries(handle_);
  uint8_t result = 7;
  ASSERT_EQ(lux_player_select_audio_track(handle_, "missing", 7, &result),
            LUX_STATUS_OK);
  EXPECT_EQ(result, 0);
  ASSERT_EQ(lux_player_select_audio_track(handle_, nullptr, 0, &result),
            LUX_STATUS_OK);
  EXPECT_EQ(result, 0);
  ASSERT_EQ(lux_player_select_audio_track(handle_, "audio-es", 8, &result),
            LUX_STATUS_OK);
  EXPECT_EQ(result, 1);
  EXPECT_EQ(source_->audio_selections, (std::vector<std::string>{"audio-es"}));
  result = 7;
  ASSERT_EQ(lux_player_select_video_track(handle_, "video-high", 10, &result),
            LUX_STATUS_OK);
  EXPECT_EQ(result, 1);
  EXPECT_EQ(source_->video_selections,
            (std::vector<std::string>{"video-high"}));
  std::vector<uint32_t> types = DrainEventTypes(handle_);
  EXPECT_EQ(std::ranges::count(types, uint32_t{LUX_EVENT_AUDIOTRACKSCHANGE}),
            1);
  EXPECT_EQ(std::ranges::count(types, uint32_t{LUX_EVENT_VIDEOTRACKSCHANGE}),
            1);
  lux_audio_track audio{};
  audio.struct_size = sizeof(audio);
  size_t size = 0;
  ASSERT_EQ(lux_player_audio_track_at(handle_, 1, &audio, nullptr, &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(audio.enabled, 1U);
  lux_video_track video{};
  video.struct_size = sizeof(video);
  size = 0;
  ASSERT_EQ(lux_player_video_track_at(handle_, 1, &video, nullptr, &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(video.selected, 1U);

  result = 7;
  ASSERT_EQ(lux_player_clear_video_track_selection(handle_, &result),
            LUX_STATUS_OK);
  EXPECT_EQ(result, 1);
  EXPECT_EQ(source_->video_selection_clears, 1U);
  types = DrainEventTypes(handle_);
  EXPECT_EQ(std::ranges::count(types, uint32_t{LUX_EVENT_VIDEOTRACKSCHANGE}),
            1);
  size = 0;
  ASSERT_EQ(lux_player_video_track_at(handle_, 0, &video, nullptr, &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(video.selected, 1U);
}

TEST_F(CApiTextCueTest, TrackEntryPointsRejectInvalidArgumentsAndThreads) {
  OpenTwoRenditions(handle_, *source_);
  DrainEntries(handle_);
  size_t count = 5;
  size_t size = 0;
  uint8_t result = 7;
  lux_audio_track audio{};
  audio.struct_size = sizeof(audio);
  lux_video_track video{};
  video.struct_size = sizeof(video);
  EXPECT_EQ(lux_player_audio_track_count(0, &count), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_video_track_count(0, &count), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_audio_track_count(handle_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_video_track_count(handle_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(count, 5U);
  EXPECT_EQ(lux_player_audio_track_at(0, 0, &audio, nullptr, &size),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_audio_track_at(handle_, 2, &audio, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_audio_track_at(handle_, 0, nullptr, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_audio_track_at(handle_, 0, &audio, nullptr, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  size = 4;
  EXPECT_EQ(lux_player_audio_track_at(handle_, 0, &audio, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  size = 0;
  audio.struct_size = sizeof(audio) - 1;
  EXPECT_EQ(lux_player_audio_track_at(handle_, 0, &audio, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_video_track_at(0, 0, &video, nullptr, &size),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_video_track_at(handle_, 2, &video, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_video_track_at(handle_, 0, nullptr, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_video_track_at(handle_, 0, &video, nullptr, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  video.struct_size = sizeof(video) - 1;
  EXPECT_EQ(lux_player_video_track_at(handle_, 0, &video, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_select_audio_track(0, "audio-es", 8, &result),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_select_audio_track(handle_, nullptr, 8, &result),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_select_audio_track(handle_, "audio-es", 8, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_select_video_track(0, "video-high", 10, &result),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_select_video_track(handle_, nullptr, 10, &result),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_select_video_track(handle_, "video-high", 10, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_clear_video_track_selection(0, &result),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_clear_video_track_selection(handle_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(result, 7);
  EXPECT_TRUE(source_->audio_selections.empty());
  EXPECT_TRUE(source_->video_selections.empty());
  audio.struct_size = sizeof(audio);
  video.struct_size = sizeof(video);
  std::thread([&] {
    EXPECT_EQ(lux_player_audio_track_count(handle_, &count),
              LUX_STATUS_WRONG_THREAD);
    EXPECT_EQ(lux_player_audio_track_at(handle_, 0, &audio, nullptr, &size),
              LUX_STATUS_WRONG_THREAD);
    EXPECT_EQ(lux_player_select_audio_track(handle_, "audio-es", 8, &result),
              LUX_STATUS_WRONG_THREAD);
    EXPECT_EQ(lux_player_video_track_count(handle_, &count),
              LUX_STATUS_WRONG_THREAD);
    EXPECT_EQ(lux_player_video_track_at(handle_, 0, &video, nullptr, &size),
              LUX_STATUS_WRONG_THREAD);
    EXPECT_EQ(lux_player_select_video_track(handle_, "video-high", 10, &result),
              LUX_STATUS_WRONG_THREAD);
    EXPECT_EQ(lux_player_clear_video_track_selection(handle_, &result),
              LUX_STATUS_WRONG_THREAD);
  }).join();
  EXPECT_EQ(count, 5U);
  EXPECT_EQ(result, 7);
}

struct EncodedCue {
  lux_styled_cue cue{};
  std::vector<lux_styled_run> runs;
  std::vector<uint8_t> data;
};

void AppendBytes(std::vector<uint8_t>& data, std::string_view text) {
  data.insert(data.end(), text.begin(), text.end());
}

void AppendClass(std::vector<uint8_t>& data, std::string_view name) {
  const auto size = static_cast<uint32_t>(name.size());
  std::array<uint8_t, sizeof(size)> prefix{};
  std::memcpy(prefix.data(), &size, sizeof(size));
  data.insert(data.end(), prefix.begin(), prefix.end());
  AppendBytes(data, name);
}

umbra::player::TextCue RichCue() {
  umbra::player::TextCue cue;
  cue.id = (uint64_t{1} << 63U) + 5U;
  cue.start_time = 0.1;
  cue.end_time = 4.75;
  cue.region = "bottom";
  cue.line = -2.5;
  cue.position = 12.5;
  cue.size = 80.25;
  cue.alignment = "end";
  cue.position_alignment = "line-left";
  cue.line_alignment = "center";
  cue.snap_to_lines = false;
  cue.line_auto = false;
  cue.fade_in_seconds = 0.2;
  cue.fade_out_seconds = 0.3;
  cue.vertical = true;
  cue.vertical_growing_right = true;
  cue.size_is_region_extent = true;
  cue.right_to_left = true;
  cue.ruby_annotation = "ふりがな";
  cue.ass_placement = umbra::player::AssCuePlacement::kPositioned;
  cue.ass_script_height = 288.0;
  cue.constrain_size_to_anchor = true;
  umbra::player::StyledTextRun first;
  first.text = std::string("Hé\0llo", 7);
  first.voice = "Ada";
  first.language = "fr";
  first.classes = {"loud", "", std::string("a\0b", 3)};
  first.timestamp = 1.5;
  first.has_timestamp = true;
  first.bold = true;
  first.underline = true;
  first.font_family = "Lux Sans";
  first.font_size = 1.25;
  first.foreground_argb = 0x80FF0001U;
  first.has_foreground_color = true;
  first.background_argb = 0x40102030U;
  first.has_background_color = true;
  first.color = "#ff0001";
  umbra::player::StyledTextRun second;
  second.italic = true;
  umbra::player::StyledTextRun third;
  third.text = "!";
  third.foreground_argb = 0;
  third.background_argb = 0xFF000000U;
  cue.runs = {std::move(first), std::move(second), std::move(third)};
  return cue;
}

EncodedCue EncodeForTest(const umbra::player::TextCue& cue) {
  EncodedCue output;
  output.cue.struct_size = sizeof(output.cue);
  output.cue.run_struct_size = sizeof(lux_styled_run);
  output.cue.flags =
      (cue.snap_to_lines ? LUX_STYLED_CUE_SNAP_TO_LINES : 0) |
      (cue.line_auto ? LUX_STYLED_CUE_LINE_AUTO : 0) |
      (cue.vertical ? LUX_STYLED_CUE_VERTICAL : 0) |
      (cue.vertical_growing_right ? LUX_STYLED_CUE_VERTICAL_GROWING_RIGHT : 0) |
      (cue.size_is_region_extent ? LUX_STYLED_CUE_SIZE_IS_REGION_EXTENT : 0) |
      (cue.right_to_left ? LUX_STYLED_CUE_RIGHT_TO_LEFT : 0) |
      (cue.constrain_size_to_anchor ? LUX_STYLED_CUE_CONSTRAIN_SIZE_TO_ANCHOR
                                    : 0);
  output.cue.id = cue.id;
  output.cue.start_time = cue.start_time;
  output.cue.end_time = cue.end_time;
  output.cue.line = cue.line;
  output.cue.position = cue.position;
  output.cue.size = cue.size;
  output.cue.fade_in_seconds = cue.fade_in_seconds;
  output.cue.fade_out_seconds = cue.fade_out_seconds;
  output.cue.ass_script_height = cue.ass_script_height;
  output.cue.ass_placement = static_cast<uint32_t>(cue.ass_placement);
  output.cue.run_count = static_cast<uint32_t>(cue.runs.size());
  output.cue.region_size = static_cast<uint32_t>(cue.region.size());
  output.cue.alignment_size = static_cast<uint32_t>(cue.alignment.size());
  output.cue.position_alignment_size =
      static_cast<uint32_t>(cue.position_alignment.size());
  output.cue.line_alignment_size =
      static_cast<uint32_t>(cue.line_alignment.size());
  output.cue.ruby_annotation_size =
      static_cast<uint32_t>(cue.ruby_annotation.size());
  AppendBytes(output.data, cue.region);
  AppendBytes(output.data, cue.alignment);
  AppendBytes(output.data, cue.position_alignment);
  AppendBytes(output.data, cue.line_alignment);
  AppendBytes(output.data, cue.ruby_annotation);
  for (const umbra::player::StyledTextRun& run : cue.runs) {
    lux_styled_run record{};
    record.flags =
        (run.has_timestamp ? LUX_STYLED_RUN_HAS_TIMESTAMP : 0) |
        (run.bold ? LUX_STYLED_RUN_BOLD : 0) |
        (run.italic ? LUX_STYLED_RUN_ITALIC : 0) |
        (run.underline ? LUX_STYLED_RUN_UNDERLINE : 0) |
        (run.has_foreground_color ? LUX_STYLED_RUN_HAS_FOREGROUND_COLOR : 0) |
        (run.has_background_color ? LUX_STYLED_RUN_HAS_BACKGROUND_COLOR : 0);
    record.foreground_argb = run.foreground_argb;
    record.background_argb = run.background_argb;
    record.timestamp = run.timestamp;
    record.font_size = run.font_size;
    record.text_size = static_cast<uint32_t>(run.text.size());
    record.voice_size = static_cast<uint32_t>(run.voice.size());
    record.language_size = static_cast<uint32_t>(run.language.size());
    record.font_family_size = static_cast<uint32_t>(run.font_family.size());
    record.color_size = static_cast<uint32_t>(run.color.size());
    record.class_count = static_cast<uint32_t>(run.classes.size());
    output.runs.push_back(record);
    AppendBytes(output.data, run.text);
    AppendBytes(output.data, run.voice);
    AppendBytes(output.data, run.language);
    AppendBytes(output.data, run.font_family);
    AppendBytes(output.data, run.color);
    for (const std::string& name : run.classes) {
      AppendClass(output.data, name);
    }
  }
  return output;
}

void ExpectSameRun(const umbra::player::StyledTextRun& actual,
                   const umbra::player::StyledTextRun& expected) {
  EXPECT_EQ(actual.text, expected.text);
  EXPECT_EQ(actual.voice, expected.voice);
  EXPECT_EQ(actual.language, expected.language);
  EXPECT_EQ(actual.classes, expected.classes);
  EXPECT_EQ(actual.timestamp, expected.timestamp);
  EXPECT_EQ(actual.has_timestamp, expected.has_timestamp);
  EXPECT_EQ(actual.bold, expected.bold);
  EXPECT_EQ(actual.italic, expected.italic);
  EXPECT_EQ(actual.underline, expected.underline);
  EXPECT_EQ(actual.font_family, expected.font_family);
  EXPECT_EQ(actual.font_size, expected.font_size);
  EXPECT_EQ(actual.foreground_argb, expected.foreground_argb);
  EXPECT_EQ(actual.has_foreground_color, expected.has_foreground_color);
  EXPECT_EQ(actual.background_argb, expected.background_argb);
  EXPECT_EQ(actual.has_background_color, expected.has_background_color);
  EXPECT_EQ(actual.color, expected.color);
}

void ExpectSameCue(const umbra::player::TextCue& actual,
                   const umbra::player::TextCue& expected) {
  EXPECT_EQ(actual.id, expected.id);
  EXPECT_EQ(actual.start_time, expected.start_time);
  EXPECT_EQ(actual.end_time, expected.end_time);
  EXPECT_EQ(actual.region, expected.region);
  EXPECT_EQ(actual.line, expected.line);
  EXPECT_EQ(actual.position, expected.position);
  EXPECT_EQ(actual.size, expected.size);
  EXPECT_EQ(actual.alignment, expected.alignment);
  EXPECT_EQ(actual.position_alignment, expected.position_alignment);
  EXPECT_EQ(actual.line_alignment, expected.line_alignment);
  EXPECT_EQ(actual.snap_to_lines, expected.snap_to_lines);
  EXPECT_EQ(actual.line_auto, expected.line_auto);
  EXPECT_EQ(actual.fade_in_seconds, expected.fade_in_seconds);
  EXPECT_EQ(actual.fade_out_seconds, expected.fade_out_seconds);
  EXPECT_EQ(actual.vertical, expected.vertical);
  EXPECT_EQ(actual.vertical_growing_right, expected.vertical_growing_right);
  EXPECT_EQ(actual.size_is_region_extent, expected.size_is_region_extent);
  EXPECT_EQ(actual.right_to_left, expected.right_to_left);
  EXPECT_EQ(actual.ruby_annotation, expected.ruby_annotation);
  EXPECT_EQ(actual.ass_placement, expected.ass_placement);
  EXPECT_EQ(actual.ass_script_height, expected.ass_script_height);
  EXPECT_EQ(actual.constrain_size_to_anchor, expected.constrain_size_to_anchor);
  ASSERT_EQ(actual.runs.size(), expected.runs.size());
  for (size_t index = 0; index < expected.runs.size(); ++index) {
    ExpectSameRun(actual.runs[index], expected.runs[index]);
  }
}

TEST_F(CApiTextCueTest, VerticalCuesKeepTheDirectionTheirLinesProgress) {
  umbra::player::TextCue growing_left = RichCue();
  growing_left.vertical_growing_right = false;
  umbra::player::TextCue growing_right = RichCue();
  growing_right.id = growing_left.id + 1;
  growing_right.start_time = growing_left.start_time + 1.0;
  growing_right.end_time = growing_left.end_time + 1.0;
  for (const umbra::player::TextCue& cue : {growing_left, growing_right}) {
    const EncodedCue input = EncodeForTest(cue);
    uint64_t id = 0;
    uint8_t added = 0;
    ASSERT_EQ(lux_text_track_add_cue(track_, &input.cue, input.runs.data(),
                                     input.data.data(), input.data.size(), &id,
                                     &added),
              LUX_STATUS_OK);
    ASSERT_EQ(added, 1);
  }
  ASSERT_EQ(text_track_->CueCount(), 2U);
  constexpr uint32_t kDirectionFlags =
      LUX_STYLED_CUE_VERTICAL | LUX_STYLED_CUE_VERTICAL_GROWING_RIGHT;
  const std::array<uint32_t, 2> expected = {LUX_STYLED_CUE_VERTICAL,
                                            kDirectionFlags};
  for (size_t index = 0; index < expected.size(); ++index) {
    SCOPED_TRACE(index);
    const umbra::player::TextCue* stored = text_track_->CueAt(index);
    ASSERT_NE(stored, nullptr);
    EXPECT_TRUE(stored->vertical);
    EXPECT_EQ(stored->vertical_growing_right, index == 1);
    lux_styled_cue header{};
    header.struct_size = sizeof(header);
    size_t run_count = 0;
    size_t data_size = 0;
    ASSERT_EQ(lux_text_track_cue_at(track_, index, &header, nullptr, &run_count,
                                    nullptr, &data_size),
              LUX_STATUS_BUFFER_TOO_SMALL);
    EXPECT_EQ(header.flags & kDirectionFlags, expected.at(index));
  }
}

TEST_F(CApiTextCueTest, StyledCueRecordsRoundTripEveryNativeField) {
  const umbra::player::TextCue rich = RichCue();
  const EncodedCue input = EncodeForTest(rich);
  uint64_t id = 0;
  uint8_t added = 0;
  ASSERT_EQ(
      lux_text_track_add_cue(track_, &input.cue, input.runs.data(),
                             input.data.data(), input.data.size(), &id, &added),
      LUX_STATUS_OK);
  EXPECT_EQ(added, 1);
  EXPECT_EQ(id, rich.id);
  ASSERT_EQ(text_track_->CueCount(), 1U);
  ExpectSameCue(*text_track_->CueAt(0), rich);

  size_t count = 0;
  ASSERT_EQ(lux_text_track_cue_count(track_, &count), LUX_STATUS_OK);
  ASSERT_EQ(count, 1U);
  lux_styled_cue header{};
  header.struct_size = sizeof(header);
  size_t run_count = 0;
  size_t data_size = 0;
  ASSERT_EQ(lux_text_track_cue_at(track_, 0, &header, nullptr, &run_count,
                                  nullptr, &data_size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  ASSERT_EQ(run_count, input.runs.size());
  ASSERT_EQ(data_size, input.data.size());
  EXPECT_EQ(header.id, rich.id);
  struct WideRun {
    lux_styled_run run;
    uint64_t trailing;
  };
  std::vector<WideRun> runs(
      run_count + 1, WideRun{.run = {}, .trailing = 0x1122334455667788U});
  std::vector<uint8_t> data(data_size + 1, 0xEE);
  header.run_struct_size = sizeof(WideRun);
  size_t short_runs = run_count - 1;
  size_t full_data = data_size;
  EXPECT_EQ(lux_text_track_cue_at(track_, 0, &header, &runs.front().run,
                                  &short_runs, data.data(), &full_data),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(short_runs, run_count);
  size_t full_runs = run_count;
  size_t short_data = data_size - 1;
  EXPECT_EQ(lux_text_track_cue_at(track_, 0, &header, &runs.front().run,
                                  &full_runs, data.data(), &short_data),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(short_data, data_size);
  EXPECT_EQ(data, std::vector<uint8_t>(data_size + 1, 0xEE));
  ASSERT_EQ(lux_text_track_cue_at(track_, 0, &header, &runs.front().run,
                                  &full_runs, data.data(), &full_data),
            LUX_STATUS_OK);
  EXPECT_EQ(header.struct_size, sizeof(header));
  EXPECT_EQ(header.run_struct_size, sizeof(WideRun));
  EXPECT_EQ(header.flags, input.cue.flags);
  EXPECT_EQ(data.back(), 0xEE);
  data.pop_back();
  EXPECT_EQ(data, input.data);
  for (size_t index = 0; index < run_count; ++index) {
    const lux_styled_run& actual = runs[index].run;
    const lux_styled_run& expected = input.runs[index];
    EXPECT_EQ(actual.flags, expected.flags);
    EXPECT_EQ(actual.foreground_argb, expected.foreground_argb);
    EXPECT_EQ(actual.timestamp, expected.timestamp);
    EXPECT_EQ(actual.font_size, expected.font_size);
    EXPECT_EQ(actual.text_size, expected.text_size);
    EXPECT_EQ(actual.voice_size, expected.voice_size);
    EXPECT_EQ(actual.language_size, expected.language_size);
    EXPECT_EQ(actual.font_family_size, expected.font_family_size);
    EXPECT_EQ(actual.color_size, expected.color_size);
    EXPECT_EQ(actual.class_count, expected.class_count);
    EXPECT_EQ(actual.background_argb, expected.background_argb);
    EXPECT_EQ(actual.reserved, 0U);
    EXPECT_EQ(runs[index].trailing, 0x1122334455667788U);
  }
  EXPECT_EQ(runs.back().run.text_size, 0U);

  lux_track_handle copy = 0;
  ASSERT_EQ(lux_player_add_text_track(handle_, LUX_TEXT_TRACK_CAPTIONS, "", 0,
                                      "", 0, &copy),
            LUX_STATUS_OK);
  header.run_struct_size = sizeof(WideRun);
  ASSERT_EQ(lux_text_track_add_cue(copy, &header, &runs.front().run,
                                   data.data(), data.size(), nullptr, &added),
            LUX_STATUS_OK);
  EXPECT_EQ(added, 1);
  const auto copied = player_->text_tracks().item(1);
  ASSERT_NE(copied, nullptr);
  ASSERT_EQ(copied->CueCount(), 1U);
  ExpectSameCue(*copied->CueAt(0), rich);
}

TEST_F(CApiTextCueTest, AddedCuesBecomeActiveAndAreRemovedByIdentifier) {
  umbra::player::TextCue plain;
  plain.id = 7;
  plain.start_time = 1.0;
  plain.end_time = 2.0;
  umbra::player::StyledTextRun run;
  run.text = "now";
  plain.runs = {std::move(run)};
  const EncodedCue input = EncodeForTest(plain);
  ASSERT_EQ(lux_text_track_set_mode(track_, LUX_TEXT_TRACK_SHOWING),
            LUX_STATUS_OK);
  text_track_->Update(1.5);
  int changes = 0;
  const umbra::player::Subscription subscription =
      text_track_->AddCueChangeListener([&changes] { ++changes; });
  uint64_t id = 99;
  uint8_t added = 0;
  ASSERT_EQ(
      lux_text_track_add_cue(track_, &input.cue, input.runs.data(),
                             input.data.data(), input.data.size(), &id, &added),
      LUX_STATUS_OK);
  EXPECT_EQ(added, 1);
  EXPECT_EQ(id, 7U);
  EXPECT_EQ(changes, 1);
  size_t count = 0;
  ASSERT_EQ(lux_text_track_active_cue_count(track_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 1U);
  added = 1;
  ASSERT_EQ(
      lux_text_track_add_cue(track_, &input.cue, input.runs.data(),
                             input.data.data(), input.data.size(), &id, &added),
      LUX_STATUS_OK);
  EXPECT_EQ(added, 0);
  EXPECT_EQ(id, 0U);
  EXPECT_EQ(text_track_->CueCount(), 1U);
  ASSERT_EQ(lux_text_track_remove_cue(track_, 8), LUX_STATUS_OK);
  EXPECT_EQ(text_track_->CueCount(), 1U);
  ASSERT_EQ(lux_text_track_remove_cue(track_, 7), LUX_STATUS_OK);
  EXPECT_EQ(text_track_->CueCount(), 0U);
  EXPECT_EQ(changes, 2);
  ASSERT_EQ(lux_text_track_cue_count(track_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 0U);
}

TEST_F(CApiTextCueTest, AssignsFreeTrackScopedIdentifiersOnRequest) {
  umbra::player::TextCue plain;
  plain.id = 1;
  plain.end_time = 2.0;
  EncodedCue input = EncodeForTest(plain);
  uint64_t id = 0;
  uint8_t added = 0;
  ASSERT_EQ(
      lux_text_track_add_cue(track_, &input.cue, nullptr, input.data.data(),
                             input.data.size(), &id, &added),
      LUX_STATUS_OK);
  EXPECT_EQ(added, 1);
  EXPECT_EQ(id, 1U);
  input.cue.flags |= LUX_STYLED_CUE_ASSIGN_ID;
  ASSERT_EQ(
      lux_text_track_add_cue(track_, &input.cue, nullptr, input.data.data(),
                             input.data.size(), &id, &added),
      LUX_STATUS_OK);
  EXPECT_EQ(added, 1);
  EXPECT_EQ(id, 2U);
  const std::vector<uint8_t> pixels(size_t{2} * 3 * 4, 0x7F);
  lux_bitmap_cue bitmap{};
  bitmap.struct_size = sizeof(bitmap);
  bitmap.flags = LUX_BITMAP_CUE_ASSIGN_ID;
  bitmap.id = 1;
  bitmap.end_time = 1.0;
  bitmap.width = 2;
  bitmap.height = 3;
  ASSERT_EQ(lux_text_track_add_bitmap_cue(track_, &bitmap, pixels.data(),
                                          pixels.size(), &id, &added),
            LUX_STATUS_OK);
  EXPECT_EQ(added, 1);
  EXPECT_EQ(id, 3U);
  size_t count = 0;
  ASSERT_EQ(lux_text_track_cue_count(track_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 2U);
  ASSERT_EQ(text_track_->bitmap_cues().size(), 1U);
  ASSERT_EQ(lux_text_track_remove_cue(track_, 3), LUX_STATUS_OK);
  EXPECT_TRUE(text_track_->bitmap_cues().empty());
}

TEST_F(CApiTextCueTest, BitmapCuesCopyPixelsAndPlacement) {
  std::vector<uint8_t> pixels(size_t{2} * 2 * 4);
  for (size_t index = 0; index < pixels.size(); ++index) {
    pixels[index] = static_cast<uint8_t>(index * 13U);
  }
  const std::vector<uint8_t> original = pixels;
  lux_bitmap_cue bitmap{};
  bitmap.struct_size = sizeof(bitmap);
  bitmap.flags = LUX_BITMAP_CUE_HAS_REGION;
  bitmap.id = 40;
  bitmap.start_time = 0.5;
  bitmap.end_time = 3.25;
  bitmap.width = 2;
  bitmap.height = 2;
  bitmap.region_x_percent = 10.0;
  bitmap.region_y_percent = 80.5;
  bitmap.region_width_percent = 60.0;
  bitmap.region_height_percent = 12.25;
  uint64_t id = 0;
  uint8_t added = 0;
  ASSERT_EQ(lux_text_track_add_bitmap_cue(track_, &bitmap, pixels.data(),
                                          pixels.size(), &id, &added),
            LUX_STATUS_OK);
  EXPECT_EQ(added, 1);
  EXPECT_EQ(id, 40U);
  std::ranges::fill(pixels, uint8_t{0});
  const std::vector<umbra::player::BitmapCue> stored =
      text_track_->bitmap_cues();
  ASSERT_EQ(stored.size(), 1U);
  EXPECT_EQ(stored[0].id, 40U);
  EXPECT_EQ(stored[0].start_time, 0.5);
  EXPECT_EQ(stored[0].end_time, 3.25);
  EXPECT_EQ(stored[0].rgba, original);
  EXPECT_EQ(stored[0].width, 2U);
  EXPECT_EQ(stored[0].height, 2U);
  EXPECT_TRUE(stored[0].has_region);
  EXPECT_EQ(stored[0].region_x_percent, 10.0);
  EXPECT_EQ(stored[0].region_y_percent, 80.5);
  EXPECT_EQ(stored[0].region_width_percent, 60.0);
  EXPECT_EQ(stored[0].region_height_percent, 12.25);
  added = 1;
  ASSERT_EQ(lux_text_track_add_bitmap_cue(track_, &bitmap, original.data(),
                                          original.size(), &id, &added),
            LUX_STATUS_OK);
  EXPECT_EQ(added, 0);
  EXPECT_EQ(id, 0U);
  EXPECT_GT(text_track_->memory_usage_bytes(), original.size());
}

TEST_F(CApiTextCueTest, TheTrackRefusesCuesItsOwnChecksReject) {
  umbra::player::TextCue plain;
  plain.id = 3;
  plain.start_time = 2.0;
  plain.end_time = 1.0;
  EncodedCue input = EncodeForTest(plain);
  uint64_t id = 9;
  uint8_t added = 1;
  ASSERT_EQ(
      lux_text_track_add_cue(track_, &input.cue, nullptr, input.data.data(),
                             input.data.size(), &id, &added),
      LUX_STATUS_OK);
  EXPECT_EQ(added, 0);
  EXPECT_EQ(id, 0U);
  input.cue.start_time = std::numeric_limits<double>::quiet_NaN();
  added = 1;
  ASSERT_EQ(
      lux_text_track_add_cue(track_, &input.cue, nullptr, input.data.data(),
                             input.data.size(), nullptr, &added),
      LUX_STATUS_OK);
  EXPECT_EQ(added, 0);
  umbra::player::TextCue large;
  large.id = 4;
  large.end_time = 1.0;
  umbra::player::StyledTextRun run;
  run.text.assign(size_t{2} * 1024 * 1024, 'x');
  large.runs = {std::move(run)};
  const EncodedCue oversized = EncodeForTest(large);
  added = 1;
  ASSERT_EQ(lux_text_track_add_cue(track_, &oversized.cue,
                                   oversized.runs.data(), oversized.data.data(),
                                   oversized.data.size(), &id, &added),
            LUX_STATUS_OK);
  EXPECT_EQ(added, 0);
  EXPECT_EQ(text_track_->CueCount(), 0U);

  std::vector<uint8_t> unread = oversized.data;
  unread.push_back(0);
  added = 1;
  id = 9;
  ASSERT_EQ(
      lux_text_track_add_cue(track_, &oversized.cue, oversized.runs.data(),
                             unread.data(), unread.size(), &id, &added),
      LUX_STATUS_OK);
  EXPECT_EQ(added, 0);
  EXPECT_EQ(id, 0U);

  lux_bitmap_cue bitmap{};
  bitmap.struct_size = sizeof(bitmap);
  bitmap.id = 5;
  bitmap.end_time = 1.0;
  bitmap.width =
      static_cast<uint32_t>((text_track_->MemoryBudgetBytes() / 4) + 1);
  bitmap.height = 1;
  const std::vector<uint8_t> pixels(size_t{bitmap.width} * 4, 0x7F);
  added = 1;
  id = 9;
  ASSERT_EQ(lux_text_track_add_bitmap_cue(track_, &bitmap, pixels.data(),
                                          pixels.size(), &id, &added),
            LUX_STATUS_OK);
  EXPECT_EQ(added, 0);
  EXPECT_EQ(id, 0U);
  EXPECT_TRUE(text_track_->bitmap_cues().empty());
}

TEST_F(CApiTextCueTest, CueRecordsRejectMalformedInput) {
  const umbra::player::TextCue rich = RichCue();
  const EncodedCue valid = EncodeForTest(rich);
  uint64_t id = 9;
  uint8_t added = 7;
  const auto add = [&](const EncodedCue& input, size_t data_size) {
    return lux_text_track_add_cue(track_, &input.cue, input.runs.data(),
                                  input.data.data(), data_size, &id, &added);
  };
  EXPECT_EQ(
      lux_text_track_add_cue(0, &valid.cue, valid.runs.data(),
                             valid.data.data(), valid.data.size(), &id, &added),
      LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(
      lux_text_track_add_cue(track_, nullptr, valid.runs.data(),
                             valid.data.data(), valid.data.size(), &id, &added),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(
      lux_text_track_add_cue(track_, &valid.cue, nullptr, valid.data.data(),
                             valid.data.size(), &id, &added),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_text_track_add_cue(track_, &valid.cue, valid.runs.data(),
                                   nullptr, valid.data.size(), &id, &added),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_text_track_add_cue(track_, &valid.cue, valid.runs.data(),
                                   valid.data.data(), valid.data.size(), &id,
                                   nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(add(valid, valid.data.size() - 1), LUX_STATUS_INVALID_ARGUMENT);
  EncodedCue padded = valid;
  padded.data.push_back(0);
  EXPECT_EQ(add(padded, padded.data.size()), LUX_STATUS_INVALID_ARGUMENT);
  EncodedCue changed = valid;
  changed.cue.struct_size = sizeof(lux_styled_cue) - 1;
  EXPECT_EQ(add(changed, changed.data.size()), LUX_STATUS_INVALID_ARGUMENT);
  changed = valid;
  changed.cue.run_struct_size = sizeof(lux_styled_run) - 1;
  EXPECT_EQ(add(changed, changed.data.size()), LUX_STATUS_INVALID_ARGUMENT);
  changed = valid;
  changed.runs[0].reserved = 1;
  EXPECT_EQ(add(changed, changed.data.size()), LUX_STATUS_INVALID_ARGUMENT);
  changed = valid;
  changed.cue.flags |= 0x80000000U;
  EXPECT_EQ(add(changed, changed.data.size()), LUX_STATUS_INVALID_ARGUMENT);
  changed = valid;
  changed.cue.ass_placement = LUX_ASS_CUE_PLACEMENT_POSITIONED + 1;
  EXPECT_EQ(add(changed, changed.data.size()), LUX_STATUS_INVALID_ARGUMENT);
  changed = valid;
  changed.runs[1].flags = 0x100U;
  EXPECT_EQ(add(changed, changed.data.size()), LUX_STATUS_INVALID_ARGUMENT);
  changed = valid;
  changed.cue.ruby_annotation_size = UINT32_MAX;
  EXPECT_EQ(add(changed, changed.data.size()), LUX_STATUS_INVALID_ARGUMENT);
  changed = valid;
  changed.runs[0].class_count = UINT32_MAX;
  EXPECT_EQ(add(changed, changed.data.size()), LUX_STATUS_INVALID_ARGUMENT);
  changed = valid;
  changed.runs[2].text_size = 2;
  EXPECT_EQ(add(changed, changed.data.size()), LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(added, 7);
  EXPECT_EQ(id, 9U);
  EXPECT_EQ(text_track_->CueCount(), 0U);
  EXPECT_EQ(lux_text_track_remove_cue(0, 1), LUX_STATUS_INVALID_HANDLE);

  const std::vector<uint8_t> pixels(size_t{4} * 4, 1);
  lux_bitmap_cue bitmap{};
  bitmap.struct_size = sizeof(bitmap);
  bitmap.end_time = 1.0;
  bitmap.width = 2;
  bitmap.height = 2;
  const auto add_bitmap = [&](const lux_bitmap_cue& input, const uint8_t* rgba,
                              size_t size) {
    return lux_text_track_add_bitmap_cue(track_, &input, rgba, size, &id,
                                         &added);
  };
  EXPECT_EQ(lux_text_track_add_bitmap_cue(0, &bitmap, pixels.data(),
                                          pixels.size(), &id, &added),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_text_track_add_bitmap_cue(track_, nullptr, pixels.data(),
                                          pixels.size(), &id, &added),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_text_track_add_bitmap_cue(track_, &bitmap, pixels.data(),
                                          pixels.size(), &id, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(add_bitmap(bitmap, nullptr, pixels.size()),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(add_bitmap(bitmap, pixels.data(), pixels.size() - 1),
            LUX_STATUS_INVALID_ARGUMENT);
  lux_bitmap_cue altered = bitmap;
  altered.width = 0;
  EXPECT_EQ(add_bitmap(altered, pixels.data(), 0), LUX_STATUS_INVALID_ARGUMENT);
  altered = bitmap;
  altered.width = UINT32_MAX;
  altered.height = UINT32_MAX;
  EXPECT_EQ(add_bitmap(altered, pixels.data(), pixels.size()),
            LUX_STATUS_INVALID_ARGUMENT);
  altered = bitmap;
  altered.flags = 4;
  EXPECT_EQ(add_bitmap(altered, pixels.data(), pixels.size()),
            LUX_STATUS_INVALID_ARGUMENT);
  altered = bitmap;
  altered.struct_size = sizeof(bitmap) - 1;
  EXPECT_EQ(add_bitmap(altered, pixels.data(), pixels.size()),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(added, 7);
  EXPECT_TRUE(text_track_->bitmap_cues().empty());
}

TEST_F(CApiTextCueTest, CueReadsRejectInvalidOutputsHandlesAndThreads) {
  const EncodedCue input = EncodeForTest(RichCue());
  uint8_t added = 0;
  ASSERT_EQ(lux_text_track_add_cue(track_, &input.cue, input.runs.data(),
                                   input.data.data(), input.data.size(),
                                   nullptr, &added),
            LUX_STATUS_OK);
  ASSERT_EQ(added, 1);
  size_t count = 5;
  size_t run_count = 0;
  size_t data_size = 0;
  lux_styled_cue header{};
  header.struct_size = sizeof(header);
  std::vector<lux_styled_run> runs(input.runs.size());
  std::vector<uint8_t> data(input.data.size());
  EXPECT_EQ(lux_text_track_cue_count(0, &count), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_text_track_cue_count(track_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(count, 5U);
  EXPECT_EQ(lux_text_track_cue_at(0, 0, &header, nullptr, &run_count, nullptr,
                                  &data_size),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_text_track_cue_at(track_, 1, &header, nullptr, &run_count,
                                  nullptr, &data_size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_text_track_cue_at(track_, 0, nullptr, nullptr, &run_count,
                                  nullptr, &data_size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_text_track_cue_at(track_, 0, &header, nullptr, nullptr, nullptr,
                                  &data_size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_text_track_cue_at(track_, 0, &header, nullptr, &run_count,
                                  nullptr, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  run_count = runs.size();
  EXPECT_EQ(lux_text_track_cue_at(track_, 0, &header, nullptr, &run_count,
                                  nullptr, &data_size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_text_track_cue_at(track_, 0, &header, runs.data(), &run_count,
                                  nullptr, &data_size),
            LUX_STATUS_INVALID_ARGUMENT);
  header.run_struct_size = sizeof(lux_styled_run);
  data_size = data.size();
  EXPECT_EQ(lux_text_track_cue_at(track_, 0, &header, runs.data(), &run_count,
                                  nullptr, &data_size),
            LUX_STATUS_INVALID_ARGUMENT);
  header.struct_size = sizeof(header) - 1;
  EXPECT_EQ(lux_text_track_cue_at(track_, 0, &header, runs.data(), &run_count,
                                  data.data(), &data_size),
            LUX_STATUS_INVALID_ARGUMENT);
  header.struct_size = sizeof(header);
  EXPECT_EQ(header.id, 0U);
  uint64_t id = 0;
  std::thread([&] {
    EXPECT_EQ(lux_text_track_cue_count(track_, &count),
              LUX_STATUS_WRONG_THREAD);
    EXPECT_EQ(lux_text_track_cue_at(track_, 0, &header, runs.data(), &run_count,
                                    data.data(), &data_size),
              LUX_STATUS_WRONG_THREAD);
    EXPECT_EQ(lux_text_track_add_cue(track_, &input.cue, input.runs.data(),
                                     input.data.data(), input.data.size(), &id,
                                     &added),
              LUX_STATUS_WRONG_THREAD);
    EXPECT_EQ(lux_text_track_remove_cue(track_, input.cue.id),
              LUX_STATUS_WRONG_THREAD);
  }).join();
  EXPECT_EQ(count, 5U);
  EXPECT_EQ(text_track_->CueCount(), 1U);
  ASSERT_EQ(lux_text_track_cue_at(track_, 0, &header, runs.data(), &run_count,
                                  data.data(), &data_size),
            LUX_STATUS_OK);
  EXPECT_EQ(data, input.data);
  ASSERT_EQ(lux_text_track_release(track_), LUX_STATUS_OK);
  EXPECT_EQ(lux_text_track_cue_count(track_, &count),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_text_track_remove_cue(track_, input.cue.id),
            LUX_STATUS_INVALID_HANDLE);
}

class CApiTextCueWithoutLoaderTest : public CApiTextCueTest {
 protected:
  CApiTextCueWithoutLoaderTest() { install_text_loader_ = false; }
};

TEST_F(CApiTextCueWithoutLoaderTest, UrlTracksAreUnsupportedWithoutALoader) {
  const std::string url = "https://example.test/subtitles.vtt";
  lux_track_handle added = 77;
  EXPECT_EQ(lux_player_add_text_track_from_url(
                handle_, LUX_TEXT_TRACK_SUBTITLES, url.data(), url.size(), "",
                0, "", 0, &added),
            LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(added, 77U);
  size_t count = 0;
  ASSERT_EQ(lux_player_text_track_count(handle_, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 1U);
}

TEST_F(CApiTextCueTest, RejectsInvalidOutputsHandlesAndWrongThreads) {
  umbra::player::TextCue value;
  value.id = 9;
  value.end_time = 2.0;
  umbra::player::StyledTextRun run;
  run.text = "cue";
  value.runs = {std::move(run)};
  ASSERT_TRUE(text_track_->AddCue(std::move(value)));
  ASSERT_EQ(lux_text_track_set_mode(track_, LUX_TEXT_TRACK_SHOWING),
            LUX_STATUS_OK);
  lux_text_cue cue{};
  cue.struct_size = sizeof(cue);
  cue.id = 123;
  size_t size = 0;
  size_t count = 123;
  EXPECT_EQ(lux_text_track_active_cue_count(0, &count),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(count, 123U);
  EXPECT_EQ(lux_text_track_active_cue_count(track_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_text_track_active_cue_at(track_, 1, &cue, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_text_track_active_cue_at(track_, 0, nullptr, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_text_track_active_cue_at(track_, 0, &cue, nullptr, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  cue.struct_size = sizeof(cue) - 1;
  EXPECT_EQ(lux_text_track_active_cue_at(track_, 0, &cue, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  cue.struct_size = sizeof(cue);
  size = 1;
  EXPECT_EQ(lux_text_track_active_cue_at(track_, 0, &cue, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(size, 1U);
  size = 0;
  lux_status count_status = LUX_STATUS_OK;
  lux_status cue_status = LUX_STATUS_OK;
  std::thread other([&] {
    count_status = lux_text_track_active_cue_count(track_, &count);
    cue_status = lux_text_track_active_cue_at(track_, 0, &cue, nullptr, &size);
  });
  other.join();
  EXPECT_EQ(count_status, LUX_STATUS_WRONG_THREAD);
  EXPECT_EQ(cue_status, LUX_STATUS_WRONG_THREAD);
  EXPECT_EQ(cue.id, 123U);
  EXPECT_EQ(size, 0U);
  EXPECT_EQ(count, 123U);
  struct ExtendedCue {
    lux_text_cue cue;
    uint64_t trailing;
  } extended{};
  extended.cue.struct_size = sizeof(extended);
  extended.trailing = 456;
  EXPECT_EQ(
      lux_text_track_active_cue_at(track_, 0, &extended.cue, nullptr, &size),
      LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(extended.cue.struct_size, sizeof(extended));
  EXPECT_EQ(extended.trailing, 456U);
  EXPECT_EQ(extended.cue.id, 9U);
  ASSERT_EQ(lux_text_track_release(track_), LUX_STATUS_OK);
  EXPECT_EQ(lux_text_track_active_cue_count(track_, &count),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_text_track_active_cue_at(track_, 0, &cue, nullptr, &size),
            LUX_STATUS_INVALID_HANDLE);
  lux_track_handle another = 0;
  ASSERT_EQ(lux_player_text_track_at(handle_, 0, &another), LUX_STATUS_OK);
  ASSERT_EQ(lux_text_track_active_cue_count(another, &count), LUX_STATUS_OK);
  EXPECT_EQ(count, 1U);
  ASSERT_EQ(lux_player_destroy(handle_), LUX_STATUS_OK);
  handle_ = 0;
  EXPECT_EQ(lux_text_track_active_cue_count(another, &count),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_text_track_active_cue_at(another, 0, &cue, nullptr, &size),
            LUX_STATUS_INVALID_HANDLE);
}

TEST(CApiConsumerTest, DrivesFakePortAndReadsSettingsAndErrors) {
  std::shared_ptr<penumbra::test::FakePort> port;
  umbra::player::Player* player = nullptr;
  umbra::c_api::testing::SetPlayerCreator(
      [&port, &player](umbra::player::PlayerOptions options) {
        auto control = std::make_shared<lux::test::OptionsRunner>(options);
        port = std::make_shared<penumbra::test::FakePort>(control);
        umbra::player::internal::PlayerDependencies dependencies;
        dependencies.factory = lux::test::BorrowFactory(*port);
        dependencies.capabilities = lux::test::BorrowCapabilities(*port);
        dependencies.resolve_source =
            [](std::string_view, umbra::player::TextTrackList*,
               const umbra::player::internal::TextTrackRoutingOptions&,
               const std::vector<std::string>&, bool,
               const umbra::pipeline::CmcdOptions&, std::size_t,
               const std::optional<umbra::settings::Snapshot>&)
            -> std::unique_ptr<umbra::pipeline::SampleSource> {
          return std::make_unique<FakeSource>();
        };
        auto created = umbra::player::internal::PlayerAccess::Create(
            std::move(options), control, std::move(dependencies));
        EXPECT_FALSE(
            created->settings()
                .Set("player.events.timeupdate_interval_ms", std::int64_t{250})
                .has_value());
        player = created.get();
        return created;
      });

  EXPECT_EQ(RunCConsumerBegin(), 0);
  ASSERT_NE(player, nullptr);
  const auto interval =
      player->settings().Get("player.events.timeupdate_interval_ms");
  ASSERT_TRUE(interval.has_value());
  EXPECT_EQ(std::get<std::int64_t>(*interval), 100);
  EXPECT_FALSE(
      player->settings()
          .Set("player.events.timeupdate_interval_ms", std::int64_t{200})
          .has_value());
  EXPECT_EQ(std::get<std::int64_t>(*player->settings().Get(
                "player.events.timeupdate_interval_ms")),
            100);
  ASSERT_NE(port, nullptr);
  ASSERT_GE(port->PlayersCreated(), 1U);
  ASSERT_NE(port->LatestPlayer(), nullptr);
  ASSERT_FALSE(port->LatestPlayer()->Seeks().empty());
  ASSERT_TRUE(
      port->LatestPlayer()
          ->ReportError({.status = absl::InternalError("fake port failure"),
                         .category = penumbra::PortErrorCategory::kPlatform,
                         .recovery = penumbra::RecoveryHint::kFatal})
          .ok());
  EXPECT_EQ(RunCConsumerFinish(), 0);
  EXPECT_EQ(port->ActivePlayers(), 0U);
  umbra::c_api::testing::SetPlayerCreator({});
}

#ifdef LUX_C_API_DESKTOP_PLAYBACK
TEST(CApiConsumerTest, ReadsNonSilentPcmFromProgressiveFileAtEos) {
  umbra::base::TestTaskEnvironment environment;
  const auto runner = environment.CreateSequencedTaskRunner(
      umbra::base::TaskPriority::kControl);
  const auto consumption = std::make_shared<PlaybackConsumption>();
  const DesktopAudioSinkFactoryReset reset_sink;
  penumbra::desktop::SetDefaultAudioSinkFactoryForTesting([consumption] {
    return absl::StatusOr<std::unique_ptr<penumbra::AudioSink>>(
        std::make_unique<CApiAudioSink>(consumption));
  });
  umbra::c_api::testing::SetPlayerCreator(
      [runner](umbra::player::PlayerOptions options) {
        options.preroll_ms = 100;
        options.post_task = [runner](std::function<void()> task,
                                     std::chrono::microseconds delay) {
          static_cast<void>(runner->PostDelayedTask(
              std::move(task), absl::Microseconds(delay.count())));
        };
        options.runs_on_sequence = [runner] {
          return runner->RunsTasksInCurrentSequence();
        };
        return umbra::player::Player::Create(std::move(options));
      });

  const std::filesystem::path fixture =
      std::filesystem::path(LUX_PROGRESSIVE_FIXTURE_DIR) /
      "progressive_faststart.mp4";
  const auto source = umbra::source::FileUrlFromPath(
      std::filesystem::absolute(fixture).string());
  ASSERT_TRUE(source.ok()) << source.status();
  const auto run_on_sequence = [&environment,
                                &runner](std::function<void()> task) {
    EXPECT_TRUE(runner->PostTask(std::move(task)));
    environment.RunUntilIdle();
  };
  int start_status = 1;
  lux_handle player = 0;
  run_on_sequence(
      [&] { start_status = RunCPlaybackStart(source->c_str(), &player); });
  ASSERT_EQ(start_status, 0);

  uint8_t playing_event = 0;
  uint8_t ended_event = 0;
  uint8_t error_event = 0;
  uint8_t ended_state = 0;
  double duration = 0.0;
  double current_time = 0.0;
  int poll_status = 0;
  for (std::size_t index = 0;
       index < 100000 &&
       (ended_event == 0 || consumption->non_silent_samples.load() == 0) &&
       poll_status == 0 && error_event == 0;
       ++index) {
    environment.FastForwardBy(absl::Milliseconds(10));
    uint8_t observed_playing = 0;
    uint8_t observed_ended = 0;
    uint8_t observed_error = 0;
    run_on_sequence([&] {
      poll_status = RunCPlaybackPoll(player, &observed_playing, &observed_ended,
                                     &observed_error, &ended_state, &duration,
                                     &current_time);
    });
    playing_event |= observed_playing;
    ended_event |= observed_ended;
    error_event |= observed_error;
    if (poll_status != 0 || error_event != 0) {
      break;
    }
    std::this_thread::yield();
  }
  int finish_status = 1;
  run_on_sequence([&] { finish_status = RunCPlaybackFinish(player); });

  EXPECT_EQ(poll_status, 0);
  EXPECT_EQ(finish_status, 0);
  EXPECT_EQ(error_event, 0);
  EXPECT_NE(playing_event, 0);
  EXPECT_NE(ended_event, 0);
  EXPECT_EQ(ended_state, 1);
  EXPECT_GT(duration, 0.0);
  EXPECT_GT(current_time, 0.0);
  EXPECT_GT(consumption->audio_bytes.load(), 0U);
  EXPECT_GT(consumption->non_silent_samples.load(), 0U);
}
#endif

}
