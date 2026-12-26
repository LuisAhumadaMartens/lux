#include "umbra/player/can_play_type.h"

#include <string>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "player_fixture.h"
#include "umbra/player/media_state.h"
#include "umbra/player/player.h"

namespace umbra::player {
namespace {

using test::PlayerFixture;

class RefusingCapabilities final : public penumbra::CapabilityProvider {
 public:
  [[nodiscard]] absl::StatusOr<penumbra::DecodingCapability> QueryDecoding(
      const penumbra::CapabilityRequest& request) const override {
    penumbra::DecodingCapability capability;
    capability.supported = request.stream.codec != penumbra::CodecId::kHevc;
    return capability;
  }
  [[nodiscard]] absl::StatusOr<bool> CanChangeType(
      [[maybe_unused]] const penumbra::StreamConfig& from,
      [[maybe_unused]] const penumbra::StreamConfig& to) const override {
    return false;
  }
};

class RecordingCapabilities final : public penumbra::CapabilityProvider {
 public:
  [[nodiscard]] absl::StatusOr<penumbra::DecodingCapability> QueryDecoding(
      const penumbra::CapabilityRequest& request) const override {
    codec_strings.push_back(request.stream.codec_string);
    if (const auto* audio =
            std::get_if<penumbra::AudioInfo>(&request.stream.format)) {
      sample_formats.push_back(audio->sample_format);
    }
    penumbra::DecodingCapability capability;
    capability.supported = true;
    return capability;
  }
  [[nodiscard]] absl::StatusOr<bool> CanChangeType(
      [[maybe_unused]] const penumbra::StreamConfig& from,
      [[maybe_unused]] const penumbra::StreamConfig& to) const override {
    return false;
  }

  mutable std::vector<std::string> codec_strings;
  mutable std::vector<penumbra::SampleFormat> sample_formats;
};

class CanPlayTypeTest : public PlayerFixture {
 protected:
  CanPlayTypeResult Ask(const char* type) {
    Create();
    return player_->CanPlayType(type);
  }

