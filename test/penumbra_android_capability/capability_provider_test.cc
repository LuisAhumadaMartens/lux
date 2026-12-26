#include "penumbra/android/capability_provider.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/android/platform_probe.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/decoder_blocklist.h"

namespace penumbra::android {
namespace {

constexpr int32_t kBaseline = 0x01;
constexpr int32_t kHigh = 0x08;
constexpr int32_t kConstrainedBaseline = 0x10000;
constexpr int32_t kAvcLevel3 = 0x100;
constexpr int32_t kAvcLevel4 = 0x800;
constexpr int32_t kAvcLevel5 = 0x4000;
constexpr int32_t kHevcMain10 = 0x02;
constexpr int32_t kHevcLevel51 = 0x10000;

class FakeProbe : public PlatformProbe {
 public:
  absl::StatusOr<std::vector<DecoderDescription>> ListDecoders()
      const override {
    ++list_calls;
    if (!list_status.ok()) {
      return list_status;
    }
    return decoders;
  }

  absl::StatusOr<DeviceProfile> DescribeDevice() const override {
    if (!device_status.ok()) {
      return device_status;
    }
    return device;
  }

  absl::StatusOr<VideoSupport> QueryVideoSupport(
      const VideoFormatQuery& query) const override {
    ++support_calls;
    last_query = query;
    if (!support_status.ok()) {
      return support_status;
    }
    VideoSupport answer = support;
    if (query.width > MaximumWidthFor(query)) {
      answer.size_supported = false;
    }
    return answer;
  }

  absl::StatusOr<DisplayDescription> DescribeDisplay() const override {
    ++display_calls;
    return display;
  }

  absl::StatusOr<AudioOutputDescription> DescribeAudioOutput() const override {
    return audio;
  }

  void SetPlatformChangeListener(std::function<void()> listener) override {
    listener_ = std::move(listener);
  }

  void Change() const {
    if (listener_) {
      listener_();
    }
  }

  bool Listening() const { return static_cast<bool>(listener_); }

  int32_t MaximumWidthFor(const VideoFormatQuery& query) const {
    if (query.profiles.empty() || profile_widths.empty()) {
      return maximum_width;
    }
    int32_t widest = 0;
    for (const int32_t profile : query.profiles) {
      const auto found = profile_widths.find(profile);
      widest = std::max(widest, found == profile_widths.end()
                                    ? maximum_width
                                    : std::min(maximum_width, found->second));
    }
    return widest;
  }

  std::vector<DecoderDescription> decoders;
  VideoSupport support = {.size_supported = true,
                          .rate_supported = true,
                          .covered_by_performance_point = std::nullopt};
  DisplayDescription display;
  AudioOutputDescription audio;
  absl::Status list_status;
  absl::Status support_status;
  absl::Status device_status;
  DeviceProfile device = {.port = "android",
                          .os_version = "34",
                          .device_model = "Pixel 6",
                          .gpu_vendor = "",
                          .gpu_device = "",
                          .driver_version = ""};
  int32_t maximum_width = 4096;
  std::map<int32_t, int32_t> profile_widths;
  mutable int list_calls = 0;
  mutable int support_calls = 0;
  mutable int display_calls = 0;
  mutable VideoFormatQuery last_query;

 private:
  std::function<void()> listener_;
};

DecoderDescription Decoder(std::string name, std::string mime, bool hardware) {
  DecoderDescription decoder;
  decoder.name = std::move(name);
  decoder.mime_type = std::move(mime);
  decoder.hardware_accelerated = hardware;
  decoder.software_only = !hardware;
  return decoder;
}

CapabilityRequest Video(std::string codec_string, int32_t width, int32_t height,
                        int32_t frame_rate) {
  CapabilityRequest request;
  request.stream.codec_string = std::move(codec_string);
  VideoInfo video;
  video.coded_width = width;
  video.coded_height = height;
  video.frame_rate = Rational::Create(frame_rate, 1).value_or(Rational());
  request.stream.format = video;
  return request;
}

CapabilityRequest Audio(std::string codec_string, int32_t channels,
                        int32_t sample_rate = 48000) {
  CapabilityRequest request;
  request.stream.codec_string = std::move(codec_string);
  AudioInfo audio;
  audio.channel_count = channels;
  audio.sample_rate = sample_rate;
  request.stream.format = audio;
  return request;
}

DecodePolicy Policy(bool allow_software,
                    std::span<const BlocklistEntry> blocklist = {},
                    std::vector<std::string> ignored = {}) {
  return {.allow_software_decoders = allow_software,
          .blocklist = blocklist,
          .ignored_blocklist_entries = std::move(ignored)};
}

class AndroidCapabilityProviderTest : public ::testing::Test {
 protected:
  AndroidCapabilityProvider Make(bool allow_software = true) {
    return {probe_, Policy(allow_software)};
  }

