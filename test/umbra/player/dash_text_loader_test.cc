#include "umbra/player/dash_text_loader.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "mp4_builder.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/manifest/presentation.h"
#include "umbra/player/source_router.h"
#include "umbra/player/text_limits.h"
#include "umbra/player/text_track.h"
#include "umbra/player/text_track_routing.h"

namespace umbra::player::internal {
namespace {

constexpr std::string_view kManifestUrl =
    "https://example.test/live/manifest.mpd";

std::string Url(std::string_view name) {
  return "https://example.test/live/" + std::string(name);
}

std::string VttSet(int first_seconds, int count) {
  return R"(<AdaptationSet id="text" contentType="text" mimeType="text/vtt" )"
         R"(lang="en"><Representation id="en">)"
         R"(<SegmentTemplate timescale="1" media="s-$Time$.vtt">)"
         R"(<SegmentTimeline><S t=")" +
         std::to_string(first_seconds) + R"(" d="2" r=")" +
         std::to_string(count - 1) +
         R"("/></SegmentTimeline></SegmentTemplate></Representation>)"
         "</AdaptationSet>";
}

std::string LiveMpd(int first_seconds, int count) {
  return "<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" "
         "availabilityStartTime=\"1970-01-01T00:00:00Z\" "
         "minimumUpdatePeriod=\"PT2S\"><Period id=\"p\" start=\"PT0S\">" +
         VttSet(first_seconds, count) + "</Period></MPD>";
}

std::vector<DashTextSource> Sources(const std::string& mpd) {
  const auto parsed = manifest::ParseDashMpd(mpd);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  std::vector<DashTextSource> sources;
  if (!parsed.ok()) {
    return sources;
  }
  for (const auto& period : parsed->periods) {
    for (const auto& switching_set : period->switching_sets) {
      if (switching_set->type == penumbra::StreamType::kText) {
        sources.push_back({.track = switching_set->tracks.front(),
                           .period_end = period->End()});
      }
    }
  }
  return sources;
}

std::string Box(std::string_view type, std::string_view payload) {
  const auto size = static_cast<std::uint32_t>(payload.size() + 8);
  std::string box{static_cast<char>(size >> 24U),
                  static_cast<char>(size >> 16U), static_cast<char>(size >> 8U),
                  static_cast<char>(size)};
  box += type;
  box += payload;
  return box;
}

struct Mp4Text {
  std::string init;
  std::vector<std::string> segments;
};

Mp4Text BuildWvtt(const std::vector<std::string>& texts,
                  const std::vector<std::int64_t>& decode_times) {
  demux::test::TrackSpec track;
  track.codec = demux::test::TestCodec::kUnknown;
  demux::test::FragmentedSpec spec;
  for (std::size_t index = 0; index < texts.size(); ++index) {
    const std::string sample = Box("vttc", Box("payl", texts.at(index)));
    track.samples.push_back(demux::test::MakeSample(
        static_cast<std::uint32_t>(sample.size()), 2000, 0, true));
    track.data_override[index] =
        demux::test::Bytes(sample.begin(), sample.end());
    spec.tfdt_override[index] = decode_times.at(index);
  }
  spec.tracks = {track};
  spec.fragments = static_cast<int>(texts.size());
  spec.samples_per_fragment = 1;
  const auto file = demux::test::BuildFragmented(spec);
  std::string bytes(file.bytes.begin(), file.bytes.end());
  const std::size_t entry = bytes.find("xxxx");
  EXPECT_LT(entry, file.init_size);
  if (entry < file.init_size) {
    bytes.replace(entry, 4, "wvtt");
  }
  Mp4Text result;
  result.init = bytes.substr(0, file.init_size);
  for (std::size_t index = 0; index < texts.size(); ++index) {
    const std::size_t start = file.fragment_offsets.at(index);
    const std::size_t end = index + 1 < texts.size()
                                ? file.fragment_offsets.at(index + 1)
                                : bytes.size();
    result.segments.push_back(bytes.substr(start, end - start));
  }
  return result;
}

