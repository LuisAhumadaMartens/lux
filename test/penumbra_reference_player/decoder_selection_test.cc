#include "penumbra/reference_player/decoder_selection.h"

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/decoder_blocklist.h"
#include "penumbra/reference_player/feature_blocklist.h"
#include "penumbra/reference_player/feature_blocklist_table.h"

namespace penumbra {
namespace {

DecoderCandidate Candidate(std::string name, DecoderKind kind,
                           bool secure = false) {
  DecoderCandidate candidate;
  candidate.name = std::move(name);
  candidate.kind = kind;
  candidate.secure = secure;
  candidate.codecs = {CodecId::kH264, CodecId::kAv1};
  return candidate;
}

StreamConfig Video(CodecId codec = CodecId::kH264, int32_t width = 1920,
                   int32_t height = 1080) {
  StreamConfig config;
  config.info.codec = codec;
  VideoInfo video;
  video.coded_width = width;
  video.coded_height = height;
  config.info.format = video;
  return config;
}

std::vector<DecoderCandidate> Pool() {
  return {Candidate("bundled.a", DecoderKind::kBundledSoftware),
          Candidate("platform.a", DecoderKind::kPlatformSoftware),
          Candidate("hardware.a", DecoderKind::kHardware),
          Candidate("hardware.b", DecoderKind::kHardware),
          Candidate("bundled.b", DecoderKind::kBundledSoftware)};
}

std::vector<std::string> Names(const std::vector<DecoderCandidate>& list) {
  std::vector<std::string> names;
  names.reserve(list.size());
  for (const auto& candidate : list) {
    names.push_back(candidate.name);
  }
  return names;
}

SelectionRequest Request(DecoderSettings settings = {}) {
  SelectionRequest request;
  request.stream = Video();
  request.settings = std::move(settings);
  return request;
}

DecoderSettings Hardware(HardwarePreference preference) {
  DecoderSettings settings;
  settings.prefer_hardware = preference;
  return settings;
}

DecoderSettings Preferring(std::vector<std::string> names) {
  DecoderSettings settings;
  settings.preferred_decoders = std::move(names);
  return settings;
}

DecoderSettings Excluding(std::vector<std::string> names) {
  DecoderSettings settings;
  settings.blocklist_extra_decoders = std::move(names);
  return settings;
}

DecoderSettings Ignoring(std::vector<std::string> ids) {
  DecoderSettings settings;
  settings.blocklist_ignored_entries = std::move(ids);
  return settings;
}

DeviceProfile Driver(std::string version) {
  DeviceProfile device;
  device.driver_version = std::move(version);
  return device;
}

constexpr BlocklistEntry HardwareEntry() {
  BlocklistEntry entry;
  entry.id = "hardware-a-old-driver";
  entry.decoder = "hardware.a";
  entry.codec = "h264";
  entry.driver_min = "1.0";
  entry.driver_max = "2.5";
  entry.reason = "Corrupt output";
  entry.evidence = "https://example.org/1";
  entry.since = "0.1.0";
  return entry;
}

constexpr BlocklistEntry PlatformEntry() {
  BlocklistEntry entry;
  entry.id = "platform-a-android";
  entry.decoder = "platform.a";
  entry.port = "android";
  entry.os_min = "12";
  entry.os_max = "13";
  entry.device_model = "Model X";
  entry.reason = "Hangs";
  entry.evidence = "https://example.org/2";
  entry.since = "0.1.0";
  return entry;
}

constexpr std::array kBlocklist = {HardwareEntry(), PlatformEntry()};

constexpr FeatureBlocklistEntry RefreshEntry() {
  FeatureBlocklistEntry entry;
  entry.feature = BlocklistedFeature::kDisplayRefreshRateMatching;
  entry.match.id = "refresh-old-driver";
  entry.match.port = "desktop";
  entry.match.os_min = "12";
  entry.match.os_max = "13";
  entry.match.device_model = "Model X";
  entry.match.gpu_vendor = "acme";
  entry.match.gpu_device = "1234";
  entry.match.driver_min = "1.0";
  entry.match.driver_max = "2.5";
  return entry;
}

constexpr std::array kFeatureEntries = {RefreshEntry()};

DeviceProfile RefreshDevice() {
  DeviceProfile device;
  device.port = "desktop";
  device.os_version = "12";
  device.device_model = "Model X";
  device.gpu_vendor = "acme";
  device.gpu_device = "1234";
  device.driver_version = "1.0";
  return device;
}

using Names_t = std::vector<std::string>;

TEST(DecoderSelectionTest, OrdersHardwareThenPlatformThenBundled) {
  const auto selected = SelectDecoderCandidates(Pool(), Request());
  EXPECT_EQ(Names(selected), (Names_t{"hardware.a", "hardware.b", "platform.a",
                                      "bundled.a", "bundled.b"}));
}

TEST(DecoderSelectionTest, DropsCandidatesThatDoNotSupportTheStream) {
  auto pool = Pool();
  pool[0].codecs = {CodecId::kAv1};
  pool[1].max_width = 1280;
  pool[2].max_height = 720;
  auto request = Request();
  const auto selected = SelectDecoderCandidates(pool, request);
  EXPECT_EQ(Names(selected), (Names_t{"hardware.b", "bundled.b"}));
  request.stream = Video(CodecId::kAv1, 1280, 720);
  EXPECT_EQ(SelectDecoderCandidates(pool, request).size(), 5U);
  request.stream = Video(CodecId::kHevc);
  EXPECT_TRUE(SelectDecoderCandidates(pool, request).empty());
}

TEST(DecoderSelectionTest, PreferHardwareNeverKeepsSoftwareOnly) {
  const auto selected = SelectDecoderCandidates(
      Pool(), Request(Hardware(HardwarePreference::kNever)));
  EXPECT_EQ(Names(selected), (Names_t{"platform.a", "bundled.a", "bundled.b"}));
}

TEST(DecoderSelectionTest, PreferHardwareAlwaysKeepsHardwareOnly) {
  const auto selected = SelectDecoderCandidates(
      Pool(), Request(Hardware(HardwarePreference::kAlways)));
  EXPECT_EQ(Names(selected), (Names_t{"hardware.a", "hardware.b"}));
}

TEST(DecoderSelectionTest, PreferHardwareAlwaysLeavesAudioDecodersAlone) {
  auto request = Request(Hardware(HardwarePreference::kAlways));
  request.stream.info.codec = CodecId::kAac;
  request.stream.info.format =
      AudioInfo{.sample_rate = 48000, .channel_count = 2};
  auto pool = Pool();
  for (DecoderCandidate& candidate : pool) {
    candidate.codecs = {CodecId::kAac};
  }
  EXPECT_EQ(Names(SelectDecoderCandidates(pool, request)),
            (Names_t{"hardware.a", "hardware.b", "platform.a", "bundled.a",
                     "bundled.b"}));
}

TEST(DecoderSelectionTest, RequiredSecureDecoderSurvivesPreferHardware) {
  const std::vector<DecoderCandidate> pool = {
      Candidate("secure.software", DecoderKind::kPlatformSoftware, true),
      Candidate("secure.hardware", DecoderKind::kHardware, true),
      Candidate("clear.software", DecoderKind::kBundledSoftware)};
  for (const auto preference :
       {HardwarePreference::kNever, HardwarePreference::kAlways}) {
    auto request = Request(Hardware(preference));
    request.require_secure = true;
    EXPECT_EQ(Names(SelectDecoderCandidates(pool, request)),
              (Names_t{"secure.hardware", "secure.software"}));
  }
}

TEST(DecoderSelectionTest, SecureStreamNeverGetsNonSecureCandidate) {
  const std::vector<DecoderCandidate> pool = {
      Candidate("clear.hardware", DecoderKind::kHardware),
      Candidate("clear.software", DecoderKind::kBundledSoftware)};
  auto request = Request();
  request.require_secure = true;
  EXPECT_TRUE(SelectDecoderCandidates(pool, request).empty());
}

TEST(DecoderSelectionTest, BlocklistRemovesMatchingDecoders) {
  auto request = Request();
  request.blocklist = kBlocklist;
  request.device.driver_version = "2.0";
  EXPECT_EQ(Names(SelectDecoderCandidates(Pool(), request)),
            (Names_t{"hardware.b", "platform.a", "bundled.a", "bundled.b"}));
  request.device.driver_version = "2.6";
  EXPECT_EQ(SelectDecoderCandidates(Pool(), request).size(), 5U);
  request.device = Driver("9");
  request.device.port = "android";
  request.device.os_version = "12.1";
  request.device.device_model = "Model X";
  EXPECT_EQ(Names(SelectDecoderCandidates(Pool(), request)),
            (Names_t{"hardware.a", "hardware.b", "bundled.a", "bundled.b"}));
}

TEST(DecoderSelectionTest, IgnoredEntriesAreNotApplied) {
  auto request = Request(Ignoring({"hardware-a-old-driver"}));
  request.blocklist = kBlocklist;
  request.device.driver_version = "2.0";
  EXPECT_EQ(SelectDecoderCandidates(Pool(), request).size(), 5U);
}

TEST(DecoderSelectionTest, ExtraDecodersExcludeByNameAndCodec) {
  auto request =
      Request(Excluding({"bundled.a", "hardware.b:h264", "platform.a:av1"}));
  EXPECT_EQ(Names(SelectDecoderCandidates(Pool(), request)),
            (Names_t{"hardware.a", "platform.a", "bundled.b"}));
}

TEST(DecoderSelectionTest, PreferredDecodersReorderTheFilteredList) {
  auto request = Request(Preferring({"bundled.b", "platform.a"}));
  EXPECT_EQ(Names(SelectDecoderCandidates(Pool(), request)),
            (Names_t{"bundled.b", "platform.a", "hardware.a", "hardware.b",
                     "bundled.a"}));
}

TEST(DecoderSelectionTest, PreferredDecodersCannotRestoreBlockedOnes) {
  auto settings = Preferring({"hardware.a", "bundled.a"});
  settings.blocklist_extra_decoders = {"hardware.a"};
  const auto request = Request(settings);
  EXPECT_EQ(Names(SelectDecoderCandidates(Pool(), request)),
            (Names_t{"bundled.a", "hardware.b", "platform.a", "bundled.b"}));
}

TEST(DecoderSelectionTest, UnknownPreferredNamesAreIgnored) {
  auto request = Request(Preferring({"missing"}));
  EXPECT_EQ(SelectDecoderCandidates(Pool(), request).size(), 5U);
}

TEST(BlocklistTest, MatchesVersionRangesInclusively) {
  const DeviceProfile device = Driver("1.0.0");
  EXPECT_NE(
      FindBlocklistEntry(kBlocklist, "hardware.a", CodecId::kH264, device, {}),
      nullptr);
  const DeviceProfile edge = Driver("2.5");
  EXPECT_NE(
      FindBlocklistEntry(kBlocklist, "hardware.a", CodecId::kH264, edge, {}),
      nullptr);
  const DeviceProfile above = Driver("2.5.1");
  EXPECT_EQ(
      FindBlocklistEntry(kBlocklist, "hardware.a", CodecId::kH264, above, {}),
      nullptr);
}

TEST(BlocklistTest, CodecAndDecoderMustMatch) {
  const DeviceProfile device = Driver("2.0");
  EXPECT_EQ(
      FindBlocklistEntry(kBlocklist, "hardware.a", CodecId::kAv1, device, {}),
      nullptr);
  EXPECT_EQ(
      FindBlocklistEntry(kBlocklist, "hardware.b", CodecId::kH264, device, {}),
      nullptr);
}

TEST(BlocklistTest, UnknownOrMalformedDeviceValuesDoNotMatchConstraints) {
  EXPECT_EQ(
      FindBlocklistEntry(kBlocklist, "hardware.a", CodecId::kH264, {}, {}),
      nullptr);
  const DeviceProfile malformed = Driver("two");
  EXPECT_EQ(FindBlocklistEntry(kBlocklist, "hardware.a", CodecId::kH264,
                               malformed, {}),
            nullptr);
  DeviceProfile other_model;
  other_model.port = "android";
  other_model.os_version = "12";
  other_model.device_model = "Model Y";
  EXPECT_EQ(FindBlocklistEntry(kBlocklist, "platform.a", CodecId::kH264,
                               other_model, {}),
            nullptr);
}

TEST(BlocklistTest, ReturnsTheMatchingEntry) {
  const DeviceProfile device = Driver("2.0");
  const auto* entry =
      FindBlocklistEntry(kBlocklist, "hardware.a", CodecId::kH264, device, {});
  ASSERT_NE(entry, nullptr);
  EXPECT_EQ(entry->id, "hardware-a-old-driver");
  EXPECT_EQ(entry->reason, "Corrupt output");
}

TEST(FeatureBlocklistTest, MatchesDeviceAndInclusiveVersionBounds) {
  auto device = RefreshDevice();
  const auto feature = BlocklistedFeature::kDisplayRefreshRateMatching;
  EXPECT_EQ(FindFeatureBlocklistEntry(kFeatureEntries, feature, device, {}),
            kFeatureEntries.data());
  device.os_version = "13.0";
  device.driver_version = "2.5.0";
  EXPECT_NE(FindFeatureBlocklistEntry(kFeatureEntries, feature, device, {}),
            nullptr);
  device.driver_version = "2.5.1";
  EXPECT_EQ(FindFeatureBlocklistEntry(kFeatureEntries, feature, device, {}),
            nullptr);
  device.driver_version = "0.9";
  EXPECT_EQ(FindFeatureBlocklistEntry(kFeatureEntries, feature, device, {}),
            nullptr);
  device.driver_version = "1.0";
  device.os_version = "11.9";
  EXPECT_EQ(FindFeatureBlocklistEntry(kFeatureEntries, feature, device, {}),
            nullptr);
  device.os_version = "13.1";
  EXPECT_EQ(FindFeatureBlocklistEntry(kFeatureEntries, feature, device, {}),
            nullptr);
}

TEST(FeatureBlocklistTest, RequiresKnownMatchingDeviceFields) {
  const auto feature = BlocklistedFeature::kDisplayRefreshRateMatching;
  auto device = RefreshDevice();
  for (auto field :
       {&DeviceProfile::port, &DeviceProfile::device_model,
        &DeviceProfile::gpu_vendor, &DeviceProfile::gpu_device,
        &DeviceProfile::os_version, &DeviceProfile::driver_version}) {
    auto other = device;
    other.*field = "";
    EXPECT_EQ(FindFeatureBlocklistEntry(kFeatureEntries, feature, other, {}),
              nullptr);
    other.*field = "wrong";
    EXPECT_EQ(FindFeatureBlocklistEntry(kFeatureEntries, feature, other, {}),
              nullptr);
  }
  device.driver_version = "18446744073709551616";
  EXPECT_EQ(FindFeatureBlocklistEntry(kFeatureEntries, feature, device, {}),
            nullptr);
  EXPECT_EQ(FindFeatureBlocklistEntry(kFeatureEntries,
                                      static_cast<BlocklistedFeature>(100),
                                      RefreshDevice(), {}),
            nullptr);
}

TEST(FeatureBlocklistTest, UnspecifiedDeviceFieldsMatchAnyDevice) {
  FeatureBlocklistEntry entry;
  entry.feature = BlocklistedFeature::kDisplayRefreshRateMatching;
  entry.match.id = "all-devices";
  const std::array entries = {entry};
  EXPECT_EQ(FindFeatureBlocklistEntry(entries, entry.feature, {}, {}),
            entries.data());
}

TEST(FeatureBlocklistTest, GeneratedTableOverloadUsesSameMatchingRules) {
  const auto feature = BlocklistedFeature::kDisplayRefreshRateMatching;
  const auto device = RefreshDevice();
  const std::vector<std::string> ignored = {"refresh-old-driver"};
  EXPECT_EQ(
      FindFeatureBlocklistEntry(feature, device, ignored),
      FindFeatureBlocklistEntry(kFeatureBlocklist, feature, device, ignored));
}

TEST(FeatureBlocklistTest, IgnoredEntriesSkipOnlyThoseIds) {
  auto second = RefreshEntry();
  second.match.id = "other-refresh-entry";
  const std::array entries = {RefreshEntry(), second};
  const auto feature = BlocklistedFeature::kDisplayRefreshRateMatching;
  const std::vector<std::string> ignored = {"refresh-old-driver"};
  EXPECT_EQ(
      FindFeatureBlocklistEntry(entries, feature, RefreshDevice(), ignored),
      &entries[1]);
  const std::vector<std::string> all_ignored = {"refresh-old-driver",
                                                "other-refresh-entry"};
  EXPECT_EQ(
      FindFeatureBlocklistEntry(entries, feature, RefreshDevice(), all_ignored),
      nullptr);
}

TEST(FeatureBlocklistTest, FeatureEntriesCannotBlockDecoders) {
  const std::array entries = {RefreshEntry().match};
  EXPECT_EQ(
      FindBlocklistEntry(entries, "", CodecId::kH264, RefreshDevice(), {}),
      nullptr);
  EXPECT_EQ(FindBlocklistEntry(entries, "hardware.a", CodecId::kH264,
                               RefreshDevice(), {}),
            nullptr);
}

}
}