  static CanPlayTypeResult AskWithoutCapabilities(const char* type) {
    return internal::AnswerCanPlayType(type, nullptr);
  }
};

TEST_F(CanPlayTypeTest, KnownCodecsOnAKnownContainerAreProbablySupported) {
  EXPECT_EQ(Ask("video/mp4; codecs=\"avc1.64001f, mp4a.40.2\""),
            CanPlayTypeResult::kProbably);
}

TEST_F(CanPlayTypeTest, AContainerWithoutCodecsIsOnlyMaybeSupported) {
  EXPECT_EQ(Ask("video/mp4"), CanPlayTypeResult::kMaybe);
  EXPECT_EQ(Ask("audio/webm"), CanPlayTypeResult::kMaybe);
}

TEST_F(CanPlayTypeTest,
       ADanglingOrEmptyCodecsParameterDoesNotExcludeAKnownContainer) {
  for (const char* type :
       {"video/mp4;", "video/mp4; codecs", "video/mp4; codecs="}) {
    EXPECT_EQ(Ask(type), CanPlayTypeResult::kMaybe) << type;
  }
}

TEST_F(CanPlayTypeTest, WithoutACapabilityProviderTheAnswerNeverExceedsMaybe) {
  EXPECT_EQ(AskWithoutCapabilities("video/mp4; codecs=\"avc1.64001f\""),
            CanPlayTypeResult::kMaybe);
}

TEST_F(CanPlayTypeTest, AnUnknownContainerIsNotSupported) {
  EXPECT_EQ(Ask("video/x-unknown"), CanPlayTypeResult::kNone);
  EXPECT_EQ(Ask("application/octet-stream"), CanPlayTypeResult::kNone);
}

TEST_F(CanPlayTypeTest, MalformedTypesAreNotSupported) {
  EXPECT_EQ(Ask(""), CanPlayTypeResult::kNone);
  EXPECT_EQ(Ask("video"), CanPlayTypeResult::kNone);
  EXPECT_EQ(Ask("/mp4"), CanPlayTypeResult::kNone);
  EXPECT_EQ(Ask("video/"), CanPlayTypeResult::kNone);
  EXPECT_EQ(Ask("video/mp4/extra"), CanPlayTypeResult::kNone);
}

TEST_F(CanPlayTypeTest, UnknownParametersAreNotSupported) {
  EXPECT_EQ(Ask("video/mp4; profiles=isom"), CanPlayTypeResult::kNone);
  EXPECT_EQ(Ask("video/mp4; codecs=avc1.64001f; codecs=avc1.64001f"),
            CanPlayTypeResult::kNone);
  for (const char* type : {"video/mp4; codecs=; codecs=avc1.64001f",
                           "video/mp4; codecs; codecs=avc1.64001f",
                           "video/mp4; codecs=avc1.64001f; codecs="}) {
    EXPECT_EQ(Ask(type), CanPlayTypeResult::kNone) << type;
  }
}

TEST_F(CanPlayTypeTest, AnUnparsableCodecStringIsNotSupported) {
  EXPECT_EQ(Ask("video/mp4; codecs=\"avc1.zz\""), CanPlayTypeResult::kNone);
  EXPECT_EQ(Ask("video/mp4; codecs=\"nonsense\""), CanPlayTypeResult::kNone);
  EXPECT_EQ(Ask("video/mp4; codecs=\"\""), CanPlayTypeResult::kNone);
}

TEST_F(CanPlayTypeTest, ACodecThatTheContainerCannotHoldIsNotSupported) {
  EXPECT_EQ(Ask("video/webm; codecs=\"avc1.64001f\""),
            CanPlayTypeResult::kNone);
  EXPECT_EQ(Ask("audio/mp4; codecs=\"avc1.64001f\""), CanPlayTypeResult::kNone);
  EXPECT_EQ(Ask("video/webm; codecs=\"vp09.00.10.08, opus\""),
            CanPlayTypeResult::kProbably);
}

TEST_F(CanPlayTypeTest, WebmAndMatroskaLegacyCodecsAreRecognised) {
  EXPECT_EQ(Ask("video/webm; codecs=\"vp8, vorbis\""),
            CanPlayTypeResult::kProbably);
  EXPECT_EQ(Ask("video/x-matroska; codecs=\"theora, vorbis\""),
            CanPlayTypeResult::kProbably);
}

TEST_F(CanPlayTypeTest, BareVp9IsQueriedAsTheBaselineProfile) {
  const RecordingCapabilities capabilities;
  for (const char* type :
       {"video/webm; codecs=\"vp9\"", "video/webm; codecs=vp9",
        "video/mp4; codecs=\"vp9\"", "video/x-matroska; codecs=\"vp9\""}) {
    EXPECT_EQ(internal::AnswerCanPlayType(type, &capabilities),
              CanPlayTypeResult::kProbably)
        << type;
  }
  EXPECT_EQ(capabilities.codec_strings,
            std::vector<std::string>(4, "vp09.00.10.08"));
}

TEST_F(CanPlayTypeTest, LosslessAudioInMp4IsAskedOfThePort) {
  const RecordingCapabilities capabilities;
  for (const char* type :
       {"audio/mp4; codecs=\"alac\"", "video/mp4; codecs=\"pcm-s16\"",
        "audio/mp4; codecs=\"pcm-u8\"", "audio/mp4; codecs=\"pcm-s32\"",
        "audio/mp4; codecs=\"pcm-f32\""}) {
    EXPECT_EQ(internal::AnswerCanPlayType(type, &capabilities),
              CanPlayTypeResult::kProbably)
        << type;
  }
  EXPECT_EQ(capabilities.codec_strings,
            (std::vector<std::string>{"alac", "pcm-s16", "pcm-u8", "pcm-s32",
                                      "pcm-f32"}));
  EXPECT_EQ(capabilities.sample_formats,
            (std::vector<penumbra::SampleFormat>{
                penumbra::SampleFormat::kF32, penumbra::SampleFormat::kS16,
                penumbra::SampleFormat::kU8, penumbra::SampleFormat::kS32,
                penumbra::SampleFormat::kF32}));
  EXPECT_EQ(Ask("audio/webm; codecs=\"pcm-s16\""), CanPlayTypeResult::kNone);
  EXPECT_EQ(Ask("audio/mp4; codecs=\"pcm-s24\""), CanPlayTypeResult::kNone);
}

TEST_F(CanPlayTypeTest, BareVp9FollowsTheContainerAndCapabilityRules) {
  EXPECT_EQ(Ask("video/webm; codecs=\"vp9, opus\""),
            CanPlayTypeResult::kProbably);
  EXPECT_EQ(Ask("audio/webm; codecs=\"vp9\""), CanPlayTypeResult::kNone);
  EXPECT_EQ(AskWithoutCapabilities("video/webm; codecs=\"vp9\""),
            CanPlayTypeResult::kMaybe);
}

TEST_F(CanPlayTypeTest, RegisteredMatroskaTypesMatchLegacyAliases) {
  for (const char* type : {"video/matroska", "audio/matroska"}) {
    EXPECT_EQ(Ask(type), CanPlayTypeResult::kMaybe) << type;
  }
  EXPECT_EQ(Ask("video/matroska; codecs=\"theora, vorbis\""),
            CanPlayTypeResult::kProbably);
  EXPECT_EQ(Ask("audio/matroska; codecs=\"opus\""),
            CanPlayTypeResult::kProbably);
  EXPECT_EQ(Ask("audio/matroska; codecs=\"theora\""), CanPlayTypeResult::kNone);
}

TEST_F(CanPlayTypeTest, MatchingIsCaseInsensitiveForTheTypeAndParameterName) {
  EXPECT_EQ(Ask("VIDEO/MP4; CODECS=\"avc1.64001f\""),
            CanPlayTypeResult::kProbably);
  EXPECT_EQ(Ask("  video/mp4 ;  codecs = 'avc1.64001f'"),
            CanPlayTypeResult::kProbably);
}

TEST_F(CanPlayTypeTest, ACodecTheCapabilityQueryRefusesIsNotSupported) {
  const RefusingCapabilities refusing;
  EXPECT_EQ(internal::AnswerCanPlayType("video/mp4; codecs=\"hvc1.1.6.L93.B0\"",
                                        &refusing),
            CanPlayTypeResult::kNone);
}

TEST_F(CanPlayTypeTest, EveryCodecOfTheListIsQueried) {
  const RefusingCapabilities refusing;
  EXPECT_EQ(
      internal::AnswerCanPlayType(
          "video/mp4; codecs=\"avc1.64001f, hvc1.1.6.L93.B0\"", &refusing),
      CanPlayTypeResult::kNone);
  EXPECT_EQ(internal::AnswerCanPlayType(
                "video/mp4; codecs=\"avc1.64001f, mp4a.40.2\"", &refusing),
            CanPlayTypeResult::kProbably);
}

}
}
