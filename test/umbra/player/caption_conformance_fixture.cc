#include "caption_conformance_fixture.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../codec/fixtures.h"
#include "fake_http_transport.h"
#include "fake_stream_provider.h"
#include "gtest/gtest.h"
#include "mp4_builder.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "ts_builder.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/base/url_redactor.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/source_router.h"
#include "umbra/player/text_track.h"
#include "umbra/source/scheme_registry.h"
#include "umbra/source/source_resolver.h"

namespace umbra::player::internal::test {
namespace {

using demux::test::Bytes;

struct Frame {
  Bytes cc_data;
};

constexpr size_t kFrameCount = 18;
constexpr uint32_t kMp4FrameMilliseconds = 1000;
constexpr uint64_t kTsStart = 900000;
constexpr uint64_t kTsFrameTicks = 3600;
constexpr uint64_t kTsDelayTicks = 7200;
constexpr uint32_t kTsVideoPid = 0x101;
constexpr uint32_t kMp4VideoTrack = 1;

Bytes Cc608Pair(uint8_t first, uint8_t second) { return {0xFC, first, second}; }

Bytes Doubled608(uint8_t first, uint8_t second) {
  Bytes data = Cc608Pair(first, second);
  const Bytes again = Cc608Pair(first, second);
  data.insert(data.end(), again.begin(), again.end());
  return data;
}

Bytes Cc708Packet(Bytes packet) {
  if (packet.size() % 2 == 0) {
    packet.push_back(0);
  }
  Bytes data = {0xFF, static_cast<uint8_t>((packet.size() + 1) / 2),
                packet.front()};
  for (size_t index = 1; index < packet.size(); index += 2) {
    data.insert(data.end(), {0xFE, packet[index], packet[index + 1]});
  }
  return data;
}

void Append(Bytes& target, const Bytes& more) {
  target.insert(target.end(), more.begin(), more.end());
}

std::vector<Frame> Script() {
  std::vector<Frame> frames(kFrameCount);
  frames[1].cc_data = Doubled608(0x14, 0x20);
  frames[2].cc_data = Cc608Pair(0x14, 0x70);
  Append(frames[2].cc_data, Cc608Pair(0x48, 0x49));
  frames[3].cc_data = Doubled608(0x14, 0x2F);
  frames[4].cc_data =
      Cc708Packet({0x29, 0x99, 0x20, 0x01, 0x02, 0x00, 0x00, 0x00, 'O', 'K'});
  frames[5].cc_data = Doubled608(0x14, 0x2C);
  frames[6].cc_data = Doubled608(0x14, 0x25);
  Append(frames[6].cc_data, Cc608Pair(0x14, 0x70));
  frames[7].cc_data = Cc608Pair(0x41, 0x42);
  frames[8].cc_data = Doubled608(0x14, 0x2D);
  frames[9].cc_data = Cc608Pair(0x43, 0x44);
  frames[10].cc_data = Doubled608(0x14, 0x2C);
  frames[11].cc_data = Doubled608(0x14, 0x29);
  frames[12].cc_data = Cc608Pair(0x11, 0x40);
  Append(frames[12].cc_data, Cc608Pair(0x58, 0x00));
  frames[13].cc_data = Doubled608(0x14, 0x2C);
  frames[14].cc_data = Cc708Packet({0x22, 0x88, 0x02});
  return frames;
}

Bytes SeiMessage(const Bytes& cc_data) {
  const auto flags = static_cast<uint8_t>(0x40U | (cc_data.size() / 3));
  Bytes payload = {0xB5, 0x00, 0x31, 'G', 'A', '9', '4', 0x03, flags, 0xFF};
  Append(payload, cc_data);
  payload.push_back(0xFF);
  Bytes message = {0x04, static_cast<uint8_t>(payload.size())};
  Append(message, payload);
  message.push_back(0x80);
  return message;
}

Bytes AnnexB(const Bytes& nal) {
  Bytes unit = {0, 0, 0, 1};
  Append(unit, nal);
  return unit;
}

Bytes LengthPrefixed(const Bytes& nal) {
  const auto size = static_cast<uint32_t>(nal.size());
  Bytes unit = {static_cast<uint8_t>(size >> 24U),
                static_cast<uint8_t>(size >> 16U),
                static_cast<uint8_t>(size >> 8U), static_cast<uint8_t>(size)};
  Append(unit, nal);
  return unit;
}

Bytes SeiNal(VideoCodec codec, const Bytes& cc_data) {
  Bytes nal = codec == VideoCodec::kH264 ? Bytes{0x06} : Bytes{0x4E, 0x01};
  Append(nal, SeiMessage(cc_data));
  return nal;
}

Bytes SliceNal(VideoCodec codec, bool key) {
  if (codec == VideoCodec::kH264) {
    return {static_cast<uint8_t>(key ? 0x65 : 0x41), 0x88, 0x55, 0x55};
  }
  return {static_cast<uint8_t>(key ? 0x26 : 0x02), 0x01, 0xAF, 0x55, 0x55};
}

std::vector<Bytes> HevcParameterSets() {
  const Bytes config = demux::test::FromHex(codec::test_data::kHvcC1080Main);
  std::vector<Bytes> sets;
  size_t offset = 22;
  const size_t arrays = config[offset++];
  for (size_t array = 0; array < arrays; ++array) {
    ++offset;
    const size_t count = (static_cast<size_t>(config[offset]) << 8U) |
                         static_cast<size_t>(config[offset + 1]);
    offset += 2;
    for (size_t unit = 0; unit < count; ++unit) {
      const size_t size = (static_cast<size_t>(config[offset]) << 8U) |
                          static_cast<size_t>(config[offset + 1]);
      offset += 2;
      sets.emplace_back(
          config.begin() + static_cast<std::ptrdiff_t>(offset),
          config.begin() + static_cast<std::ptrdiff_t>(offset + size));
      offset += size;
    }
  }
  return sets;
}

Bytes TsAccessUnit(VideoCodec codec, bool key, const Bytes& cc_data) {
  Bytes unit;
  if (codec == VideoCodec::kH264) {
    Append(unit, AnnexB({0x09, 0xF0}));
    if (key) {
      Append(unit, demux::test::FromHex(
                       "00000001674d400beca146fc9808800000030080000019078a14cb"
                       "0000000168ef8fc8"));
    }
  } else {
    Append(unit, AnnexB({0x46, 0x01, 0x50}));
    if (key) {
      for (const Bytes& set : HevcParameterSets()) {
        Append(unit, AnnexB(set));
      }
    }
  }
  if (!cc_data.empty()) {
    Append(unit, AnnexB(SeiNal(codec, cc_data)));
  }
  Append(unit, AnnexB(SliceNal(codec, key)));
  return unit;
}

Bytes BuildTs(VideoCodec codec, const std::vector<Frame>& frames) {
  demux::test::TsWriter writer;
  const std::vector<demux::test::EsSpec> streams = {
      {codec == VideoCodec::kH264 ? uint8_t{0x1B} : uint8_t{0x24},
       static_cast<uint16_t>(kTsVideoPid),
       {}}};
  std::vector<Bytes> packets;
  auto append = [&packets](const std::vector<Bytes>& more) {
    packets.insert(packets.end(), more.begin(), more.end());
  };
  for (size_t index = 0; index < frames.size(); ++index) {
    const uint64_t dts = kTsStart + (index * kTsFrameTicks);
    if (index % 6 == 0) {
      append(writer.Pat({{1, 0x100}}));
      append(writer.Pmt(0x100, 1, kTsVideoPid, streams));
    }
    demux::test::PesOptions options;
    options.dts = dts;
    options.pts = dts + kTsDelayTicks;
    options.random_access = index % 6 == 0;
    if (options.random_access) {
      options.pcr = dts * 300;
    }
    append(writer.Pes(
        kTsVideoPid,
        TsAccessUnit(codec, options.random_access, frames[index].cc_data),
        options));
  }
  return demux::test::Flatten(packets);
}

Bytes Mp4Sample(VideoCodec codec, bool key, const Bytes& cc_data) {
  Bytes sample;
  if (!cc_data.empty()) {
    Append(sample, LengthPrefixed(SeiNal(codec, cc_data)));
  }
  Append(sample, LengthPrefixed(SliceNal(codec, key)));
  return sample;
}

demux::test::TrackSpec Mp4Track(VideoCodec codec,
                                const std::vector<Frame>& frames) {
  demux::test::TrackSpec track;
  track.id = kMp4VideoTrack;
  track.timescale = 1000;
  track.codec = codec == VideoCodec::kH264 ? demux::test::TestCodec::kAvc
                                           : demux::test::TestCodec::kHevc;
  for (size_t index = 0; index < frames.size(); ++index) {
    const bool key = index % 6 == 0;
    const Bytes data = Mp4Sample(codec, key, frames[index].cc_data);
    demux::test::SampleSpec sample;
    sample.size = static_cast<uint32_t>(data.size());
    sample.duration = kMp4FrameMilliseconds;
    sample.sync = key;
    track.samples.push_back(sample);
    track.data_override[index] = data;
  }
  return track;
}

Bytes BuildProgressiveMp4(VideoCodec codec, const std::vector<Frame>& frames) {
  demux::test::ProgressiveSpec spec;
  spec.tracks = {Mp4Track(codec, frames)};
  return demux::test::BuildProgressive(spec).Flatten();
}

Bytes BuildFragmentedMp4(VideoCodec codec, const std::vector<Frame>& frames) {
  demux::test::FragmentedSpec spec;
  spec.tracks = {Mp4Track(codec, frames)};
  spec.samples_per_fragment = 6;
  spec.fragments = (frames.size() + 5) / 6;
  return demux::test::BuildFragmented(spec).bytes;
}

std::map<std::string, std::vector<TextCue>> DecodeCaptionTracks(
    Bytes bytes, const std::string& url, uint32_t track_id) {
  base::TestTaskEnvironment environment;
  const auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  const auto redactor = std::make_shared<const base::UrlRedactor>();
  TextTrackList tracks;
  auto provider = std::make_shared<source::test::FakeStreamProvider>(
      std::move(bytes), true, true, 4096);
  auto transport = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  EXPECT_TRUE(registry->RegisterByteStream(provider).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor);
  auto create = CreateSourceResolver(
      resolver, runner,
      std::static_pointer_cast<penumbra::HttpTransport>(transport), redactor);
  TextTrackRoutingOptions options;
  options.cue_memory_budget_bytes = size_t{1024} * 1024;
  auto routed = create(url, &tracks, options, {}, false, {},
                       manifest::kDefaultDashMpdMaxBytes, {});
  EXPECT_NE(routed, nullptr);
  if (routed == nullptr) {
    return {};
  }
  class Sink final : public pipeline::SampleSink {
   public:
    void OnOpened(pipeline::SourceDescription value) override {
      description = std::move(value);
    }
    void OnOpenFailed(base::ErrorDetail value) override {
      error = std::move(value);
    }
    void OnDurationChanged(penumbra::MediaTime duration) override {
      static_cast<void>(duration);
    }
    void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                   std::vector<penumbra::EncodedSample> samples) override {
      static_cast<void>(ticket);
      static_cast<void>(track_id);
      static_cast<void>(samples);
    }
    void OnEndOfStream(penumbra::SeekTicket ticket,
                       uint32_t track_id) override {
      static_cast<void>(ticket);
      ended_track = track_id;
    }
    void OnSourceError(base::ErrorDetail value) override {
      error = std::move(value);
    }
    std::optional<uint32_t> ended_track;
    std::optional<pipeline::SourceDescription> description;
    std::optional<base::ErrorDetail> error;
  };
  auto sink = std::make_shared<Sink>();
  EXPECT_TRUE(
      runner->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  for (size_t attempt = 0; attempt < 60 && !sink->description && !sink->error;
       ++attempt) {
    provider->StepAll();
    environment.RunUntilIdle();
  }
  if (sink->error.has_value()) {
    ADD_FAILURE() << ::testing::PrintToString(sink->error->context);
    return {};
  }
  EXPECT_TRUE(sink->description.has_value());
  if (!sink->description) {
    return {};
  }
  EXPECT_TRUE(runner->PostTask([source = routed.get(), track_id] {
    source->RequestSamples(1, track_id, 1000);
  }));
  for (size_t attempt = 0; attempt < 120 && !sink->ended_track && !sink->error;
       ++attempt) {
    provider->StepAll();
    environment.RunUntilIdle();
  }
  if (sink->error.has_value()) {
    ADD_FAILURE() << ::testing::PrintToString(sink->error->context);
    return {};
  }
  EXPECT_EQ(sink->ended_track, track_id);
  std::map<std::string, std::vector<TextCue>> captions;
  for (size_t index = 0; index < tracks.length(); ++index) {
    const std::shared_ptr<TextTrack> track = tracks.item(index);
    captions.emplace(track->label(), track->cues());
  }
  return captions;
}

std::map<std::string, std::vector<TextCue>> DecodeMp4TextTrack(
    Container container, const demux::test::TrackSpec& text) {
  const std::size_t frame_count = text.samples.size();
  auto video = Mp4Track(VideoCodec::kH264, std::vector<Frame>(frame_count));
  for (std::size_t index = 0; index < frame_count; ++index) {
    video.samples[index].duration = text.samples[index].duration;
  }
  if (container == Container::kFragmentedMp4) {
    demux::test::FragmentedSpec spec;
    spec.tracks = {std::move(video), text};
    spec.samples_per_fragment = 1;
    spec.fragments = frame_count;
    return DecodeCaptionTracks(demux::test::BuildFragmented(spec).bytes,
                               "fake://example.test/captions.m4s",
                               kMp4VideoTrack);
  }
  demux::test::ProgressiveSpec spec;
  spec.tracks = {std::move(video), text};
  return DecodeCaptionTracks(demux::test::BuildProgressive(spec).Flatten(),
                             "fake://example.test/captions.mp4",
                             kMp4VideoTrack);
}
}

double CaptionFrameSeconds(Container container, size_t index) {
  if (container == Container::kTs) {
    return static_cast<double>(kTsStart + kTsDelayTicks +
                               (index * kTsFrameTicks)) /
           90000.0;
  }
  return static_cast<double>(index * kMp4FrameMilliseconds) / 1000.0;
}

std::map<std::string, std::vector<TextCue>> DecodeScriptedCaptions(
    Container container, VideoCodec codec) {
  const std::vector<Frame> frames = Script();
  Bytes bytes;
  std::string url;
  uint32_t track_id = kMp4VideoTrack;
  if (container == Container::kTs) {
    bytes = BuildTs(codec, frames);
    url = "fake://example.test/captions.ts";
    track_id = kTsVideoPid;
  } else if (container == Container::kProgressiveMp4) {
    bytes = BuildProgressiveMp4(codec, frames);
    url = "fake://example.test/captions.mp4";
  } else {
    bytes = BuildFragmentedMp4(codec, frames);
    url = "fake://example.test/captions.m4s";
  }
  return DecodeCaptionTracks(std::move(bytes), url, track_id);
}

std::map<std::string, std::vector<TextCue>> DecodeMp4WebVtt(
    Container container) {
  constexpr uint32_t kTextTrack = 2;
  demux::test::Writer settings;
  settings.Text("line:15% position:25% align:start");
  demux::test::Writer payload;
  payload.Text("WebVTT from MP4");
  const Bytes empty = demux::test::Box("vtte", {});
  const Bytes cue = demux::test::Box(
      "vttc", demux::test::Concat({demux::test::Box("sttg", settings.Data()),
                                   demux::test::Box("payl", payload.Data())}));
  demux::test::TrackSpec text;
  text.id = kTextTrack;
  text.codec = demux::test::TestCodec::kWvtt;
  for (const Bytes* sample : {&empty, &cue, &empty}) {
    text.data_override[text.samples.size()] = *sample;
    text.samples.push_back(demux::test::MakeSample(
        static_cast<uint32_t>(sample->size()), kMp4FrameMilliseconds, 0, true));
  }
  return DecodeMp4TextTrack(container, text);
}

std::map<std::string, std::vector<TextCue>> DecodeMp4Imsc(
    Container container, std::string_view document) {
  constexpr uint32_t kTextTrack = 2;
  constexpr std::string_view kEmptyDocument =
      R"(<tt xmlns="http://www.w3.org/ns/ttml"><body/></tt>)";
  const Bytes empty(kEmptyDocument.begin(), kEmptyDocument.end());
  const Bytes cues(document.begin(), document.end());
  demux::test::TrackSpec text;
  text.id = kTextTrack;
  text.codec = demux::test::TestCodec::kStpp;
  for (const auto& [sample, duration] :
       {std::pair{&cues, 4 * kMp4FrameMilliseconds},
        std::pair{&empty, kMp4FrameMilliseconds}}) {
    text.data_override[text.samples.size()] = *sample;
    text.samples.push_back(demux::test::MakeSample(
        static_cast<uint32_t>(sample->size()), duration, 0, true));
  }
  return DecodeMp4TextTrack(container, text);
}

}
