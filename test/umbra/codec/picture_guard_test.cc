#include "umbra/codec/picture_guard.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "fixtures.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/interface/stream_info.h"
#include "test_util.h"
#include "umbra/codec/av1.h"
#include "umbra/codec/avc.h"
#include "umbra/codec/hevc.h"
#include "umbra/codec/nal_unit.h"
#include "umbra/codec/reader_util.h"
#include "umbra/codec/video_geometry.h"

namespace umbra::codec {
namespace {

using penumbra::CodecId;
using test_data::BitWriter;
using test_data::FromHex;
using test_data::WithEmulationPrevention;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

using ByteVector = std::vector<std::uint8_t>;

constexpr PictureLimit kLimit{.max_pixels = 35651584, .max_dimension = 16888};
constexpr std::uint32_t kHugeMacroblocksMinus1 = 1014;

struct H264Spec {
  std::uint8_t profile = 66;
  std::uint32_t sps_id = 0;
  std::uint32_t width_mbs_minus1 = 44;
  std::uint32_t height_units_minus1 = 35;
  bool frame_mbs_only = true;
  bool scaling_lists = false;
  std::uint32_t poc_type = 0;
};

void PutScalingLists(BitWriter& bits) {
  for (int list = 0; list < 8; ++list) {
    const bool present = list == 0 || list == 6;
    bits.Flag(present);
    const int size = list == 0 ? 16 : 64;
    for (int i = 0; present && i < size; ++i) {
      bits.Se(i % 2 == 0 ? 1 : -1);
    }
  }
}

void PutChromaInfo(BitWriter& bits, bool scaling_lists) {
  bits.Ue(1).Ue(0).Ue(0).Flag(false).Flag(scaling_lists);
  if (scaling_lists) {
    PutScalingLists(bits);
  }
}

void PutPictureOrderCount(BitWriter& bits, std::uint32_t type) {
  bits.Ue(type);
  if (type == 0) {
    bits.Ue(0);
  } else if (type == 1) {
    bits.Flag(false).Se(-3).Se(2).Ue(2).Se(1).Se(-1);
  }
}

ByteVector H264SpsRbsp(const H264Spec& spec) {
  BitWriter bits;
  bits.Put(spec.profile, 8).Put(0xc0, 8).Put(30, 8).Ue(spec.sps_id);
  if (H264ProfileHasChromaInfo(spec.profile)) {
    PutChromaInfo(bits, spec.scaling_lists);
  }
  bits.Ue(0);
  PutPictureOrderCount(bits, spec.poc_type);
  bits.Ue(4).Flag(false);
  bits.Ue(spec.width_mbs_minus1).Ue(spec.height_units_minus1);
  bits.Flag(spec.frame_mbs_only);
  if (!spec.frame_mbs_only) {
    bits.Flag(false);
  }
  bits.Flag(true).Flag(false).Flag(false);
  return bits.Rbsp();
}

ByteVector WithHeader(std::initializer_list<std::uint8_t> header,
                      const ByteVector& rbsp) {
  ByteVector nal(header);
  const ByteVector payload = WithEmulationPrevention(rbsp);
  nal.insert(nal.end(), payload.begin(), payload.end());
  return nal;
}

ByteVector H264Sps(const H264Spec& spec) {
  return WithHeader({0x67}, H264SpsRbsp(spec));
}

ByteVector HugeH264Sps() {
  return H264Sps({.width_mbs_minus1 = kHugeMacroblocksMinus1,
                  .height_units_minus1 = kHugeMacroblocksMinus1});
}

struct HevcSpec {
  std::uint32_t width = 1920;
  std::uint32_t height = 1088;
  int sub_layers_minus1 = 0;
  std::uint8_t layer = 0;
};

ByteVector HevcSps(const HevcSpec& spec) {
  BitWriter bits;
  bits.Put(0, 4).Put(spec.sub_layers_minus1, 3).Flag(true);
  bits.Put(0, 2).Flag(false).Put(1, 5).Put(0x60000000U, 32);
  bits.Put(0x900000000000ULL, 48).Put(93, 8);
  for (int i = 0; i < spec.sub_layers_minus1; ++i) {
    bits.Flag(true).Flag(true);
  }
  if (spec.sub_layers_minus1 > 0) {
    for (int i = spec.sub_layers_minus1; i < 8; ++i) {
      bits.Put(0, 2);
    }
  }
  for (int i = 0; i < spec.sub_layers_minus1; ++i) {
    bits.Put(0, 44).Put(0, 44).Put(90, 8);
  }
  bits.Ue(0).Ue(1).Ue(spec.width).Ue(spec.height).Flag(false);
  const auto first = static_cast<std::uint8_t>(0x42U | (spec.layer >> 5U));
  const auto second = static_cast<std::uint8_t>((spec.layer << 3U) | 1U);
  return WithHeader({first, second}, bits.Rbsp());
}

ByteVector AnnexB(std::initializer_list<ByteVector> units) {
  ByteVector output;
  for (const ByteVector& unit : units) {
    output.insert(output.end(), {0, 0, 0, 1});
    output.insert(output.end(), unit.begin(), unit.end());
  }
  return output;
}

ByteVector LengthPrefixed(std::initializer_list<ByteVector> units,
                          std::size_t length_size) {
  ByteVector output;
  for (const ByteVector& unit : units) {
    for (std::size_t i = length_size; i > 0; --i) {
      output.push_back(static_cast<std::uint8_t>(unit.size() >> (8 * (i - 1))));
    }
    output.insert(output.end(), unit.begin(), unit.end());
  }
  return output;
}

ByteVector AvcC(std::initializer_list<ByteVector> sps,
                std::initializer_list<ByteVector> pps,
                std::uint8_t length_size = 4) {
  ByteVector record{1,
                    66,
                    0xc0,
                    30,
                    static_cast<std::uint8_t>(0xfcU | (length_size - 1U)),
                    static_cast<std::uint8_t>(0xe0U | sps.size())};
  const ByteVector first = LengthPrefixed(sps, 2);
  record.insert(record.end(), first.begin(), first.end());
  record.push_back(static_cast<std::uint8_t>(pps.size()));
  const ByteVector second = LengthPrefixed(pps, 2);
  record.insert(record.end(), second.begin(), second.end());
  return record;
}

ByteVector Av1StillSequenceHeader(std::uint32_t width, std::uint32_t height) {
  BitWriter bits;
  bits.Put(0, 3).Flag(true).Flag(true).Put(0, 5);
  bits.Put(15, 4).Put(15, 4).Put(width - 1, 16).Put(height - 1, 16);
  bits.Put(0, 6);
  bits.Flag(false).Flag(false).Flag(false).Flag(false).Put(0, 2).Flag(false);
  bits.Flag(false);
  const ByteVector payload = bits.Rbsp();
  ByteVector obu{0x0a, static_cast<std::uint8_t>(payload.size())};
  obu.insert(obu.end(), payload.begin(), payload.end());
  return obu;
}

ByteVector Joined(std::initializer_list<ByteVector> parts) {
  ByteVector output;
  for (const ByteVector& part : parts) {
    output.insert(output.end(), part.begin(), part.end());
  }
  return output;
}

const ByteVector kPps = {0x68, 0xce, 0x38, 0x80};
const ByteVector kSlice = {0x65, 0x88, 0x84, 0xa2, 0x72, 0x78};

void ExpectRefused(const absl::Status& status, absl::StatusCode code,
                   std::string_view catalogue) {
  EXPECT_EQ(status.code(), code) << status;
  EXPECT_THAT(status.message(), HasSubstr(catalogue));
}

TEST(PictureGuardTest, ReadsTheCodedSizeOfAnH264Sps) {
  const auto size = H264SpsCodedPictureSize(H264Sps({}));
  ASSERT_TRUE(size.ok()) << size.status();
  EXPECT_EQ(size->width, 720);
  EXPECT_EQ(size->height, 576);
  const auto interlaced = H264SpsCodedPictureSize(
      H264Sps({.height_units_minus1 = 17, .frame_mbs_only = false}));
  ASSERT_TRUE(interlaced.ok()) << interlaced.status();
  EXPECT_EQ(interlaced->height, 576);
}

TEST(PictureGuardTest, ReadsPastScalingListsAndEveryPictureOrderCountType) {
  for (const std::uint32_t poc_type : {0U, 1U, 2U}) {
    for (const std::uint8_t profile : {66, 100, 110, 122, 244}) {
      SCOPED_TRACE(testing::Message()
                   << "profile " << int{profile} << " poc " << poc_type);
      const auto size = H264SpsCodedPictureSize(H264Sps(
          {.profile = profile, .scaling_lists = true, .poc_type = poc_type}));
      ASSERT_TRUE(size.ok()) << size.status();
      EXPECT_EQ(size->width, 720);
      EXPECT_EQ(size->height, 576);
    }
  }
}

TEST(PictureGuardTest, AgreesWithTheFullH264Parser) {
  for (const std::string_view record :
       {test_data::kAvcC1080, test_data::kAvcC1078}) {
    const auto config = ParseAvcC(FromHex(record));
    ASSERT_TRUE(config.ok()) << config.status();
    const auto full = ParseH264Sps(config->sps.front());
    const auto size = H264SpsCodedPictureSize(config->sps.front());
    ASSERT_TRUE(full.ok() && size.ok());
    EXPECT_EQ(size->width, full->coded_width);
    EXPECT_EQ(size->height, full->coded_height);
  }
}

TEST(PictureGuardTest, ReportsAnH264SizeTooLargeForAnyLevel) {
  const auto huge = H264SpsCodedPictureSize(HugeH264Sps());
  ASSERT_TRUE(huge.ok()) << huge.status();
  EXPECT_EQ(huge->width, 16240);
  EXPECT_EQ(huge->height, 16240);
  const auto larger =
      H264SpsCodedPictureSize(H264Sps({.width_mbs_minus1 = 0x15554,
                                       .height_units_minus1 = 0x15554,
                                       .frame_mbs_only = false}));
  ASSERT_TRUE(larger.ok()) << larger.status();
  EXPECT_EQ(larger->width, std::int64_t{0x15555} * 16);
  EXPECT_EQ(larger->height, std::int64_t{0x15555} * 32);
  EXPECT_FALSE(WithinPictureLimit(*larger, kLimit));
  EXPECT_EQ(
      H264SpsCodedPictureSize(H264Sps({.width_mbs_minus1 = 0xfffffffeU,
                                       .height_units_minus1 = 0xfffffffeU}))
          .status()
          .code(),
      absl::StatusCode::kDataLoss);
}

TEST(PictureGuardTest, RefusesAnH264ProfileWhoseLayoutIsDisputed) {
  for (const std::uint8_t profile : {134, 135, 139, 144}) {
    SCOPED_TRACE(int{profile});
    ExpectRefused(
        H264SpsCodedPictureSize(H264Sps({.profile = profile})).status(),
        absl::StatusCode::kUnimplemented, "LUX-4001");
  }
}

TEST(PictureGuardTest, RefusesAnH264SpsIdThatFfmpegReadsAsAnother) {
  EXPECT_TRUE(H264SpsCodedPictureSize(H264Sps({.sps_id = 31})).ok());
  for (const std::uint32_t id : {32U, 33U, 34U, 35U}) {
    SCOPED_TRACE(id);
    ExpectRefused(H264SpsCodedPictureSize(H264Sps({.sps_id = id})).status(),
                  absl::StatusCode::kDataLoss, "LUX-3001");
  }
}

TEST(PictureGuardTest, RefusesAnH264SpsEscapedBeforeItsSize) {
  ByteVector rbsp = H264SpsRbsp({});
  rbsp[1] = 0;
  rbsp[2] = 0;
  ASSERT_TRUE(H264SpsCodedPictureSize(WithHeader({0x67}, rbsp)).ok());
  ByteVector escaped{0x67};
  escaped.insert(escaped.end(), rbsp.begin(), rbsp.begin() + 3);
  escaped.push_back(3);
  escaped.insert(escaped.end(), rbsp.begin() + 3, rbsp.end());
  ExpectRefused(H264SpsCodedPictureSize(escaped).status(),
                absl::StatusCode::kDataLoss, "LUX-3001");
}

TEST(PictureGuardTest, AcceptsAnH264SpsEscapedAfterItsSize) {
  ByteVector rbsp = H264SpsRbsp({});
  rbsp.insert(rbsp.end() - 1, {0, 0, 1});
  const ByteVector sps = WithHeader({0x67}, rbsp);
  ASSERT_GT(sps.size(), rbsp.size() + 1);
  const auto size = H264SpsCodedPictureSize(sps);
  ASSERT_TRUE(size.ok()) << size.status();
  EXPECT_EQ(size->width, 720);
}

TEST(PictureGuardTest, RefusesATruncatedOrMistypedH264Sps) {
  const ByteVector sps = H264Sps({});
  for (std::size_t size = 0; size + 2 < sps.size(); ++size) {
    EXPECT_EQ(H264SpsCodedPictureSize(Bytes(sps).first(size)).status().code(),
              absl::StatusCode::kDataLoss)
        << size;
  }
  EXPECT_FALSE(H264SpsCodedPictureSize(kPps).ok());
}

TEST(PictureGuardTest, RefusesAnH264ScalingDeltaOutOfRange) {
  BitWriter bits;
  bits.Put(100, 8).Put(0, 8).Put(30, 8).Ue(0);
  bits.Ue(1).Ue(0).Ue(0).Flag(false).Flag(true).Flag(true).Se(40000);
  ByteVector rbsp = bits.Rbsp();
  const ByteVector rest = H264SpsRbsp({});
  rbsp.insert(rbsp.end(), rest.begin(), rest.end());
  EXPECT_EQ(H264SpsCodedPictureSize(WithHeader({0x67}, rbsp)).status().code(),
            absl::StatusCode::kDataLoss);
}

TEST(PictureGuardTest, ReadsTheCodedSizeOfAnHevcSps) {
  const auto size = HevcSpsCodedPictureSize(HevcSps({}));
  ASSERT_TRUE(size.ok()) << size.status();
  EXPECT_EQ(size->width, 1920);
  EXPECT_EQ(size->height, 1088);
  const auto layered = HevcSpsCodedPictureSize(
      HevcSps({.width = 3840, .height = 2160, .sub_layers_minus1 = 3}));
  ASSERT_TRUE(layered.ok()) << layered.status();
  EXPECT_EQ(layered->width, 3840);
  EXPECT_EQ(layered->height, 2160);
  const auto huge =
      HevcSpsCodedPictureSize(HevcSps({.width = 16248, .height = 16248}));
  ASSERT_TRUE(huge.ok()) << huge.status();
  EXPECT_FALSE(WithinPictureLimit(*huge, kLimit));
}

TEST(PictureGuardTest, AgreesWithTheFullHevcParser) {
  for (const std::string_view record :
       {test_data::kHvcC1080Main, test_data::kHvcC1080Main10}) {
    const auto config = ParseHvcC(FromHex(record));
    ASSERT_TRUE(config.ok()) << config.status();
    for (const HevcNalArray& array : config->arrays) {
      if (array.nal_unit_type != kHevcSpsNalType) {
        continue;
      }
      const auto full = ParseHevcSps(array.units.front());
      const auto size = HevcSpsCodedPictureSize(array.units.front());
      ASSERT_TRUE(full.ok() && size.ok());
      EXPECT_EQ(size->width, full->coded_width);
      EXPECT_EQ(size->height, full->coded_height);
    }
  }
}

TEST(PictureGuardTest, RefusesAnEmptyOrTruncatedHevcSps) {
  EXPECT_EQ(HevcSpsCodedPictureSize(HevcSps({.width = 0})).status().code(),
            absl::StatusCode::kDataLoss);
  const ByteVector sps = HevcSps({});
  for (std::size_t size = 0; size + 2 < sps.size(); ++size) {
    EXPECT_EQ(HevcSpsCodedPictureSize(Bytes(sps).first(size)).status().code(),
              absl::StatusCode::kDataLoss)
        << size;
  }
}

TEST(PictureGuardTest, AppliesThePixelAndTheDimensionRule) {
  EXPECT_TRUE(WithinPictureLimit({.width = 8192, .height = 4352}, kLimit));
  EXPECT_TRUE(WithinPictureLimit({.width = 16888, .height = 2111}, kLimit));
  EXPECT_FALSE(WithinPictureLimit({.width = 8192, .height = 4353}, kLimit));
  EXPECT_FALSE(WithinPictureLimit({.width = 16889, .height = 16}, kLimit));
  EXPECT_FALSE(WithinPictureLimit({.width = 16, .height = 16889}, kLimit));
  EXPECT_FALSE(WithinPictureLimit({.width = 0, .height = 16}, kLimit));
  EXPECT_FALSE(WithinPictureLimit({.width = 16, .height = -1}, kLimit));
}

TEST(PictureGuardTest, RewritesEveryFramingAsAnnexB) {
  const ByteVector sps = H264Sps({});
  const ByteVector expected = AnnexB({sps, kPps, kSlice});
  const auto annex_b = GuardNalUnits(CodecId::kH264, expected, 0, kLimit);
  ASSERT_TRUE(annex_b.ok()) << annex_b.status();
  EXPECT_THAT(*annex_b, ElementsAreArray(expected));
  ByteVector short_codes;
  for (const ByteVector& unit : {sps, kPps, kSlice}) {
    short_codes.insert(short_codes.end(), {0, 0, 1});
    short_codes.insert(short_codes.end(), unit.begin(), unit.end());
  }
  const auto normalised = GuardNalUnits(CodecId::kH264, short_codes, 0, kLimit);
  ASSERT_TRUE(normalised.ok()) << normalised.status();
  EXPECT_THAT(*normalised, ElementsAreArray(expected));
  for (const std::size_t length_size : {1U, 2U, 4U}) {
    SCOPED_TRACE(length_size);
    const auto converted = GuardNalUnits(
        CodecId::kH264, LengthPrefixed({sps, kPps, kSlice}, length_size),
        length_size, kLimit);
    ASSERT_TRUE(converted.ok()) << converted.status();
    EXPECT_THAT(*converted, ElementsAreArray(expected));
  }
}

TEST(PictureGuardTest, IsIdempotent) {
  const ByteVector input = LengthPrefixed(
      {HevcSps({}), HevcSps({.layer = 1}), {0x26, 0x01, 0xaf}}, 4);
  const auto first = GuardNalUnits(CodecId::kHevc, input, 4, kLimit);
  ASSERT_TRUE(first.ok()) << first.status();
  const auto second = GuardNalUnits(CodecId::kHevc, *first, 0, kLimit);
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_THAT(*second, ElementsAreArray(*first));
}

TEST(PictureGuardTest, DropsTheZeroBytesThatTrailAUnit) {
  ByteVector padded_pps = kPps;
  padded_pps.insert(padded_pps.end(), {0x00, 0x00, 0x00});
  const ByteVector input =
      LengthPrefixed({padded_pps, {0x00, 0x00}, kSlice}, 4);
  const auto guarded = GuardNalUnits(CodecId::kH264, input, 4, kLimit);
  ASSERT_TRUE(guarded.ok()) << guarded.status();
  EXPECT_THAT(*guarded, ElementsAreArray(AnnexB({kPps, kSlice})));
  const auto again = GuardNalUnits(CodecId::kH264, *guarded, 0, kLimit);
  ASSERT_TRUE(again.ok()) << again.status();
  EXPECT_THAT(*again, ElementsAreArray(*guarded));
}

TEST(PictureGuardTest, RefusesAnOversizedSpsInAnyFraming) {
  const ByteVector huge = HugeH264Sps();
  ExpectRefused(
      GuardNalUnits(CodecId::kH264, AnnexB({huge, kPps}), 0, kLimit).status(),
      absl::StatusCode::kUnimplemented, "LUX-4001");
  ExpectRefused(
      GuardNalUnits(CodecId::kH264, LengthPrefixed({kPps, huge}, 2), 2, kLimit)
          .status(),
      absl::StatusCode::kUnimplemented, "LUX-4001");
  const ByteVector hevc = HevcSps({.width = 16248, .height = 16248});
  const absl::Status refused =
      GuardNalUnits(CodecId::kHevc, AnnexB({hevc}), 0, kLimit).status();
  ExpectRefused(refused, absl::StatusCode::kUnimplemented, "LUX-4001");
  EXPECT_THAT(refused.message(), HasSubstr("16248 by 16248"));
  EXPECT_THAT(refused.message(), HasSubstr("35651584"));
  EXPECT_THAT(refused.message(), HasSubstr("16888"));
}

TEST(PictureGuardTest, AcceptsAPictureExactlyAtTheLimit) {
  const ByteVector sps = H264Sps({});
  constexpr std::int64_t kPixels = std::int64_t{720} * 576;
  const PictureLimit exact{.max_pixels = kPixels, .max_dimension = 720};
  EXPECT_TRUE(GuardNalUnits(CodecId::kH264, AnnexB({sps}), 0, exact).ok());
  const PictureLimit fewer{.max_pixels = kPixels - 1, .max_dimension = 720};
  EXPECT_FALSE(GuardNalUnits(CodecId::kH264, AnnexB({sps}), 0, fewer).ok());
  const PictureLimit narrower{.max_pixels = kPixels, .max_dimension = 719};
  EXPECT_FALSE(GuardNalUnits(CodecId::kH264, AnnexB({sps}), 0, narrower).ok());
}

TEST(PictureGuardTest, SplitsAUnitAtEveryStartCodeItHolds) {
  const ByteVector sei{0x06, 0x05, 0x10};
  const ByteVector sps = H264Sps({});
  ByteVector holding = sei;
  for (const ByteVector& hidden : {AnnexB({sps}), ByteVector{0, 0, 1}, kPps}) {
    holding.insert(holding.end(), hidden.begin(), hidden.end());
  }
  const ByteVector expected = AnnexB({sei, sps, kPps, kSlice});
  const auto guarded = GuardNalUnits(
      CodecId::kH264, LengthPrefixed({holding, kSlice}, 4), 4, kLimit);
  ASSERT_TRUE(guarded.ok()) << guarded.status();
  EXPECT_THAT(*guarded, ElementsAreArray(expected));
  ByteVector leading{0, 0, 1};
  leading.insert(leading.end(), kPps.begin(), kPps.end());
  const auto led =
      GuardNalUnits(CodecId::kH264, LengthPrefixed({leading}, 2), 2, kLimit);
  ASSERT_TRUE(led.ok()) << led.status();
  EXPECT_THAT(*led, ElementsAreArray(AnnexB({kPps})));
}

TEST(PictureGuardTest, InspectsWhatAStartCodeHidesInsideAUnit) {
  ByteVector sei{0x06, 0x05, 0x10};
  const ByteVector hidden = AnnexB({HugeH264Sps()});
  sei.insert(sei.end(), hidden.begin(), hidden.end());
  ExpectRefused(
      GuardNalUnits(CodecId::kH264, LengthPrefixed({sei, kSlice}, 4), 4, kLimit)
          .status(),
      absl::StatusCode::kUnimplemented, "LUX-4001");
  ByteVector hevc_sei{0x4e, 0x01, 0x05, 0x10};
  const ByteVector hidden_hevc =
      AnnexB({HevcSps({.width = 16240, .height = 16240})});
  hevc_sei.insert(hevc_sei.end(), hidden_hevc.begin(), hidden_hevc.end());
  ExpectRefused(
      GuardNalUnits(CodecId::kHevc, LengthPrefixed({hevc_sei}, 4), 4, kLimit)
          .status(),
      absl::StatusCode::kUnimplemented, "LUX-4001");
}

TEST(PictureGuardTest, RefusesAUnitThatHoldsTheBytesThatCutItShort) {
  const ByteVector truncating{0x65, 0x88, 0x00, 0x00, 0x02, 0x40};
  ExpectRefused(
      GuardNalUnits(CodecId::kH264, AnnexB({truncating}), 0, kLimit).status(),
      absl::StatusCode::kDataLoss, "LUX-3001");
  ExpectRefused(
      GuardNalUnits(CodecId::kH264, LengthPrefixed({truncating}, 4), 4, kLimit)
          .status(),
      absl::StatusCode::kDataLoss, "LUX-3001");
}

TEST(PictureGuardTest, RefusesLengthFieldsThatDoNotFitTheSample) {
  ByteVector sample = LengthPrefixed({kSlice}, 4);
  sample.pop_back();
  ExpectRefused(GuardNalUnits(CodecId::kH264, sample, 4, kLimit).status(),
                absl::StatusCode::kDataLoss, "LUX-3001");
  ExpectRefused(GuardNalUnits(CodecId::kH264, sample, 7, kLimit).status(),
                absl::StatusCode::kDataLoss, "LUX-3001");
}

TEST(PictureGuardTest, ReadsAnAnnexBSampleInALengthPrefixedStream) {
  const ByteVector annex_b = AnnexB({H264Sps({}), kPps, kSlice});
  const auto guarded = GuardNalUnits(CodecId::kH264, annex_b, 4, kLimit);
  ASSERT_TRUE(guarded.ok()) << guarded.status();
  EXPECT_THAT(*guarded, ElementsAreArray(annex_b));
  ExpectRefused(
      GuardNalUnits(CodecId::kH264, AnnexB({HugeH264Sps()}), 4, kLimit)
          .status(),
      absl::StatusCode::kUnimplemented, "LUX-4001");
}

TEST(PictureGuardTest, DropsHevcUnitsOfEnhancementLayers) {
  const ByteVector base = HevcSps({});
  const ByteVector enhancement =
      HevcSps({.width = 65535, .height = 65535, .layer = 1});
  const ByteVector slice{0x26, 0x01, 0xaf};
  const ByteVector other_layer{0x02, 0x09, 0xaf};
  const auto guarded = GuardNalUnits(
      CodecId::kHevc, AnnexB({base, enhancement, slice, other_layer, {0x40}}),
      0, kLimit);
  ASSERT_TRUE(guarded.ok()) << guarded.status();
  EXPECT_THAT(*guarded, ElementsAreArray(AnnexB({base, slice})));
}

TEST(PictureGuardTest, LeavesNothingOfASampleWithoutBaseLayerUnits) {
  const auto guarded =
      GuardNalUnits(CodecId::kHevc, AnnexB({HevcSps({.layer = 1})}), 0, kLimit);
  ASSERT_TRUE(guarded.ok()) << guarded.status();
  EXPECT_THAT(*guarded, IsEmpty());
}

TEST(PictureGuardTest, RefusesAnEmptyAccessUnit) {
  const ByteVector delimiter{0, 0, 0, 1};
  ExpectRefused(GuardNalUnits(CodecId::kHevc, delimiter, 0, kLimit).status(),
                absl::StatusCode::kDataLoss, "LUX-3001");
}

TEST(PictureGuardTest, HandlesOnlyNalUnitCodecs) {
  EXPECT_EQ(GuardNalUnits(CodecId::kVp9, kSlice, 0, kLimit).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(GuardParameterSets(CodecId::kAac, kSlice, kLimit).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(PictureGuardTest, TurnsAnAvcCRecordIntoAnnexB) {
  const ByteVector record = FromHex(test_data::kAvcC1080);
  const auto config = ParseAvcC(record);
  ASSERT_TRUE(config.ok()) << config.status();
  const auto sets = GuardParameterSets(CodecId::kH264, record, kLimit);
  ASSERT_TRUE(sets.ok()) << sets.status();
  EXPECT_EQ(sets->nal_length_size, 4U);
  EXPECT_THAT(
      sets->annex_b,
      ElementsAreArray(AnnexB({config->sps.front(), config->pps.front()})));
}

TEST(PictureGuardTest, TurnsAnHvcCRecordIntoAnnexB) {
  const ByteVector record = FromHex(test_data::kHvcC1080Main);
  const auto config = ParseHvcC(record);
  ASSERT_TRUE(config.ok()) << config.status();
  ByteVector expected;
  for (const HevcNalArray& array : config->arrays) {
    for (const ByteVector& unit : array.units) {
      expected.insert(expected.end(), {0, 0, 0, 1});
      expected.insert(expected.end(), unit.begin(), unit.end());
    }
  }
  const auto sets = GuardParameterSets(CodecId::kHevc, record, kLimit);
  ASSERT_TRUE(sets.ok()) << sets.status();
  EXPECT_EQ(sets->nal_length_size, 4U);
  EXPECT_THAT(sets->annex_b, ElementsAreArray(expected));
  const auto units = SplitAnnexB(sets->annex_b);
  ASSERT_TRUE(units.ok());
  EXPECT_EQ(units->size(), 3U);
}

TEST(PictureGuardTest, AcceptsAnnexBAndEmptyConfigurations) {
  const ByteVector annex_b = AnnexB({H264Sps({}), kPps});
  const auto sets = GuardParameterSets(CodecId::kH264, annex_b, kLimit);
  ASSERT_TRUE(sets.ok()) << sets.status();
  EXPECT_EQ(sets->nal_length_size, 0U);
  EXPECT_THAT(sets->annex_b, ElementsAreArray(annex_b));
  ByteVector padded{0, 0, 0};
  padded.insert(padded.end(), annex_b.begin(), annex_b.end());
  const auto led = GuardParameterSets(CodecId::kH264, padded, kLimit);
  ASSERT_TRUE(led.ok()) << led.status();
  EXPECT_EQ(led->nal_length_size, 0U);
  EXPECT_THAT(led->annex_b, ElementsAreArray(annex_b));
  const auto sample = GuardNalUnits(CodecId::kH264, padded, 4, kLimit);
  ASSERT_TRUE(sample.ok()) << sample.status();
  EXPECT_THAT(*sample, ElementsAreArray(annex_b));
  const auto empty = GuardParameterSets(CodecId::kHevc, {}, kLimit);
  ASSERT_TRUE(empty.ok()) << empty.status();
  EXPECT_THAT(empty->annex_b, IsEmpty());
  EXPECT_EQ(empty->nal_length_size, 0U);
}

TEST(PictureGuardTest, RefusesARecordWithAnOversizedSpsInAnySlot) {
  const ByteVector sps = H264Sps({});
  const ByteVector huge = HugeH264Sps();
  ExpectRefused(
      GuardParameterSets(CodecId::kH264, AvcC({huge}, {kPps}), kLimit).status(),
      absl::StatusCode::kUnimplemented, "LUX-4001");
  ExpectRefused(
      GuardParameterSets(CodecId::kH264, AvcC({sps}, {kPps, huge}), kLimit)
          .status(),
      absl::StatusCode::kUnimplemented, "LUX-4001");
  ByteVector hiding{0x68, 0xce};
  const ByteVector hidden = AnnexB({huge});
  hiding.insert(hiding.end(), hidden.begin(), hidden.end());
  ExpectRefused(
      GuardParameterSets(CodecId::kH264, AvcC({sps}, {hiding}), kLimit)
          .status(),
      absl::StatusCode::kUnimplemented, "LUX-4001");
  ByteVector holding = kPps;
  const ByteVector second = AnnexB({kPps});
  holding.insert(holding.end(), second.begin(), second.end());
  const auto split =
      GuardParameterSets(CodecId::kH264, AvcC({sps}, {holding}), kLimit);
  ASSERT_TRUE(split.ok()) << split.status();
  EXPECT_THAT(split->annex_b, ElementsAreArray(AnnexB({sps, kPps, kPps})));
  const auto accepted =
      GuardParameterSets(CodecId::kH264, AvcC({sps}, {kPps}, 2), kLimit);
  ASSERT_TRUE(accepted.ok()) << accepted.status();
  EXPECT_EQ(accepted->nal_length_size, 2U);
}

TEST(PictureGuardTest, RefusesAMalformedRecord) {
  ByteVector record = FromHex(test_data::kAvcC1080);
  record.resize(record.size() / 2);
  EXPECT_FALSE(GuardParameterSets(CodecId::kH264, record, kLimit).ok());
  record = FromHex(test_data::kHvcC1080Main);
  record.resize(record.size() / 2);
  EXPECT_FALSE(GuardParameterSets(CodecId::kHevc, record, kLimit).ok());
}

TEST(PictureGuardTest, ChecksTheAv1SequenceHeader) {
  const auto config = ParseAv1C(FromHex(test_data::kAv1C));
  ASSERT_TRUE(config.ok()) << config.status();
  ASSERT_TRUE(config->sequence_header.has_value());
  const std::int64_t width = config->sequence_header->max_frame_width;
  const std::int64_t height = config->sequence_header->max_frame_height;
  const PictureLimit exact{.max_pixels = width * height,
                           .max_dimension = std::max(width, height)};
  EXPECT_TRUE(CheckAv1PictureLimit(config->config_obus, exact).ok());
  const PictureLimit fewer{.max_pixels = (width * height) - 1,
                           .max_dimension = std::max(width, height)};
  ExpectRefused(CheckAv1PictureLimit(config->config_obus, fewer),
                absl::StatusCode::kUnimplemented, "LUX-4001");
  const PictureLimit narrower{.max_pixels = width * height,
                              .max_dimension = std::max(width, height) - 1};
  ExpectRefused(CheckAv1PictureLimit(config->config_obus, narrower),
                absl::StatusCode::kUnimplemented, "LUX-4001");
}

TEST(PictureGuardTest, ChecksEveryAv1SequenceHeader) {
  const ByteVector small = Av1StillSequenceHeader(1920, 1080);
  const ByteVector strip = Av1StillSequenceHeader(20000, 16);
  const auto parsed = ParseAv1SequenceHeaderObu(strip);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->max_frame_width, 20000U);
  EXPECT_EQ(parsed->max_frame_height, 16U);
  const ByteVector delimiter{0x12, 0x00};
  ByteVector unreadable = small;
  unreadable.resize(4);
  unreadable[1] = 2;
  EXPECT_TRUE(
      CheckAv1PictureLimit(Joined({small, delimiter, small}), kLimit).ok());
  ExpectRefused(CheckAv1PictureLimit(Joined({small, delimiter, strip}), kLimit),
                absl::StatusCode::kUnimplemented, "LUX-4001");
  ExpectRefused(CheckAv1PictureLimit(Joined({unreadable, strip}), kLimit),
                absl::StatusCode::kUnimplemented, "LUX-4001");
  const ByteVector cut{0x0a, 0x7f, 0x00};
  EXPECT_TRUE(CheckAv1PictureLimit(Joined({small, cut, strip}), kLimit).ok());
}

TEST(PictureGuardTest, LeavesUnreadableAv1DataToTheDecoder) {
  EXPECT_TRUE(CheckAv1PictureLimit({}, kLimit).ok());
  const ByteVector garbage{0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
  EXPECT_TRUE(CheckAv1PictureLimit(garbage, kLimit).ok());
  const ByteVector delimiter{0x12, 0x00};
  EXPECT_TRUE(CheckAv1PictureLimit(delimiter, kLimit).ok());
}

}
}
