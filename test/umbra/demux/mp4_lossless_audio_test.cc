#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "capturing_sink.h"
#include "gtest/gtest.h"
#include "mp4_builder.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/stream_info.h"
#include "test_support.h"
#include "umbra/codec/pcm.h"
#include "umbra/demux/demuxer.h"
#include "umbra/demux/mp4_demuxer.h"
#include "umbra/demux/mp4_tables.h"
#include "umbra/demux/mp4_types.h"
#include "umbra/observability/category.h"
#include "umbra/observability/log.h"

namespace umbra::demux::test {
namespace {

constexpr uint32_t kVideoId = 1;
constexpr uint32_t kAudioId = 2;
constexpr uint32_t kLpcmFloat = 1;
constexpr uint32_t kLpcmBigEndian = 2;
constexpr uint32_t kLpcmSigned = 4;

TrackSpec VideoTrack(size_t count) {
  TrackSpec track;
  track.id = kVideoId;
  track.timescale = 30000;
  track.codec = TestCodec::kAvc;
  for (size_t index = 0; index < count; ++index) {
    SampleSpec sample;
    sample.size = 60 + static_cast<uint32_t>(index);
    sample.duration = 1001;
    track.samples.push_back(sample);
  }
  return track;
}

TrackSpec PcmTrack(Bytes entry, uint32_t frame_bytes, size_t frames,
                   uint32_t timescale = 44100) {
  TrackSpec track;
  track.id = kAudioId;
  track.timescale = timescale;
  track.sample_entry = std::move(entry);
  track.constant_sample_size = frame_bytes;
  for (size_t index = 0; index < frames; ++index) {
    SampleSpec sample;
    sample.size = frame_bytes;
    sample.duration = 1;
    track.samples.push_back(sample);
  }
  return track;
}

Bytes QuickTimeEntry(std::string_view fourcc, uint16_t channels, uint16_t bits,
                     const std::vector<Bytes>& boxes = {}) {
  return Box(fourcc, SoundSampleEntryPayload(channels, bits, 44100, boxes));
}

Bytes AlacRecord(uint8_t bit_depth, uint8_t channels) {
  return Bytes{0, 0, 0x10, 0, 0, bit_depth, 40,   10, 14, channels, 0,    255,
               0, 0, 0x40, 0, 0, 1,         0x77, 0,  0,  0,        0xAC, 0x44};
}

Bytes AlacEntry(const Bytes& record) {
  return Box("alac", SoundSampleEntryPayload(2, 16, 44100,
                                             {FullBox("alac", 0, 0, record)}));
}

Bytes PaddedLpcmEntry() {
  Bytes payload = LpcmSampleEntryPayload(2, 24, kLpcmSigned, 48000.0);
  payload[payload.size() - 5] = 8;
  return Box("lpcm", payload);
}

Bytes ProtectedEntryWithoutAlacBox() {
  const Bytes scheme = {'c', 'e', 'n', 'c', 0, 1, 0, 0};
  Bytes encryption = {0, 0, 1, 8};
  encryption.resize(encryption.size() + 16, 0x11);
  const Bytes sinf =
      Box("sinf", Concat({Box("frma", Writer().Text("alac").Data()),
                          FullBox("schm", 0, 0, scheme),
                          Box("schi", FullBox("tenc", 0, 0, encryption))}));
  return Box("enca", SoundSampleEntryPayload(2, 16, 44100, {sinf}));
}

Bytes FramesOf(const BuiltFile& file, uint32_t track_id, size_t first,
               size_t count) {
  Bytes data;
  size_t seen = 0;
  for (const ExpectedSample& sample : file.expected) {
    if (sample.track_id != track_id) {
      continue;
    }
    if (seen >= first && seen < first + count) {
      data.insert(data.end(), sample.data.begin(), sample.data.end());
    }
    ++seen;
  }
  return data;
}

Bytes DataOf(const penumbra::EncodedSample& sample) {
  const auto span = sample.data.span();
  return {span.begin(), span.end()};
}

struct Parsed {
  explicit Parsed(const BuiltFile& file) : demuxer(output) {
    result = Drive(demuxer, file, 4096);
  }

  RecordingOutput output;
  Mp4Demuxer demuxer;
  DriveResult result;
};

const penumbra::AudioInfo& AudioOf(const penumbra::StreamInfo& stream) {
  return std::get<penumbra::AudioInfo>(stream.format);
}

class LogCapture {
 public:
  LogCapture() : sink_(std::make_shared<observability::CapturingSink>()) {
    observability::SetSink(sink_);
  }
  LogCapture(const LogCapture&) = delete;
  LogCapture& operator=(const LogCapture&) = delete;
  ~LogCapture() { observability::SetSink(nullptr); }

  [[nodiscard]] std::vector<observability::LogRecord> Warnings() const {
    std::vector<observability::LogRecord> warnings;
    for (const observability::LogRecord& record : sink_->Records()) {
      if (record.level == observability::Level::kWarning) {
        warnings.push_back(record);
      }
    }
    return warnings;
  }

