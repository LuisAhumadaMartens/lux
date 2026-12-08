#include "penumbra/reference_player/frame_stamp.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/evidence.h"

namespace penumbra {
namespace {

struct Picture {
  int32_t width = 0;
  int32_t height = 0;
  int32_t stride = 0;
  std::vector<uint8_t> luma;

  [[nodiscard]] FrameStampLuma View() const {
    return {.bytes = luma,
            .width = width,
            .height = height,
            .stride = stride,
            .bytes_per_sample = 1,
            .shift = 0};
  }

  [[nodiscard]] uint8_t At(int32_t x, int32_t y) const {
    return luma[(static_cast<size_t>(y) * static_cast<size_t>(stride)) +
                static_cast<size_t>(x)];
  }

  void Set(int32_t x, int32_t y, uint8_t value) {
    luma[(static_cast<size_t>(y) * static_cast<size_t>(stride)) +
         static_cast<size_t>(x)] = value;
  }
};

Picture Grey(int32_t width, int32_t height, int32_t padding = 0,
             uint8_t level = 128) {
  Picture picture;
  picture.width = width;
  picture.height = height;
  picture.stride = width + padding;
  picture.luma.assign(
      static_cast<size_t>(picture.stride) * static_cast<size_t>(height), level);
  return picture;
}

Picture Stamped(uint32_t word, int32_t width, int32_t height,
                int32_t padding = 0) {
  Picture picture = Grey(width, height, padding);
  EXPECT_TRUE(DrawFrameStamp(word, picture.luma, picture.width, picture.height,
                             picture.stride));
  return picture;
}

uint32_t Word(uint32_t stream, uint32_t frame) {
  return PackFrameStamp({.stream = stream, .frame = frame}).value_or(0);
}

class Noise {
 public:
  explicit Noise(uint32_t seed) : state_(seed) {}

  int32_t Next(int32_t amplitude) {
    state_ = (state_ * 1'664'525U) + 1'013'904'223U;
    const auto span = static_cast<uint32_t>((2 * amplitude) + 1);
    return static_cast<int32_t>((state_ >> 8U) % span) - amplitude;
  }