class DashTextLoaderTest : public ::testing::Test {
 protected:
  DashTextLoaderTest()
      : runner_(environment_.CreateSequencedTaskRunner(
            base::TaskPriority::kControl)),
        track_(std::make_shared<TextTrack>(TextTrackKind::kSubtitles, "English",
                                           "en", std::size_t{1024} * 1024)) {
    const TextTrackUrlLoader load = [this](const std::string& url, std::size_t,
                                           const TextPayloadCallback& done) {
      requests_.push_back(url);
      if (deferred_) {
        waiting_.emplace_back(url, done);
        return;
      }
      Answer(url, done);
    };
    loader_ = std::make_shared<DashTextLoader>(DashTextLoaderConfig{
        .track = track_,
        .runner = runner_,
        .load = load,
        .max_payload_bytes = std::size_t{1024} * 1024,
        .parse = {.webvtt_style_blocks = true,
                  .ttml_max_document_bytes = kDefaultTtmlDocumentBytes,
                  .live_limits = limits_},
        .deliver = [this](const std::string& payload,
                          TextSegmentTiming timing) {
          delivered_.push_back(timing.start_seconds);
          static_cast<void>(LoadTextSegmentPayload(
              *track_, payload, "windows-1252", true, timing));
        }});
  }

  void Answer(const std::string& url, const TextPayloadCallback& done) {
    const auto found = payloads_.find(url);
    if (found == payloads_.end()) {
      done(absl::NotFoundError("no such text resource"));
      return;
    }
    done(found->second);
  }

  void Publish(const std::string& mpd, bool live = true) {
    loader_->Update(Sources(mpd), kManifestUrl, live);
    environment_.RunUntilIdle();
  }

  void SetMode(TextTrackMode mode) {
    track_->set_mode(mode);
    environment_.RunUntilIdle();
  }

  void Vtt(int seconds, const std::string& text) {
    payloads_[Url("s-" + std::to_string(seconds) + ".vtt")] =
        "WEBVTT\n\n00:00:00.500 --> 00:00:01.500\n" + text + "\n";
  }

  std::size_t Requests(std::string_view name) const {
    return static_cast<std::size_t>(std::ranges::count(requests_, Url(name)));
  }

  std::vector<std::pair<double, std::string>> Cues() const {
    std::vector<std::pair<double, std::string>> cues;
    for (const TextCue& cue : track_->cues()) {
      cues.emplace_back(cue.start_time, cue.runs.front().text);
    }
    std::ranges::sort(cues);
    return cues;
  }

  std::shared_ptr<TextLiveLimits> limits_ = std::make_shared<TextLiveLimits>();
  base::TestTaskEnvironment environment_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::shared_ptr<TextTrack> track_;
  std::shared_ptr<DashTextLoader> loader_;
  std::map<std::string, std::string> payloads_;
  std::vector<std::string> requests_;
  std::vector<double> delivered_;
  std::vector<std::pair<std::string, TextPayloadCallback>> waiting_;
  bool deferred_ = false;
};

TEST_F(DashTextLoaderTest, RequestsEachPublishedSegmentOnce) {
  Vtt(0, "one");
  Vtt(2, "two");
  Vtt(4, "three");
  SetMode(TextTrackMode::kShowing);

  Publish(LiveMpd(0, 2));
  Publish(LiveMpd(0, 2));
  Publish(LiveMpd(2, 2));

  EXPECT_EQ(requests_, (std::vector<std::string>{Url("s-2.vtt"), Url("s-0.vtt"),
                                                 Url("s-4.vtt")}));
  EXPECT_EQ(Cues(), (std::vector<std::pair<double, std::string>>{
                        {0.5, "one"}, {2.5, "two"}, {4.5, "three"}}));
}

TEST_F(DashTextLoaderTest, ResolvesSegmentsAgainstTheFirstAbsoluteBaseUrl) {
  std::string mpd = LiveMpd(0, 1);
  mpd.insert(mpd.find("<Period"), "<BaseURL>https://text.test/subs/</BaseURL>");
  SetMode(TextTrackMode::kShowing);

  Publish(mpd);

  EXPECT_EQ(requests_,
            (std::vector<std::string>{"https://text.test/subs/s-0.vtt"}));
}

TEST_F(DashTextLoaderTest, ASegmentListNamingItsBaseUrlRequestsThatUrl) {
  const std::string mpd =
      "<MPD type=\"static\" mediaPresentationDuration=\"PT2S\">"
      "<Period id=\"p\"><AdaptationSet id=\"text\" contentType=\"text\" "
      "mimeType=\"text/vtt\" lang=\"en\"><Representation id=\"en\">"
      "<BaseURL>https://text.test/all.vtt?token=1</BaseURL>"
      "<SegmentList duration=\"2\"><SegmentURL/></SegmentList>"
      "</Representation></AdaptationSet></Period></MPD>";
  SetMode(TextTrackMode::kShowing);

  Publish(mpd, false);

  EXPECT_EQ(requests_,
            (std::vector<std::string>{"https://text.test/all.vtt?token=1"}));
}

