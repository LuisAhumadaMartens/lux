#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "fake_http_transport.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_provider.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/base/url_redactor.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/source_router.h"
#include "umbra/source/scheme_registry.h"
#include "umbra/source/source_resolver.h"

namespace umbra::player::internal {
namespace {

constexpr std::string_view kMultivariant =
    "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=400000,RESOLUTION=320x180\n";
constexpr std::string_view kPlaylist =
    "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4,\n";

class FileTree final : public penumbra::ByteStreamProvider {
 public:
  class Stream final : public penumbra::ByteStream {
   public:
    void Cancel() override { cancelled = true; }
    absl::Status Pause() override { return absl::OkStatus(); }
    absl::Status Resume() override { return absl::OkStatus(); }
    bool cancelled = false;
  };

  struct Pending {
    std::string url;
    std::shared_ptr<penumbra::ByteStreamCallbacks> callbacks;
  };

  [[nodiscard]] std::vector<std::string> Schemes() const override {
    return {"file", "http"};
  }

  absl::StatusOr<std::unique_ptr<penumbra::ByteStream>> Open(
      penumbra::ByteStreamRequest request,
      std::shared_ptr<penumbra::ByteStreamCallbacks> callbacks) override {
    opened.push_back(request.url);
    pending_.push_back(
        {.url = std::move(request.url), .callbacks = std::move(callbacks)});
    return std::make_unique<Stream>();
  }

  void Deliver() {
    for (const Pending& request : std::exchange(pending_, {})) {
      const auto found = files.find(request.url);
      if (found == files.end()) {
        static_cast<void>(
            request.callbacks->OnError(absl::NotFoundError("missing")));
        continue;
      }
      penumbra::ByteStreamInfo info;
      info.seekable = true;
      info.size = found->second.size();
      info.final_url = request.url;
      if (!request.callbacks->OnOpen(std::move(info)).ok()) {
        continue;
      }
      const std::vector<uint8_t> bytes(found->second.begin(),
                                       found->second.end());
      penumbra::ByteStreamChunk chunk;
      chunk.data = penumbra::SharedBytes::Copy(bytes);
      if (request.callbacks->OnData(std::move(chunk)).ok()) {
        static_cast<void>(request.callbacks->OnEnd());
      }
    }
  }

  std::map<std::string, std::string> files;
  std::vector<std::string> opened;

 private:
  std::vector<Pending> pending_;
};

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
  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
  }
  void OnSourceError(base::ErrorDetail value) override {
    error = std::move(value);
  }

  std::optional<pipeline::SourceDescription> description;
  std::optional<base::ErrorDetail> error;
};

std::string Segment() {
  std::ifstream file(std::string(LUX_ADAPTIVE_FIXTURE_DIR) + "/h264_aac.ts",
                     std::ios::binary);
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}

class SourceRouterLocalFileTest : public ::testing::Test {
 protected:
  SourceRouterLocalFileTest()
      : runner_(environment_.CreateSequencedTaskRunner(
            base::TaskPriority::kControl)),
        redactor_(std::make_shared<const base::UrlRedactor>()),
        tree_(std::make_shared<FileTree>()),
        network_(std::make_shared<source::test::FakeHttpTransport>()),
        sink_(std::make_shared<Sink>()) {}

  void TearDown() override {
    if (routed_ != nullptr) {
      static_cast<void>(
          runner_->PostTask([source = routed_.get()] { source->Close(); }));
      environment_.RunUntilIdle();
    }
  }

  void Open(const std::string& url) {
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(tree_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create = CreateSourceResolver(resolver, runner_, network_, redactor_);
    routed_ = create(url, nullptr, TextTrackRoutingOptions{}, {}, false, {},
                     manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed_, nullptr);
    ASSERT_TRUE(runner_->PostTask(
        [source = routed_.get(), sink = sink_] { source->Open(sink); }));
    environment_.RunUntilIdle();
    Pump();
  }

  void Pump() {
    for (int step = 0; step < 20; ++step) {
      tree_->Deliver();
      environment_.RunUntilIdle();
    }
  }

  base::TestTaskEnvironment environment_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::shared_ptr<const base::UrlRedactor> redactor_;
  std::shared_ptr<FileTree> tree_;
  std::shared_ptr<source::test::FakeHttpTransport> network_;
  std::shared_ptr<Sink> sink_;
  std::unique_ptr<pipeline::SampleSource> routed_;
};

TEST_F(SourceRouterLocalFileTest, LoadsALocalPresentationWithoutTheNetwork) {
  tree_->files["file:///show/master.m3u8"] =
      std::string(kMultivariant) + "low/index.m3u8\n";
  tree_->files["file:///show/low/index.m3u8"] =
      std::string(kPlaylist) + "segment.ts\n#EXT-X-ENDLIST\n";
  tree_->files["file:///show/low/segment.ts"] = Segment();

  Open("file:///show/master.m3u8");

  EXPECT_FALSE(sink_->error.has_value());
  EXPECT_TRUE(sink_->description.has_value());
  EXPECT_EQ(tree_->opened,
            (std::vector<std::string>{"file:///show/master.m3u8",
                                      "file:///show/low/index.m3u8",
                                      "file:///show/low/segment.ts"}));
  EXPECT_TRUE(network_->Requests().empty());
}

TEST_F(SourceRouterLocalFileTest, FailsALocalLoadWhoseSegmentIsMissing) {
  tree_->files["file:///show/index.m3u8"] =
      std::string(kPlaylist) + "segment.ts\n#EXT-X-ENDLIST\n";

  Open("file:///show/index.m3u8");

  EXPECT_TRUE(sink_->error.has_value());
  EXPECT_TRUE(network_->Requests().empty());
}

TEST_F(SourceRouterLocalFileTest, ANetworkSourceAsksTheNetworkForItsPlaylists) {
  tree_->files["http://cdn.example/master.m3u8"] =
      std::string(kMultivariant) + "file:///private/index.m3u8\n";

  Open("http://cdn.example/master.m3u8");

  EXPECT_EQ(tree_->opened,
            std::vector<std::string>{"http://cdn.example/master.m3u8"});
}

TEST_F(SourceRouterLocalFileTest,
       ARemotePlaylistInALocalSourceCannotNameALocalFile) {
  tree_->files["file:///show/master.m3u8"] =
      std::string(kMultivariant) + "http://cdn.example/index.m3u8\n";
  tree_->files["file:///private/segment.ts"] = Segment();

  Open("file:///show/master.m3u8");
  ASSERT_EQ(network_->Requests().size(), 1U);
  const std::string playlist =
      std::string(kPlaylist) + "file:///private/segment.ts\n#EXT-X-ENDLIST\n";
  network_->Respond(0, 200, {});
  network_->Chunk(0, {playlist.begin(), playlist.end()});
  network_->Complete(0, 200, playlist.size());
  environment_.RunUntilIdle();
  Pump();

  EXPECT_EQ(tree_->opened,
            std::vector<std::string>{"file:///show/master.m3u8"});
  EXPECT_TRUE(sink_->error.has_value());
}

}
}