 private:
  uint32_t state_;
};

Picture Blurred(const Picture& source) {
  Picture result = source;
  for (int32_t y = 0; y < source.height; ++y) {
    for (int32_t x = 0; x < source.width; ++x) {
      int32_t sum = 0;
      for (int32_t dy = -1; dy <= 1; ++dy) {
        for (int32_t dx = -1; dx <= 1; ++dx) {
          sum += source.At(std::clamp(x + dx, 0, source.width - 1),
                           std::clamp(y + dy, 0, source.height - 1));
        }
      }
      result.Set(x, y, static_cast<uint8_t>(sum / 9));
    }
  }
  return result;
}

Picture Subsampled(const Picture& source, int32_t factor) {
  Picture result = Grey(source.width / factor, source.height / factor);
  for (int32_t y = 0; y < result.height; ++y) {
    for (int32_t x = 0; x < result.width; ++x) {
      result.Set(x, y, source.At(x * factor, y * factor));
    }
  }
  return result;
}

TEST(FrameStampTest, ReadsBackWhatWasDrawnAtEverySize) {
  struct Size {
    int32_t width;
    int32_t height;
    int32_t padding;
  };
  const std::vector<Size> sizes = {
      {64, 64, 0},   {160, 90, 0},   {320, 180, 16},  {640, 360, 0},
      {853, 481, 3}, {1280, 720, 0}, {1920, 1080, 64}};
  const std::vector<uint32_t> words = {
      Word(0, 0),         Word(0, 1),
      Word(5, 299),       Word(63, kFrameStampMaxFrame),
      Word(42, 0x555555), Word(21, 0xAAAAAA)};
  for (const Size& size : sizes) {
    for (const uint32_t word : words) {
      const Picture picture =
          Stamped(word, size.width, size.height, size.padding);
      EXPECT_EQ(ReadFrameStamp(picture.View()), word)
          << size.width << "x" << size.height << " word " << word;
    }
  }
}

TEST(FrameStampTest, TheStampStaysInsideTheTopLeftQuarter) {
  const Picture picture = Stamped(Word(63, kFrameStampMaxFrame), 640, 360);
  for (int32_t y = 0; y < picture.height; ++y) {
    for (int32_t x = 0; x < picture.width; ++x) {
      if (x >= picture.width / 2 || y >= picture.height / 2) {
        ASSERT_EQ(picture.At(x, y), 128) << x << "," << y;
      } else {
        ASSERT_NE(picture.At(x, y), 128) << x << "," << y;
      }
    }
  }
}

TEST(FrameStampTest, EveryPairHoldsOneLightAndOneDarkCell) {
  const Picture picture = Stamped(Word(9, 123'456), 640, 360);
  const int32_t cell_width = 640 / 16;
  const int32_t cell_height = 360 / 16;
  int32_t light = 0;
  for (int32_t index = 0; index < 32; ++index) {
    const int32_t x = ((index % 8) * cell_width) + (cell_width / 2);
    const int32_t y = ((index / 8) * cell_height) + (cell_height / 2);
    const uint8_t direct = picture.At(x, y);
    const uint8_t complement = picture.At(x, y + (4 * cell_height));
    EXPECT_NE(direct, complement);
    EXPECT_TRUE(direct == kFrameStampLight || direct == kFrameStampDark);
    EXPECT_TRUE(complement == kFrameStampLight ||
                complement == kFrameStampDark);
    light += direct == kFrameStampLight ? 1 : 0;
    light += complement == kFrameStampLight ? 1 : 0;
  }
  EXPECT_EQ(light, 32);
}

TEST(FrameStampTest, SurvivesBlurNoiseAndALevelChange) {
  for (const uint32_t word : {Word(1, 30), Word(17, 86'399), Word(63, 1)}) {
    Picture picture = Blurred(Blurred(Stamped(word, 320, 180)));
    Noise noise(word);
    for (uint8_t& sample : picture.luma) {
      const int32_t changed = ((sample * 6) / 10) + 30 + noise.Next(12);
      sample = static_cast<uint8_t>(std::clamp(changed, 0, 255));
    }
    EXPECT_EQ(ReadFrameStamp(picture.View()), word);
  }
}

TEST(FrameStampTest, SurvivesScalingDown) {
  const uint32_t word = Word(3, 7200);
  const Picture source = Stamped(word, 1280, 720);
  EXPECT_EQ(ReadFrameStamp(Subsampled(source, 2).View()), word);
  EXPECT_EQ(ReadFrameStamp(Subsampled(source, 4).View()), word);
  EXPECT_EQ(ReadFrameStamp(Subsampled(source, 8).View()), word);
}

TEST(FrameStampTest, APictureWithoutAStampReadsAsNone) {
  EXPECT_FALSE(ReadFrameStamp(Grey(640, 360).View()).has_value());
  EXPECT_FALSE(ReadFrameStamp(Grey(640, 360, 0, 16).View()).has_value());
  EXPECT_FALSE(ReadFrameStamp(Grey(640, 360, 0, 235).View()).has_value());
  Picture gradient = Grey(640, 360);
  for (int32_t y = 0; y < gradient.height; ++y) {
    for (int32_t x = 0; x < gradient.width; ++x) {
      gradient.Set(x, y, static_cast<uint8_t>((x + y) % 256));
    }
  }
  EXPECT_FALSE(ReadFrameStamp(gradient.View()).has_value());
  for (uint32_t seed = 1; seed <= 64; ++seed) {
    Picture random = Grey(160, 90);
    Noise noise(seed);
    for (uint8_t& sample : random.luma) {
      sample = static_cast<uint8_t>(128 + noise.Next(127));
    }
    EXPECT_FALSE(ReadFrameStamp(random.View()).has_value()) << seed;
  }
}

TEST(FrameStampTest, ACoveredCellGivesNoStampInsteadOfAWrongOne) {
  const uint32_t word = Word(4, 1000);
  for (int32_t index = 0; index < 64; ++index) {
    Picture picture = Stamped(word, 640, 360);
    const int32_t left = (index % 8) * 40;
    const int32_t top = (index / 8) * 22;
    const uint8_t opposite = picture.At(left + 20, top + 11) == kFrameStampLight
                                 ? kFrameStampDark
                                 : kFrameStampLight;
    for (int32_t y = top; y < top + 22; ++y) {
      for (int32_t x = left; x < left + 40; ++x) {
        picture.Set(x, y, opposite);
      }
    }
    EXPECT_FALSE(ReadFrameStamp(picture.View()).has_value()) << index;
  }
}

TEST(FrameStampTest, AWordWithoutTheMarkerIsNotAStamp) {
  EXPECT_FALSE(
      ReadFrameStamp(Stamped(0x00000001U, 640, 360).View()).has_value());
  EXPECT_FALSE(
      ReadFrameStamp(Stamped(0xC0000001U, 640, 360).View()).has_value());
  EXPECT_TRUE(
      ReadFrameStamp(Stamped(0x80000001U, 640, 360).View()).has_value());
}

TEST(FrameStampTest, RefusesGeometryItCannotRead) {
  std::vector<uint8_t> small(size_t{63} * 64, 128);
  EXPECT_FALSE(DrawFrameStamp(Word(0, 0), small, 63, 64, 63));
  const Picture picture = Stamped(Word(0, 0), 640, 360);
  FrameStampLuma view = picture.View();
  view.width = 63;
  EXPECT_FALSE(ReadFrameStamp(view).has_value());
  view = picture.View();
  view.stride = 639;
  EXPECT_FALSE(ReadFrameStamp(view).has_value());
  view = picture.View();
  view.bytes = view.bytes.first(size_t{640} * 100);
  EXPECT_FALSE(ReadFrameStamp(view).has_value());
  view = picture.View();
  view.bytes_per_sample = 3;
  EXPECT_FALSE(ReadFrameStamp(view).has_value());
  view = picture.View();
  view.bytes = {};
  EXPECT_FALSE(ReadFrameStamp(view).has_value());
  EXPECT_FALSE(DrawFrameStamp(Word(0, 0), std::span<uint8_t>(), 640, 360, 640));
  std::vector<uint8_t> narrow(size_t{640} * 360, 128);
  EXPECT_FALSE(DrawFrameStamp(Word(0, 0), narrow, 640, 360, 320));
}

TEST(FrameStampTest, ReadsTheLumaPlaneOfEightBitFrames) {
  const uint32_t word = Word(7, 77);
  const Picture picture = Stamped(word, 320, 180, 32);
  for (const PixelFormat format : {PixelFormat::kI420, PixelFormat::kNv12}) {
    DecodedVideoFrame frame;
    frame.width = picture.width;
    frame.height = picture.height;
    frame.format = format;
    frame.planes.front() = {.data = picture.luma.data(),
                            .stride = picture.stride};
    EXPECT_EQ(ReadFrameStamp(frame), word);
  }
}

TEST(FrameStampTest, ReadsTenBitFramesInBothLayouts) {
  const uint32_t word = Word(8, 88);
  const Picture picture = Stamped(word, 320, 180);
  struct Layout {
    PixelFormat format;
    uint32_t shift;
  };
  for (const Layout layout :
       {Layout{.format = PixelFormat::kP010, .shift = 8U},
        Layout{.format = PixelFormat::kI010, .shift = 2U}}) {
    std::vector<uint8_t> wide;
    wide.reserve(picture.luma.size() * 2);
    for (const uint8_t sample : picture.luma) {
      const uint32_t value = uint32_t{sample} << layout.shift;
      wide.push_back(static_cast<uint8_t>(value & 0xFFU));
      wide.push_back(static_cast<uint8_t>(value >> 8U));
    }
    DecodedVideoFrame frame;
    frame.width = picture.width;
    frame.height = picture.height;
    frame.format = layout.format;
    frame.planes.front() = {.data = wide.data(), .stride = picture.stride * 2};
    EXPECT_EQ(ReadFrameStamp(frame), word);
  }
}

TEST(FrameStampTest, AFrameWithoutReadablePixelsHasNoStamp) {
  const Picture picture = Stamped(Word(1, 1), 320, 180);
  DecodedVideoFrame frame;
  frame.width = picture.width;
  frame.height = picture.height;
  frame.format = PixelFormat::kOpaque;
  frame.planes.front() = {.data = picture.luma.data(),
                          .stride = picture.stride};
  EXPECT_FALSE(ReadFrameStamp(frame).has_value());
  frame.format = PixelFormat::kUnknown;
  EXPECT_FALSE(ReadFrameStamp(frame).has_value());
  frame.format = PixelFormat::kI420;
  frame.planes.front() = {.data = nullptr, .stride = picture.stride};
  EXPECT_FALSE(ReadFrameStamp(frame).has_value());
  frame.planes.front() = {.data = picture.luma.data(), .stride = 0};
  EXPECT_FALSE(ReadFrameStamp(frame).has_value());
  frame.planes.front() = {.data = picture.luma.data(),
                          .stride = picture.stride};
  frame.height = 0;
  EXPECT_FALSE(ReadFrameStamp(frame).has_value());
  EXPECT_FALSE(ReadFrameStamp(DecodedVideoFrame()).has_value());
}

struct ExportedFrame {
  std::string file;
  int32_t width = 0;
  int32_t height = 0;
  std::optional<uint32_t> word;
};

std::vector<ExportedFrame> ExportedFrames() {
  const std::string directory = LUX_STAMPED_FIXTURE_DIR;
  std::ifstream manifest(directory + "/manifest.txt");
  std::vector<ExportedFrame> frames;
  std::string line;
  while (std::getline(manifest, line)) {
    std::istringstream fields(line);
    std::string size;
    std::string word;
    ExportedFrame frame;
    fields >> frame.file >> size >> word;
    const size_t cross = size.find('x');
    frame.width = std::stoi(size.substr(0, cross));
    frame.height = std::stoi(size.substr(cross + 1));
    if (word != "none") {
      frame.word = static_cast<uint32_t>(std::stoul(word, nullptr, 16));
    }
    frames.push_back(frame);
  }
  return frames;
}

TEST(FrameStampTest, ReadsEveryFrameThatTheBrowserReaderIsCheckedAgainst) {
  const std::vector<ExportedFrame> frames = ExportedFrames();
  ASSERT_GE(frames.size(), 7U);
  const std::string directory = LUX_STAMPED_FIXTURE_DIR;
  bool half_size = false;
  bool unstamped = false;
  for (const ExportedFrame& frame : frames) {
    std::ifstream file(directory + "/" + frame.file, std::ios::binary);
    const std::vector<uint8_t> luma((std::istreambuf_iterator<char>(file)),
                                    std::istreambuf_iterator<char>());
    ASSERT_EQ(luma.size(), static_cast<size_t>(frame.width) *
                               static_cast<size_t>(frame.height))
        << frame.file;
    const FrameStampLuma view = {.bytes = luma,
                                 .width = frame.width,
                                 .height = frame.height,
                                 .stride = frame.width,
                                 .bytes_per_sample = 1,
                                 .shift = 0};
    EXPECT_EQ(ReadFrameStamp(view), frame.word) << frame.file;
    half_size = half_size ||
                (frame.file.starts_with("half_") && frame.word.has_value());
    unstamped = unstamped || !frame.word.has_value();
  }
  EXPECT_TRUE(half_size);
  EXPECT_TRUE(unstamped);
}

}
}
