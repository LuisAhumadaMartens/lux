#include "umbra/pipeline/hls_index_resolver.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"

namespace umbra::pipeline {
namespace {

manifest::IndexLocation HlsLocation() {
  manifest::IndexLocation location;
  location.source = manifest::IndexLocation::Source::kHlsMediaPlaylist;
  location.uri = "https://cdn.example/video/index.m3u8";
  return location;
}

penumbra::SharedBytes Text(const std::string& text) {
  return penumbra::SharedBytes::Copy(
      std::vector<std::uint8_t>(text.begin(), text.end()));
}

std::string PlaylistUrl() { return "https://edge.example/v/index.m3u8"; }

TEST(HlsIndexResolverTest, BuildsAnIndexResolvedAgainstThePlaylistUrl) {
  auto resolver = CreateHlsIndexResolver();
  const auto index = resolver->ParseIndex(
      HlsLocation(), PlaylistUrl(),
      Text("#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:4\n"
           "#EXT-X-MEDIA-SEQUENCE:7\n#EXT-X-PLAYLIST-TYPE:VOD\n"
           "#EXT-X-MAP:URI=\"init.mp4\"\n"
           "#EXTINF:4.000,\nseg0.m4s\n#EXTINF:2.500,\n/other/seg1.m4s\n"
           "#EXT-X-ENDLIST\n"));
  ASSERT_TRUE(index.ok()) << index.status();
  ASSERT_EQ((*index)->size(), 2U);
  const manifest::Segment first = (*index)->At(0);
  const manifest::Segment second = (*index)->At(1);
  EXPECT_EQ(first.uri, "https://edge.example/v/seg0.m4s");
  EXPECT_EQ(second.uri, "https://edge.example/other/seg1.m4s");
  EXPECT_EQ(first.sequence_number, 7);
  EXPECT_EQ(second.sequence_number, 8);
  EXPECT_EQ(first.duration.InMicroseconds(), 4'000'000);
  EXPECT_EQ(second.start.InMicroseconds(), 4'000'000);
  EXPECT_EQ(second.duration.InMicroseconds(), 2'500'000);
  ASSERT_EQ((*index)->InitSections().size(), 1U);
  EXPECT_EQ((*index)->InitSections().front().uri,
            "https://edge.example/v/init.mp4");
}

TEST(HlsIndexResolverTest, KeepsDiscontinuitySequencesInOneIndex) {
  auto resolver = CreateHlsIndexResolver();
  const auto index = resolver->ParseIndex(
      HlsLocation(), PlaylistUrl(),
      Text("#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n"
           "#EXT-X-DISCONTINUITY-SEQUENCE:3\n"
           "#EXTINF:2.0,\na.ts\n#EXT-X-DISCONTINUITY\n#EXTINF:2.0,\nb.ts\n"
           "#EXT-X-ENDLIST\n"));
  ASSERT_TRUE(index.ok()) << index.status();
  ASSERT_EQ((*index)->size(), 2U);
  EXPECT_EQ((*index)->At(0).discontinuity_sequence, 3);
  EXPECT_EQ((*index)->At(1).discontinuity_sequence, 4);
}

TEST(HlsIndexResolverTest, IndexesAPlaylistWithoutEndList) {
  auto resolver = CreateHlsIndexResolver();
  const auto index = resolver->ParseIndex(
      HlsLocation(), PlaylistUrl(),
      Text("#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n"
           "#EXTINF:2.0,\na.ts\n#EXTINF:2.0,\nb.ts\n"));
  ASSERT_TRUE(index.ok()) << index.status();
  EXPECT_EQ((*index)->size(), 2U);
}

TEST(HlsIndexResolverTest, RejectsAMultivariantPlaylist) {
  auto resolver = CreateHlsIndexResolver();
  const auto index = resolver->ParseIndex(
      HlsLocation(), PlaylistUrl(),
      Text("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000\nlow.m3u8\n"));
  EXPECT_FALSE(index.ok());
}

TEST(HlsIndexResolverTest, RejectsInvalidPlaylistsAndLocations) {
  auto resolver = CreateHlsIndexResolver();
  EXPECT_FALSE(resolver
                   ->ParseIndex(HlsLocation(), PlaylistUrl(),
                                Text("#EXTM3U\n#EXTINF:2.0,\n"))
                   .ok());
  EXPECT_FALSE(
      resolver->ParseIndex(HlsLocation(), PlaylistUrl(), Text("")).ok());
  EXPECT_EQ(
      resolver
          ->ParseIndex(HlsLocation(), "", Text("#EXTM3U\n#EXTINF:2.0,\na.ts\n"))
          .status()
          .code(),
      absl::StatusCode::kInvalidArgument);
  manifest::IndexLocation dash = HlsLocation();
  dash.source = manifest::IndexLocation::Source::kDashSegmentBase;
  EXPECT_EQ(resolver
                ->ParseIndex(dash, PlaylistUrl(),
                             Text("#EXTM3U\n#EXTINF:2.0,\na.ts\n"))
                .status()
                .code(),
            absl::StatusCode::kUnimplemented);
}

}
}
