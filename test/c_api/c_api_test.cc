#include "umbra/c_api/c_api.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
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
#include "c_api_test_support.h"
#include "fake_port.h"
#include "fake_sample_source.h"
#include "gtest/gtest.h"
#ifdef LUX_C_API_DESKTOP_PLAYBACK
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/interface/components.h"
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
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/source_router.h"
#include "umbra/player/text_track.h"
#ifdef LUX_C_API_DESKTOP_PLAYBACK
#include "umbra/settings/store.h"
#include "umbra/source/file_url.h"
#endif

extern "C" int RunCConsumerBegin(void);
extern "C" int RunCConsumerFinish(void);
extern "C" int RunCLegacyConfig(void);
extern "C" int RunCPlaybackStart(const char* source, lux_handle* player);
extern "C" int RunCPlaybackPoll(lux_handle player, uint8_t* ended_event,
                                uint8_t* error_event, uint8_t* ended_state,
                                double* duration, double* current_time);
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
          [this](std::string_view, umbra::player::TextTrackList*,
                 const umbra::player::internal::TextTrackRoutingOptions&,
                 const std::vector<std::string>&, bool,
                 const umbra::pipeline::CmcdOptions&, std::size_t,
                 const std::optional<umbra::settings::Snapshot>&) {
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
  }

  void TearDown() override {
    if (handle_ != 0) {
      EXPECT_EQ(lux_player_destroy(handle_), LUX_STATUS_OK);
    }
    umbra::c_api::testing::SetPlayerCreator({});
  }

  bool install_text_loader_ = true;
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
    uint8_t observed_ended = 0;
    uint8_t observed_error = 0;
    run_on_sequence([&] {
      poll_status = RunCPlaybackPoll(player, &observed_ended, &observed_error,
                                     &ended_state, &duration, &current_time);
    });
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
  EXPECT_NE(ended_event, 0);
  EXPECT_EQ(ended_state, 1);
  EXPECT_GT(duration, 0.0);
  EXPECT_GT(current_time, 0.0);
  EXPECT_GT(consumption->audio_bytes.load(), 0U);
  EXPECT_GT(consumption->non_silent_samples.load(), 0U);
}
#endif

}
