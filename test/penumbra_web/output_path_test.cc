#include "penumbra/web/webcodecs/output_path.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::web {
namespace {

using ::testing::HasSubstr;

StreamPathSupport Video(uint32_t track_id, bool mse, bool webcodecs) {
  return StreamPathSupport{.track_id = track_id,
                           .type = StreamType::kVideo,
                           .encrypted = false,
                           .high_dynamic_range = false,
                           .mse = mse,
                           .webcodecs = webcodecs};
}

StreamPathSupport Audio(uint32_t track_id, bool mse, bool webcodecs) {
  StreamPathSupport stream = Video(track_id, mse, webcodecs);
  stream.type = StreamType::kAudio;
  return stream;
}

StreamPathSupport Text(uint32_t track_id) {
  StreamPathSupport stream = Video(track_id, false, false);
  stream.type = StreamType::kText;
  return stream;
}

OutputPathInputs Inputs(
    std::vector<StreamPathSupport> streams,
    OutputPathPreference preference = OutputPathPreference::kAuto) {
  return OutputPathInputs{.preference = preference,
                          .device_requires_mse = false,
                          .streams = std::move(streams)};
}

OutputPathChoice Choice(OutputPath path, OutputPathReason reason,
                        bool preference_unavailable = false) {
  return OutputPathChoice{.path = path,
                          .reason = reason,
                          .preference_unavailable = preference_unavailable};
}

TEST(OutputPathTest, AutoPrefersMseWhenItPlaysEveryStream) {
  const auto choice =
      SelectOutputPath(Inputs({Video(1, true, true), Audio(2, true, true)}));

  ASSERT_TRUE(choice.ok()) << choice.status();
  EXPECT_EQ(*choice, Choice(OutputPath::kMse, OutputPathReason::kPreferred));
}

TEST(OutputPathTest, AutoUsesWebCodecsWithoutWarningWhenMseMissesAStream) {
  const auto choice =
      SelectOutputPath(Inputs({Video(1, false, true), Audio(2, true, true)}));

  ASSERT_TRUE(choice.ok()) << choice.status();
  EXPECT_EQ(*choice, Choice(OutputPath::kWebCodecs,
                            OutputPathReason::kOnlyPathThatPlays));
}

TEST(OutputPathTest, ExplicitMsePreferenceFallsBackWithAWarning) {
  const auto choice = SelectOutputPath(
      Inputs({Audio(1, false, true)}, OutputPathPreference::kMse));

  ASSERT_TRUE(choice.ok()) << choice.status();
  EXPECT_EQ(*choice, Choice(OutputPath::kWebCodecs,
                            OutputPathReason::kOnlyPathThatPlays, true));
}

TEST(OutputPathTest, WebCodecsPreferenceWinsWhenItPlaysEveryStream) {
  const auto choice =
      SelectOutputPath(Inputs({Video(1, true, true), Audio(2, true, true)},
                              OutputPathPreference::kWebCodecs));

  ASSERT_TRUE(choice.ok()) << choice.status();
  EXPECT_EQ(*choice,
            Choice(OutputPath::kWebCodecs, OutputPathReason::kPreferred));
}

TEST(OutputPathTest, WebCodecsPreferenceFallsBackToMseWithAWarning) {
  const auto choice =
      SelectOutputPath(Inputs({Video(1, true, false), Audio(2, true, true)},
                              OutputPathPreference::kWebCodecs));

  ASSERT_TRUE(choice.ok()) << choice.status();
  EXPECT_EQ(*choice, Choice(OutputPath::kMse,
                            OutputPathReason::kOnlyPathThatPlays, true));
}

TEST(OutputPathTest, AudioAndVideoNeverTakeDifferentPaths) {
  const auto choice =
      SelectOutputPath(Inputs({Video(1, true, false), Audio(2, false, true)}));

  ASSERT_FALSE(choice.ok());
  EXPECT_EQ(choice.status().code(), absl::StatusCode::kUnimplemented);
  EXPECT_THAT(choice.status().message(), HasSubstr("no single"));
}

TEST(OutputPathTest, NamesTheTrackThatNoPathPlays) {
  const auto choice =
      SelectOutputPath(Inputs({Video(1, true, true), Audio(7, false, false)}));

  ASSERT_FALSE(choice.ok());
  EXPECT_EQ(choice.status().code(), absl::StatusCode::kUnimplemented);
  EXPECT_THAT(choice.status().message(), HasSubstr("audio track 7"));
}

TEST(OutputPathTest, EncryptedMediaTakesMseEvenWhenWebCodecsIsPreferred) {
  StreamPathSupport video = Video(1, true, true);
  video.encrypted = true;

  const auto choice = SelectOutputPath(
      Inputs({video, Audio(2, true, true)}, OutputPathPreference::kWebCodecs));

  ASSERT_TRUE(choice.ok()) << choice.status();
  EXPECT_EQ(*choice,
            Choice(OutputPath::kMse, OutputPathReason::kEncrypted, true));
}

TEST(OutputPathTest, EncryptedMediaThatMseCannotPlayHasNoPath) {
  StreamPathSupport audio = Audio(3, false, true);
  audio.encrypted = true;

  const auto choice = SelectOutputPath(Inputs({audio}));

  ASSERT_FALSE(choice.ok());
  EXPECT_EQ(choice.status().code(), absl::StatusCode::kUnimplemented);
  EXPECT_THAT(choice.status().message(),
              HasSubstr("Media Source Extensions cannot play audio track 3"));
}

TEST(OutputPathTest, HighDynamicRangeVideoTakesMse) {
  StreamPathSupport video = Video(1, true, true);
  video.high_dynamic_range = true;

  const auto choice = SelectOutputPath(Inputs({video}));

  ASSERT_TRUE(choice.ok()) << choice.status();
  EXPECT_EQ(*choice,
            Choice(OutputPath::kMse, OutputPathReason::kHighDynamicRange));
}

TEST(OutputPathTest, HighDynamicRangeOnlyAppliesToVideo) {
  StreamPathSupport audio = Audio(1, false, true);
  audio.high_dynamic_range = true;

  const auto choice = SelectOutputPath(Inputs({audio}));

  ASSERT_TRUE(choice.ok()) << choice.status();
  EXPECT_EQ(choice->path, OutputPath::kWebCodecs);
}

TEST(OutputPathTest, DeviceThatRequiresMseNeverUsesWebCodecs) {
  OutputPathInputs inputs = Inputs({Video(1, true, true)});
  inputs.device_requires_mse = true;

  const auto choice = SelectOutputPath(inputs);

  ASSERT_TRUE(choice.ok()) << choice.status();
  EXPECT_EQ(*choice,
            Choice(OutputPath::kMse, OutputPathReason::kDeviceRequiresMse));

  inputs.streams = {Video(1, false, true)};
  EXPECT_EQ(SelectOutputPath(inputs).status().code(),
            absl::StatusCode::kUnimplemented);
}

TEST(OutputPathTest, EncryptionOutranksTheOtherHardRules) {
  StreamPathSupport video = Video(1, true, true);
  video.encrypted = true;
  video.high_dynamic_range = true;
  OutputPathInputs inputs = Inputs({video});
  inputs.device_requires_mse = true;

  const auto choice = SelectOutputPath(inputs);

  ASSERT_TRUE(choice.ok()) << choice.status();
  EXPECT_EQ(choice->reason, OutputPathReason::kEncrypted);
}

TEST(OutputPathTest, TextStreamsTakeNoPart) {
  const auto choice =
      SelectOutputPath(Inputs({Text(3), Video(1, false, true)}));

  ASSERT_TRUE(choice.ok()) << choice.status();
  EXPECT_EQ(choice->path, OutputPath::kWebCodecs);
}

TEST(OutputPathTest, NeedsAnAudioOrVideoStream) {
  EXPECT_EQ(SelectOutputPath(Inputs({Text(1)})).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(SelectOutputPath(Inputs({})).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(OutputPathTest, ParsesTheSettingValues) {
  EXPECT_EQ(ParseOutputPathPreference("auto").value(),
            OutputPathPreference::kAuto);
  EXPECT_EQ(ParseOutputPathPreference("mse").value(),
            OutputPathPreference::kMse);
  EXPECT_EQ(ParseOutputPathPreference("webcodecs").value(),
            OutputPathPreference::kWebCodecs);
  EXPECT_EQ(ParseOutputPathPreference("canvas").status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(OutputPathTest, RecognisesHighDynamicRangeTransfersAndDolbyVision) {
  StreamInfo info;
  VideoInfo video;
  info.format = video;
  EXPECT_FALSE(IsHighDynamicRange(info));

  video.color.transfer = 16;
  info.format = video;
  EXPECT_TRUE(IsHighDynamicRange(info));

  video.color.transfer = 18;
  info.format = video;
  EXPECT_TRUE(IsHighDynamicRange(info));

  video.color.transfer = 1;
  video.dolby_vision = DolbyVisionConfig{
      .profile = 8, .level = 6, .base_layer_compatibility_id = 1};
  info.format = video;
  EXPECT_TRUE(IsHighDynamicRange(info));

  const AudioInfo audio;
  info.format = audio;
  EXPECT_FALSE(IsHighDynamicRange(info));
}

TEST(OutputPathTest, DescribesAStreamConfiguration) {
  StreamConfig config;
  config.info.track_id = 4;
  VideoInfo video;
  video.color.transfer = 16;
  config.info.format = video;
  config.encryption_scheme = EncryptionScheme::kCenc;

  const StreamPathSupport described = DescribeStream(config, true, false);

  EXPECT_EQ(described.track_id, 4U);
  EXPECT_EQ(described.type, StreamType::kVideo);
  EXPECT_TRUE(described.encrypted);
  EXPECT_TRUE(described.high_dynamic_range);
  EXPECT_TRUE(described.mse);
  EXPECT_FALSE(described.webcodecs);
}

}
}