TEST_F(DashTextLoaderTest, LoadsNothingWhileTheLiveTrackIsDisabled) {
  Vtt(0, "one");
  Vtt(2, "two");
  Vtt(4, "three");

  Publish(LiveMpd(0, 1));
  EXPECT_TRUE(requests_.empty());

  SetMode(TextTrackMode::kShowing);
  EXPECT_EQ(Requests("s-0.vtt"), 1U);

  SetMode(TextTrackMode::kDisabled);
  Publish(LiveMpd(0, 3));
  EXPECT_EQ(requests_.size(), 1U);

  SetMode(TextTrackMode::kHidden);
  EXPECT_EQ(requests_.size(), 3U);
  EXPECT_EQ(Requests("s-0.vtt"), 1U);
}

TEST_F(DashTextLoaderTest, LoadsAStaticPresentationEvenWhileDisabled) {
  Vtt(0, "one");
  Vtt(2, "two");

  Publish(LiveMpd(0, 2), false);

  EXPECT_EQ(requests_,
            (std::vector<std::string>{Url("s-0.vtt"), Url("s-2.vtt")}));
}

TEST_F(DashTextLoaderTest, LimitsConcurrentRequestsAndStartsAtTheLiveEdge) {
  deferred_ = true;
  SetMode(TextTrackMode::kShowing);

  Publish(LiveMpd(0, 6));

  EXPECT_EQ(requests_,
            (std::vector<std::string>{Url("s-10.vtt"), Url("s-8.vtt"),
                                      Url("s-6.vtt"), Url("s-4.vtt")}));
  const TextPayloadCallback done = waiting_.front().second;
  done(std::string("WEBVTT\n"));
  EXPECT_EQ(requests_.size(), 5U);
  EXPECT_EQ(requests_.back(), Url("s-2.vtt"));
}

TEST_F(DashTextLoaderTest, RetriesAFailedSegmentOnLaterUpdatesUpToALimit) {
  Vtt(2, "two");
  SetMode(TextTrackMode::kShowing);

  for (int update = 0; update < 5; ++update) {
    Publish(LiveMpd(0, 2));
  }

  EXPECT_EQ(Requests("s-0.vtt"), 3U);
  EXPECT_EQ(Requests("s-2.vtt"), 1U);
  EXPECT_EQ(Cues(),
            (std::vector<std::pair<double, std::string>>{{2.5, "two"}}));
}

TEST_F(DashTextLoaderTest, ARepeatedCueAppearsOnceAndKeepsTheCuesAfterIt) {
  payloads_[Url("s-0.vtt")] =
      "WEBVTT\n\n1\n00:00:02.500 --> 00:00:03.500\nspans\n";
  payloads_[Url("s-2.vtt")] =
      "WEBVTT\n\n1\n00:00:00.500 --> 00:00:01.500\nspans\n\n"
      "2\n00:00:01.600 --> 00:00:01.900\nafter\n";
  SetMode(TextTrackMode::kShowing);

  Publish(LiveMpd(0, 2));

  EXPECT_EQ(Cues(), (std::vector<std::pair<double, std::string>>{
                        {2.5, "spans"}, {3.6, "after"}}));
}

TEST_F(DashTextLoaderTest, IgnoresResponsesAfterStop) {
  deferred_ = true;
  SetMode(TextTrackMode::kShowing);
  Publish(LiveMpd(0, 6));
  const std::size_t requested = requests_.size();

  loader_->Stop();
  for (const auto& [url, done] : waiting_) {
    done(std::string("WEBVTT\n"));
  }
  SetMode(TextTrackMode::kDisabled);
  SetMode(TextTrackMode::kShowing);
  Publish(LiveMpd(0, 8));

  EXPECT_EQ(requests_.size(), requested);
  EXPECT_TRUE(delivered_.empty());
}

