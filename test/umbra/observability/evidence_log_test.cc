#include "umbra/observability/evidence_log.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/port_types.h"
#include "umbra/base/test_support/fake_tick_clock.h"

namespace umbra::observability {
namespace {

using penumbra::EvidenceKind;
using penumbra::EvidenceRecord;
using penumbra::kEvidenceUnknown;

EvidenceRecord Numbered(uint32_t producer, int64_t number) {
  EvidenceRecord record;
  record.kind = EvidenceKind::kVideoPresented;
  record.track_id = producer;
  record.count = number;
  return record;
}

TEST(EvidenceLogTest, StampsARecordThatHasNoTime) {
  base::FakeTickClock clock;
  clock.Advance(absl::Milliseconds(5));
  EvidenceLog log(clock, 8);
  log.Record(Numbered(1, 0));
  clock.Advance(absl::Microseconds(250));
  log.Record(Numbered(1, 1));
  std::vector<EvidenceRecord> records;
  EXPECT_EQ(log.Drain(records), 2U);
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records[0].monotonic_ns, 5'000'000);
  EXPECT_EQ(records[1].monotonic_ns, 5'250'000);
}

TEST(EvidenceLogTest, KeepsATimeThatTheProducerMeasured) {
  base::FakeTickClock clock;
  clock.Advance(absl::Seconds(1));
  EvidenceLog log(clock, 8);
  EvidenceRecord record = Numbered(1, 0);
  record.monotonic_ns = 42;
  log.Record(record);
  std::vector<EvidenceRecord> records;
  log.Drain(records);
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].monotonic_ns, 42);
}

TEST(EvidenceLogTest, AProducerPlacesAnInstantItMeasuredOnTheLogsClock) {
  base::FakeTickClock clock;
  clock.Advance(absl::Milliseconds(20));
  EvidenceLog log(clock, 8);
  const penumbra::EvidenceRecorder& recorder = log;
  EXPECT_EQ(recorder.NowNs(), 20'000'000);
  constexpr int64_t kDisplayedBeforeNowNs = 4'000'000;
  EvidenceRecord record = Numbered(1, 0);
  record.kind = EvidenceKind::kVideoDisplayed;
  record.monotonic_ns = recorder.NowNs() - kDisplayedBeforeNowNs;
  log.Record(record);
  log.Record(Numbered(1, 1));
  std::vector<EvidenceRecord> records;
  log.Drain(records);
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records[0].monotonic_ns, 16'000'000);
  EXPECT_EQ(records[1].monotonic_ns, 20'000'000);
}

TEST(EvidenceLogTest, DrainsInTheOrderRecordsEntered) {
  const base::FakeTickClock clock;
  EvidenceLog log(clock, 16);
  for (int64_t number = 0; number < 10; ++number) {
    log.Record(Numbered(1, number));
  }
  std::vector<EvidenceRecord> records;
  EXPECT_EQ(log.Drain(records), 10U);
  ASSERT_EQ(records.size(), 10U);
  for (int64_t number = 0; number < 10; ++number) {
    EXPECT_EQ(records[static_cast<size_t>(number)].count, number);
  }
  EXPECT_EQ(log.Drain(records), 0U);
  EXPECT_EQ(records.size(), 10U);
}

TEST(EvidenceLogTest, DrainAppendsToWhatTheCallerHolds) {
  const base::FakeTickClock clock;
  EvidenceLog log(clock, 8);
  std::vector<EvidenceRecord> records;
  records.push_back(Numbered(9, 99));
  log.Record(Numbered(1, 0));
  EXPECT_EQ(log.Drain(records), 1U);
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records[0].count, 99);
  EXPECT_EQ(records[1].count, 0);
}

TEST(EvidenceLogTest, CapacityIsAPowerOfTwoWithinBounds) {
  const base::FakeTickClock clock;
  EXPECT_EQ(EvidenceLog(clock, 0).Capacity(), 2U);
  EXPECT_EQ(EvidenceLog(clock, 5).Capacity(), 8U);
  EXPECT_EQ(EvidenceLog(clock, 4096).Capacity(), 4096U);
  EXPECT_EQ(EvidenceLog(clock, EvidenceLog::kDefaultCapacity).Capacity(),
            EvidenceLog::kDefaultCapacity);
}