  static DecodingCapability Query(const AndroidCapabilityProvider& provider,
                                  const CapabilityRequest& request) {
    const absl::StatusOr<DecodingCapability> result =
        provider.QueryDecoding(request);
    EXPECT_TRUE(result.ok()) << result.status();
    return result.ok() ? *result : DecodingCapability();
  }

  std::shared_ptr<FakeProbe> probe_ = std::make_shared<FakeProbe>();
};

TEST_F(AndroidCapabilityProviderTest, PrefersTheHardwareDecoderForPunchOut) {
  probe_->decoders = {Decoder("c2.android.avc.decoder", "video/avc", false),
                      Decoder("c2.vendor.avc.decoder", "video/avc", true)};
  const AndroidCapabilityProvider provider = Make();

  const DecodingCapability capability =
      Query(provider, Video("avc1.640028", 1920, 1080, 30));

  EXPECT_TRUE(capability.supported);
  EXPECT_TRUE(capability.smooth);
  EXPECT_TRUE(capability.power_efficient);
  EXPECT_EQ(capability.preferred_output_mode, OutputMode::kPunchOut);
  EXPECT_FALSE(capability.output_modes.texture);
  EXPECT_TRUE(capability.output_modes.punch_out);
  EXPECT_FALSE(capability.accepts_fragments);
}

TEST_F(AndroidCapabilityProviderTest, DisallowingSoftwareFiltersRenditions) {
  probe_->decoders = {Decoder("c2.android.avc.decoder", "video/avc", false),
                      Decoder("c2.vendor.hevc.decoder", "video/hevc", true)};
  const AndroidCapabilityProvider allowing = Make(true);
  const AndroidCapabilityProvider refusing = Make(false);

  EXPECT_TRUE(Query(allowing, Video("avc1.42E01E", 640, 360, 30)).supported);
  EXPECT_FALSE(Query(refusing, Video("avc1.42E01E", 640, 360, 30)).supported);
  EXPECT_TRUE(
      Query(refusing, Video("hvc1.1.6.L93.B0", 640, 360, 30)).supported);
}

constexpr std::array<BlocklistEntry, 1> kQuirks = {
    {{.id = "pixel-6-avc",
      .decoder = "c2.vendor.avc.decoder",
      .codec = "h264",
      .port = "android",
      .os_min = "33",
      .os_max = "34",
      .device_model = "Pixel 6",
      .gpu_vendor = "",
      .gpu_device = "",
      .driver_min = "",
      .driver_max = "",
      .reason = "test quirk",
      .evidence = "test",
      .since = "0.1.0"}}};

TEST_F(AndroidCapabilityProviderTest, AppliesTheQuirkTableToThisDevice) {
  probe_->decoders = {Decoder("c2.vendor.avc.decoder", "video/avc", true)};
  const AndroidCapabilityProvider quirked(probe_, Policy(true, kQuirks));
  const AndroidCapabilityProvider ignoring(
      probe_, Policy(true, kQuirks, {"pixel-6-avc"}));

  EXPECT_FALSE(Query(quirked, Video("avc1", 640, 360, 30)).supported);
  EXPECT_TRUE(Query(ignoring, Video("avc1", 640, 360, 30)).supported);

  probe_->device.device_model = "Pixel 7";
  const AndroidCapabilityProvider elsewhere(probe_, Policy(true, kQuirks));
  EXPECT_TRUE(Query(elsewhere, Video("avc1", 640, 360, 30)).supported);
}

TEST_F(AndroidCapabilityProviderTest, ReportsAnUnknownDeviceAsAFailure) {
  probe_->decoders = {Decoder("c2.vendor.avc.decoder", "video/avc", true)};
  probe_->device_status = absl::UnavailableError("no device");
  const AndroidCapabilityProvider provider = Make();

  EXPECT_EQ(provider.QueryDecoding(Video("avc1", 640, 360, 30)).status().code(),
            absl::StatusCode::kUnavailable);
}

TEST_F(AndroidCapabilityProviderTest, IgnoresSecureAndTunneledOnlyDecoders) {
  DecoderDescription secure =
      Decoder("c2.vendor.avc.decoder.secure", "video/avc", true);
  secure.secure_only = true;
  DecoderDescription tunneled =
      Decoder("c2.vendor.avc.decoder.tunneled", "video/avc", true);
  tunneled.tunneled_only = true;
  probe_->decoders = {secure, tunneled};
  const AndroidCapabilityProvider provider = Make();

  EXPECT_FALSE(Query(provider, Video("avc1", 640, 360, 30)).supported);
}

TEST_F(AndroidCapabilityProviderTest, RequiresAListedProfileAndLevel) {
  DecoderDescription decoder =
      Decoder("c2.vendor.avc.decoder", "video/avc", true);
  decoder.profile_levels = {{.profile = kBaseline, .level = kAvcLevel4},
                            {.profile = kHigh, .level = kAvcLevel4}};
  probe_->decoders = {decoder};
  const AndroidCapabilityProvider provider = Make();

  EXPECT_TRUE(Query(provider, Video("avc1.640028", 1280, 720, 30)).supported);
  EXPECT_TRUE(Query(provider, Video("avc1.42E01E", 1280, 720, 30)).supported);
  EXPECT_FALSE(Query(provider, Video("avc1.4D4028", 1280, 720, 30)).supported);
  EXPECT_FALSE(Query(provider, Video("avc1.640033", 1280, 720, 30)).supported);
}

TEST_F(AndroidCapabilityProviderTest, RejectsSizesTheDecoderCannotDecode) {
  probe_->decoders = {Decoder("c2.vendor.avc.decoder", "video/avc", true)};
  probe_->maximum_width = 1920;
  const AndroidCapabilityProvider provider = Make();

  EXPECT_TRUE(Query(provider, Video("avc1", 1920, 1080, 30)).supported);
  EXPECT_FALSE(Query(provider, Video("avc1", 3840, 2160, 30)).supported);
}

TEST_F(AndroidCapabilityProviderTest, AppliesTheSizeLimitOfTheStreamsProfile) {
  DecoderDescription avc = Decoder("c2.vendor.avc.decoder", "video/avc", true);
  avc.profile_levels = {{.profile = kBaseline, .level = kAvcLevel3},
                        {.profile = kHigh, .level = kAvcLevel5}};
  probe_->decoders = {avc};
  probe_->profile_widths = {{kBaseline, 720}, {kHigh, 4096}};
  const AndroidCapabilityProvider provider = Make();

  EXPECT_TRUE(Query(provider, Video("avc1.42E01E", 720, 576, 25)).supported);
  EXPECT_EQ(probe_->last_query.profiles, (std::vector<int32_t>{kBaseline}));
  EXPECT_EQ(probe_->last_query.level, kAvcLevel3);
  EXPECT_FALSE(Query(provider, Video("avc1.42E01E", 1920, 1088, 30)).supported);
  EXPECT_TRUE(Query(provider, Video("avc1.640028", 1920, 1088, 30)).supported);
  EXPECT_EQ(probe_->last_query.profiles, (std::vector<int32_t>{kHigh}));
  EXPECT_EQ(probe_->last_query.level, kAvcLevel4);
  EXPECT_TRUE(Query(provider, Video("avc1", 1920, 1088, 30)).supported);
  EXPECT_TRUE(probe_->last_query.profiles.empty());
  EXPECT_EQ(probe_->last_query.level, 0);
}

TEST_F(AndroidCapabilityProviderTest, AsksAboutEveryListedProfileOfTheStream) {
  DecoderDescription avc = Decoder("c2.vendor.avc.decoder", "video/avc", true);
  avc.profile_levels = {{.profile = kBaseline, .level = kAvcLevel3},
                        {.profile = kConstrainedBaseline, .level = kAvcLevel5},
                        {.profile = kConstrainedBaseline, .level = kAvcLevel4},
                        {.profile = kHigh, .level = kAvcLevel5}};
  probe_->decoders = {avc};
  probe_->profile_widths = {{kBaseline, 720}, {kConstrainedBaseline, 4096}};
  const AndroidCapabilityProvider provider = Make();

  EXPECT_TRUE(Query(provider, Video("avc1.42E01E", 1920, 1088, 30)).supported);
  EXPECT_EQ(probe_->last_query.profiles,
            (std::vector<int32_t>{kBaseline, kConstrainedBaseline}));
  EXPECT_TRUE(Query(provider, Video("avc1.42E028", 1920, 1088, 30)).supported);
  EXPECT_EQ(probe_->last_query.profiles,
            (std::vector<int32_t>{kConstrainedBaseline}));
  EXPECT_FALSE(Query(provider, Video("avc1.42001E", 1920, 1088, 30)).supported);
  EXPECT_EQ(probe_->last_query.profiles, (std::vector<int32_t>{kBaseline}));
}

TEST_F(AndroidCapabilityProviderTest, LeavesTheProfileOutWhenNoneIsListed) {
  probe_->decoders = {Decoder("c2.vendor.avc.decoder", "video/avc", true)};
  probe_->profile_widths = {{kHigh, 720}};
  const AndroidCapabilityProvider provider = Make();

  EXPECT_TRUE(Query(provider, Video("avc1.640028", 1920, 1088, 30)).supported);
  EXPECT_TRUE(probe_->last_query.profiles.empty());
  EXPECT_EQ(probe_->last_query.level, 0);
}

TEST_F(AndroidCapabilityProviderTest, ReportsSlowRatesAsNotSmooth) {
  probe_->decoders = {Decoder("c2.vendor.avc.decoder", "video/avc", true)};
  probe_->support.rate_supported = false;
  const AndroidCapabilityProvider provider = Make();

  const DecodingCapability capability =
      Query(provider, Video("avc1", 1920, 1080, 120));

  EXPECT_TRUE(capability.supported);
  EXPECT_FALSE(capability.smooth);
}

TEST_F(AndroidCapabilityProviderTest, HonoursPerformancePoints) {
  probe_->decoders = {Decoder("c2.vendor.avc.decoder", "video/avc", true)};
  probe_->support.covered_by_performance_point = false;
  const AndroidCapabilityProvider provider = Make();

  EXPECT_FALSE(Query(provider, Video("avc1", 1920, 1080, 60)).smooth);
}

TEST_F(AndroidCapabilityProviderTest, LimitsSoftwareSmoothnessTo1080p60) {
  probe_->decoders = {Decoder("c2.android.avc.decoder", "video/avc", false)};
  const AndroidCapabilityProvider provider = Make();

  EXPECT_TRUE(Query(provider, Video("avc1", 1920, 1080, 60)).smooth);
  EXPECT_FALSE(Query(provider, Video("avc1", 3840, 2160, 30)).smooth);
}

TEST_F(AndroidCapabilityProviderTest, AnswersUnsupportedForWhatItCannotPlay) {
  probe_->decoders = {
      Decoder("c2.vendor.avc.decoder", "video/avc", true),
      Decoder("c2.android.aac.decoder", "audio/mp4a-latm", false)};
  const AndroidCapabilityProvider provider = Make();

  CapabilityRequest protected_video = Video("avc1", 640, 360, 30);
  protected_video.key_system = "com.widevine.alpha";
  CapabilityRequest encrypted = Video("avc1", 640, 360, 30);
  encrypted.encryption_scheme = EncryptionScheme::kCenc;
  CapabilityRequest unknown_container = Video("avc1", 640, 360, 30);
  unknown_container.mime_type = "video/x-unknown";
  CapabilityRequest wrong_codec = Video("avc1", 640, 360, 30);
  wrong_codec.stream.codec = CodecId::kHevc;
  CapabilityRequest text;
  text.stream.format = TextInfo();

  EXPECT_FALSE(Query(provider, protected_video).supported);
  EXPECT_FALSE(Query(provider, encrypted).supported);
  EXPECT_FALSE(Query(provider, unknown_container).supported);
  EXPECT_FALSE(Query(provider, wrong_codec).supported);
  EXPECT_FALSE(Query(provider, text).supported);
  EXPECT_FALSE(Query(provider, Video("nonsense", 640, 360, 30)).supported);
  EXPECT_FALSE(Query(provider, Video("vp09.00.10.08", 640, 360, 30)).supported);
  EXPECT_FALSE(Query(provider, Audio("avc1", 2)).supported);
  EXPECT_FALSE(Query(provider, Video("mp4a.40.2", 640, 360, 30)).supported);
}

TEST_F(AndroidCapabilityProviderTest, AcceptsKnownContainersWithParameters) {
  probe_->decoders = {Decoder("c2.vendor.avc.decoder", "video/avc", true)};
  const AndroidCapabilityProvider provider = Make();
  CapabilityRequest request = Video("avc1.42E01E", 640, 360, 30);
  request.mime_type = "Video/MP4; codecs=\"avc1.42E01E\"";

  EXPECT_TRUE(Query(provider, request).supported);
}

TEST_F(AndroidCapabilityProviderTest, RejectsNegativeValues) {
  const AndroidCapabilityProvider provider = Make();
  CapabilityRequest negative_bitrate = Video("avc1", 640, 360, 30);
  negative_bitrate.bitrate = -1;

  EXPECT_EQ(provider.QueryDecoding(negative_bitrate).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(provider.QueryDecoding(Video("avc1", -1, 360, 30)).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(AndroidCapabilityProviderTest, FiltersAudioByChannelCount) {
  DecoderDescription aac =
      Decoder("c2.android.aac.decoder", "audio/mp4a-latm", false);
  aac.input_channels = {{.minimum = 1, .maximum = 8}};
  probe_->decoders = {aac};
  const AndroidCapabilityProvider provider = Make();

  const DecodingCapability capability = Query(provider, Audio("mp4a.40.2", 2));

  EXPECT_TRUE(capability.supported);
  EXPECT_TRUE(capability.smooth);
  EXPECT_EQ(capability.preferred_output_mode, OutputMode::kTexture);
  EXPECT_FALSE(capability.output_modes.punch_out);
  EXPECT_FALSE(Query(provider, Audio("mp4a.40.2", 16)).supported);
}

TEST_F(AndroidCapabilityProviderTest, FiltersAudioByChannelRanges) {
  DecoderDescription surround =
      Decoder("c2.vendor.eac3.decoder", "audio/eac3", true);
  surround.input_channels = {{.minimum = 2, .maximum = 6}};
  DecoderDescription gapped =
      Decoder("c2.vendor.opus.decoder", "audio/opus", true);
  gapped.input_channels = {{.minimum = 1, .maximum = 2},
                           {.minimum = 6, .maximum = 8}};
  probe_->decoders = {surround, gapped,
                      Decoder("c2.android.flac.decoder", "audio/flac", false)};
  const AndroidCapabilityProvider provider = Make();

  EXPECT_FALSE(Query(provider, Audio("ec-3", 1)).supported);
  EXPECT_TRUE(Query(provider, Audio("ec-3", 2)).supported);
  EXPECT_TRUE(Query(provider, Audio("ec-3", 4)).supported);
  EXPECT_TRUE(Query(provider, Audio("ec-3", 6)).supported);
  EXPECT_FALSE(Query(provider, Audio("ec-3", 8)).supported);
  EXPECT_TRUE(Query(provider, Audio("opus", 1)).supported);
  EXPECT_TRUE(Query(provider, Audio("opus", 2)).supported);
  EXPECT_FALSE(Query(provider, Audio("opus", 4)).supported);
  EXPECT_TRUE(Query(provider, Audio("opus", 7)).supported);
  EXPECT_FALSE(Query(provider, Audio("opus", 9)).supported);
  EXPECT_TRUE(Query(provider, Audio("opus", 0)).supported);
  EXPECT_TRUE(Query(provider, Audio("flac", 32)).supported);
}

TEST_F(AndroidCapabilityProviderTest, RejectsANegativeChannelCount) {
  const AndroidCapabilityProvider provider = Make();

  EXPECT_EQ(provider.QueryDecoding(Audio("mp3", -1)).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(AndroidCapabilityProviderTest, FiltersAudioBySampleRate) {
  DecoderDescription mp3 =
      Decoder("c2.android.mp3.decoder", "audio/mpeg", false);
  mp3.sample_rates = {{.minimum_hz = 8000, .maximum_hz = 12000},
                      {.minimum_hz = 48000, .maximum_hz = 48000}};
  probe_->decoders = {mp3};
  const AndroidCapabilityProvider provider = Make();

  EXPECT_TRUE(Query(provider, Audio("mp3", 2, 8000)).supported);
  EXPECT_TRUE(Query(provider, Audio("mp3", 2, 12000)).supported);
  EXPECT_FALSE(Query(provider, Audio("mp3", 2, 44100)).supported);
  EXPECT_TRUE(Query(provider, Audio("mp3", 2, 48000)).supported);
  EXPECT_FALSE(Query(provider, Audio("mp3", 2, 96000)).supported);
  EXPECT_TRUE(Query(provider, Audio("mp3", 2, 0)).supported);
}

TEST_F(AndroidCapabilityProviderTest, RejectsANegativeSampleRate) {
  const AndroidCapabilityProvider provider = Make();

  EXPECT_EQ(provider.QueryDecoding(Audio("mp3", 2, -1)).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(AndroidCapabilityProviderTest, NeedsAnHdrDisplayForHdrStreams) {
  DecoderDescription hevc =
      Decoder("c2.vendor.hevc.decoder", "video/hevc", true);
  hevc.profile_levels = {{.profile = kHevcMain10, .level = kHevcLevel51}};
  probe_->decoders = {hevc};
  CapabilityRequest request = Video("hvc1.2.4.L150.B0", 3840, 2160, 30);
  request.hdr_format = "pq";

  EXPECT_FALSE(Query(Make(), request).supported);

  probe_->display.hdr10 = true;
  EXPECT_TRUE(Query(Make(), request).supported);

  request.hdr_format = "hlg";
  EXPECT_FALSE(Query(Make(), request).supported);
  request.hdr_format = "dolby-vision";
  EXPECT_FALSE(Query(Make(), request).supported);
}

TEST_F(AndroidCapabilityProviderTest, CachesUntilThePlatformChanges) {
  probe_->decoders = {Decoder("c2.vendor.avc.decoder", "video/avc", true)};
  AndroidCapabilityProvider provider = Make();
  int changes = 0;
  provider.SetChangeObserver([&changes] { ++changes; });
  const CapabilityRequest request = Video("avc1", 1280, 720, 30);

  EXPECT_TRUE(Query(provider, request).supported);
  EXPECT_TRUE(Query(provider, request).supported);
  EXPECT_EQ(probe_->list_calls, 1);
  EXPECT_EQ(probe_->support_calls, 1);

  probe_->decoders.clear();
  EXPECT_TRUE(Query(provider, request).supported);

  probe_->Change();

  EXPECT_EQ(changes, 1);
  EXPECT_FALSE(Query(provider, request).supported);
  EXPECT_EQ(probe_->list_calls, 2);
}

TEST_F(AndroidCapabilityProviderTest, RefreshesTheOutputDescriptionOnChange) {
  probe_->display.modes = {
      {.width = 1920, .height = 1080, .refresh_rate_millihertz = 60000}};
  probe_->audio = {.maximum_channels = 2, .encodings = {2}};
  const AndroidCapabilityProvider provider = Make();

  const absl::StatusOr<OutputCapabilities> before = provider.QueryOutput();
  probe_->display.modes.push_back(
      {.width = 3840, .height = 2160, .refresh_rate_millihertz = 120000});
  probe_->audio = {.maximum_channels = 8, .encodings = {2, 5, 6}};
  const absl::StatusOr<OutputCapabilities> cached = provider.QueryOutput();
  probe_->Change();
  const absl::StatusOr<OutputCapabilities> after = provider.QueryOutput();

  ASSERT_TRUE(before.ok() && cached.ok() && after.ok());
  EXPECT_EQ(*before, *cached);
  EXPECT_EQ(probe_->display_calls, 2);
  EXPECT_EQ(after->display.modes.size(), 2U);
  EXPECT_EQ(after->audio.maximum_channels, 8);
}

TEST_F(AndroidCapabilityProviderTest, StopsListeningWhenDestroyed) {
  {
    const AndroidCapabilityProvider provider = Make();
    EXPECT_TRUE(probe_->Listening());
  }
  EXPECT_FALSE(probe_->Listening());
}

TEST_F(AndroidCapabilityProviderTest, ReportsProbeFailuresWithoutCachingThem) {
  probe_->decoders = {Decoder("c2.vendor.avc.decoder", "video/avc", true)};
  probe_->list_status = absl::UnavailableError("media server died");
  const AndroidCapabilityProvider provider = Make();
  const CapabilityRequest request = Video("avc1", 640, 360, 30);

  EXPECT_EQ(provider.QueryDecoding(request).status().code(),
            absl::StatusCode::kUnavailable);
  probe_->list_status = absl::OkStatus();
  probe_->support_status = absl::UnavailableError("codec service died");
  EXPECT_EQ(provider.QueryDecoding(request).status().code(),
            absl::StatusCode::kUnavailable);
  probe_->support_status = absl::OkStatus();

  EXPECT_TRUE(Query(provider, request).supported);
}

TEST_F(AndroidCapabilityProviderTest, ChangesTypeOnlyWithinAnAdaptiveDecoder) {
  DecoderDescription adaptive =
      Decoder("c2.vendor.avc.decoder", "video/avc", true);
  adaptive.adaptive_playback = true;
  probe_->decoders = {adaptive};
  const AndroidCapabilityProvider provider = Make();
  StreamConfig from;
  from.info = Video("avc1", 640, 360, 30).stream;
  from.info.codec = CodecId::kH264;
  StreamConfig to = from;
  std::get<VideoInfo>(to.info.format).coded_width = 1280;

  EXPECT_EQ(provider.CanChangeType(from, to), absl::StatusOr<bool>(true));

  StreamConfig other_track = to;
  other_track.info.track_id = 7;
  EXPECT_EQ(provider.CanChangeType(from, other_track),
            absl::StatusOr<bool>(false));
  StreamConfig other_mode = to;
  other_mode.output_mode = OutputMode::kPunchOut;
  EXPECT_EQ(provider.CanChangeType(from, other_mode),
            absl::StatusOr<bool>(false));
  StreamConfig other_framing = to;
  other_framing.info.nal_unit_framing = NalUnitFraming::kAnnexB;
  EXPECT_EQ(provider.CanChangeType(from, other_framing),
            absl::StatusOr<bool>(false));
  StreamConfig other_colour = to;
  std::get<VideoInfo>(other_colour.info.format).color.primaries = 9;
  EXPECT_EQ(provider.CanChangeType(from, other_colour),
            absl::StatusOr<bool>(false));

  probe_->decoders.front().adaptive_playback = false;
  EXPECT_EQ(Make().CanChangeType(from, to), absl::StatusOr<bool>(false));
}

TEST_F(AndroidCapabilityProviderTest, ChangesAacOnlyWithTheSameConfiguration) {
  probe_->decoders = {
      Decoder("c2.android.aac.decoder", "audio/mp4a-latm", false)};
  const AndroidCapabilityProvider provider = Make();
  StreamConfig from;
  from.info = Audio("mp4a.40.2", 2).stream;
  from.info.codec = CodecId::kAac;
  from.info.codec_config = SharedBytes::Copy(std::vector<uint8_t>{0x12, 0x10});
  const StreamConfig same = from;
  StreamConfig different = from;
  different.info.codec_config =
      SharedBytes::Copy(std::vector<uint8_t>{0x11, 0x90});

  EXPECT_EQ(provider.CanChangeType(from, same), absl::StatusOr<bool>(true));
  EXPECT_EQ(provider.CanChangeType(from, different),
            absl::StatusOr<bool>(false));
  StreamConfig other_rate = from;
  std::get<AudioInfo>(other_rate.info.format).sample_rate = 44100;
  EXPECT_EQ(provider.CanChangeType(from, other_rate),
            absl::StatusOr<bool>(false));
  StreamConfig other_channels = from;
  std::get<AudioInfo>(other_channels.info.format).channel_count = 1;
  EXPECT_EQ(provider.CanChangeType(from, other_channels),
            absl::StatusOr<bool>(false));
}

TEST_F(AndroidCapabilityProviderTest, RequiresAListedAacProfile) {
  DecoderDescription aac =
      Decoder("c2.android.aac.decoder", "audio/mp4a-latm", false);
  aac.profile_levels = {{.profile = 2, .level = 0}};
  probe_->decoders = {aac};
  const AndroidCapabilityProvider provider = Make();

  EXPECT_TRUE(Query(provider, Audio("mp4a.40.2", 2)).supported);
  EXPECT_FALSE(Query(provider, Audio("mp4a.40.42", 2)).supported);
}

TEST_F(AndroidCapabilityProviderTest, KeepsAdjacentStringsApartInTheCache) {
  probe_->decoders = {Decoder("c2.vendor.avc.decoder", "video/avc", true)};
  const AndroidCapabilityProvider provider = Make();
  CapabilityRequest unreadable = Video("avc1|", 640, 360, 30);
  unreadable.stream.codec = CodecId::kH264;
  unreadable.mime_type = "video/mp4;x=";
  CapabilityRequest readable = Video("", 640, 360, 30);
  readable.stream.codec = CodecId::kH264;
  readable.mime_type = "video/mp4;x=|avc1";

  EXPECT_FALSE(Query(provider, unreadable).supported);
  EXPECT_TRUE(Query(provider, readable).supported);
}

}
}