std::string PeriodsMpd() {
  const auto period = [](std::string_view id, std::string_view start,
                         std::string_view offset, std::string_view first) {
    return "<Period id=\"" + std::string(id) + "\" start=\"" +
           std::string(start) +
           "\" duration=\"PT4S\"><AdaptationSet id=\"text\" "
           "contentType=\"text\" mimeType=\"application/mp4\" "
           "codecs=\"wvtt\" lang=\"en\"><Representation id=\"en\">"
           "<SegmentTemplate timescale=\"1000\" presentationTimeOffset=\"" +
           std::string(offset) + "\" initialization=\"" + std::string(id) +
           "-init.mp4\" media=\"" + std::string(id) +
           "-$Time$.m4s\"><SegmentTimeline><S t=\"" + std::string(first) +
           "\" d=\"2000\" r=\"1\"/></SegmentTimeline></SegmentTemplate>"
           "</Representation></AdaptationSet></Period>";
  };
  return "<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" "
         "availabilityStartTime=\"1970-01-01T00:00:00Z\" "
         "minimumUpdatePeriod=\"PT2S\">" +
         period("a", "PT0S", "10000", "10000") + period("b", "PT4S", "0", "0") +
         "</MPD>";
}

TEST_F(DashTextLoaderTest,
       PlacesMp4CuesOnThePresentationTimelineAcrossPeriods) {
  const Mp4Text first = BuildWvtt({"one", "two"}, {10000, 12000});
  const Mp4Text second = BuildWvtt({"three", "four"}, {0, 2000});
  payloads_[Url("a-init.mp4")] = first.init;
  payloads_[Url("a-10000.m4s")] = first.segments.at(0);
  payloads_[Url("a-12000.m4s")] = first.segments.at(1);
  payloads_[Url("b-init.mp4")] = second.init;
  payloads_[Url("b-0.m4s")] = second.segments.at(0);
  payloads_[Url("b-2000.m4s")] = second.segments.at(1);
  SetMode(TextTrackMode::kShowing);

  Publish(PeriodsMpd());
  Publish(PeriodsMpd());

  EXPECT_EQ(Cues(),
            (std::vector<std::pair<double, std::string>>{
                {0.0, "one"}, {2.0, "two"}, {4.0, "three"}, {6.0, "four"}}));
  EXPECT_EQ(Requests("a-init.mp4"), 1U);
  EXPECT_EQ(Requests("b-init.mp4"), 1U);
  EXPECT_EQ(Requests("a-10000.m4s"), 1U);
  EXPECT_EQ(Requests("b-2000.m4s"), 1U);
}

TEST_F(DashTextLoaderTest, BoundsMp4CuesByTheConfiguredCueLimit) {
  const Mp4Text first =
      BuildWvtt({std::string(2000, 'a'), "two"}, {10000, 12000});
  payloads_[Url("a-init.mp4")] = first.init;
  payloads_[Url("a-10000.m4s")] = first.segments.at(0);
  payloads_[Url("a-12000.m4s")] = first.segments.at(1);
  limits_->webvtt_max_cue_text_bytes.store(1024);
  SetMode(TextTrackMode::kShowing);

  Publish(PeriodsMpd());

  ASSERT_EQ(Cues().size(), 1U);
  EXPECT_EQ(Cues().front().second, "two");
}

TEST_F(DashTextLoaderTest, RetriesAFailedInitialisationOnEveryLaterUpdate) {
  const Mp4Text first = BuildWvtt({"one", "two"}, {10000, 12000});
  const Mp4Text second = BuildWvtt({"three", "four"}, {0, 2000});
  payloads_[Url("a-10000.m4s")] = first.segments.at(0);
  payloads_[Url("a-12000.m4s")] = first.segments.at(1);
  payloads_[Url("b-init.mp4")] = second.init;
  payloads_[Url("b-0.m4s")] = second.segments.at(0);
  payloads_[Url("b-2000.m4s")] = second.segments.at(1);
  SetMode(TextTrackMode::kShowing);

  for (int update = 0; update < 4; ++update) {
    Publish(PeriodsMpd());
  }
  EXPECT_EQ(Requests("a-init.mp4"), 4U);
  EXPECT_EQ(Requests("a-10000.m4s"), 0U);
  EXPECT_EQ(Cues().size(), 2U);

  payloads_[Url("a-init.mp4")] = first.init;
  Publish(PeriodsMpd());

  EXPECT_EQ(Cues().size(), 4U);
}

}
}
