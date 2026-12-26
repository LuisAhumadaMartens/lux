#include "umbra/pipeline/live_timeline.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "umbra/manifest/dash_live.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/manifest/hls_parser.h"
#include "umbra/manifest/presentation.h"
#include "umbra/pipeline/live_timeline_builder.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::pipeline {
namespace {

using penumbra::MediaTime;
using penumbra::TimeDelta;

settings::Snapshot SnapshotWith(
    const std::function<void(settings::Store&)>& configure) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  configure(store);
  return store.TakeSnapshot();
}

settings::Snapshot Defaults() {
  return SnapshotWith([](settings::Store&) {});
}

manifest::Presentation HlsLive(std::int64_t start_s, std::int64_t end_s) {
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.type = manifest::PresentationType::kDynamic;
  manifest::LiveInfo live;
  live.window_start = MediaTime::FromSeconds(start_s);
  live.window_end = MediaTime::FromSeconds(end_s);
  live.target_segment_duration = TimeDelta::FromSeconds(4);
  presentation.live = live;
  return presentation;
}

std::shared_ptr<const manifest::Presentation> DashLive(
    absl::Time now, absl::Duration utc_offset = absl::ZeroDuration(),
    std::string_view availability_time_offset = {}, bool low_latency = true) {
  std::string xml =
      "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
      "publishTime='1970-01-01T00:00:00Z' timeShiftBufferDepth='PT20S' "
      "suggestedPresentationDelay='PT6S' minimumUpdatePeriod='PT2S'>"
      "<Period start='PT0S'><AdaptationSet id='v' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate timescale='1' "
      "startNumber='1' media='s-$Number$.m4s' duration='2'";
  if (!availability_time_offset.empty()) {
    xml += " availabilityTimeOffset='";
    xml += availability_time_offset;
    xml += "'";
  }
  xml += "/></Representation></AdaptationSet></Period></MPD>";
  manifest::DashParseOptions options;
  options.low_latency = low_latency;
  auto parsed = manifest::ParseDashMpd(xml, std::string_view(), options);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  if (!parsed.ok()) {
    return nullptr;
  }
  auto extended = manifest::ExtendDashLiveIndexes(
      std::make_shared<const manifest::Presentation>(*std::move(parsed)), now,
      utc_offset);
  EXPECT_TRUE(extended.ok()) << extended.status();
  return extended.ok() ? *extended : nullptr;
}

absl::Time At(std::int64_t seconds) {
  return absl::UnixEpoch() + absl::Seconds(seconds);
}

LiveTimeline Timeline(std::int64_t start_s, std::int64_t edge_s,
                      std::int64_t target_s, std::int64_t step_s) {
  return {.window_start = MediaTime::FromSeconds(start_s),
          .edge = MediaTime::FromSeconds(edge_s),
          .target_latency = TimeDelta::FromSeconds(target_s),
          .min_latency = TimeDelta::FromSeconds(3),
          .max_latency = TimeDelta::FromSeconds(12),
          .min_rate = 0.97,
          .max_rate = 1.03,
          .edge_step = TimeDelta::FromSeconds(step_s),
          .segment_duration = TimeDelta::FromSeconds(step_s),
          .clock_position = std::nullopt};
}

manifest::Presentation LowLatencyHls() {
  const auto parsed = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-VERSION:9\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-MEDIA-SEQUENCE:10\n#EXT-X-SERVER-CONTROL:CAN-BLOCK-RELOAD=YES,"
      "HOLD-BACK=12,PART-HOLD-BACK=1.5\n#EXT-X-PART-INF:PART-TARGET=0.5\n"
      "#EXT-X-PROGRAM-DATE-TIME:2026-01-01T00:00:00.000Z\n"
      "#EXTINF:4,\na.m4s\n#EXTINF:4,\nb.m4s\n"
      "#EXT-X-PART:DURATION=0.5,URI=\"c.0.m4s\"\n");
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  return parsed.ok() ? *parsed : manifest::Presentation{};
}

TEST(LiveTimelineTest, LowLatencyHlsTargetsThePartHoldBack) {
  const std::optional<LiveTimeline> timeline =
      HlsLiveTimeline(LowLatencyHls(), Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->target_latency, TimeDelta::FromMilliseconds(1500));
}