 private:
  std::shared_ptr<observability::CapturingSink> sink_;
};

std::string FieldOf(const observability::LogRecord& record,
                    std::string_view name) {
  for (const observability::LogField& field : record.fields) {
    if (field.name != name) {
      continue;
    }
    if (const auto* text = std::get_if<std::string>(&field.value)) {
      return *text;
    }
    if (const auto* number = std::get_if<std::uint64_t>(&field.value)) {
      return std::to_string(*number);
    }
    if (const auto* number = std::get_if<std::int64_t>(&field.value)) {
      return std::to_string(*number);
    }
  }
  return {};
}

TEST(Mp4LosslessAudioTest, GroupsBigEndianPcmFramesIntoConvertedBlocks) {
  ProgressiveSpec spec;
  TrackSpec audio = PcmTrack(QuickTimeEntry("twos", 2, 16), 4, 2500);
  audio.samples_per_chunk = 1500;
  audio.constant_sample_size = 1;
  spec.tracks = {VideoTrack(4), audio};
  const BuiltFile file = BuildProgressive(spec);
  const Parsed parsed(file);
  ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
  ASSERT_EQ(parsed.output.streams.size(), 2U);
  const penumbra::StreamInfo& stream = parsed.output.streams[1];
  EXPECT_EQ(stream.codec, penumbra::CodecId::kPcm);
  EXPECT_EQ(stream.codec_string, "pcm-s16");
  EXPECT_TRUE(stream.codec_config.empty());
  EXPECT_EQ(AudioOf(stream).sample_rate, 44100);
  EXPECT_EQ(AudioOf(stream).channel_count, 2);
  EXPECT_EQ(AudioOf(stream).sample_format, penumbra::SampleFormat::kS16);

  const std::vector<penumbra::EncodedSample> samples =
      parsed.output.SamplesOf(kAudioId);
  ASSERT_EQ(samples.size(), 3U);
  const std::vector<size_t> first = {0, 1024, 1500};
  const std::vector<size_t> frames = {1024, 476, 1000};
  const codec::PcmLayout layout{.bits_per_sample = 16,
                                .big_endian = true,
                                .floating_point = false,
                                .is_signed = true};
  for (size_t index = 0; index < samples.size(); ++index) {
    EXPECT_EQ(samples[index].pts.value, static_cast<int64_t>(first[index]));
    EXPECT_EQ(samples[index].duration.value,
              static_cast<int64_t>(frames[index]));
    EXPECT_TRUE(samples[index].key_frame);
    EXPECT_EQ(
        DataOf(samples[index]),
        codec::ToCanonicalPcm(
            layout, FramesOf(file, kAudioId, first[index], frames[index])))
        << index;
  }
  EXPECT_EQ(parsed.output.SamplesOf(kVideoId).size(), 4U);
}

TEST(Mp4LosslessAudioTest, LittleEndianPcmPassesThroughUnchanged) {
  ProgressiveSpec spec;
  TrackSpec audio = PcmTrack(QuickTimeEntry("sowt", 1, 16), 2, 1100);
  audio.samples_per_chunk = 1100;
  spec.tracks = {audio};
  const BuiltFile file = BuildProgressive(spec);
  const Parsed parsed(file);
  ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
  ASSERT_EQ(parsed.output.streams.size(), 1U);
  EXPECT_EQ(parsed.output.streams[0].codec_string, "pcm-s16");
  EXPECT_EQ(AudioOf(parsed.output.streams[0]).channel_mask, 0x4U);
  ASSERT_EQ(parsed.output.samples.size(), 2U);
  EXPECT_EQ(DataOf(parsed.output.samples[0]),
            FramesOf(file, kAudioId, 0, 1024));
  EXPECT_EQ(DataOf(parsed.output.samples[1]),
            FramesOf(file, kAudioId, 1024, 76));
}

TEST(Mp4LosslessAudioTest, ReadsEveryQuickTimePcmEntry) {
  struct Case {
    std::string_view name;
    Bytes entry;
    uint32_t frame_bytes;
    std::string_view codec_string;
    penumbra::SampleFormat format;
  };
  const Bytes little = Box("enda", Bytes{0, 1});
  const std::vector<Case> cases = {
      {"twos8", QuickTimeEntry("twos", 1, 8), 1, "pcm-u8",
       penumbra::SampleFormat::kU8},
      {"raw8", QuickTimeEntry("raw ", 1, 8), 1, "pcm-u8",
       penumbra::SampleFormat::kU8},
      {"raw16", QuickTimeEntry("raw ", 1, 16), 2, "pcm-s16",
       penumbra::SampleFormat::kS16},
      {"sowt24", QuickTimeEntry("sowt", 2, 24), 6, "pcm-s32",
       penumbra::SampleFormat::kS32},
      {"in24", QuickTimeEntry("in24", 2, 24), 6, "pcm-s32",
       penumbra::SampleFormat::kS32},
      {"in24le", QuickTimeEntry("in24", 2, 24, {Box("wave", little)}), 6,
       "pcm-s32", penumbra::SampleFormat::kS32},
      {"in32", QuickTimeEntry("in32", 2, 32), 8, "pcm-s32",
       penumbra::SampleFormat::kS32},
      {"fl32", QuickTimeEntry("fl32", 2, 32), 8, "pcm-f32",
       penumbra::SampleFormat::kF32},
      {"fl64", QuickTimeEntry("fl64", 1, 64), 8, "pcm-f32",
       penumbra::SampleFormat::kF32},
      {"lpcm24",
       Box("lpcm", LpcmSampleEntryPayload(2, 24, kLpcmBigEndian | kLpcmSigned,
                                          96000.0)),
       6, "pcm-s32", penumbra::SampleFormat::kS32},
      {"lpcmf32",
       Box("lpcm", LpcmSampleEntryPayload(2, 32, kLpcmFloat, 48000.0)), 8,
       "pcm-f32", penumbra::SampleFormat::kF32},
      {"ipcm",
       QuickTimeEntry("ipcm", 2, 16, {FullBox("pcmC", 0, 0, Bytes{1, 24})}), 6,
       "pcm-s32", penumbra::SampleFormat::kS32},
      {"fpcm",
       QuickTimeEntry("fpcm", 2, 16, {FullBox("pcmC", 0, 0, Bytes{0, 32})}), 8,
       "pcm-f32", penumbra::SampleFormat::kF32},
  };
  for (const Case& entry : cases) {
    ProgressiveSpec spec;
    TrackSpec audio = PcmTrack(entry.entry, entry.frame_bytes, 40);
    audio.samples_per_chunk = 40;
    spec.tracks = {audio};
    const Parsed parsed(BuildProgressive(spec));
    ASSERT_TRUE(parsed.result.status.ok())
        << entry.name << ": " << parsed.result.status;
    ASSERT_EQ(parsed.output.streams.size(), 1U) << entry.name;
    const penumbra::StreamInfo& stream = parsed.output.streams[0];
    EXPECT_EQ(stream.codec, penumbra::CodecId::kPcm) << entry.name;
    EXPECT_EQ(stream.codec_string, entry.codec_string) << entry.name;
    EXPECT_EQ(AudioOf(stream).sample_format, entry.format) << entry.name;
    ASSERT_EQ(parsed.output.samples.size(), 1U) << entry.name;
    EXPECT_EQ(parsed.output.samples[0].duration.value, 40) << entry.name;
  }
}

TEST(Mp4LosslessAudioTest, ReadsTheSampleRateOfAVersionTwoDescription) {
  ProgressiveSpec spec;
  TrackSpec audio = PcmTrack(
      Box("lpcm",
          LpcmSampleEntryPayload(6, 24, kLpcmBigEndian | kLpcmSigned, 96000.0)),
      18, 10, 96000);
  audio.samples_per_chunk = 10;
  spec.tracks = {audio};
  const BuiltFile file = BuildProgressive(spec);
  const Parsed parsed(file);
  ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
  ASSERT_EQ(parsed.output.streams.size(), 1U);
  EXPECT_EQ(AudioOf(parsed.output.streams[0]).sample_rate, 96000);
  EXPECT_EQ(AudioOf(parsed.output.streams[0]).channel_count, 6);
  EXPECT_EQ(AudioOf(parsed.output.streams[0]).channel_mask, 0x3FU);
  ASSERT_EQ(parsed.output.samples.size(), 1U);
  EXPECT_EQ(parsed.output.samples[0].data.size(), 10U * 6 * 4);
}

TEST(Mp4LosslessAudioTest, TakesTheSampleRateFromTheTimescaleWhenUnstated) {
  ProgressiveSpec spec;
  TrackSpec audio =
      PcmTrack(Box("sowt", SoundSampleEntryPayload(2, 16, 0, {})), 4, 8, 48000);
  audio.samples_per_chunk = 8;
  spec.tracks = {audio};
  const Parsed parsed(BuildProgressive(spec));
  ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
  ASSERT_EQ(parsed.output.streams.size(), 1U);
  EXPECT_EQ(AudioOf(parsed.output.streams[0]).sample_rate, 48000);
}

TEST(Mp4LosslessAudioTest, SamplesThatAlreadyHoldBlocksAreNotRegrouped) {
  ProgressiveSpec spec;
  TrackSpec audio = PcmTrack(QuickTimeEntry("twos", 2, 16), 4, 3);
  audio.constant_sample_size = 0;
  for (SampleSpec& sample : audio.samples) {
    sample.size = 400;
    sample.duration = 100;
  }
  spec.tracks = {audio};
  const BuiltFile file = BuildProgressive(spec);
  const Parsed parsed(file);
  ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
  ASSERT_EQ(parsed.output.samples.size(), 3U);
  EXPECT_EQ(parsed.output.samples[1].pts.value, 100);
  EXPECT_EQ(parsed.output.samples[1].data.size(), 400U);
}

TEST(Mp4LosslessAudioTest, ReadsAnAlacTrack) {
  ProgressiveSpec spec;
  const Bytes record = AlacRecord(16, 2);
  TrackSpec audio;
  audio.id = kAudioId;
  audio.timescale = 44100;
  audio.sample_entry = AlacEntry(record);
  for (size_t index = 0; index < 5; ++index) {
    SampleSpec sample;
    sample.size = 200 + static_cast<uint32_t>(index);
    sample.duration = 4096;
    audio.samples.push_back(sample);
  }
  spec.tracks = {VideoTrack(3), audio};
  const BuiltFile file = BuildProgressive(spec);
  const Parsed parsed(file);
  ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
  ASSERT_EQ(parsed.output.streams.size(), 2U);
  const penumbra::StreamInfo& stream = parsed.output.streams[1];
  EXPECT_EQ(stream.codec, penumbra::CodecId::kAlac);
  EXPECT_EQ(stream.codec_string, "alac");
  Bytes expected_config = {0, 0, 0, 0};
  expected_config.insert(expected_config.end(), record.begin(), record.end());
  const auto config = stream.codec_config.span();
  EXPECT_EQ(Bytes(config.begin(), config.end()), expected_config);
  EXPECT_EQ(AudioOf(stream).sample_rate, 44100);
  EXPECT_EQ(AudioOf(stream).channel_count, 2);
  EXPECT_EQ(AudioOf(stream).sample_format, penumbra::SampleFormat::kS16);
  const std::vector<penumbra::EncodedSample> samples =
      parsed.output.SamplesOf(kAudioId);
  ASSERT_EQ(samples.size(), 5U);
  EXPECT_EQ(samples[2].pts.value, 8192);
  EXPECT_EQ(DataOf(samples[2]), FramesOf(file, kAudioId, 2, 1));
}

TEST(Mp4LosslessAudioTest, ReadsAlacConfigurationNestedInAWaveBox) {
  ProgressiveSpec spec;
  TrackSpec audio;
  audio.id = kAudioId;
  audio.timescale = 48000;
  audio.sample_entry =
      Box("alac",
          SoundSampleEntryPayload(
              2, 16, 44100,
              {Box("wave", Concat({Box("frma", Writer().Text("alac").Data()),
                                   FullBox("alac", 0, 0, AlacRecord(24, 2)),
                                   Writer().U32(8).U32(0).Data()}))}));
  audio.samples.push_back(MakeSample(100, 4096, 0, true));
  spec.tracks = {audio};
  const Parsed parsed(BuildProgressive(spec));
  ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
  ASSERT_EQ(parsed.output.streams.size(), 1U);
  EXPECT_EQ(parsed.output.streams[0].codec, penumbra::CodecId::kAlac);
  EXPECT_EQ(AudioOf(parsed.output.streams[0]).sample_format,
            penumbra::SampleFormat::kS32);
}

TEST(Mp4LosslessAudioTest, WarnsAndSkipsAudioItCannotPlay) {
  struct Case {
    std::string_view name;
    Bytes entry;
    std::string_view format;
  };
  const std::vector<Case> cases = {
      {"twelve bits", QuickTimeEntry("sowt", 2, 12), "sowt"},
      {"nine channels", QuickTimeEntry("twos", 9, 16), "twos"},
      {"old lpcm", QuickTimeEntry("lpcm", 2, 16), "lpcm"},
      {"no pcmC", QuickTimeEntry("ipcm", 2, 16), "ipcm"},
      {"no alac box", QuickTimeEntry("alac", 2, 16), "alac"},
      {"bad alac", AlacEntry(AlacRecord(12, 2)), "alac"},
      {"protected alac without its box", ProtectedEntryWithoutAlacBox(),
       "enca"},
      {"nine lpcm channels",
       Box("lpcm", LpcmSampleEntryPayload(9, 16, kLpcmSigned, 48000.0)),
       "lpcm"},
      {"lpcm without a rate",
       Box("lpcm", LpcmSampleEntryPayload(2, 16, kLpcmSigned, 0.5)), "lpcm"},
      {"lpcm in wider containers", PaddedLpcmEntry(), "lpcm"},
      {"mu-law", QuickTimeEntry("ulaw", 1, 16), "ulaw"},
  };
  for (const Case& entry : cases) {
    const LogCapture log;
    ProgressiveSpec spec;
    TrackSpec audio = PcmTrack(entry.entry, 4, 20);
    audio.quicktime_data_handler = true;
    spec.tracks = {VideoTrack(4), audio};
    const Parsed parsed(BuildProgressive(spec));
    ASSERT_TRUE(parsed.result.status.ok())
        << entry.name << ": " << parsed.result.status;
    ASSERT_EQ(parsed.output.streams.size(), 1U) << entry.name;
    EXPECT_EQ(parsed.output.streams[0].track_id, kVideoId) << entry.name;
    EXPECT_EQ(parsed.output.samples.size(), 4U) << entry.name;
    EXPECT_EQ(parsed.demuxer.Stats().skipped_tracks, 1U) << entry.name;
    const std::vector<observability::LogRecord> warnings = log.Warnings();
    ASSERT_EQ(warnings.size(), 1U) << entry.name;
    EXPECT_EQ(warnings[0].category, observability::Category::kDemux);
    EXPECT_EQ(FieldOf(warnings[0], "track"), "2") << entry.name;
    EXPECT_EQ(FieldOf(warnings[0], "type"), "audio") << entry.name;
    EXPECT_EQ(FieldOf(warnings[0], "format"), entry.format) << entry.name;
    EXPECT_FALSE(FieldOf(warnings[0], "reason").empty()) << entry.name;
  }
}

TEST(Mp4LosslessAudioTest, DoesNotWarnAboutSkippedTextTracks) {
  const LogCapture log;
  ProgressiveSpec spec;
  TrackSpec text = PcmTrack({}, 4, 3);
  text.constant_sample_size = 0;
  text.codec = TestCodec::kUnknown;
  spec.tracks = {VideoTrack(4), text};
  const Parsed parsed(BuildProgressive(spec));
  ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
  EXPECT_EQ(parsed.demuxer.Stats().skipped_tracks, 1U);
  EXPECT_TRUE(log.Warnings().empty());
}

TEST(Mp4LosslessAudioTest, APcmTrackWithABrokenTableIsSkippedNotFatal) {
  const LogCapture log;
  ProgressiveSpec spec;
  TrackSpec audio = PcmTrack(QuickTimeEntry("sowt", 2, 16), 4, 50);
  audio.samples_per_chunk = 50;
  spec.tracks = {VideoTrack(4), audio};
  Bytes bytes = BuildProgressive(spec).Flatten();
  const Bytes name = {'s', 't', 't', 's'};
  const auto found = std::ranges::find_end(bytes, name);
  ASSERT_FALSE(found.empty());
  const auto count = found.begin() + 15;
  ASSERT_LT(count, bytes.end());
  ASSERT_EQ(*count, 50);
  *count = 10;
  RecordingOutput output;
  Mp4Demuxer demuxer(output);
  const DriveResult result = DriveBytes(demuxer, bytes, 4096);
  ASSERT_TRUE(result.status.ok()) << result.status;
  ASSERT_EQ(output.streams.size(), 1U);
  EXPECT_EQ(output.streams[0].track_id, kVideoId);
  EXPECT_EQ(output.samples.size(), 4U);
  EXPECT_EQ(demuxer.Stats().skipped_tracks, 1U);
  const std::vector<observability::LogRecord> warnings = log.Warnings();
  ASSERT_EQ(warnings.size(), 1U);
  EXPECT_EQ(FieldOf(warnings[0], "format"), "sowt");
  EXPECT_NE(FieldOf(warnings[0], "reason").find("stts"), std::string::npos);
}

TEST(Mp4LosslessAudioTest, ALosslessTrackWithoutATimescaleIsSkippedNotFatal) {
  for (const Bytes& entry :
       {QuickTimeEntry("sowt", 2, 16), AlacEntry(AlacRecord(16, 2))}) {
    const LogCapture log;
    ProgressiveSpec spec;
    TrackSpec audio = PcmTrack(entry, 4, 50);
    audio.samples_per_chunk = 50;
    spec.tracks = {VideoTrack(4), audio};
    Bytes bytes = BuildProgressive(spec).Flatten();
    const Bytes name = {'m', 'd', 'h', 'd'};
    const auto found = std::ranges::find_end(bytes, name);
    ASSERT_FALSE(found.empty());
    const auto timescale = found.begin() + 16;
    ASSERT_LT(timescale + 4, bytes.end());
    ASSERT_EQ(*(timescale + 2), 44100 >> 8);
    std::fill_n(timescale, 4, 0);
    RecordingOutput output;
    Mp4Demuxer demuxer(output);
    const DriveResult result = DriveBytes(demuxer, bytes, 4096);
    ASSERT_TRUE(result.status.ok()) << result.status;
    ASSERT_EQ(output.streams.size(), 1U);
    EXPECT_EQ(output.streams[0].track_id, kVideoId);
    EXPECT_EQ(output.samples.size(), 4U);
    EXPECT_EQ(demuxer.Stats().skipped_tracks, 1U);
    const std::vector<observability::LogRecord> warnings = log.Warnings();
    ASSERT_EQ(warnings.size(), 1U);
    EXPECT_NE(FieldOf(warnings[0], "reason").find("timescale"),
              std::string::npos);
  }
}

TEST(Mp4LosslessAudioTest, APcmSampleIsCutToWholeFrames) {
  for (const std::string_view fourcc : {"sowt", "twos"}) {
    ProgressiveSpec spec;
    TrackSpec audio = PcmTrack(QuickTimeEntry(fourcc, 2, 16), 4, 3);
    audio.constant_sample_size = 0;
    for (SampleSpec& sample : audio.samples) {
      sample.size = 402;
      sample.duration = 100;
    }
    spec.tracks = {audio};
    const BuiltFile file = BuildProgressive(spec);
    const Parsed parsed(file);
    ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
    ASSERT_EQ(parsed.output.samples.size(), 3U) << fourcc;
    for (size_t index = 0; index < 3; ++index) {
      const Bytes stored = FramesOf(file, kAudioId, index, 1);
      const Bytes sent = DataOf(parsed.output.samples[index]);
      ASSERT_EQ(sent.size(), 400U) << fourcc;
      const bool swapped = fourcc == "twos";
      EXPECT_EQ(sent[0], stored[swapped ? 1 : 0]) << fourcc;
      EXPECT_EQ(sent[399], stored[swapped ? 398 : 399]) << fourcc;
    }
  }
}

TEST(Mp4LosslessAudioTest, APcmSampleShorterThanOneFrameIsLeftOut) {
  for (const std::string_view fourcc : {"sowt", "in24"}) {
    ProgressiveSpec spec;
    TrackSpec audio = PcmTrack(QuickTimeEntry(fourcc, 2, 16), 4, 3);
    audio.constant_sample_size = 0;
    for (SampleSpec& sample : audio.samples) {
      sample.size = 3;
      sample.duration = 1;
    }
    audio.samples[1].size = 12;
    spec.tracks = {VideoTrack(4), audio};
    const Parsed parsed(BuildProgressive(spec));
    ASSERT_TRUE(parsed.result.status.ok()) << fourcc << parsed.result.status;
    size_t audio_samples = 0;
    for (const penumbra::EncodedSample& sample : parsed.output.samples) {
      audio_samples += sample.track_id == kAudioId ? 1 : 0;
    }
    EXPECT_EQ(audio_samples, 1U) << fourcc;
    EXPECT_EQ(parsed.output.samples.size(), 5U) << fourcc;
  }
}

TEST(Mp4LosslessAudioTest, AnnouncesTheDescriptionTheSamplesUse) {
  ProgressiveSpec spec;
  TrackSpec audio = PcmTrack(QuickTimeEntry("sowt", 2, 16), 8, 1500);
  audio.more_sample_entries = {QuickTimeEntry("in32", 2, 32)};
  audio.description_index = 2;
  audio.samples_per_chunk = 1500;
  audio.constant_sample_size = 1;
  spec.tracks = {VideoTrack(4), audio};
  const BuiltFile file = BuildProgressive(spec);
  const Parsed parsed(file);
  ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
  ASSERT_EQ(parsed.output.streams.size(), 2U);
  const penumbra::StreamInfo& stream = parsed.output.streams[1];
  EXPECT_EQ(stream.codec_string, "pcm-s32");
  EXPECT_EQ(AudioOf(stream).sample_format, penumbra::SampleFormat::kS32);
  const std::vector<penumbra::EncodedSample> samples =
      parsed.output.SamplesOf(kAudioId);
  ASSERT_EQ(samples.size(), 2U);
  EXPECT_EQ(samples[0].config_change, nullptr);
  EXPECT_EQ(samples[1].config_change, nullptr);
  const codec::PcmLayout layout{.bits_per_sample = 32,
                                .big_endian = true,
                                .floating_point = false,
                                .is_signed = true};
  EXPECT_EQ(DataOf(samples[0]),
            codec::ToCanonicalPcm(layout, FramesOf(file, kAudioId, 0, 1024)));
  EXPECT_EQ(samples[1].duration.value, 476);
}

TEST(Mp4LosslessAudioTest, AnnouncesAnotherCodecWhenTheSamplesUseIt) {
  ProgressiveSpec spec;
  TrackSpec audio;
  audio.id = kAudioId;
  audio.timescale = 44100;
  audio.more_sample_entries = {AlacEntry(AlacRecord(16, 2))};
  audio.description_index = 2;
  audio.samples = {MakeSample(100, 4096, 0, true),
                   MakeSample(100, 4096, 0, true)};
  spec.tracks = {VideoTrack(4), audio};
  const Parsed parsed(BuildProgressive(spec));
  ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
  ASSERT_EQ(parsed.output.streams.size(), 2U);
  EXPECT_EQ(parsed.output.streams[1].codec, penumbra::CodecId::kAlac);
  const std::vector<penumbra::EncodedSample> samples =
      parsed.output.SamplesOf(kAudioId);
  ASSERT_EQ(samples.size(), 2U);
  EXPECT_EQ(samples[0].config_change, nullptr);
}

TEST(Mp4LosslessAudioTest, GroupedPcmKeepsItsCompositionOffsets) {
  ProgressiveSpec spec;
  TrackSpec audio = PcmTrack(QuickTimeEntry("sowt", 2, 16), 4, 2500);
  audio.samples_per_chunk = 1500;
  audio.constant_sample_size = 1;
  audio.use_ctts = true;
  for (size_t index = 0; index < audio.samples.size(); ++index) {
    audio.samples[index].cts = index < 700 ? 5 : 9;
  }
  spec.tracks = {VideoTrack(4), audio};
  const BuiltFile file = BuildProgressive(spec);
  const Parsed parsed(file);
  ASSERT_TRUE(parsed.result.status.ok()) << parsed.result.status;
  const std::vector<penumbra::EncodedSample> samples =
      parsed.output.SamplesOf(kAudioId);
  ASSERT_EQ(samples.size(), 3U);
  const std::vector<int64_t> dts = {0, 700, 1500};
  const std::vector<int64_t> pts = {5, 709, 1509};
  const std::vector<int64_t> frames = {700, 800, 1000};
  for (size_t index = 0; index < samples.size(); ++index) {
    EXPECT_EQ(samples[index].dts.value, dts[index]) << index;
    EXPECT_EQ(samples[index].pts.value, pts[index]) << index;
    EXPECT_EQ(samples[index].duration.value, frames[index]) << index;
    EXPECT_EQ(DataOf(samples[index]),
              FramesOf(file, kAudioId, static_cast<size_t>(dts[index]),
                       static_cast<size_t>(frames[index])))
        << index;
  }
}

TEST(Mp4LosslessAudioTest, ALosslessTrackThatCannotBeReadIsSkippedAtOpening) {
  struct Case {
    Bytes entry;
    uint32_t constant_size;
  };
  const std::vector<Case> cases = {
      {QuickTimeEntry("sowt", 2, 16), 4},
      {QuickTimeEntry("sowt", 2, 16), 1},
      {AlacEntry(AlacRecord(16, 2)), 0},
  };
  for (const Case& entry : cases) {
    const LogCapture log;
    ProgressiveSpec spec;
    TrackSpec audio = PcmTrack(entry.entry, 4, 50);
    audio.samples_per_chunk = 50;
    audio.constant_sample_size = entry.constant_size;
    audio.description_index = 2;
    spec.tracks = {VideoTrack(4), audio};
    RecordingOutput output;
    Mp4Demuxer demuxer(output);
    const DriveResult result = Drive(demuxer, BuildProgressive(spec), 4096);
    ASSERT_TRUE(result.status.ok()) << result.status;
    ASSERT_EQ(output.streams.size(), 1U);
    EXPECT_EQ(output.streams[0].track_id, kVideoId);
    EXPECT_EQ(output.samples.size(), 4U);
    EXPECT_EQ(demuxer.Stats().skipped_tracks, 1U);
    const std::vector<observability::LogRecord> warnings = log.Warnings();
    ASSERT_EQ(warnings.size(), 1U);
    EXPECT_EQ(FieldOf(warnings[0], "track"), "2");
    EXPECT_NE(FieldOf(warnings[0], "reason").find("missing sample description"),
              std::string::npos);
  }
}

TEST(Mp4LosslessAudioTest, ALosslessSampleOverTheLimitSkipsItsTrack) {
  const LogCapture log;
  ProgressiveSpec spec;
  TrackSpec audio = PcmTrack(AlacEntry(AlacRecord(16, 2)), 40, 6);
  audio.constant_sample_size = 0;
  spec.tracks = {VideoTrack(4), audio};
  Bytes bytes = BuildProgressive(spec).Flatten();
  const Bytes name = {'s', 't', 's', 'z'};
  const auto found = std::ranges::find_end(bytes, name);
  ASSERT_FALSE(found.empty());
  const auto third_size = found.begin() + 24;
  ASSERT_LT(third_size + 4, bytes.end());
  ASSERT_EQ(*(third_size + 3), 40);
  *third_size = 0x7F;
  RecordingOutput output;
  Mp4Demuxer demuxer(output);
  const DriveResult result = DriveBytes(demuxer, bytes, 4096);
  ASSERT_TRUE(result.status.ok()) << result.status;
  ASSERT_EQ(output.streams.size(), 1U);
  EXPECT_EQ(output.samples.size(), 4U);
  const std::vector<observability::LogRecord> warnings = log.Warnings();
  ASSERT_EQ(warnings.size(), 1U);
  EXPECT_NE(FieldOf(warnings[0], "reason").find("sample limit"),
            std::string::npos);
}

StreamAdmission Refusing(penumbra::CodecId codec) {
  return [codec](const penumbra::StreamInfo& stream) {
    return stream.codec != codec;
  };
}

struct Admitted {
  Admitted(const BuiltFile& file, const StreamAdmission& admission)
      : demuxer(output) {
    demuxer.SetStreamAdmission(admission);
    result = Drive(demuxer, file, 4096);
  }
  Admitted(const Bytes& bytes, const StreamAdmission& admission)
      : demuxer(output) {
    demuxer.SetStreamAdmission(admission);
    result = DriveBytes(demuxer, bytes, 4096);
  }

