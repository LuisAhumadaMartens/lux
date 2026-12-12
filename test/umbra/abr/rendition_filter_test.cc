#include "umbra/abr/rendition_filter.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/codec/codec_string.h"
#include "umbra/manifest/hls_parser.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::abr {
namespace {

manifest::Track MakeTrack(std::string id, std::int32_t height,
                          std::int64_t bitrate, std::uint8_t profile = 100) {
  manifest::Track track;
  track.id = manifest::TrackId(std::move(id));
  track.bandwidth_bps = bitrate;
  track.codecs.emplace_back(codec::AvcCodec{
      .profile_idc = profile, .constraint_flags = 0, .level_idc = 31});
  track.format =
      manifest::VideoTrackFormat{.width = height * 16 / 9,
                                 .height = height,
                                 .frame_rate = penumbra::Rational::Of(30, 1),
                                 .bit_depth = 8,
                                 .range = manifest::VideoRange::kSdr,
                                 .color = {},
                                 .dolby_vision = std::nullopt};
  return track;
}

RenditionDescriptor Describe(const manifest::Track& track) {
  return RenditionDescriptor{
      .id = track.id.Value(),
      .height = std::get<manifest::VideoTrackFormat>(track.format).height,
      .bitrate_bps = track.bandwidth_bps.value_or(0)};
}

manifest::HlsTrackExtension WithSupplementalCodecs(std::string codecs) {
  manifest::HlsTrackExtension extension;
  extension.supplemental_codecs = std::move(codecs);
  return extension;
}

class FakeCapabilityProvider : public penumbra::CapabilityProvider {
 public:
  absl::StatusOr<penumbra::DecodingCapability> QueryDecoding(
      const penumbra::CapabilityRequest& request) const override {
    requests.push_back(request);
    const bool supported = request.stream.codec_string != "avc1.64001f" &&
                           request.hdr_format.empty();
    return penumbra::DecodingCapability{
        .supported = supported,
        .smooth = supported,
        .power_efficient = false,
        .preferred_output_mode =
            request.stream.codec == penumbra::CodecId::kH264
                ? h264_output_mode
                : penumbra::OutputMode::kTexture,
        .accepts_fragments = false};
  }

  absl::StatusOr<bool> CanChangeType(
      const penumbra::StreamConfig& from,
      const penumbra::StreamConfig& to) const override {
    static_cast<void>(from);
    static_cast<void>(to);
    return false;
  }

  penumbra::OutputMode h264_output_mode = penumbra::OutputMode::kTexture;
  mutable std::vector<penumbra::CapabilityRequest> requests;
};

class HdrCapabilityProvider : public penumbra::CapabilityProvider {
 public:
  absl::StatusOr<penumbra::DecodingCapability> QueryDecoding(
      const penumbra::CapabilityRequest& request) const override {
    requests.push_back(request);
    if (error_on_base && request.hdr_format != "dolby-vision") {
      return absl::InternalError("base query failed");
    }
    const bool supported = request.hdr_format == supported_format;
    return penumbra::DecodingCapability{
        .supported = supported,
        .smooth = supported && smooth,
        .power_efficient = false,
        .preferred_output_mode = penumbra::OutputMode::kTexture,
        .accepts_fragments = false};
  }

  absl::StatusOr<bool> CanChangeType(
      const penumbra::StreamConfig& from,
      const penumbra::StreamConfig& to) const override {
    static_cast<void>(from);
    static_cast<void>(to);
    return false;
  }