TEST(LiveTimelineTest, LowLatencyHlsCountsListedPartsInTheEdge) {
  manifest::Presentation presentation = LowLatencyHls();
  ASSERT_TRUE(presentation.live.has_value());
  const MediaTime complete_end = presentation.live->window_end;
  ASSERT_TRUE(presentation.live->partial_window_end.has_value());
  const MediaTime partial_end = *presentation.live->partial_window_end;
  EXPECT_GT(partial_end, complete_end);
  const std::optional<LiveTimeline> timeline =
      HlsLiveTimeline(presentation, Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->edge, partial_end);
  presentation.hls->can_block_reload = false;
  const std::optional<LiveTimeline> regular =
      HlsLiveTimeline(presentation, Defaults());
  ASSERT_TRUE(regular.has_value());
  EXPECT_EQ(regular->edge, complete_end);
}

TEST(LiveTimelineTest, DisablingLowLatencyTargetsTheHoldBack) {
  const settings::Snapshot regular = SnapshotWith([](settings::Store& store) {
    EXPECT_TRUE(
        store.Set(settings::Layer::kIntegrator, settings::kHlsLlEnabled, false)
            .ok());
  });
  const std::optional<LiveTimeline> timeline =
      HlsLiveTimeline(LowLatencyHls(), regular);
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->target_latency, TimeDelta::FromSeconds(12));
}

TEST(LiveTimelineTest, AFailedServerProfileTargetsTheHoldBack) {
  manifest::Presentation presentation = LowLatencyHls();
  presentation.hls->can_block_reload = false;
  const std::optional<LiveTimeline> timeline =
      HlsLiveTimeline(presentation, Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->target_latency, TimeDelta::FromSeconds(12));
}

TEST(LiveTimelineTest, HlsUsesThePlaylistWindowAndThreeTargetDurations) {
  const std::optional<LiveTimeline> timeline =
      HlsLiveTimeline(HlsLive(40, 100), Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->window_start, MediaTime::FromSeconds(40));
  EXPECT_EQ(timeline->edge, MediaTime::FromSeconds(100));
  EXPECT_EQ(timeline->target_latency, TimeDelta::FromSeconds(12));
  EXPECT_EQ(timeline->edge_step, TimeDelta::FromSeconds(4));
  EXPECT_EQ(timeline->segment_duration, TimeDelta::FromSeconds(4));
  EXPECT_EQ(LivePosition(*timeline), MediaTime::FromSeconds(88));
}

TEST(LiveTimelineTest, HlsCarriesTheLatencyBandAndTheCatchUpRateBand) {
  const std::optional<LiveTimeline> timeline =
      HlsLiveTimeline(HlsLive(40, 100), Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->min_latency, TimeDelta::FromSeconds(2));
  EXPECT_EQ(timeline->max_latency, TimeDelta::FromSeconds(12));
  EXPECT_DOUBLE_EQ(timeline->min_rate, 0.97);
  EXPECT_DOUBLE_EQ(timeline->max_rate, 1.03);
}

TEST(LiveTimelineTest, WithoutSettingsTheBandWidensAroundTheTarget) {
  const std::optional<LiveTimeline> timeline =
      HlsLiveTimeline(HlsLive(40, 100), std::nullopt);
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->target_latency, TimeDelta::FromSeconds(12));
  EXPECT_EQ(timeline->min_latency, TimeDelta::FromSeconds(2));
  EXPECT_EQ(timeline->max_latency, TimeDelta::FromSeconds(12));
  EXPECT_DOUBLE_EQ(timeline->min_rate, 0.97);
  EXPECT_DOUBLE_EQ(timeline->max_rate, 1.03);
}

TEST(LiveTimelineTest, AServiceDescriptionNarrowsTheBandsOfTheTimeline) {
  manifest::Presentation presentation = HlsLive(40, 100);
  presentation.live->service_description = manifest::LiveServiceDescription{
      .latency_target = TimeDelta::FromMilliseconds(3200),
      .latency_min = TimeDelta::FromMilliseconds(2500),
      .latency_max = TimeDelta::FromMilliseconds(8000),
      .latency_reference_id = std::nullopt,
      .playback_rate_min = 0.98,
      .playback_rate_max = 1.02};
  const std::optional<LiveTimeline> timeline =
      HlsLiveTimeline(presentation, Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->target_latency, TimeDelta::FromMilliseconds(3200));
  EXPECT_EQ(timeline->min_latency, TimeDelta::FromMilliseconds(2500));
  EXPECT_EQ(timeline->max_latency, TimeDelta::FromMilliseconds(8000));
  EXPECT_DOUBLE_EQ(timeline->min_rate, 0.98);
  EXPECT_DOUBLE_EQ(timeline->max_rate, 1.02);
}

