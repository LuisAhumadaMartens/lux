#include "penumbra/android/probe_report.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/android/platform_probe.h"
#include "penumbra/reference_player/decoder_blocklist.h"

namespace penumbra::android {
namespace {

TEST(ProbeReportTest, ReadsDecodersWithFlagsAndProfiles) {
  const auto decoders = ParseDecoderReport(
      "c2.vendor.avc.decoder\tvideo/avc\t5\t\t1:256,8:2048\t\n"
      "c2.android.aac.decoder\taudio/"
      "mp4a-latm\t2\t1:2,6:8\t\t8000:12000,48000:48000\n"
      "c2.vendor.hevc.decoder.secure\tvideo/hevc\t25\t\t\t\n");

  ASSERT_TRUE(decoders.ok()) << decoders.status();
  ASSERT_EQ(decoders->size(), 3U);
  EXPECT_TRUE((*decoders)[0].hardware_accelerated);
  EXPECT_TRUE((*decoders)[0].adaptive_playback);
  EXPECT_FALSE((*decoders)[0].software_only);
  EXPECT_EQ((*decoders)[0].profile_levels,
            (std::vector<ProfileLevel>{{.profile = 1, .level = 256},
                                       {.profile = 8, .level = 2048}}));
  EXPECT_TRUE((*decoders)[1].software_only);
  EXPECT_EQ((*decoders)[1].input_channels,
            (std::vector<ChannelCountRange>{{.minimum = 1, .maximum = 2},
                                            {.minimum = 6, .maximum = 8}}));
  EXPECT_TRUE((*decoders)[0].input_channels.empty());
  EXPECT_TRUE((*decoders)[1].profile_levels.empty());
  EXPECT_EQ((*decoders)[1].sample_rates,
            (std::vector<SampleRateRange>{
                {.minimum_hz = 8000, .maximum_hz = 12000},
                {.minimum_hz = 48000, .maximum_hz = 48000}}));
  EXPECT_TRUE((*decoders)[0].sample_rates.empty());
  EXPECT_TRUE((*decoders)[2].secure_only);
  EXPECT_TRUE((*decoders)[2].tunneled_only);
}

TEST(ProbeReportTest, RejectsMalformedDecoderLines) {
  for (const char* report :
       {"name\tvideo/avc\t1\t\t", "\tvideo/avc\t1\t\t\t", "name\t\t1\t\t\t",
        "name\tvideo/avc\tx\t\t\t", "name\taudio/opus\t1\t8\t\t",
        "name\taudio/opus\t1\t1:x\t\t", "name\taudio/opus\t1\t0:8\t\t",
        "name\taudio/opus\t1\t6:2\t\t", "name\tvideo/avc\t1\t\t1\t",
        "name\tvideo/avc\t1\t\t1:x\t", "name\taudio/opus\t1\t1:2\t\t48000",
        "name\taudio/opus\t1\t1:2\t\t8000:x",
        "name\taudio/opus\t1\t1:2\t\t0:8000",
        "name\taudio/opus\t1\t1:2\t\t48000:8000"}) {
    EXPECT_EQ(ParseDecoderReport(report).status().code(),
              absl::StatusCode::kDataLoss)
        << report;
  }
}

TEST(ProbeReportTest, ReadsVideoSupportBits) {
  const VideoSupport unknown = ParseVideoSupport(3);
  EXPECT_TRUE(unknown.size_supported);
  EXPECT_TRUE(unknown.rate_supported);
  EXPECT_EQ(unknown.covered_by_performance_point, std::nullopt);
  EXPECT_EQ(ParseVideoSupport(5).covered_by_performance_point, false);
  EXPECT_EQ(ParseVideoSupport(13).covered_by_performance_point, true);
  EXPECT_FALSE(ParseVideoSupport(0).size_supported);
}

TEST(ProbeReportTest, ReadsDisplayModesAndHdrTypes) {
  const std::vector<int32_t> report = {
      (1 << 2) | (1 << 3), 2, 1920, 1080, 60000, 3840, 2160, 119880};

  const auto display = ParseDisplayReport(report);

  ASSERT_TRUE(display.ok()) << display.status();
  EXPECT_TRUE(display->hdr10);
  EXPECT_TRUE(display->hlg);
  EXPECT_FALSE(display->dolby_vision);
  EXPECT_FALSE(display->hdr10_plus);
  ASSERT_EQ(display->modes.size(), 2U);
  EXPECT_EQ(
      display->modes[1],
      (DisplayMode{
          .width = 3840, .height = 2160, .refresh_rate_millihertz = 119880}));
}

TEST(ProbeReportTest, RejectsInconsistentDisplayReports) {
  const std::vector<std::vector<int32_t>> reports = {
      {}, {0}, {0, -1}, {0, 2, 1, 2, 3}, {0, 1, 1, 2}};
  for (const std::vector<int32_t>& report : reports) {
    EXPECT_FALSE(ParseDisplayReport(report).ok()) << report.size();
  }
}

TEST(ProbeReportTest, ReadsAudioOutputs) {
  const std::vector<int32_t> report = {8, 2, 5, 6};

  const auto audio = ParseAudioReport(report);

  ASSERT_TRUE(audio.ok()) << audio.status();
  EXPECT_EQ(audio->maximum_channels, 8);
  EXPECT_EQ(audio->encodings, (std::vector<int32_t>{2, 5, 6}));
  EXPECT_FALSE(ParseAudioReport({}).ok());
  EXPECT_FALSE(ParseAudioReport(std::vector<int32_t>{-1}).ok());
}

TEST(ProbeReportTest, ReadsTheDeviceForQuirkMatching) {
  const absl::StatusOr<DeviceProfile> device = ParseDeviceReport("34\tPixel 6");

  ASSERT_TRUE(device.ok()) << device.status();
  EXPECT_EQ(device->port, "android");
  EXPECT_EQ(device->os_version, "34");
  EXPECT_EQ(device->device_model, "Pixel 6");
}

TEST(ProbeReportTest, RejectsMalformedDeviceReports) {
  for (const char* report : {"", "34", "x\tPixel", "0\tPixel", "34\ta\tb"}) {
    EXPECT_EQ(ParseDeviceReport(report).status().code(),
              absl::StatusCode::kDataLoss)
        << report;
  }
}

}
}