  std::string supported_format;
  bool smooth = true;
  bool error_on_base = false;
  mutable std::vector<penumbra::CapabilityRequest> requests;
};

TEST(RenditionFilterTest, SupplementalDolbyVisionFallsBackToHdrBase) {
  constexpr std::string_view input =
      "#EXTM3U\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2500000,CODECS=\"hvc1.2.4.L153.B0\","
      "VIDEO-RANGE=PQ,SUPPLEMENTAL-CODECS=\"dvh1.08.04/db1p\"\n"
      "pq.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2000000,CODECS=\"hvc1.2.4.L153.B0\","
      "VIDEO-RANGE=HLG,SUPPLEMENTAL-CODECS=\"dvh1.08.04/db4h\"\n"
      "hlg.m3u8\n";
  const auto parsed = manifest::ParseHlsPlaylist(input);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto* set = parsed->periods.front()->FindSwitchingSet(
      manifest::HlsVideoSwitchingSetId());
  ASSERT_NE(set, nullptr);
  ASSERT_EQ(set->tracks.size(), 2);

  for (std::size_t i = 0; i < set->tracks.size(); ++i) {
    HdrCapabilityProvider provider;
    provider.supported_format = i == 0 ? "pq" : "hlg";
    const std::vector<const manifest::Track*> tracks{set->tracks[i].get()};
    const auto result = QueryRenditionCapabilities(tracks, provider);
    ASSERT_TRUE(result.ok()) << result.status();
    ASSERT_EQ(result->size(), 1);
    EXPECT_TRUE(result->front().supported);
    EXPECT_TRUE(result->front().smooth);
    ASSERT_EQ(provider.requests.size(), 2);
    EXPECT_EQ(provider.requests[0].hdr_format, "dolby-vision");
    EXPECT_TRUE(
        std::get<penumbra::VideoInfo>(provider.requests[0].stream.format)
            .dolby_vision.has_value());
    EXPECT_EQ(provider.requests[1].hdr_format, provider.supported_format);
    EXPECT_FALSE(
        std::get<penumbra::VideoInfo>(provider.requests[1].stream.format)
            .dolby_vision.has_value());
    EXPECT_EQ(provider.requests[1].stream.codec_string, "hvc1.2.4.L153.B0");
    EXPECT_EQ(std::get<penumbra::VideoInfo>(provider.requests[1].stream.format)
                  .color.transfer,
              i == 0 ? 16 : 18);
  }
}

TEST(RenditionFilterTest, DolbyVisionFallbackRespectsSupportAndProvenance) {
  auto track = MakeTrack("video", 1080, 4'000'000);
  track.codecs.front() = codec::HevcCodec{};
  auto& video = std::get<manifest::VideoTrackFormat>(track.format);
  video.range = manifest::VideoRange::kPq;
  video.dolby_vision = penumbra::DolbyVisionConfig{.profile = 8, .level = 4};
  track.extension = WithSupplementalCodecs("dvh1.08.04/db1p");
  const std::vector<const manifest::Track*> tracks{&track};

  HdrCapabilityProvider supported;
  supported.supported_format = "dolby-vision";
  supported.smooth = false;
  const auto preferred = QueryRenditionCapabilities(tracks, supported);
  ASSERT_TRUE(preferred.ok()) << preferred.status();
  EXPECT_TRUE(preferred->front().supported);
  EXPECT_FALSE(preferred->front().smooth);
  EXPECT_EQ(supported.requests.size(), 1);

  HdrCapabilityProvider unsupported;
  unsupported.supported_format = "none";
  const auto rejected = QueryRenditionCapabilities(tracks, unsupported);
  ASSERT_TRUE(rejected.ok()) << rejected.status();
  EXPECT_FALSE(rejected->front().supported);
  EXPECT_EQ(unsupported.requests.size(), 2);

  HdrCapabilityProvider failed;
  failed.error_on_base = true;
  EXPECT_FALSE(QueryRenditionCapabilities(tracks, failed).ok());

  track.extension = manifest::DashTrackExtension{};
  HdrCapabilityProvider primary;
  primary.supported_format = "pq";
  const auto no_supplement = QueryRenditionCapabilities(tracks, primary);
  ASSERT_TRUE(no_supplement.ok()) << no_supplement.status();
  EXPECT_FALSE(no_supplement->front().supported);
  EXPECT_EQ(primary.requests.size(), 1);

  track.extension = WithSupplementalCodecs("dvh1.08.04/db1p");
  video.range = manifest::VideoRange::kUnspecified;
  const HdrCapabilityProvider unknown_range;
  const auto unknown = QueryRenditionCapabilities(tracks, unknown_range);
  ASSERT_TRUE(unknown.ok()) << unknown.status();
  EXPECT_EQ(unknown_range.requests.size(), 1);

  video.range = manifest::VideoRange::kPq;
  track.extension = WithSupplementalCodecs("dvh1.09.04/db1p");
  const HdrCapabilityProvider mismatch;
  const auto different = QueryRenditionCapabilities(tracks, mismatch);
  ASSERT_TRUE(different.ok()) << different.status();
  EXPECT_EQ(mismatch.requests.size(), 1);

  track.extension = WithSupplementalCodecs("dvh1.08.04/db1p");
  track.codecs.front() = codec::AvcCodec{};
  const HdrCapabilityProvider wrong_base;
  const auto different_base = QueryRenditionCapabilities(tracks, wrong_base);
  ASSERT_TRUE(different_base.ok()) << different_base.status();
  EXPECT_EQ(wrong_base.requests.size(), 1);

  track.codecs.front() =
      codec::DolbyVisionCodec{.sample_entry = "dvh1", .profile = 8, .level = 4};
  const HdrCapabilityProvider primary_codec;
  const auto no_base = QueryRenditionCapabilities(tracks, primary_codec);
  ASSERT_TRUE(no_base.ok()) << no_base.status();
  EXPECT_EQ(primary_codec.requests.size(), 1);
}

TEST(RenditionFilterTest, RejectsUnprovenDolbyVisionBaseCompatibility) {
  struct Case {
    std::string supplemental;
    std::uint8_t profile;
    manifest::VideoRange range;
    bool av1 = false;
  };
  const std::vector<Case> cases{
      {"dvh1.08.04/db4h", 8, manifest::VideoRange::kPq},
      {"dvh1.08.04/db1p", 8, manifest::VideoRange::kHlg},
      {"dvh1.05.04/db1p", 5, manifest::VideoRange::kPq},
      {"dvh1.07.04/db1p", 7, manifest::VideoRange::kPq},
      {"dvh1.08.04", 8, manifest::VideoRange::kPq},
      {"dvh1.08.04/xxxx", 8, manifest::VideoRange::kPq},
      {"dvh1.08.04/db1p/db4h", 8, manifest::VideoRange::kPq},
      {"dvh1.08.04/db1p/xxxx", 8, manifest::VideoRange::kPq},
      {"dvh1.08.04/db1p,dvh1.08.04/db4h", 8, manifest::VideoRange::kPq},
      {"dav1.10.04", 10, manifest::VideoRange::kPq, true},
      {"dav1.10.04/db4h", 10, manifest::VideoRange::kPq, true},
      {"dav1.08.04/db1p", 8, manifest::VideoRange::kPq, true},
  };
  for (const auto& test : cases) {
    SCOPED_TRACE(test.supplemental);
    auto track = MakeTrack("video", 1080, 4'000'000);
    if (test.av1) {
      track.codecs.front() = codec::Av1Codec{};
    } else {
      track.codecs.front() = codec::HevcCodec{};
    }
    auto& video = std::get<manifest::VideoTrackFormat>(track.format);
    video.range = test.range;
    video.dolby_vision =
        penumbra::DolbyVisionConfig{.profile = test.profile, .level = 4};
    track.extension = WithSupplementalCodecs(test.supplemental);
    HdrCapabilityProvider provider;
    provider.supported_format =
        test.range == manifest::VideoRange::kPq ? "pq" : "hlg";
    const std::vector<const manifest::Track*> tracks{&track};
    const auto result = QueryRenditionCapabilities(tracks, provider);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_FALSE(result->front().supported);
    EXPECT_EQ(provider.requests.size(), 1);
  }
}

TEST(RenditionFilterTest, FallsBackForCompatibleAv1DolbyVision) {
  for (const auto& range :
       {manifest::VideoRange::kPq, manifest::VideoRange::kHlg}) {
    auto track = MakeTrack("video", 1080, 4'000'000);
    track.codecs.front() = codec::Av1Codec{};
    auto& video = std::get<manifest::VideoTrackFormat>(track.format);
    video.range = range;
    video.dolby_vision = penumbra::DolbyVisionConfig{.profile = 10, .level = 4};
    track.extension = WithSupplementalCodecs(range == manifest::VideoRange::kPq
                                                 ? "dav1.10.04/db1p"
                                                 : "dav1.10.04/db4h");
    HdrCapabilityProvider provider;
    provider.supported_format =
        range == manifest::VideoRange::kPq ? "pq" : "hlg";
    const std::vector<const manifest::Track*> tracks{&track};
    const auto result = QueryRenditionCapabilities(tracks, provider);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_TRUE(result->front().supported);
    ASSERT_EQ(provider.requests.size(), 2);
    EXPECT_EQ(provider.requests.back().stream.codec, penumbra::CodecId::kAv1);
  }
}

TEST(RenditionFilterTest, FiltersUnsupportedAndNotSmoothRenditions) {
  const auto low = MakeTrack("low", 360, 500'000, 77);
  const auto mid = MakeTrack("mid", 720, 1'500'000);
  const auto high = MakeTrack("high", 1080, 4'000'000);
  const std::vector<RenditionDescriptor> renditions{
      Describe(low), Describe(mid), Describe(high)};
  const std::vector<RenditionCapability> capabilities{
      {.id = "low", .supported = true, .smooth = true},
      {.id = "mid", .supported = true, .smooth = false},
      {.id = "high", .supported = false, .smooth = false}};

  const auto result =
      FilterRenditions(renditions, capabilities, FilterPolicy{});

  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->eligible_indices.size(), 1);
  EXPECT_EQ(result->eligible_indices.front(), 0);
  ASSERT_EQ(result->excluded.size(), 2);
  EXPECT_EQ(result->excluded[0].id, "mid");
  EXPECT_EQ(result->excluded[0].reason, FilterReason::kNotSmooth);
  EXPECT_EQ(result->excluded[1].id, "high");
  EXPECT_EQ(result->excluded[1].reason, FilterReason::kUnsupported);
}

TEST(RenditionFilterTest, MixedOutputSetKeepsPunchOutRenditions) {
  const auto low = MakeTrack("h264-low", 360, 500'000, 66);
  const auto high = MakeTrack("h264-high", 720, 1'500'000, 77);
  auto vp8 = MakeTrack("vp8", 480, 900'000);
  vp8.codecs.front() = codec::Vp8Codec{};
  const std::vector<const manifest::Track*> tracks{&vp8, &low, &high};
  const std::vector<RenditionDescriptor> renditions{
      Describe(vp8), Describe(low), Describe(high)};

  FakeCapabilityProvider provider;
  provider.h264_output_mode = penumbra::OutputMode::kPunchOut;
  const auto mixed = QueryRenditionCapabilities(tracks, provider);
  ASSERT_TRUE(mixed.ok()) << mixed.status();
  FilterPolicy policy;
  policy.viewport_height_pixels = 480;
  const auto filtered = FilterRenditions(renditions, *mixed, policy);
  ASSERT_TRUE(filtered.ok()) << filtered.status();
  EXPECT_EQ(filtered->eligible_indices, (std::vector<std::size_t>{1, 2}));
  ASSERT_EQ(filtered->excluded.size(), 1);
  EXPECT_EQ(filtered->excluded.front().id, "vp8");
  EXPECT_EQ(filtered->excluded.front().reason, FilterReason::kOutputMode);

  provider.h264_output_mode = penumbra::OutputMode::kTexture;
  const auto texture_only = QueryRenditionCapabilities(tracks, provider);
  ASSERT_TRUE(texture_only.ok()) << texture_only.status();
  const auto unfiltered =
      FilterRenditions(renditions, *texture_only, FilterPolicy{});
  ASSERT_TRUE(unfiltered.ok()) << unfiltered.status();
  EXPECT_EQ(unfiltered->eligible_indices, (std::vector<std::size_t>{0, 1, 2}));
  EXPECT_TRUE(unfiltered->excluded.empty());
}

TEST(RenditionFilterTest, EmptyResultPreservesReasonsForSourceFailure) {
  const auto track = MakeTrack("unsupported", 1080, 4'000'000);
  const std::vector<RenditionDescriptor> renditions{Describe(track)};
  const std::vector<RenditionCapability> capabilities{
      {.id = "unsupported", .supported = false, .smooth = false}};

  const auto result =
      FilterRenditions(renditions, capabilities, FilterPolicy{});

  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_TRUE(result->eligible_indices.empty());
  ASSERT_EQ(result->excluded.size(), 1);
  EXPECT_EQ(result->excluded.front().reason, FilterReason::kUnsupported);
}

TEST(RenditionFilterTest, ViewportCapTracksResizeInBothDirections) {
  const auto low = MakeTrack("low", 360, 500'000);
  const auto medium = MakeTrack("medium", 720, 1'500'000);
  const auto high = MakeTrack("high", 1080, 4'000'000);
  const std::vector<RenditionDescriptor> renditions{
      Describe(low), Describe(medium), Describe(high)};
  const std::vector<RenditionCapability> capabilities{
      {.id = "low", .supported = true, .smooth = true},
      {.id = "medium", .supported = true, .smooth = true},
      {.id = "high", .supported = true, .smooth = true}};

  FilterPolicy small_viewport;
  small_viewport.viewport_height_pixels = 360;
  auto small_result =
      FilterRenditions(renditions, capabilities, small_viewport);
  ASSERT_TRUE(small_result.ok()) << small_result.status();
  ASSERT_EQ(small_result->eligible_indices.size(), 1);
  EXPECT_EQ(small_result->eligible_indices.front(), 0);

  FilterPolicy large_viewport;
  large_viewport.viewport_height_pixels = 1080;
  auto large_result =
      FilterRenditions(renditions, capabilities, large_viewport);
  ASSERT_TRUE(large_result.ok()) << large_result.status();
  ASSERT_EQ(large_result->eligible_indices.size(), 3);
}

TEST(RenditionFilterTest, HeightAndBitrateCapsHaveDistinctReasons) {
  const auto low = MakeTrack("low", 360, 500'000);
  const auto high_bitrate = MakeTrack("high_bitrate", 720, 4'000'000);
  const auto high = MakeTrack("high", 1080, 1'500'000);
  const std::vector<RenditionDescriptor> renditions{
      Describe(low), Describe(high_bitrate), Describe(high)};
  const std::vector<RenditionCapability> capabilities{
      {.id = "low", .supported = true, .smooth = true},
      {.id = "high_bitrate", .supported = true, .smooth = true},
      {.id = "high", .supported = true, .smooth = true}};
  FilterPolicy policy;
  policy.max_height = 720;
  policy.max_bitrate_bps = 1'500'000;

  const auto result = FilterRenditions(renditions, capabilities, policy);

  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->eligible_indices.size(), 1);
  EXPECT_EQ(result->eligible_indices.front(), 0);
  ASSERT_EQ(result->excluded.size(), 2);
  EXPECT_EQ(result->excluded[0].reason, FilterReason::kMaximumBitrate);
  EXPECT_EQ(result->excluded[1].reason, FilterReason::kMaximumHeight);
}

TEST(RenditionFilterTest, ManualSelectionKeepsOnlySelectedTrack) {
  const auto low = MakeTrack("low", 360, 500'000);
  const auto medium = MakeTrack("medium", 720, 1'500'000);
  const auto high = MakeTrack("high", 1080, 4'000'000);
  const std::vector<RenditionDescriptor> renditions{
      Describe(low), Describe(medium), Describe(high)};
  const std::vector<RenditionCapability> capabilities{
      {.id = "low", .supported = true, .smooth = true},
      {.id = "medium", .supported = true, .smooth = true},
      {.id = "high", .supported = true, .smooth = true}};
  FilterPolicy policy;
  policy.manual_selection = "medium";

  const auto result = FilterRenditions(renditions, capabilities, policy);

  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->eligible_indices.size(), 1);
  EXPECT_EQ(result->eligible_indices.front(), 1);
  ASSERT_EQ(result->excluded.size(), 2);
  EXPECT_EQ(result->excluded[0].reason, FilterReason::kManualSelection);
  EXPECT_EQ(result->excluded[1].reason, FilterReason::kManualSelection);
}

TEST(RenditionFilterTest, AppliesDataSaverBitrateCap) {
  const auto low = MakeTrack("low", 360, 500'000);
  const auto high = MakeTrack("high", 720, 1'500'000);
  const std::vector<RenditionDescriptor> renditions{Describe(low),
                                                    Describe(high)};
  const std::vector<RenditionCapability> capabilities{
      {.id = "low", .supported = true, .smooth = true},
      {.id = "high", .supported = true, .smooth = true}};
  FilterPolicy policy;
  policy.data_saver_max_bitrate_bps = 1'000'000;

  const auto result = FilterRenditions(renditions, capabilities, policy);

  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->eligible_indices.size(), 1);
  ASSERT_EQ(result->excluded.size(), 1);
  EXPECT_EQ(result->excluded.front().reason, FilterReason::kDataSaver);
}

TEST(RenditionFilterTest, AppliesCmsdAndDecodeDropCaps) {
  const auto low = MakeTrack("low", 360, 500'000);
  const auto high_bitrate = MakeTrack("high_bitrate", 720, 1'500'000);
  const auto high = MakeTrack("high", 1080, 1'000'000);
  const std::vector<RenditionDescriptor> renditions{
      Describe(low), Describe(high_bitrate), Describe(high)};
  const std::vector<RenditionCapability> capabilities{
      {.id = "low", .supported = true, .smooth = true},
      {.id = "high_bitrate", .supported = true, .smooth = true},
      {.id = "high", .supported = true, .smooth = true}};
  FilterPolicy policy;
  policy.cmsd_max_bitrate_bps = 1'000'000;
  policy.decode_drop_max_height = 720;

  const auto result = FilterRenditions(renditions, capabilities, policy);

  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->eligible_indices.size(), 1);
  EXPECT_EQ(result->eligible_indices.front(), 0);
  ASSERT_EQ(result->excluded.size(), 2);
  EXPECT_EQ(result->excluded[0].reason, FilterReason::kCmsd);
  EXPECT_EQ(result->excluded[1].reason, FilterReason::kDecodeDropCap);
}

TEST(RenditionFilterTest, CapabilityQueryCarriesCodecResolutionAndFrameRate) {
  auto track = MakeTrack("video", 1080, 4'000'000);
  track.codecs.insert(track.codecs.begin(), codec::Mp4aCodec{});
  std::get<manifest::VideoTrackFormat>(track.format).frame_rate =
      penumbra::Rational::Of(120, 1);
  const std::vector<const manifest::Track*> tracks{&track};
  FakeCapabilityProvider provider;

  const auto result = QueryRenditionCapabilities(tracks, provider);

  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->size(), 1);
  EXPECT_FALSE(result->front().supported);
  ASSERT_EQ(provider.requests.size(), 1);
  EXPECT_EQ(provider.requests.front().stream.codec_string, "avc1.64001f");
  const auto& video =
      std::get<penumbra::VideoInfo>(provider.requests.front().stream.format);
  EXPECT_EQ(video.coded_height, 1080);
  EXPECT_EQ(video.frame_rate, penumbra::Rational::Of(120, 1));
  EXPECT_EQ(provider.requests.front().bitrate, 4'000'000);
}

TEST(RenditionFilterTest, SdrOnlyPortFiltersPqAndHlgRenditions) {
  auto sdr = MakeTrack("sdr", 720, 1'000'000);
  auto pq = MakeTrack("pq", 1080, 3'000'000);
  auto hlg = MakeTrack("hlg", 1080, 3'000'000);
  sdr.codecs.front() = codec::AvcCodec{
      .profile_idc = 77, .constraint_flags = 0, .level_idc = 31};
  std::get<manifest::VideoTrackFormat>(pq.format).range =
      manifest::VideoRange::kPq;
  std::get<manifest::VideoTrackFormat>(hlg.format).range =
      manifest::VideoRange::kHlg;
  std::get<manifest::VideoTrackFormat>(pq.format).color.transfer = 16;
  std::get<manifest::VideoTrackFormat>(hlg.format).color.transfer = 18;
  const std::vector<const manifest::Track*> tracks{&sdr, &pq, &hlg};
  FakeCapabilityProvider provider;

  const auto queried = QueryRenditionCapabilities(tracks, provider);

  ASSERT_TRUE(queried.ok()) << queried.status();
  ASSERT_EQ(queried->size(), 3);
  EXPECT_TRUE(queried->at(0).supported);
  EXPECT_FALSE(queried->at(1).supported);
  EXPECT_FALSE(queried->at(2).supported);
  ASSERT_EQ(provider.requests.size(), 3);
  EXPECT_TRUE(provider.requests[0].hdr_format.empty());
  EXPECT_EQ(provider.requests[1].hdr_format, "pq");
  EXPECT_EQ(provider.requests[2].hdr_format, "hlg");
  EXPECT_EQ(std::get<penumbra::VideoInfo>(provider.requests[1].stream.format)
                .color.transfer,
            16);
  EXPECT_EQ(std::get<penumbra::VideoInfo>(provider.requests[2].stream.format)
                .color.transfer,
            18);
  const std::vector<RenditionDescriptor> renditions{Describe(sdr), Describe(pq),
                                                    Describe(hlg)};
  std::vector<RenditionCapability> capabilities;
  capabilities.reserve(queried->size());
  for (std::size_t index = 0; index < queried->size(); ++index) {
    capabilities.push_back({.id = renditions[index].id,
                            .supported = queried->at(index).supported,
                            .smooth = queried->at(index).smooth});
  }
  const auto filtered = FilterRenditions(renditions, capabilities, {});
  ASSERT_TRUE(filtered.ok()) << filtered.status();
  ASSERT_EQ(filtered->eligible_indices.size(), 1);
  EXPECT_EQ(filtered->eligible_indices.front(), 0);
}

TEST(RenditionFilterTest, NextLoadCapsRemainFixedAndViewportSettingIsLive) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  ASSERT_TRUE(store
                  .Set(settings::Layer::kIntegrator, settings::kAbrMaxHeight,
                       std::int64_t{720})
                  .ok());
  ASSERT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kAbrMaxBitrateBps, std::int64_t{2'000'000})
                  .ok());
  ASSERT_TRUE(
      store
          .Set(settings::Layer::kIntegrator, settings::kAbrCapToViewport, false)
          .ok());