  RecordingOutput output;
  Mp4Demuxer demuxer;
  DriveResult result;
};

ProgressiveSpec VideoThenAudioWithAMissingDescription() {
  ProgressiveSpec spec;
  TrackSpec video = VideoTrack(6);
  video.samples_per_chunk = 6;
  TrackSpec audio;
  audio.id = kAudioId;
  audio.timescale = 44100;
  audio.description_index = 2;
  audio.samples_per_chunk = 4;
  for (size_t index = 0; index < 4; ++index) {
    audio.samples.push_back(MakeSample(100, 1024, 0, true));
  }
  spec.tracks = {video, audio};
  return spec;
}

constexpr uint32_t kPcmDescription = 1;
constexpr uint32_t kAacDescription = 2;
constexpr size_t kSamplesInAChunk = 4;

TrackSpec PcmAndAacTrack(const std::vector<uint32_t>& chunk_descriptions) {
  TrackSpec audio;
  audio.id = kAudioId;
  audio.timescale = 44100;
  audio.sample_entry = QuickTimeEntry("sowt", 2, 16);
  audio.more_sample_entries = {Box("mp4a", AacSampleEntryPayload())};
  audio.samples_per_chunk = static_cast<uint32_t>(kSamplesInAChunk);
  audio.chunk_descriptions = chunk_descriptions;
  for (const uint32_t description : chunk_descriptions) {
    for (size_t index = 0; index < kSamplesInAChunk; ++index) {
      audio.samples.push_back(description == kPcmDescription
                                  ? MakeSample(400, 100, 0, true)
                                  : MakeSample(120, 1024, 0, true));
    }
  }
  return audio;
}

ProgressiveSpec VideoWithPcmAndAac(
    const std::vector<uint32_t>& chunk_descriptions) {
  ProgressiveSpec spec;
  TrackSpec video = VideoTrack(6);
  video.samples_per_chunk = 6;
  spec.tracks = {video, PcmAndAacTrack(chunk_descriptions)};
  return spec;
}

size_t ConfigurationChanges(
    const std::vector<penumbra::EncodedSample>& samples) {
  return static_cast<size_t>(
      std::ranges::count_if(samples, [](const penumbra::EncodedSample& sample) {
        return sample.config_change != nullptr;
      }));
}

TEST(Mp4AdmissionTest, AFaultInARefusedTrackDoesNotFailTheFile) {
  const BuiltFile file =
      BuildProgressive(VideoThenAudioWithAMissingDescription());
  RecordingOutput plain;
  Mp4Demuxer reading(plain);
  EXPECT_EQ(Drive(reading, file, 4096).status.code(),
            absl::StatusCode::kDataLoss);

  const LogCapture log;
  const Admitted admitted(file, Refusing(penumbra::CodecId::kAac));
  ASSERT_TRUE(admitted.result.status.ok()) << admitted.result.status;
  ASSERT_EQ(admitted.output.streams.size(), 1U);
  EXPECT_EQ(admitted.output.streams[0].track_id, kVideoId);
  EXPECT_EQ(admitted.output.samples.size(), 6U);
  EXPECT_EQ(admitted.demuxer.Stats().skipped_tracks, 1U);
  const std::vector<observability::LogRecord> warnings = log.Warnings();
  ASSERT_EQ(warnings.size(), 1U);
  EXPECT_EQ(warnings[0].message, "skipping a track this device cannot decode");
  EXPECT_EQ(FieldOf(warnings[0], "track"), "2");
  EXPECT_EQ(FieldOf(warnings[0], "codec_string"), "mp4a.40.2");
}

TEST(Mp4AdmissionTest, ARefusedTrackIsNeverFetched) {
  ProgressiveSpec spec;
  TrackSpec video = VideoTrack(6);
  video.samples_per_chunk = 6;
  TrackSpec audio = PcmTrack(AlacEntry(AlacRecord(16, 2)), 4000, 100);
  audio.constant_sample_size = 0;
  audio.samples_per_chunk = 100;
  spec.tracks = {video, audio};
  const BuiltFile file = BuildProgressive(spec);
  RecordingOutput plain;
  Mp4Demuxer reading(plain);
  const DriveResult whole = Drive(reading, file, 4096);
  ASSERT_TRUE(whole.status.ok()) << whole.status;
  EXPECT_EQ(plain.SamplesOf(kAudioId).size(), 100U);

  const Admitted admitted(file, Refusing(penumbra::CodecId::kAlac));
  ASSERT_TRUE(admitted.result.status.ok()) << admitted.result.status;
  EXPECT_EQ(admitted.output.samples.size(), 6U);
  EXPECT_LT(admitted.result.bytes_fetched + 300000, whole.bytes_fetched);
}

TEST(Mp4AdmissionTest, SeeksByTheTracksThatArePlayed) {
  ProgressiveSpec spec;
  TrackSpec audio = PcmTrack(AlacEntry(AlacRecord(16, 2)), 200, 40, 1000);
  audio.constant_sample_size = 0;
  audio.samples_per_chunk = 40;
  for (SampleSpec& sample : audio.samples) {
    sample.duration = 1000;
  }
  TrackSpec video = VideoTrack(30);
  video.samples_per_chunk = 30;
  spec.tracks = {audio, video};
  const BuiltFile file = BuildProgressive(spec);
  RecordingOutput plain;
  Mp4Demuxer reading(plain);
  ASSERT_TRUE(Drive(reading, file, 4096).status.ok());
  ASSERT_NE(plain.seek_map, nullptr);
  const penumbra::MediaTime target = penumbra::MediaTime::FromMilliseconds(500);
  const std::optional<SeekPoint> with_audio =
      plain.seek_map->SeekPointFor(target);
  ASSERT_TRUE(with_audio.has_value());

  Admitted admitted(file, Refusing(penumbra::CodecId::kAlac));
  ASSERT_TRUE(admitted.result.status.ok()) << admitted.result.status;
  ASSERT_NE(admitted.output.seek_map, nullptr);
  const std::optional<SeekPoint> video_only =
      admitted.output.seek_map->SeekPointFor(target);
  ASSERT_TRUE(video_only.has_value());
  EXPECT_GT(video_only->byte_offset, with_audio->byte_offset);
  const absl::StatusOr<uint64_t> resumed = admitted.demuxer.Seek(*video_only);
  ASSERT_TRUE(resumed.ok()) << resumed.status();
  EXPECT_EQ(*resumed, video_only->byte_offset);
}

TEST(Mp4AdmissionTest, KeepsTheDescriptionsTheDeviceDecodesInAnIndexedTrack) {
  const std::vector<std::vector<uint32_t>> orders = {
      {kPcmDescription, kPcmDescription, kAacDescription, kAacDescription},
      {kAacDescription, kAacDescription, kPcmDescription, kPcmDescription},
      {kAacDescription, kPcmDescription, kAacDescription, kPcmDescription},
  };
  for (const std::vector<uint32_t>& order : orders) {
    const LogCapture log;
    const BuiltFile file = BuildProgressive(VideoWithPcmAndAac(order));
    const Admitted admitted(file, Refusing(penumbra::CodecId::kPcm));
    ASSERT_TRUE(admitted.result.status.ok()) << admitted.result.status;
    ASSERT_EQ(admitted.output.streams.size(), 2U);
    EXPECT_EQ(admitted.output.streams[1].codec, penumbra::CodecId::kAac);
    const std::vector<penumbra::EncodedSample> samples =
        admitted.output.SamplesOf(kAudioId);
    ASSERT_EQ(samples.size(), 2U * kSamplesInAChunk);
    EXPECT_EQ(ConfigurationChanges(samples), 0U);
    size_t played = 0;
    for (size_t chunk = 0; chunk < order.size(); ++chunk) {
      if (order[chunk] != kAacDescription) {
        continue;
      }
      for (size_t index = 0; index < kSamplesInAChunk; ++index) {
        EXPECT_EQ(
            DataOf(samples[played]),
            FramesOf(file, kAudioId, (chunk * kSamplesInAChunk) + index, 1));
        ++played;
      }
    }
    EXPECT_EQ(admitted.demuxer.Stats().skipped_tracks, 0U);
    const std::vector<observability::LogRecord> warnings = log.Warnings();
    ASSERT_EQ(warnings.size(), 1U);
    EXPECT_EQ(warnings[0].message,
              "skipping the samples of a sample description this device "
              "cannot decode");
    EXPECT_EQ(FieldOf(warnings[0], "track"), "2");
    EXPECT_EQ(FieldOf(warnings[0], "codec_string"), "pcm-s16");
  }
}

TEST(Mp4AdmissionTest, ADeviceThatDecodesBothFollowsTheChange) {
  const BuiltFile file = BuildProgressive(VideoWithPcmAndAac(
      {kPcmDescription, kPcmDescription, kAacDescription, kAacDescription}));
  const Admitted admitted(file, [](const penumbra::StreamInfo& stream) {
    static_cast<void>(stream);
    return true;
  });
  ASSERT_TRUE(admitted.result.status.ok()) << admitted.result.status;
  ASSERT_EQ(admitted.output.streams.size(), 2U);
  EXPECT_EQ(admitted.output.streams[1].codec, penumbra::CodecId::kPcm);
  const std::vector<penumbra::EncodedSample> samples =
      admitted.output.SamplesOf(kAudioId);
  ASSERT_EQ(samples.size(), 4U * kSamplesInAChunk);
  EXPECT_EQ(ConfigurationChanges(samples), 1U);
  const size_t first_aac = 2U * kSamplesInAChunk;
  ASSERT_NE(samples[first_aac].config_change, nullptr);
  EXPECT_EQ(samples[first_aac].config_change->codec, penumbra::CodecId::kAac);
}

TEST(Mp4AdmissionTest, TheSamplesOfARefusedDescriptionAreNotRead) {
  const BuiltFile file = BuildProgressive(VideoWithPcmAndAac(
      {kAacDescription, kAacDescription, kPcmDescription, kPcmDescription}));
  size_t audio_seen = 0;
  uint64_t first_pcm = 0;
  for (const ExpectedSample& sample : file.expected) {
    if (sample.track_id != kAudioId) {
      continue;
    }
    if (audio_seen == 2U * kSamplesInAChunk) {
      first_pcm = sample.offset;
    }
    ++audio_seen;
  }
  ASSERT_NE(first_pcm, 0U);
  Bytes cut = file.Flatten();
  ASSERT_LT(first_pcm, cut.size());
  cut.resize(first_pcm);

  RecordingOutput plain;
  Mp4Demuxer reading(plain);
  EXPECT_FALSE(DriveBytes(reading, cut, 4096).status.ok());

  const Admitted admitted(cut, Refusing(penumbra::CodecId::kPcm));
  ASSERT_TRUE(admitted.result.status.ok()) << admitted.result.status;
  EXPECT_EQ(admitted.output.SamplesOf(kVideoId).size(), 6U);
  EXPECT_EQ(admitted.output.SamplesOf(kAudioId).size(), 2U * kSamplesInAChunk);
}

TEST(Mp4AdmissionTest, ATrackWhoseSamplesAreAllRefusedIsSkipped) {
  const LogCapture log;
  const BuiltFile file =
      BuildProgressive(VideoWithPcmAndAac({kPcmDescription, kPcmDescription}));
  const Admitted admitted(file, Refusing(penumbra::CodecId::kPcm));
  ASSERT_TRUE(admitted.result.status.ok()) << admitted.result.status;
  ASSERT_EQ(admitted.output.streams.size(), 1U);
  EXPECT_EQ(admitted.output.streams[0].track_id, kVideoId);
  EXPECT_EQ(admitted.output.samples.size(), 6U);
  EXPECT_EQ(admitted.demuxer.Stats().skipped_tracks, 1U);
  const std::vector<observability::LogRecord> warnings = log.Warnings();
  ASSERT_EQ(warnings.size(), 2U);
  EXPECT_EQ(warnings[1].message, "skipping a track that cannot be played");
  EXPECT_NE(FieldOf(warnings[1], "reason").find("no sample uses"),
            std::string::npos);
}

TEST(Mp4AdmissionTest, KeepsEveryDescriptionWhenTheDeviceDecodesNone) {
  const LogCapture log;
  const BuiltFile file = BuildProgressive(VideoWithPcmAndAac(
      {kPcmDescription, kAacDescription, kPcmDescription, kAacDescription}));
  const Admitted admitted(file, [](const penumbra::StreamInfo& stream) {
    static_cast<void>(stream);
    return false;
  });
  ASSERT_TRUE(admitted.result.status.ok()) << admitted.result.status;
  ASSERT_EQ(admitted.output.streams.size(), 2U);
  EXPECT_EQ(admitted.output.streams[1].codec, penumbra::CodecId::kPcm);
  EXPECT_EQ(admitted.output.SamplesOf(kAudioId).size(), 4U * kSamplesInAChunk);
  EXPECT_TRUE(log.Warnings().empty());
}

TEST(Mp4AdmissionTest, AsksTheDeviceOnceForEachDescription) {
  std::vector<std::string> asked;
  const BuiltFile file = BuildProgressive(VideoWithPcmAndAac(
      {kPcmDescription, kAacDescription, kPcmDescription, kAacDescription}));
  const Admitted admitted(file, [&asked](const penumbra::StreamInfo& stream) {
    asked.push_back(stream.codec_string);
    return stream.codec != penumbra::CodecId::kPcm;
  });
  ASSERT_TRUE(admitted.result.status.ok()) << admitted.result.status;
  ASSERT_EQ(asked.size(), 3U);
  EXPECT_EQ(asked[1], "pcm-s16");
  EXPECT_EQ(asked[2], "mp4a.40.2");
}

FragmentedSpec FragmentsWithPcmAndAac(
    uint32_t trex_description, std::optional<uint32_t> tfhd_description) {
  FragmentedSpec spec;
  const TrackSpec video = VideoTrack(12);
  TrackSpec audio;
  audio.id = kAudioId;
  audio.timescale = 44100;
  audio.sample_entry = QuickTimeEntry("sowt", 2, 16);
  audio.more_sample_entries = {Box("mp4a", AacSampleEntryPayload())};
  audio.trex_description = trex_description;
  audio.tfhd_description = tfhd_description;
  for (size_t index = 0; index < 12; ++index) {
    audio.samples.push_back(MakeSample(120, 1024, 0, true));
  }
  spec.tracks = {video, audio};
  return spec;
}

TEST(Mp4AdmissionTest, AFragmentedTrackPlaysTheDescriptionItsFragmentsSelect) {
  struct Case {
    uint32_t trex;
    std::optional<uint32_t> tfhd;
  };
  const std::vector<Case> cases = {{kAacDescription, std::nullopt},
                                   {kPcmDescription, kAacDescription}};
  for (const Case& selected : cases) {
    const LogCapture log;
    const FragmentedFile file =
        BuildFragmented(FragmentsWithPcmAndAac(selected.trex, selected.tfhd));
    const Admitted admitted(file.bytes, Refusing(penumbra::CodecId::kPcm));
    ASSERT_TRUE(admitted.result.status.ok()) << admitted.result.status;
    ASSERT_EQ(admitted.output.streams.size(), 2U);
    EXPECT_EQ(admitted.output.streams[1].codec, penumbra::CodecId::kAac);
    const std::vector<penumbra::EncodedSample> samples =
        admitted.output.SamplesOf(kAudioId);
    ASSERT_EQ(samples.size(), 12U);
    EXPECT_EQ(ConfigurationChanges(samples), 0U);
    EXPECT_EQ(admitted.demuxer.Stats().skipped_tracks, 0U);
    const std::vector<observability::LogRecord> warnings = log.Warnings();
    ASSERT_EQ(warnings.size(), 1U);
    EXPECT_EQ(FieldOf(warnings[0], "codec_string"), "pcm-s16");
  }
}

TEST(Mp4AdmissionTest, AnnouncesTheDescriptionTheFragmentsUseByDefault) {
  const FragmentedFile by_default =
      BuildFragmented(FragmentsWithPcmAndAac(kAacDescription, std::nullopt));
  RecordingOutput output;
  Mp4Demuxer demuxer(output);
  ASSERT_TRUE(DriveBytes(demuxer, by_default.bytes, 4096).status.ok());
  ASSERT_EQ(output.streams.size(), 2U);
  EXPECT_EQ(output.streams[1].codec, penumbra::CodecId::kAac);
  EXPECT_EQ(ConfigurationChanges(output.SamplesOf(kAudioId)), 0U);

  const FragmentedFile overridden =
      BuildFragmented(FragmentsWithPcmAndAac(kPcmDescription, kAacDescription));
  RecordingOutput other;
  Mp4Demuxer second(other);
  ASSERT_TRUE(DriveBytes(second, overridden.bytes, 4096).status.ok());
  ASSERT_EQ(other.streams.size(), 2U);
  EXPECT_EQ(other.streams[1].codec, penumbra::CodecId::kPcm);
  const std::vector<penumbra::EncodedSample> samples =
      other.SamplesOf(kAudioId);
  ASSERT_EQ(samples.size(), 12U);
  ASSERT_NE(samples[0].config_change, nullptr);
  EXPECT_EQ(samples[0].config_change->codec, penumbra::CodecId::kAac);
  EXPECT_EQ(ConfigurationChanges(samples), 1U);
}

SttsEntry Durations(uint32_t count, uint32_t delta) {
  SttsEntry entry;
  entry.count = count;
  entry.delta = delta;
  return entry;
}

StscEntry Chunks(uint32_t first, uint32_t samples, uint32_t description) {
  StscEntry entry;
  entry.first_chunk = first;
  entry.samples_per_chunk = samples;
  entry.description_index = description;
  return entry;
}

RawSampleTable PcmTable(uint32_t frames) {
  RawSampleTable table;
  table.stts = {Durations(frames, 1)};
  table.stsc = {Chunks(1, 2000, 1)};
  table.constant_size = 1;
  table.sample_count = frames;
  table.has_sizes = true;
  for (uint32_t offset = 0; offset * 2000 < frames; ++offset) {
    table.chunk_offsets.push_back(1000 +
                                  (static_cast<uint64_t>(offset) * 8000));
  }
  return table;
}

TEST(PcmSampleListTest, OnlyConstantSingleFrameTablesAreRegrouped) {
  const std::vector<uint32_t> four = {4};
  RawSampleTable table = PcmTable(10);
  EXPECT_TRUE(StoresSinglePcmFrames(table, four));
  table.constant_size = 4;
  EXPECT_TRUE(StoresSinglePcmFrames(table, four));
  table.constant_size = 8;
  EXPECT_FALSE(StoresSinglePcmFrames(table, four));
  table.constant_size = 0;
  EXPECT_FALSE(StoresSinglePcmFrames(table, four));
  table.constant_size = 1;
  EXPECT_FALSE(StoresSinglePcmFrames(table, {}));
  const std::vector<uint32_t> unused_unplayable = {4, 0};
  EXPECT_TRUE(StoresSinglePcmFrames(table, unused_unplayable));
  table.stsc = {Chunks(1, 2000, 1), Chunks(2, 2000, 2)};
  EXPECT_FALSE(StoresSinglePcmFrames(table, unused_unplayable));
  table.stsc = {Chunks(1, 2000, 3)};
  EXPECT_FALSE(StoresSinglePcmFrames(table, unused_unplayable));
  table.stsc.clear();
  EXPECT_FALSE(StoresSinglePcmFrames(table, four));
}

TEST(PcmSampleListTest, AnUnusedDescriptionDoesNotStopRegrouping) {
  const std::vector<uint32_t> unused_unplayable = {4, 0};
  const auto list = BuildPcmSampleList(PcmTable(3000), unused_unplayable, 100);
  ASSERT_TRUE(list.ok()) << list.status();
  ASSERT_EQ((*list)->size(), 3U);
  EXPECT_EQ((**list)[0].size, 1024U * 4);
  EXPECT_EQ((**list)[0].description, 1);
}

TEST(PcmSampleListTest, AnHourOfAudioFitsTheSampleLimit) {
  const uint32_t frames = 48000U * 3600U;
  const std::vector<uint32_t> four = {4};
  const auto list = BuildPcmSampleList(PcmTable(frames), four, 1U << 30U);
  ASSERT_TRUE(list.ok()) << list.status();
  EXPECT_EQ((*list)->size(), (frames / 2000) * 2);
  EXPECT_EQ((*list)->front().size, 4096U);
  EXPECT_EQ((*list)->at(1).size, 3904U);
  EXPECT_EQ((*list)->at(1).offset, 1000U + 4096U);
  EXPECT_EQ((*list)->at(2).offset, 9000U);
  EXPECT_EQ((*list)->back().dts + (*list)->back().duration,
            static_cast<int64_t>(frames));
}

TEST(PcmSampleListTest, VariableDurationsAreSummedPerBlock) {
  RawSampleTable table = PcmTable(1500);
  table.stts = {Durations(1000, 1), Durations(500, 3)};
  const std::vector<uint32_t> two = {2};
  const auto list = BuildPcmSampleList(table, two, 100);
  ASSERT_TRUE(list.ok()) << list.status();
  ASSERT_EQ((*list)->size(), 2U);
  EXPECT_EQ((*list)->at(0).duration, 1000U + (24U * 3U));
  EXPECT_EQ((*list)->at(1).dts, 1072);
  EXPECT_EQ((*list)->at(1).duration, 476U * 3U);
}

CttsEntry Offsets(uint32_t count, int32_t offset) {
  CttsEntry entry;
  entry.count = count;
  entry.offset = offset;
  return entry;
}

TEST(PcmSampleListTest, BlocksSplitWhereTheCompositionOffsetChanges) {
  RawSampleTable table = PcmTable(3000);
  table.ctts = {Offsets(700, 5), Offsets(0, 40), Offsets(300, 5),
                Offsets(1500, -3)};
  const std::vector<uint32_t> four = {4};
  const auto list = BuildPcmSampleList(table, four, 100);
  ASSERT_TRUE(list.ok()) << list.status();
  const std::vector<int64_t> dts = {0, 1000, 2000, 2500};
  const std::vector<int32_t> offsets = {5, -3, -3, 0};
  const std::vector<uint32_t> frames = {1000, 1000, 500, 500};
  const std::vector<uint64_t> positions = {1000, 5000, 9000, 11000};
  ASSERT_EQ((*list)->size(), dts.size());
  for (size_t index = 0; index < dts.size(); ++index) {
    const SampleRef& ref = (**list)[index];
    EXPECT_EQ(ref.dts, dts[index]) << index;
    EXPECT_EQ(ref.cts_offset, offsets[index]) << index;
    EXPECT_EQ(ref.duration, frames[index]) << index;
    EXPECT_EQ(ref.size, frames[index] * 4) << index;
    EXPECT_EQ(ref.offset, positions[index]) << index;
  }
}

TEST(PcmSampleListTest, GroupsLikeTheSampleIndexForEveryFrame) {
  RawSampleTable table = PcmTable(2600);
  table.constant_size = 4;
  table.ctts = {Offsets(3, 7), Offsets(1030, 0), Offsets(900, 2)};
  const std::vector<uint32_t> four = {4};
  const auto grouped = BuildPcmSampleList(table, four, 100);
  const auto single = BuildSampleList(table, 10000);
  ASSERT_TRUE(grouped.ok()) << grouped.status();
  ASSERT_TRUE(single.ok()) << single.status();
  size_t frame = 0;
  for (const SampleRef& block : **grouped) {
    const SampleRef& first = (**single)[frame];
    EXPECT_EQ(block.dts, first.dts) << frame;
    EXPECT_EQ(block.offset, first.offset) << frame;
    for (uint32_t index = 0; index < block.duration; ++index) {
      EXPECT_EQ((**single)[frame + index].cts_offset, block.cts_offset)
          << frame + index;
    }
    frame += block.duration;
  }
  EXPECT_EQ(frame, 2600U);
}

TEST(PcmSampleListTest, RejectsTablesThatDoNotCoverTheFrames) {
  const std::vector<uint32_t> four = {4};
  RawSampleTable short_times = PcmTable(3000);
  short_times.stts = {Durations(100, 1)};
  EXPECT_EQ(BuildPcmSampleList(short_times, four, 100).status().code(),
            absl::StatusCode::kDataLoss);
  RawSampleTable short_chunks = PcmTable(3000);
  short_chunks.chunk_offsets.resize(1);
  EXPECT_EQ(BuildPcmSampleList(short_chunks, four, 100).status().code(),
            absl::StatusCode::kDataLoss);
  RawSampleTable missing = PcmTable(3000);
  missing.stsc = {Chunks(1, 2000, 2)};
  EXPECT_EQ(BuildPcmSampleList(missing, four, 100).status().code(),
            absl::StatusCode::kDataLoss);
  EXPECT_EQ(BuildPcmSampleList(PcmTable(3000), four, 2).status().code(),
            absl::StatusCode::kDataLoss);
  RawSampleTable no_chunks = PcmTable(3000);
  no_chunks.chunk_offsets.clear();
  EXPECT_EQ(BuildPcmSampleList(no_chunks, four, 100).status().code(),
            absl::StatusCode::kDataLoss);
  const RawSampleTable empty = PcmTable(0);
  const auto none = BuildPcmSampleList(empty, four, 100);
  ASSERT_TRUE(none.ok());
  EXPECT_TRUE((*none)->empty());
}

}
}
