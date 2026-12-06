#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/fallback_demuxer.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::conformance {
namespace {

constexpr std::chrono::seconds kWait{60};
constexpr size_t kGrantSize = 4;
constexpr size_t kMaxGrants = 4096;
constexpr size_t kUnknownWindow = 4096;

struct FallbackReply {
  SeekTicket ticket = 0;
  uint32_t track_id = 0;
  std::vector<EncodedSample> samples;
  bool end = false;
};

struct FallbackRecord {
  std::vector<FallbackDemuxerInfo> opens;
  std::vector<FallbackReply> replies;
  std::vector<absl::Status> errors;
  size_t after_barrier = 0;
};

class FallbackRecorder final : public FallbackDemuxerCallbacks {
 public:
  absl::Status OnOpen(FallbackDemuxerInfo info) override {
    {
      std::scoped_lock const lock(mutex_);
      Note();
      record_.opens.push_back(std::move(info));
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnSamples(SeekTicket ticket, uint32_t track_id,
                         std::vector<EncodedSample> samples) override {
    {
      std::scoped_lock const lock(mutex_);
      Note();
      record_.replies.push_back({.ticket = ticket,
                                 .track_id = track_id,
                                 .samples = std::move(samples),
                                 .end = false});
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnEndOfStream(SeekTicket ticket, uint32_t track_id) override {
    {
      std::scoped_lock const lock(mutex_);
      Note();
      record_.replies.push_back(
          {.ticket = ticket, .track_id = track_id, .samples = {}, .end = true});
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnError(absl::Status error) override {
    {
      std::scoped_lock const lock(mutex_);
      Note();
      record_.errors.push_back(std::move(error));
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  void RaiseBarrier() {
    std::scoped_lock const lock(mutex_);
    barrier_ = true;
  }

  [[nodiscard]] FallbackRecord Take() const {
    std::scoped_lock const lock(mutex_);
    return record_;
  }

  bool WaitFor(const std::function<bool(const FallbackRecord&)>& done) const {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, kWait, [&] { return done(record_); });
  }

 private:
  void Note() { record_.after_barrier += barrier_ ? 1 : 0; }

  mutable std::mutex mutex_;
  mutable std::condition_variable changed_;
  FallbackRecord record_;
  bool barrier_ = false;
};

class MemorySource final : public FallbackByteSource {
 public:
  explicit MemorySource(std::vector<uint8_t> bytes)
      : bytes_(std::move(bytes)) {}

  absl::StatusOr<size_t> ReadAt(uint64_t offset,
                                std::span<uint8_t> destination) override {
    if (offset >= bytes_.size()) {
      return size_t{0};
    }
    const auto start = static_cast<size_t>(offset);
    const size_t count = std::min(destination.size(), bytes_.size() - start);
    std::copy_n(bytes_.begin() + static_cast<std::ptrdiff_t>(start), count,
                destination.begin());
    return count;
  }

  [[nodiscard]] std::optional<uint64_t> Size() const override {
    return bytes_.size();
  }

  [[nodiscard]] bool Seekable() const override { return true; }

 private:
  std::vector<uint8_t> bytes_;
};

std::vector<uint8_t> UnknownBytes() {
  std::vector<uint8_t> bytes(kUnknownWindow);
  for (size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<uint8_t>(0xA0 + (i % 7));
  }
  return bytes;
}

absl::Status StopDemuxer(FallbackDemuxer& demuxer) {
  const auto deadline = std::chrono::steady_clock::now() + kWait;
  while (true) {
    absl::Status status = demuxer.Stop();
    if (status.code() != absl::StatusCode::kUnavailable ||
        std::chrono::steady_clock::now() >= deadline) {
      return status;
    }
    std::this_thread::yield();
  }
}

class Session {
 public:
  Session() = default;
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  ~Session() {
    if (demuxer != nullptr) {
      static_cast<void>(StopDemuxer(*demuxer));
    }
  }

  void Open(Port& port, std::vector<uint8_t> bytes, std::string name_hint) {
    source = std::make_shared<MemorySource>(std::move(bytes));
    recorder = std::make_shared<FallbackRecorder>();
    auto opened = port.OpenFallbackDemuxer(
        {.initial_ticket = ticket, .name_hint = std::move(name_hint)}, source,
        recorder);
    ASSERT_TRUE(opened.ok()) << opened.status();
    ASSERT_NE(*opened, nullptr);
    demuxer = std::move(*opened);
  }

  void AwaitOpen() {
    ASSERT_TRUE(recorder->WaitFor([](const FallbackRecord& record) {
      return !record.opens.empty() || !record.errors.empty();
    }));
    const FallbackRecord record = recorder->Take();
    ASSERT_TRUE(record.errors.empty()) << record.errors.front();
    ASSERT_EQ(record.opens.size(), 1U);
    info = record.opens.front();
    ASSERT_FALSE(info.streams.empty());
  }

  void Reply(uint32_t track_id, size_t max_samples,
             FallbackReply* reply) const {
    const size_t before = recorder->Take().replies.size();
    ASSERT_TRUE(demuxer->RequestSamples(ticket, track_id, max_samples).ok());
    ASSERT_TRUE(recorder->WaitFor([before](const FallbackRecord& record) {
      return record.replies.size() > before || !record.errors.empty();
    }));
    const FallbackRecord record = recorder->Take();
    ASSERT_TRUE(record.errors.empty()) << record.errors.front();
    ASSERT_EQ(record.replies.size(), before + 1);
    *reply = record.replies.back();
  }

  SeekTicket ticket = 1;
  std::shared_ptr<MemorySource> source;
  std::shared_ptr<FallbackRecorder> recorder;
  std::unique_ptr<FallbackDemuxer> demuxer;
  FallbackDemuxerInfo info;
};

}

TEST_P(FallbackDemuxerConformance, APortWithoutTheSlotAnswersUnimplemented) {
  if (Has(Capability::kFallbackDemuxer)) {
    GTEST_SKIP() << "port declares "
                 << CapabilityName(Capability::kFallbackDemuxer);
  }
  const std::vector<uint8_t> window = UnknownBytes();
  auto source = std::make_shared<MemorySource>(window);
  auto recorder = std::make_shared<FallbackRecorder>();
  absl::StatusOr<FallbackProbe> probe;
  absl::Status opened;
  Run([&] {
    probe = Harness().UnderTest().ProbeFallbackDemuxer(window, "clip.bin");
    opened = Harness()
                 .UnderTest()
                 .OpenFallbackDemuxer({.initial_ticket = 1, .name_hint = {}},
                                      source, recorder)
                 .status();
  });
  EXPECT_EQ(probe.status().code(), absl::StatusCode::kUnimplemented);
  EXPECT_EQ(opened.code(), absl::StatusCode::kUnimplemented);
  EXPECT_EQ(source.use_count(), 1);
  EXPECT_EQ(recorder.use_count(), 1);
  const FallbackRecord record = recorder->Take();
  EXPECT_TRUE(record.opens.empty());
  EXPECT_TRUE(record.replies.empty());
  EXPECT_TRUE(record.errors.empty());
}

TEST_P(FallbackDemuxerConformance, ProbeKnowsTheClipAndRejectsUnknownBytes) {
  LUX_PORT_REQUIRE(Capability::kFallbackDemuxer);
  const auto clip = Harness().LoadFallbackClip();
  ASSERT_TRUE(clip.ok()) << clip.status();
  const std::vector<uint8_t> unknown = UnknownBytes();
  absl::StatusOr<FallbackProbe> known;
  absl::StatusOr<FallbackProbe> again;
  absl::StatusOr<FallbackProbe> rejected;
  Run([&] {
    const Port& port = Harness().UnderTest();
    known = port.ProbeFallbackDemuxer(clip->bytes, clip->name_hint);
    again = port.ProbeFallbackDemuxer(clip->bytes, clip->name_hint);
    rejected = port.ProbeFallbackDemuxer(unknown, "");
  });
  ASSERT_TRUE(known.ok()) << known.status();
  EXPECT_TRUE(known->supported);
  EXPECT_FALSE(known->container.empty());
  ASSERT_TRUE(again.ok()) << again.status();
  EXPECT_EQ(again->supported, known->supported);
  EXPECT_EQ(again->container, known->container);
  ASSERT_TRUE(rejected.ok()) << rejected.status();
  EXPECT_FALSE(rejected->supported);
}

TEST_P(FallbackDemuxerConformance, OpenRejectsMissingRecipientsAndAZeroTicket) {
  LUX_PORT_REQUIRE(Capability::kFallbackDemuxer);
  const auto clip = Harness().LoadFallbackClip();
  ASSERT_TRUE(clip.ok()) << clip.status();
  auto source = std::make_shared<MemorySource>(clip->bytes);
  auto recorder = std::make_shared<FallbackRecorder>();
  Run([&] {
    Port& port = Harness().UnderTest();
    EXPECT_EQ(port.OpenFallbackDemuxer({.initial_ticket = 1, .name_hint = {}},
                                       nullptr, recorder)
                  .status()
                  .code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(port.OpenFallbackDemuxer({.initial_ticket = 1, .name_hint = {}},
                                       source, nullptr)
                  .status()
                  .code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(port.OpenFallbackDemuxer({.initial_ticket = 0, .name_hint = {}},
                                       source, recorder)
                  .status()
                  .code(),
              absl::StatusCode::kInvalidArgument);
  });
  EXPECT_EQ(source.use_count(), 1);
  EXPECT_EQ(recorder.use_count(), 1);
  const FallbackRecord record = recorder->Take();
  EXPECT_TRUE(record.opens.empty());
  EXPECT_TRUE(record.errors.empty());
}

TEST_P(FallbackDemuxerConformance, OpenReportsDistinctPlayableStreams) {
  LUX_PORT_REQUIRE(Capability::kFallbackDemuxer);
  const auto clip = Harness().LoadFallbackClip();
  ASSERT_TRUE(clip.ok()) << clip.status();
  Session session;
  Run([&] {
    session.Open(Harness().UnderTest(), clip->bytes, clip->name_hint);
  });
  ASSERT_NE(session.demuxer, nullptr);
  ASSERT_NO_FATAL_FAILURE(session.AwaitOpen());

  EXPECT_FALSE(session.info.container.empty());
  std::set<uint32_t> tracks;
  for (const StreamInfo& stream : session.info.streams) {
    EXPECT_TRUE(tracks.insert(stream.track_id).second)
        << "track " << stream.track_id << " is listed twice";
    EXPECT_NE(stream.type(), StreamType::kText);
    EXPECT_TRUE(stream.time_base.is_positive());
  }
  EXPECT_TRUE(session.info.seekable);
  ASSERT_TRUE(StopDemuxer(*session.demuxer).ok());
}

TEST_P(FallbackDemuxerConformance, OneGrantGivesOneBoundedDelivery) {
  LUX_PORT_REQUIRE(Capability::kFallbackDemuxer);
  const auto clip = Harness().LoadFallbackClip();
  ASSERT_TRUE(clip.ok()) << clip.status();
  Session session;
  Run([&] {
    session.Open(Harness().UnderTest(), clip->bytes, clip->name_hint);
  });
  ASSERT_NE(session.demuxer, nullptr);
  ASSERT_NO_FATAL_FAILURE(session.AwaitOpen());

  size_t grants = 0;
  for (const StreamInfo& stream : session.info.streams) {
    for (const size_t max_samples : {size_t{1}, kGrantSize}) {
      FallbackReply reply;
      ASSERT_NO_FATAL_FAILURE(
          session.Reply(stream.track_id, max_samples, &reply));
      ++grants;
      EXPECT_EQ(reply.ticket, session.ticket);
      EXPECT_EQ(reply.track_id, stream.track_id);
      ASSERT_FALSE(reply.end) << "the clip ended on its first grants";
      EXPECT_GE(reply.samples.size(), 1U);
      EXPECT_LE(reply.samples.size(), max_samples);
      for (const EncodedSample& sample : reply.samples) {
        EXPECT_EQ(sample.track_id, stream.track_id);
        EXPECT_FALSE(sample.data.empty());
      }
    }
  }
  ASSERT_TRUE(StopDemuxer(*session.demuxer).ok());
  EXPECT_EQ(session.recorder->Take().replies.size(), grants);
}

TEST_P(FallbackDemuxerConformance, GrantsFollowTheTicketRules) {
  LUX_PORT_REQUIRE(Capability::kFallbackDemuxer);
  const auto clip = Harness().LoadFallbackClip();
  ASSERT_TRUE(clip.ok()) << clip.status();
  Session session;
  Run([&] {
    session.Open(Harness().UnderTest(), clip->bytes, clip->name_hint);
  });
  ASSERT_NE(session.demuxer, nullptr);
  ASSERT_NO_FATAL_FAILURE(session.AwaitOpen());
  const uint32_t track = session.info.streams.front().track_id;
  uint32_t unknown_track = 0;
  for (const StreamInfo& stream : session.info.streams) {
    unknown_track = std::max(unknown_track, stream.track_id);
  }
  ++unknown_track;
  FallbackDemuxer& demuxer = *session.demuxer;

  EXPECT_EQ(demuxer.RequestSamples(2, track, kGrantSize).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(demuxer.RequestSamples(1, unknown_track, kGrantSize).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(demuxer.RequestSamples(1, track, 0).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(demuxer.Seek(1, MediaTime::Zero()).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(demuxer.Seek(2, MediaTime::Unknown()).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(session.recorder->Take().replies.empty());

  ASSERT_TRUE(demuxer.Seek(2, MediaTime::Zero()).ok());
  session.ticket = 2;
  EXPECT_TRUE(demuxer.RequestSamples(1, track, kGrantSize).ok());
  FallbackReply reply;
  ASSERT_NO_FATAL_FAILURE(session.Reply(track, kGrantSize, &reply));
  EXPECT_EQ(reply.ticket, 2U);
  EXPECT_EQ(reply.track_id, track);
  ASSERT_TRUE(StopDemuxer(demuxer).ok());
  EXPECT_EQ(session.recorder->Take().replies.size(), 1U);
}

TEST_P(FallbackDemuxerConformance, EveryTrackReachesEndOfStreamOnce) {
  LUX_PORT_REQUIRE(Capability::kFallbackDemuxer);
  const auto clip = Harness().LoadFallbackClip();
  ASSERT_TRUE(clip.ok()) << clip.status();
  Session session;
  Run([&] {
    session.Open(Harness().UnderTest(), clip->bytes, clip->name_hint);
  });
  ASSERT_NE(session.demuxer, nullptr);
  ASSERT_NO_FATAL_FAILURE(session.AwaitOpen());

  std::set<uint32_t> open_tracks;
  for (const StreamInfo& stream : session.info.streams) {
    open_tracks.insert(stream.track_id);
  }
  size_t samples = 0;
  for (size_t grant = 0; grant < kMaxGrants && !open_tracks.empty(); ++grant) {
    for (const StreamInfo& stream : session.info.streams) {
      if (!open_tracks.contains(stream.track_id)) {
        continue;
      }
      FallbackReply reply;
      ASSERT_NO_FATAL_FAILURE(
          session.Reply(stream.track_id, kGrantSize, &reply));
      ASSERT_EQ(reply.track_id, stream.track_id);
      samples += reply.samples.size();
      if (reply.end) {
        open_tracks.erase(stream.track_id);
      }
    }
  }
  ASSERT_TRUE(open_tracks.empty()) << "a track never reached end of stream";
  EXPECT_GT(samples, 0U);
  for (const StreamInfo& stream : session.info.streams) {
    EXPECT_EQ(
        session.demuxer->RequestSamples(1, stream.track_id, kGrantSize).code(),
        absl::StatusCode::kFailedPrecondition);
  }
  ASSERT_TRUE(StopDemuxer(*session.demuxer).ok());
  size_t ends = 0;
  for (const FallbackReply& reply : session.recorder->Take().replies) {
    ends += reply.end ? 1 : 0;
  }
  EXPECT_EQ(ends, session.info.streams.size());
}

TEST_P(FallbackDemuxerConformance, UnknownBytesEndWithOneError) {
  LUX_PORT_REQUIRE(Capability::kFallbackDemuxer);
  Session session;
  Run([&] { session.Open(Harness().UnderTest(), UnknownBytes(), ""); });
  ASSERT_NE(session.demuxer, nullptr);
  ASSERT_TRUE(session.recorder->WaitFor([](const FallbackRecord& record) {
    return !record.opens.empty() || !record.errors.empty();
  }));
  ASSERT_TRUE(StopDemuxer(*session.demuxer).ok());
  const FallbackRecord record = session.recorder->Take();
  EXPECT_TRUE(record.opens.empty());
  ASSERT_EQ(record.errors.size(), 1U);
  EXPECT_EQ(record.errors.front().code(), absl::StatusCode::kInvalidArgument);
}

TEST_P(FallbackDemuxerConformance, StopIsTheCallbackBarrier) {
  LUX_PORT_REQUIRE(Capability::kFallbackDemuxer);
  const auto clip = Harness().LoadFallbackClip();
  ASSERT_TRUE(clip.ok()) << clip.status();
  Session session;
  Run([&] {
    session.Open(Harness().UnderTest(), clip->bytes, clip->name_hint);
  });
  ASSERT_NE(session.demuxer, nullptr);
  ASSERT_NO_FATAL_FAILURE(session.AwaitOpen());
  const uint32_t track = session.info.streams.front().track_id;
  ASSERT_TRUE(session.demuxer->RequestSamples(1, track, kGrantSize).ok());

  ASSERT_TRUE(StopDemuxer(*session.demuxer).ok());
  session.recorder->RaiseBarrier();
  EXPECT_TRUE(session.demuxer->Stop().ok());
  EXPECT_EQ(session.demuxer->RequestSamples(1, track, kGrantSize).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(session.demuxer->Seek(2, MediaTime::Zero()).code(),
            absl::StatusCode::kFailedPrecondition);
  session.demuxer.reset();
  EXPECT_EQ(session.recorder->Take().after_barrier, 0U);
  EXPECT_EQ(session.source.use_count(), 1);
  EXPECT_EQ(session.recorder.use_count(), 1);
}

}