  const settings::Snapshot load_settings = store.TakeSnapshot();
  const FilterPolicy policy = ReadFilterPolicy(load_settings, false, 1080);

  EXPECT_EQ(policy.max_height, 720);
  EXPECT_EQ(policy.max_bitrate_bps, 2'000'000);
  EXPECT_FALSE(policy.cap_to_viewport);
  EXPECT_EQ(policy.viewport_height_pixels, 0);

  ASSERT_TRUE(store
                  .Set(settings::Layer::kUser, settings::kAbrMaxHeight,
                       std::int64_t{360})
                  .ok());
  ASSERT_TRUE(
      store.Set(settings::Layer::kUser, settings::kAbrCapToViewport, true)
          .ok());
  const FilterPolicy same_load = ReadFilterPolicy(
      load_settings, store.Get(settings::kAbrCapToViewport), 360);
  EXPECT_EQ(same_load.max_height, 720);
  EXPECT_TRUE(same_load.cap_to_viewport);
  EXPECT_EQ(same_load.viewport_height_pixels, 360);

  const FilterPolicy next_load = ReadFilterPolicy(
      store.TakeSnapshot(), store.Get(settings::kAbrCapToViewport), 360);
  EXPECT_EQ(next_load.max_height, 360);
  EXPECT_TRUE(next_load.cap_to_viewport);
}

TEST(RenditionFilterTest, RejectsNegativeCaps) {
  FilterPolicy policy;
  policy.max_height = -1;
  const std::vector<RenditionDescriptor> renditions;
  const std::vector<RenditionCapability> capabilities;

  const auto result = FilterRenditions(renditions, capabilities, policy);

  EXPECT_FALSE(result.ok());
}

}
}
