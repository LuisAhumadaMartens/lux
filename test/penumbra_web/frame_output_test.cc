#include "penumbra/web/webcodecs/frame_output.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "fake_frame_output.h"
#include "gtest/gtest.h"
#include "penumbra/interface/decoded_frame.h"

namespace penumbra::web {
namespace {

DecodedVideoFrame OpaqueFrame(
    const std::shared_ptr<test::FakeFrameOutput>& output, uint32_t frame) {
  DecodedVideoFrame decoded;
  decoded.format = PixelFormat::kOpaque;
  decoded.width = 640;
  decoded.height = 360;
  decoded.storage = MakeFrameStorage(output, frame);
  return decoded;
}

TEST(VideoFrameHandleTest, ClosesTheFrameOnceWhenTheLastCopyGoes) {
  auto output = std::make_shared<test::FakeFrameOutput>();
  const uint32_t id = output->AddFrame();
  std::optional<DecodedVideoFrame> first = OpaqueFrame(output, id);
  std::vector<DecodedVideoFrame> copies(3, *first);

  first.reset();
  copies.pop_back();
  EXPECT_EQ(output->CloseCount(id), 0U);
  EXPECT_EQ(output->OpenFrames(), 1U);

  copies.clear();
  EXPECT_EQ(output->CloseCount(id), 1U);
  EXPECT_EQ(output->OpenFrames(), 0U);
}

TEST(VideoFrameHandleTest, MovingAFrameDoesNotCloseIt) {
  auto output = std::make_shared<test::FakeFrameOutput>();
  const uint32_t id = output->AddFrame();
  DecodedVideoFrame frame = OpaqueFrame(output, id);

  const DecodedVideoFrame moved = std::move(frame);
  EXPECT_EQ(output->CloseCount(id), 0U);
  ASSERT_NE(FrameHandleOf(moved), nullptr);
  EXPECT_EQ(FrameHandleOf(moved)->Frame(), id);
}

TEST(VideoFrameHandleTest, KeepsTheRegistryAliveUntilItsLastFrameCloses) {
  auto output = std::make_shared<test::FakeFrameOutput>();
  const std::weak_ptr<test::FakeFrameOutput> registry = output;
  const uint32_t id = output->AddFrame();
  std::optional<DecodedVideoFrame> frame = OpaqueFrame(output, id);

  output.reset();
  EXPECT_FALSE(registry.expired());

  frame.reset();
  EXPECT_TRUE(registry.expired());
}

TEST(VideoFrameHandleTest, OnlyOpaqueFramesHaveAHandle) {
  auto output = std::make_shared<test::FakeFrameOutput>();
  const DecodedVideoFrame frame = OpaqueFrame(output, output->AddFrame());
  EXPECT_NE(FrameHandleOf(frame), nullptr);

  DecodedVideoFrame planar;
  planar.format = PixelFormat::kI420;
  EXPECT_EQ(FrameHandleOf(planar), nullptr);
}

TEST(FakeFrameOutputTest, CountsEachFrameAsOpenUntilItsFirstClose) {
  test::FakeFrameOutput output;
  const uint32_t first = output.AddFrame();
  const uint32_t second = output.AddFrame();
  EXPECT_NE(first, second);
  EXPECT_EQ(output.OpenFrames(), 2U);

  output.CloseFrame(first);
  output.CloseFrame(first);
  EXPECT_EQ(output.OpenFrames(), 1U);
  EXPECT_EQ(output.CloseCount(first), 2U);
}

}
}