TEST(LiveTimelineTest, HlsStartsAtHoldBackFromThePlaylistEnd) {
  manifest::Presentation presentation = HlsLive(40, 100);
  presentation.live->hold_back = TimeDelta::FromSeconds(15);
  presentation.live->part_hold_back = TimeDelta::FromSeconds(3);
  const std::optional<LiveTimeline> timeline =
      HlsLiveTimeline(presentation, Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->target_latency, TimeDelta::FromSeconds(15));
  EXPECT_EQ(LivePosition(*timeline), MediaTime::FromSeconds(85));
}

TEST(LiveTimelineTest, HlsTimelineSlidesWithThePlaylistWindow) {
  const std::optional<LiveTimeline> before =
      HlsLiveTimeline(HlsLive(40, 100), Defaults());
  const std::optional<LiveTimeline> after =
      HlsLiveTimeline(HlsLive(44, 104), Defaults());
  ASSERT_TRUE(before.has_value());
  ASSERT_TRUE(after.has_value());
  EXPECT_NE(*before, *after);
  EXPECT_EQ(after->window_start - before->window_start,
            TimeDelta::FromSeconds(4));
  EXPECT_EQ(LivePosition(*after) - LivePosition(*before),
            TimeDelta::FromSeconds(4));
}

TEST(LiveTimelineTest, AFinishedOrInvalidHlsPresentationHasNoTimeline) {
  manifest::Presentation finished = HlsLive(40, 100);
  finished.type = manifest::PresentationType::kStatic;
  finished.live.reset();
  EXPECT_FALSE(HlsLiveTimeline(finished, Defaults()).has_value());

  const manifest::Presentation reversed = HlsLive(100, 40);
  EXPECT_FALSE(HlsLiveTimeline(reversed, Defaults()).has_value());

  manifest::Presentation unknown = HlsLive(40, 100);
  unknown.live->window_end = MediaTime::Unknown();
  EXPECT_FALSE(HlsLiveTimeline(unknown, Defaults()).has_value());

  EXPECT_FALSE(
      DashLiveTimeline(HlsLive(40, 100), At(100), {}, Defaults()).has_value());
}

TEST(LiveTimelineTest, DashUsesTheAvailabilityWindowAtTheSynchronisedClock) {
  const auto presentation = DashLive(At(100));
  ASSERT_NE(presentation, nullptr);
  const std::optional<LiveTimeline> timeline =
      DashLiveTimeline(*presentation, At(100), {}, Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->edge, MediaTime::FromSeconds(100));
  EXPECT_EQ(timeline->window_start, MediaTime::FromSeconds(80));
  EXPECT_EQ(timeline->target_latency, TimeDelta::FromSeconds(6));
  EXPECT_EQ(timeline->edge_step, TimeDelta::FromSeconds(2));
  EXPECT_FALSE(timeline->clock_position.has_value());
  EXPECT_EQ(LivePosition(*timeline), MediaTime::FromSeconds(94));
}

