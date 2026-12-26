#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "fake_network.h"
#include "fake_sample_source.h"
#include "gtest/gtest.h"
#include "penumbra/interface/crypto_provider.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/shared_bytes.h"
#include "player_fixture.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/events.h"
#include "umbra/player/linear_ad_playback.h"
#include "umbra/player/player.h"
#include "umbra/player/port_access.h"

namespace umbra::player::test {
namespace {

class CopyCipher final : public penumbra::Aes128Cipher {
 public:
  bool DecryptCtr(std::span<const uint8_t> counter,
                  std::span<const uint8_t> input,
                  std::span<uint8_t> output) override {
    static_cast<void>(counter);
    std::ranges::copy(input, output.begin());
    return true;
  }
  bool DecryptCbc(std::span<const uint8_t> iv, std::span<const uint8_t> input,
                  std::span<uint8_t> output) override {
    static_cast<void>(iv);
    std::ranges::copy(input, output.begin());
    return true;
  }
};

class CopyProvider final : public penumbra::CryptoProvider {
 public:
  std::unique_ptr<penumbra::Aes128CbcDecryptor> CreateAes128CbcDecryptor(
      std::span<const uint8_t> key, std::span<const uint8_t> iv) override {
    static_cast<void>(key);
    static_cast<void>(iv);
    return nullptr;
  }
  std::unique_ptr<penumbra::Aes128Cipher> CreateAes128Cipher(
      std::span<const uint8_t> key) override {
    return key.size() == 16 ? std::make_unique<CopyCipher>() : nullptr;
  }
};

constexpr std::array<uint8_t, 16> kKeyId = {0, 1, 2,  3,  4,  5,  6,  7,
                                            8, 9, 10, 11, 12, 13, 14, 15};

std::string Encoded(std::span<const uint8_t> bytes) {
  return absl::WebSafeBase64Escape(std::string_view(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

std::string Licence() {
  const std::array<uint8_t, 16> key = {9, 9, 9, 9, 9, 9, 9, 9,
                                       9, 9, 9, 9, 9, 9, 9, 9};
  return absl::StrCat(R"({"keys":[{"kty":"oct","kid":")", Encoded(kKeyId),
                      R"(","k":")", Encoded(key), R"("}],"type":"temporary"})");
}

bool HasUsableKey(const DrmSessionInfo& session) {
  return std::ranges::any_of(
      session.key_statuses, [](const KeyStatusEntry& entry) {
        return std::ranges::equal(entry.key_id, kKeyId) &&
               entry.status == KeyStatus::kUsable;
      });
}

class DrmEventsPlayerTest : public PlayerFixture {
 protected:
  void StartEncrypted(bool seekable_on_resume = false) {
    port_.SetCryptoProvider(std::make_shared<CopyProvider>());
    const std::string licence = Licence();
    penumbra::test::HttpScript script;
    script.chunks.push_back(
        {.data = penumbra::SharedBytes::Copy(
             std::vector<uint8_t>(licence.begin(), licence.end())),
         .arrival_time = absl::ZeroDuration()});
    ASSERT_TRUE(port_.Http().SetScript(std::move(script)).ok());
    Create();
    Do([this] {
      ASSERT_FALSE(player_->settings()
                       .Set("drm.servers.org_w3_clearkey",
                            std::string("https://license.test/clearkey"))
                       .has_value());
      status_subscription_ = player_->AddEventListener<KeyStatusChangeEvent>(
          [this](const KeyStatusChangeEvent& event) {
            statuses_.push_back(event.session);
          });
      update_subscription_ = player_->AddEventListener<DrmSessionUpdateEvent>(
          [this](const DrmSessionUpdateEvent& event) {
            updates_.push_back(event.session);
          });
    });
    SetSrc("https://example.test/encrypted.mp4");
    source_->description.seekable_on_resume = seekable_on_resume;
    source_->encryption =
        penumbra::EncryptionInfo{.scheme = penumbra::EncryptionScheme::kCenc,
                                 .key_id = kKeyId,
                                 .iv = std::vector<uint8_t>(8, 1),
                                 .subsamples = {},
                                 .pattern = std::nullopt};
    Open();
    Preroll();
    DeliverQueued();
  }