TEST(EvidenceLogTest, AFullLogCountsWhatItRefusesAndReportsItOnce) {
  base::FakeTickClock clock;
  clock.Advance(absl::Milliseconds(1));
  EvidenceLog log(clock, 4);
  for (int64_t number = 0; number < 7; ++number) {
    log.Record(Numbered(1, number));
  }
  EXPECT_EQ(log.Recorded(), 4U);
  EXPECT_EQ(log.Lost(), 3U);
  clock.Advance(absl::Milliseconds(1));
  std::vector<EvidenceRecord> records;
  EXPECT_EQ(log.Drain(records), 5U);
  ASSERT_EQ(records.size(), 5U);
  for (int64_t number = 0; number < 4; ++number) {
    EXPECT_EQ(records[static_cast<size_t>(number)].count, number);
  }
  EXPECT_EQ(records[4].kind, EvidenceKind::kLost);
  EXPECT_EQ(records[4].count, 3);
  EXPECT_EQ(records[4].monotonic_ns, 2'000'000);
  records.clear();
  EXPECT_EQ(log.Drain(records), 0U);
  EXPECT_TRUE(records.empty());
  EXPECT_EQ(log.Lost(), 3U);
}

TEST(EvidenceLogTest, AcceptsRecordsAgainAfterADrain) {
  const base::FakeTickClock clock;
  EvidenceLog log(clock, 4);
  std::vector<EvidenceRecord> records;
  int64_t next = 0;
  for (int round = 0; round < 50; ++round) {
    for (int index = 0; index < 3; ++index) {
      log.Record(Numbered(1, next));
      ++next;
    }
    EXPECT_EQ(log.Drain(records), 3U);
  }
  ASSERT_EQ(records.size(), 150U);
  for (int64_t number = 0; number < 150; ++number) {
    EXPECT_EQ(records[static_cast<size_t>(number)].count, number);
  }
  EXPECT_EQ(log.Lost(), 0U);
}

TEST(EvidenceLogTest, ARefusedRecordNeverReplacesAStoredOne) {
  const base::FakeTickClock clock;
  EvidenceLog log(clock, 2);
  log.Record(Numbered(1, 0));
  log.Record(Numbered(1, 1));
  log.Record(Numbered(1, 2));
  std::vector<EvidenceRecord> records;
  log.Drain(records);
  ASSERT_EQ(records.size(), 3U);
  EXPECT_EQ(records[0].count, 0);
  EXPECT_EQ(records[1].count, 1);
  EXPECT_EQ(records[2].kind, EvidenceKind::kLost);
  EXPECT_EQ(records[2].count, 1);
}

TEST(EvidenceLogTest, IsARecorderThatAPlayerConfigurationCanCarry) {
  const auto log = std::make_shared<EvidenceLog>(8);
  penumbra::PlayerConfig config;
  config.evidence = log;
  config.evidence->Record(Numbered(1, 7));
  std::vector<EvidenceRecord> records;
  EXPECT_EQ(log->Drain(records), 1U);
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].count, 7);
  EXPECT_NE(records[0].monotonic_ns, kEvidenceUnknown);
}

TEST(EvidenceLogTest,
     ConcurrentProducersKeepTheirOrderAndEveryRecordIsCounted) {
  constexpr uint32_t kProducers = 3;
  constexpr int64_t kPerProducer = 20'000;
  EvidenceLog log(64);
  std::atomic<uint32_t> finished{0};
  std::vector<std::thread> producers;
  producers.reserve(kProducers);
  for (uint32_t producer = 0; producer < kProducers; ++producer) {
    producers.emplace_back([&log, &finished, producer] {
      for (int64_t number = 0; number < kPerProducer; ++number) {
        log.Record(Numbered(producer, number));
      }
      finished.fetch_add(1, std::memory_order_release);
    });
  }
  std::vector<EvidenceRecord> records;
  while (finished.load(std::memory_order_acquire) < kProducers) {
    log.Drain(records);
  }
  for (std::thread& producer : producers) {
    producer.join();
  }
  log.Drain(records);

  std::array<int64_t, kProducers> last{};
  last.fill(-1);
  int64_t stored = 0;
  int64_t lost = 0;
  for (const EvidenceRecord& record : records) {
    if (record.kind == EvidenceKind::kLost) {
      lost += record.count;
      continue;
    }
    ASSERT_LT(record.track_id, kProducers);
    EXPECT_GT(record.count, last.at(record.track_id));
    last.at(record.track_id) = record.count;
    EXPECT_NE(record.monotonic_ns, kEvidenceUnknown);
    ++stored;
  }
  EXPECT_EQ(stored + lost, int64_t{kProducers} * kPerProducer);
  EXPECT_EQ(static_cast<int64_t>(log.Recorded()), stored);
  EXPECT_EQ(static_cast<int64_t>(log.Lost()), lost);
}

}
}