TEST(LiveTimelineTest, DashPublishesTheClockWhenSegmentsAreAvailableEarly) {
  const absl::Time now = At(100) + absl::Milliseconds(500);
  const auto presentation = DashLive(now, {}, "1.8");
  ASSERT_NE(presentation, nullptr);
  const std::optional<LiveTimeline> timeline =
      DashLiveTimeline(*presentation, now, {}, Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->edge, MediaTime::FromSeconds(102));
  EXPECT_EQ(timeline->window_start, MediaTime::FromSeconds(82));
  EXPECT_EQ(timeline->clock_position, MediaTime::FromMilliseconds(100'500));
  EXPECT_EQ(LivePosition(*timeline), MediaTime::FromMilliseconds(94'500));
  EXPECT_EQ(LiveLatency(*timeline, MediaTime::FromMilliseconds(94'500)),
            TimeDelta::FromSeconds(6));
}

TEST(LiveTimelineTest, DashClockFollowsTheUtcOffsetOfAWrongDeviceClock) {
  const absl::Time device = At(130) + absl::Milliseconds(500);
  const auto presentation = DashLive(device, absl::Seconds(-30), "1.8");
  ASSERT_NE(presentation, nullptr);
  const std::optional<LiveTimeline> timeline =
      DashLiveTimeline(*presentation, device, absl::Seconds(-30), Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->edge, MediaTime::FromSeconds(102));
  EXPECT_EQ(timeline->clock_position, MediaTime::FromMilliseconds(100'500));
}

TEST(LiveTimelineTest, DashClockIsHeldOneStepPastAnEdgeThatStoppedMoving) {
  const auto presentation = DashLive(At(100), {}, "1.8");
  ASSERT_NE(presentation, nullptr);
  const std::optional<LiveTimeline> timeline =
      DashLiveTimeline(*presentation, At(130), {}, Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->edge, MediaTime::FromSeconds(100));
  EXPECT_EQ(timeline->clock_position, MediaTime::FromSeconds(102));
  EXPECT_EQ(LivePosition(*timeline), MediaTime::FromSeconds(96));
}

TEST(LiveTimelineTest, DashWithAnUnboundedOffsetPublishesTheClock) {
  const auto presentation = DashLive(At(100), {}, "INF");
  ASSERT_NE(presentation, nullptr);
  const std::optional<LiveTimeline> timeline =
      DashLiveTimeline(*presentation, At(100), {}, Defaults());
  ASSERT_TRUE(timeline.has_value());
  ASSERT_TRUE(timeline->clock_position.has_value());
  EXPECT_LE(*timeline->clock_position, timeline->edge + timeline->edge_step);
  EXPECT_GE(*timeline->clock_position, timeline->window_start);
}

TEST(LiveTimelineTest, DashPublishesTheClockBehindTheEdgeOfARegularTrack) {
  constexpr std::string_view kXml =
      "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
      "publishTime='1970-01-01T00:00:00Z' timeShiftBufferDepth='PT20S' "
      "suggestedPresentationDelay='PT6S' minimumUpdatePeriod='PT2S'>"
      "<Period start='PT0S'><AdaptationSet id='v' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate timescale='1' "
      "startNumber='1' media='v-$Number$.m4s' duration='2' "
      "availabilityTimeOffset='1.8'/></Representation></AdaptationSet>"
      "<AdaptationSet id='a' mimeType='audio/mp4'>"
      "<Representation id='s' bandwidth='10'><SegmentTemplate timescale='1' "
      "startNumber='1' media='a-$Number$.m4s' duration='2'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  manifest::DashParseOptions options;
  options.low_latency = true;
  auto parsed = manifest::ParseDashMpd(kXml, std::string_view(), options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const absl::Time now = At(100) + absl::Milliseconds(500);
  const auto presentation = manifest::ExtendDashLiveIndexes(
      std::make_shared<const manifest::Presentation>(*std::move(parsed)), now,
      absl::ZeroDuration());
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  const std::optional<LiveTimeline> timeline =
      DashLiveTimeline(**presentation, now, {}, Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->edge, MediaTime::FromSeconds(100));
  EXPECT_EQ(timeline->clock_position, MediaTime::FromMilliseconds(100'500));
  EXPECT_EQ(LivePosition(*timeline), MediaTime::FromMilliseconds(94'500));
  LiveTimeline close = *timeline;
  close.target_latency = TimeDelta::FromMilliseconds(200);
  EXPECT_EQ(LivePosition(close), MediaTime::FromSeconds(100));
}

TEST(LiveTimelineTest, DashAtRegularLatencyPublishesNoClock) {
  const absl::Time now = At(100) + absl::Milliseconds(500);
  const auto presentation = DashLive(now, {}, "1.8", false);
  ASSERT_NE(presentation, nullptr);
  const std::optional<LiveTimeline> timeline =
      DashLiveTimeline(*presentation, now, {}, Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->edge, MediaTime::FromSeconds(100));
  EXPECT_FALSE(timeline->clock_position.has_value());
  EXPECT_EQ(LivePosition(*timeline), MediaTime::FromSeconds(94));
}

TEST(LiveTimelineTest, HlsPublishesNoClock) {
  const std::optional<LiveTimeline> timeline =
      HlsLiveTimeline(HlsLive(40, 100), Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_FALSE(timeline->clock_position.has_value());
}

TEST(LiveTimelineTest, DashEdgeStepsWhenTheNextSegmentBecomesAvailable) {
  const auto at_101 = DashLive(At(101));
  const auto at_102 = DashLive(At(102));
  ASSERT_NE(at_101, nullptr);
  ASSERT_NE(at_102, nullptr);
  const std::optional<LiveTimeline> partial =
      DashLiveTimeline(*at_101, At(101), {}, Defaults());
  const std::optional<LiveTimeline> stepped =
      DashLiveTimeline(*at_102, At(102), {}, Defaults());
  ASSERT_TRUE(partial.has_value());
  ASSERT_TRUE(stepped.has_value());
  EXPECT_EQ(partial->edge, MediaTime::FromSeconds(100));
  EXPECT_EQ(partial->window_start, MediaTime::FromSeconds(80));
  EXPECT_EQ(stepped->edge, MediaTime::FromSeconds(102));
  EXPECT_EQ(stepped->window_start, MediaTime::FromSeconds(82));
}

TEST(LiveTimelineTest, DashAppliesTheUtcOffsetOfADeviceClockThatIsWrong) {
  const auto presentation = DashLive(At(130), absl::Seconds(-30));
  ASSERT_NE(presentation, nullptr);
  const std::optional<LiveTimeline> timeline =
      DashLiveTimeline(*presentation, At(130), absl::Seconds(-30), Defaults());
  ASSERT_TRUE(timeline.has_value());
  EXPECT_EQ(timeline->edge, MediaTime::FromSeconds(100));
  EXPECT_EQ(timeline->window_start, MediaTime::FromSeconds(80));
}

TEST(LiveTimelineTest, AStaticDashPresentationHasNoTimeline) {
  const auto live = DashLive(At(100));
  ASSERT_NE(live, nullptr);
  manifest::Presentation finished = *live;
  finished.type = manifest::PresentationType::kStatic;
  finished.live.reset();
  EXPECT_FALSE(DashLiveTimeline(finished, At(100), {}, Defaults()).has_value());
  EXPECT_FALSE(HlsLiveTimeline(*live, Defaults()).has_value());
}

TEST(LiveTargetLatencyTest, ServiceDescriptionRanksOverThePresentationDelay) {
  manifest::LiveInfo live;
  live.suggested_presentation_delay = TimeDelta::FromSeconds(6);
  live.target_segment_duration = TimeDelta::FromSeconds(2);
  live.service_description = manifest::LiveServiceDescription{
      .latency_target = TimeDelta::FromMilliseconds(3200),
      .latency_min = std::nullopt,
      .latency_max = std::nullopt,
      .latency_reference_id = std::nullopt,
      .playback_rate_min = std::nullopt,
      .playback_rate_max = std::nullopt};
  EXPECT_EQ(ResolveLiveTargetLatency(live, Defaults()),
            TimeDelta::FromMilliseconds(3200));
  EXPECT_EQ(ResolveLiveTargetLatency(live, std::nullopt),
            TimeDelta::FromMilliseconds(3200));
  const settings::Snapshot ignoring = SnapshotWith([](settings::Store& store) {
    EXPECT_TRUE(store
                    .Set(settings::Layer::kIntegrator,
                         settings::kDashLlUseServiceDescription, false)
                    .ok());
  });
  EXPECT_EQ(ResolveLiveTargetLatency(live, ignoring),
            TimeDelta::FromSeconds(6));
}

TEST(LiveTargetLatencyTest, AnExplicitSettingBeatsTheManifest) {
  manifest::LiveInfo live;
  live.hold_back = TimeDelta::FromSeconds(15);
  live.target_segment_duration = TimeDelta::FromSeconds(4);
  const settings::Snapshot configured =
      SnapshotWith([](settings::Store& store) {
        EXPECT_TRUE(store
                        .Set(settings::Layer::kSource,
                             settings::kLiveTargetLatencyMs,
                             absl::Milliseconds(8000))
                        .ok());
      });
  EXPECT_EQ(ResolveLiveTargetLatency(live, configured),
            TimeDelta::FromSeconds(8));
}

TEST(LiveTargetLatencyTest, AMisorderedBandFallsBackToTheManifest) {
  manifest::LiveInfo live;
  live.hold_back = TimeDelta::FromSeconds(15);
  live.target_segment_duration = TimeDelta::FromSeconds(4);
  const settings::Snapshot misordered =
      SnapshotWith([](settings::Store& store) {
        EXPECT_TRUE(store
                        .Set(settings::Layer::kIntegrator,
                             settings::kLiveTargetLatencyMs,
                             absl::Milliseconds(9000))
                        .ok());
        EXPECT_TRUE(store
                        .Set(settings::Layer::kIntegrator,
                             settings::kLiveMaxLatencyMs,
                             absl::Milliseconds(4000))
                        .ok());
      });
  EXPECT_EQ(ResolveLiveTargetLatency(live, misordered),
            TimeDelta::FromSeconds(15));
}

TEST(LiveTargetLatencyTest, FallsBackToThreeSegmentsThenTheSchemaDefault) {
  manifest::LiveInfo live;
  live.target_segment_duration = TimeDelta::FromSeconds(2);
  EXPECT_EQ(ResolveLiveTargetLatency(live, std::nullopt),
            TimeDelta::FromSeconds(6));
  EXPECT_EQ(ResolveLiveTargetLatency(manifest::LiveInfo{}, std::nullopt),
            TimeDelta::FromMilliseconds(3500));
}

TEST(LivePolicyTest, ReadsTheDefaultsAndTheConfiguredValues) {
  const LivePolicy defaults = ReadLivePolicy(Defaults());
  EXPECT_TRUE(defaults.dvr_enabled);
  EXPECT_EQ(defaults.live_edge_threshold, TimeDelta::FromSeconds(5));
  EXPECT_EQ(defaults.recovery, LiveBehindWindowRecovery::kSeekToWindowStart);

  const LivePolicy configured =
      ReadLivePolicy(SnapshotWith([](settings::Store& store) {
        EXPECT_TRUE(store
                        .Set(settings::Layer::kIntegrator,
                             settings::kLiveDvrEnabled, false)
                        .ok());
        EXPECT_TRUE(store
                        .Set(settings::Layer::kIntegrator,
                             settings::kLiveSeekToLiveThresholdMs,
                             absl::Milliseconds(1500))
                        .ok());
        EXPECT_TRUE(store
                        .Set(settings::Layer::kIntegrator,
                             settings::kLiveBehindWindowRecovery,
                             settings::LiveBehindWindowRecovery::kSeekToLive)
                        .ok());
      }));
  EXPECT_FALSE(configured.dvr_enabled);
  EXPECT_EQ(configured.live_edge_threshold, TimeDelta::FromMilliseconds(1500));
  EXPECT_EQ(configured.recovery, LiveBehindWindowRecovery::kSeekToLive);
}

TEST(LivePolicyTest, TheLivePositionNeverPrecedesTheWindowStart) {
  EXPECT_EQ(LivePosition(Timeline(40, 100, 12, 4)), MediaTime::FromSeconds(88));
  EXPECT_EQ(LivePosition(Timeline(95, 100, 12, 4)), MediaTime::FromSeconds(95));
}

TEST(LivePolicyTest, AtTheLiveEdgeWithinOneStepPlusTheThreshold) {
  const LiveTimeline timeline = Timeline(40, 100, 12, 4);
  const LivePolicy policy;
  EXPECT_EQ(LiveEdgeAllowance(timeline, policy), TimeDelta::FromSeconds(9));
  EXPECT_TRUE(IsAtLiveEdge(timeline, policy, MediaTime::FromSeconds(100)));
  EXPECT_TRUE(IsAtLiveEdge(timeline, policy, MediaTime::FromSeconds(88)));
  EXPECT_TRUE(IsAtLiveEdge(timeline, policy, MediaTime::FromSeconds(79)));
  EXPECT_FALSE(
      IsAtLiveEdge(timeline, policy, MediaTime::FromMicroseconds(78'999'999)));
  EXPECT_FALSE(IsAtLiveEdge(timeline, policy, MediaTime::Unknown()));
}

TEST(LivePolicyTest, AStreamAtItsTargetStaysLiveAcrossAnEdgeStep) {
  const LivePolicy policy{
      .dvr_enabled = true,
      .live_edge_threshold = TimeDelta::Zero(),
      .recovery = LiveBehindWindowRecovery::kSeekToWindowStart};
  const MediaTime joined = LivePosition(Timeline(40, 100, 12, 4));
  for (std::int64_t elapsed_ms = 0; elapsed_ms <= 12'000; elapsed_ms += 500) {
    const std::int64_t steps = elapsed_ms / 4000;
    const LiveTimeline timeline =
        Timeline(40 + (steps * 4), 100 + (steps * 4), 12, 4);
    const MediaTime playhead = joined + TimeDelta::FromMilliseconds(elapsed_ms);
    EXPECT_TRUE(IsAtLiveEdge(timeline, policy, playhead)) << elapsed_ms;
  }
}

TEST(LivePolicyTest, SeekableSpansTheWindowOrOnlyTheLiveRegion) {
  const LiveTimeline timeline = Timeline(40, 100, 12, 4);
  LivePolicy policy;
  EXPECT_EQ(LiveSeekableRange(timeline, policy),
            (penumbra::TimeRange{.start = MediaTime::FromSeconds(40),
                                 .end = MediaTime::FromSeconds(100)}));
  policy.dvr_enabled = false;
  EXPECT_EQ(LiveSeekableRange(timeline, policy),
            (penumbra::TimeRange{.start = MediaTime::FromSeconds(79),
                                 .end = MediaTime::FromSeconds(100)}));
  EXPECT_EQ(LiveSeekableRange(Timeline(95, 100, 12, 4), policy),
            (penumbra::TimeRange{.start = MediaTime::FromSeconds(95),
                                 .end = MediaTime::FromSeconds(100)}));
}

TEST(LivePolicyTest, BehindTheWindowBeforeTheStartOfTheSeekableRange) {
  const LiveTimeline timeline = Timeline(40, 100, 12, 4);
  LivePolicy policy;
  EXPECT_TRUE(IsBehindLiveWindow(timeline, policy,
                                 MediaTime::FromMicroseconds(39'999'999)));
  EXPECT_FALSE(
      IsBehindLiveWindow(timeline, policy, MediaTime::FromSeconds(40)));
  EXPECT_FALSE(IsBehindLiveWindow(timeline, policy, MediaTime::Unknown()));
  policy.dvr_enabled = false;
  EXPECT_TRUE(IsBehindLiveWindow(timeline, policy, MediaTime::FromSeconds(60)));
  EXPECT_FALSE(
      IsBehindLiveWindow(timeline, policy, MediaTime::FromSeconds(79)));
}

TEST(LivePolicyTest, RecoveryDestinationFollowsThePolicy) {
  const LiveTimeline timeline = Timeline(40, 100, 12, 4);
  LivePolicy policy;
  EXPECT_EQ(BehindWindowDestination(timeline, policy),
            MediaTime::FromSeconds(44));
  policy.recovery = LiveBehindWindowRecovery::kSeekToLive;
  EXPECT_EQ(BehindWindowDestination(timeline, policy),
            MediaTime::FromSeconds(88));
  policy.recovery = LiveBehindWindowRecovery::kError;
  EXPECT_FALSE(BehindWindowDestination(timeline, policy).has_value());
}

TEST(LivePolicyTest, RecoveryNeverPassesTheLivePosition) {
  const LivePolicy policy;
  EXPECT_EQ(BehindWindowDestination(Timeline(86, 100, 12, 4), policy),
            MediaTime::FromSeconds(88));
  EXPECT_EQ(BehindWindowDestination(Timeline(95, 100, 12, 4), policy),
            MediaTime::FromSeconds(95));
  LivePolicy without_dvr;
  without_dvr.dvr_enabled = false;
  EXPECT_EQ(BehindWindowDestination(Timeline(40, 100, 12, 4), without_dvr),
            MediaTime::FromSeconds(83));
}

TEST(LivePolicyTest, LatencyIsTheEdgeMinusThePlayhead) {
  const LiveTimeline timeline = Timeline(40, 100, 12, 4);
  EXPECT_EQ(LiveLatencyOrigin(timeline), MediaTime::FromSeconds(100));
  EXPECT_EQ(LiveLatency(timeline, MediaTime::FromSeconds(88)),
            TimeDelta::FromSeconds(12));
  EXPECT_EQ(LiveLatency(timeline, MediaTime::FromSeconds(60)),
            TimeDelta::FromSeconds(40));
}

LiveTimeline ClockTimeline(std::int64_t start_s, std::int64_t edge_s,
                           std::int64_t target_s, std::int64_t step_s,
                           std::int64_t clock_ms) {
  LiveTimeline timeline = Timeline(start_s, edge_s, target_s, step_s);
  timeline.clock_position = MediaTime::FromMilliseconds(clock_ms);
  return timeline;
}

TEST(LivePolicyTest, LatencyIsTheClockMinusThePlayheadWhenTheClockIsKnown) {
  const LiveTimeline timeline = ClockTimeline(40, 100, 12, 4, 96'500);
  EXPECT_EQ(LiveLatencyOrigin(timeline), MediaTime::FromMilliseconds(96'500));
  EXPECT_EQ(LiveLatency(timeline, MediaTime::FromMilliseconds(84'500)),
            TimeDelta::FromSeconds(12));
  EXPECT_EQ(LiveLatency(timeline, MediaTime::FromSeconds(88)),
            TimeDelta::FromMilliseconds(8'500));
}

TEST(LivePolicyTest, TheLivePositionIsTheTargetBehindTheClock) {
  EXPECT_EQ(LivePosition(ClockTimeline(40, 100, 12, 4, 96'500)),
            MediaTime::FromMilliseconds(84'500));
  EXPECT_EQ(LivePosition(ClockTimeline(90, 100, 12, 4, 96'500)),
            MediaTime::FromSeconds(90));
}

TEST(LivePolicyTest, TheLivePositionNeverPassesTheEdge) {
  EXPECT_EQ(LivePosition(ClockTimeline(40, 100, 1, 4, 103'000)),
            MediaTime::FromSeconds(100));
  EXPECT_EQ(LivePosition(ClockTimeline(40, 100, 1, 4, 100'500)),
            MediaTime::FromMilliseconds(99'500));
}

TEST(LivePolicyTest, TheLiveRulesFollowTheLivePositionBehindTheClock) {
  const LiveTimeline timeline = ClockTimeline(40, 100, 12, 4, 96'500);
  LivePolicy policy;
  EXPECT_TRUE(
      IsAtLiveEdge(timeline, policy, MediaTime::FromMilliseconds(75'500)));
  EXPECT_FALSE(
      IsAtLiveEdge(timeline, policy, MediaTime::FromMilliseconds(75'499)));
  policy.recovery = LiveBehindWindowRecovery::kSeekToLive;
  EXPECT_EQ(BehindWindowDestination(timeline, policy),
            MediaTime::FromMilliseconds(84'500));
  policy.dvr_enabled = false;
  EXPECT_EQ(LiveSeekableRange(timeline, policy),
            (penumbra::TimeRange{.start = MediaTime::FromMilliseconds(75'500),
                                 .end = MediaTime::FromSeconds(100)}));
}

TEST(LivePolicyTest, TheSmoothedLatencyAddsTheTimeSinceTheEdgeMoved) {
  const LiveTimeline timeline = Timeline(40, 100, 12, 4);
  const MediaTime playhead = MediaTime::FromSeconds(88);
  EXPECT_EQ(SmoothedLiveLatency(timeline, playhead, TimeDelta::Zero()),
            TimeDelta::FromSeconds(12));
  EXPECT_EQ(SmoothedLiveLatency(timeline, playhead,
                                TimeDelta::FromMilliseconds(1'500)),
            TimeDelta::FromMilliseconds(13'500));
  EXPECT_EQ(SmoothedLiveLatency(timeline, playhead, TimeDelta::FromSeconds(30)),
            TimeDelta::FromSeconds(16));
  EXPECT_EQ(SmoothedLiveLatency(timeline, playhead, TimeDelta::FromSeconds(-3)),
            TimeDelta::FromSeconds(12));
}

TEST(LivePolicyTest, TheSmoothedLatencyAdvancesTheClockToOneStepPastTheEdge) {
  const LiveTimeline timeline = ClockTimeline(40, 100, 12, 4, 98'200);
  const MediaTime playhead = MediaTime::FromMilliseconds(86'200);
  EXPECT_EQ(SmoothedLiveLatency(timeline, playhead, TimeDelta::Zero()),
            TimeDelta::FromSeconds(12));
  EXPECT_EQ(SmoothedLiveLatency(timeline, playhead,
                                TimeDelta::FromMilliseconds(1'500)),
            TimeDelta::FromMilliseconds(13'500));
  EXPECT_EQ(SmoothedLiveLatency(timeline, playhead, TimeDelta::FromSeconds(30)),
            TimeDelta::FromMilliseconds(16'000));
  const LiveTimeline late = ClockTimeline(40, 100, 12, 4, 102'000);
  EXPECT_EQ(SmoothedLiveLatency(late, playhead, TimeDelta::FromSeconds(3)),
            TimeDelta::FromMilliseconds(17'800));
}

}
}