  void ExchangeLicence() {
    for (int attempt = 0; attempt < 8; ++attempt) {
      Do([this] { static_cast<void>(port_.Http().Pump()); });
    }
    Dispatch();
  }

  Subscription status_subscription_;
  Subscription update_subscription_;
  std::vector<DrmSessionInfo> statuses_;
  std::vector<DrmSessionInfo> updates_;
};

TEST_F(DrmEventsPlayerTest, AClearCreativeDoesNotHideThatTheLoadIsProtected) {
  StartEncrypted(true);
  Do([this] { EXPECT_FALSE(internal::ShowsProtectedContent(*player_)); });
  ExchangeLicence();
  Do([this] { EXPECT_TRUE(internal::ShowsProtectedContent(*player_)); });
  auto creative = std::make_shared<pipeline::test::SourceControl>();
  creative->description = source_->description;
  creative->description.duration = penumbra::MediaTime::FromSeconds(10);
  source_factory_ = [creative](std::string_view) {
    return std::make_unique<pipeline::test::FakeSampleSource>(creative);
  };
  Do([this] { ASSERT_TRUE(internal::StartLinearAd(*player_, "ad.mp4")); });
  Do([&creative] { creative->CompleteOpen(); });
  Preroll();
  Do([this] {
    EXPECT_TRUE(internal::ShowsProtectedContent(*player_));
    internal::EndLinearAd(*player_);
    EXPECT_TRUE(internal::ShowsProtectedContent(*player_));
  });
  SetSrc("https://example.test/clear.mp4");
  Do([this] { EXPECT_FALSE(internal::ShowsProtectedContent(*player_)); });
}

TEST_F(DrmEventsPlayerTest, ReportsTheSessionUpdateAndKeyStatuses) {
  StartEncrypted();
  Dispatch();
  EXPECT_TRUE(updates_.empty());
  ASSERT_FALSE(port_.Http().Requests().empty());
  ExchangeLicence();
  ASSERT_EQ(updates_.size(), 1U);
  EXPECT_EQ(updates_[0].key_system, "org.w3.clearkey");
  EXPECT_FALSE(updates_[0].session_id.empty());
  EXPECT_TRUE(HasUsableKey(updates_[0]));
  ASSERT_FALSE(statuses_.empty());
  EXPECT_EQ(statuses_.back().key_system, "org.w3.clearkey");
  EXPECT_EQ(statuses_.back().session_id, updates_[0].session_id);
  EXPECT_TRUE(HasUsableKey(statuses_.back()));
}

TEST_F(DrmEventsPlayerTest, ClearStreamsReportNoDrmEvents) {
  Create();
  Do([this] {
    status_subscription_ = player_->AddEventListener<KeyStatusChangeEvent>(
        [this](const KeyStatusChangeEvent& event) {
          statuses_.push_back(event.session);
        });
    update_subscription_ = player_->AddEventListener<DrmSessionUpdateEvent>(
        [this](const DrmSessionUpdateEvent& event) {
          updates_.push_back(event.session);
        });
  });
  SetSrc("https://example.test/clear.mp4");
  Open();
  Preroll();
  DeliverQueued();
  Dispatch();
  EXPECT_TRUE(statuses_.empty());
  EXPECT_TRUE(updates_.empty());
}

TEST(DrmEventsTest, KeyStatusNamesFollowEme) {
  EXPECT_EQ(KeyStatusChangeEvent::kName, "keystatuschange");
  EXPECT_EQ(DrmSessionUpdateEvent::kName, "drmsessionupdate");
  EXPECT_EQ(KeyStatusName(KeyStatus::kUsable), "usable");
  EXPECT_EQ(KeyStatusName(KeyStatus::kExpired), "expired");
  EXPECT_EQ(KeyStatusName(KeyStatus::kReleased), "released");
  EXPECT_EQ(KeyStatusName(KeyStatus::kOutputRestricted), "output-restricted");
  EXPECT_EQ(KeyStatusName(KeyStatus::kOutputDownscaled), "output-downscaled");
  EXPECT_EQ(KeyStatusName(KeyStatus::kStatusPending), "status-pending");
  EXPECT_EQ(KeyStatusName(KeyStatus::kInternalError), "internal-error");
}

}
}
