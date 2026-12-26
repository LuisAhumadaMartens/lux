#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "c_api_test_support.h"
#include "fake_port.h"
#include "fake_sample_source.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "theme_test_support.h"
#include "umbra/base/json.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"
#include "umbra/c_api/testing.h"
#include "umbra/c_api/theme_store.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/source_router.h"
#include "umbra/player/text_track.h"
#include "umbra/settings/store.h"
#include "umbra/theme/bundle.h"
#include "umbra/theme/embedded_themes.h"
#include "umbra/theme/store.h"
#include "umbra/theme/theme_files.h"

extern "C" int UseDuskTheme(lux_handle player, const uint8_t* bundle,
                            size_t bundle_size);

namespace {

using Json = umbra::base::JsonValue;
using umbra::theme::testing_support::RecordingProvider;

constexpr std::string_view kUrl = "https://example.test/a.mp4";
constexpr std::string_view kClassic = "cat.lux.theme.classic";
constexpr std::string_view kEdge = "cat.lux.theme.edge";
constexpr std::string_view kDusk = "cat.example.theme.dusk";
constexpr uint32_t kThemeBits = (1U << LUX_UI_SECTION_THEME_PALETTE) |
                                (1U << LUX_UI_SECTION_THEME_TOKENS) |
                                (1U << LUX_UI_SECTION_THEME_ICONS) |
                                (1U << LUX_UI_SECTION_THEME_ANIMATIONS) |
                                (1U << LUX_UI_SECTION_THEME_SURFACES);

std::string ReadOfficial(std::string_view name) {
  std::ifstream file(std::string(LUX_OFFICIAL_THEMES) + "/" + std::string(name),
                     std::ios::binary);
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}

void Replace(std::string& text, std::string_view from, std::string_view to,
             std::size_t start = 0) {
  const std::size_t found = text.find(from, start);
  ASSERT_NE(found, std::string::npos) << from;
  text.replace(found, from.size(), to);
}

umbra::theme::ThemeFiles Files(std::string_view id, std::string_view version) {
  std::vector<umbra::theme::Diagnostic> diagnostics;
  std::optional<umbra::theme::ThemeFiles> files =
      umbra::theme::UnpackBundle(ReadOfficial("classic.lux"), diagnostics);
  EXPECT_TRUE(files.has_value());
  umbra::theme::ThemeFiles theme =
      std::move(files).value_or(umbra::theme::ThemeFiles{});
  Replace(theme["theme.json"], kClassic, id);
  Replace(theme["theme.json"], R"("version":"1.0.0")",
          R"("version":")" + std::string(version) + "\"");
  return theme;
}

std::string Pack(const umbra::theme::ThemeFiles& files) {
  std::vector<umbra::theme::Diagnostic> diagnostics;
  std::optional<std::string> bundle =
      umbra::theme::PackBundle(files, diagnostics);
  EXPECT_TRUE(bundle.has_value());
  return std::move(bundle).value_or(std::string());
}

std::string Bundle(std::string_view id, std::string_view version) {
  return Pack(Files(id, version));
}

std::string WithLightText(std::string_view id, std::string_view version,
                          std::string_view colour) {
  umbra::theme::ThemeFiles files = Files(id, version);
  std::string& scheme = files["tokens/scheme-light.tokens.json"];
  Replace(scheme, "{color.neutral.900}", colour,
          scheme.find("\"text_primary\""));
  return Pack(files);
}

penumbra::StreamConfig VideoStreamConfig() {
  penumbra::StreamConfig stream;
  stream.info.track_id = 7;
  stream.info.codec = penumbra::CodecId::kH264;
  stream.info.codec_string = "avc1.64001f";
  stream.info.time_base = penumbra::Rational::Of(1, 1000);
  penumbra::VideoInfo video;
  video.coded_width = 640;
  video.coded_height = 360;
  video.display_width = 640;
  video.display_height = 360;
  stream.info.format = video;
  return stream;
}

class CApiThemeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    umbra::c_api::testing::SetPlayerCreator([this](umbra::player::PlayerOptions
                                                       options) {
      auto control = std::make_shared<lux::test::OptionsRunner>(options);
      ports_.push_back(std::make_shared<penumbra::test::FakePort>(control));
      umbra::player::internal::PlayerDependencies dependencies;
      dependencies.factory = lux::test::BorrowFactory(*ports_.back());
      dependencies.capabilities = lux::test::BorrowCapabilities(*ports_.back());
      dependencies.resolve_source =
          [this](std::string_view, umbra::player::TextTrackList*,
                 const umbra::player::internal::TextTrackRoutingOptions&,
                 const std::vector<std::string>&, bool,
                 const umbra::pipeline::CmcdOptions&, std::size_t,
                 const std::optional<umbra::settings::Snapshot>&) {
            return std::make_unique<umbra::pipeline::test::FakeSampleSource>(
                source_);
          };
      return umbra::player::internal::PlayerAccess::Create(
          std::move(options), control, std::move(dependencies));
    });
    player_ = CreatePlayer();
    ASSERT_EQ(umbra::c_api::internal::InstallThemeStore(
                  player_, umbra::theme::MakeRuntimeThemeStore(
                               umbra::theme::EmbeddedThemes(), crypto_)),
              LUX_STATUS_OK);
  }

  void TearDown() override {
    if (player_ != 0) {
      EXPECT_EQ(lux_player_destroy(player_), LUX_STATUS_OK);
    }
    umbra::c_api::testing::SetPlayerCreator({});
  }

  lux_handle CreatePlayer() {
    lux_player_config config{};
    config.struct_size = sizeof(config);
    config.notify = [](void* data) { ++*static_cast<int*>(data); };
    config.user_data = &notifications_;
    lux_handle handle = 0;
    EXPECT_EQ(lux_player_create(&config, &handle), LUX_STATUS_OK);
    return handle;
  }

  [[nodiscard]] lux_status TryCreateUi(lux_ui_handle* ui) const {
    lux_ui_config config{};
    config.struct_size = sizeof(config);
    config.layout = LUX_UI_LAYOUT_DESKTOP;
    config.draws_theme_layout = 1;
    return lux_ui_create(player_, &config, ui);
  }

  [[nodiscard]] lux_ui_handle CreateUi() const {
    lux_ui_handle ui = 0;
    EXPECT_EQ(TryCreateUi(&ui), LUX_STATUS_OK);
    EXPECT_NE(ui, 0U);
    return ui;
  }

  static lux_ui_frame Take(lux_ui_handle ui) {
    lux_ui_frame frame{};
    frame.struct_size = sizeof(frame);
    EXPECT_EQ(lux_ui_take_frame(ui, &frame), LUX_STATUS_OK);
    return frame;
  }

  static std::string Read(lux_ui_handle ui, uint32_t section) {
    size_t size = 0;
    EXPECT_EQ(lux_ui_read_section(ui, section, nullptr, &size),
              LUX_STATUS_BUFFER_TOO_SMALL);
    std::string text(size, '\0');
    EXPECT_EQ(lux_ui_read_section(ui, section, text.data(), &size),
              LUX_STATUS_OK);
    return text;
  }

  static std::string Tokens(lux_ui_handle ui) {
    const std::string text = Read(ui, LUX_UI_SECTION_THEME_TOKENS);
    const std::size_t body = text.find("\"schema\"");
    EXPECT_NE(body, std::string::npos);
    return body == std::string::npos ? std::string() : text.substr(body);
  }

  static void ReportLightScheme(lux_ui_handle ui) {
    lux_ui_contexts contexts{};
    contexts.struct_size = sizeof(contexts);
    contexts.scheme = LUX_UI_SCHEME_LIGHT;
    ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  }

  static Json Parsed(const std::string& text) {
    absl::StatusOr<Json> parsed =
        umbra::base::ParseJson(text, umbra::base::JsonLimits{});
    EXPECT_TRUE(parsed.ok()) << text;
    return parsed.ok() ? *std::move(parsed) : Json{};
  }

  static std::string StringOf(const Json* value) {
    const auto* text =
        value == nullptr ? nullptr : std::get_if<std::string>(&value->value);
    return text == nullptr ? std::string() : *text;
  }

  static std::optional<bool> BoolOf(const Json* value) {
    const auto* flag =
        value == nullptr ? nullptr : std::get_if<bool>(&value->value);
    return flag == nullptr ? std::nullopt : std::optional<bool>(*flag);
  }

  static std::string ThemeOf(lux_ui_handle ui) {
    return StringOf(
        Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE)).Find("theme"));
  }

  static std::string LayoutOf(lux_ui_handle ui) {
    return StringOf(Parsed(Read(ui, LUX_UI_SECTION_LAYOUT)).Find("name"));
  }

  static std::string ReportTextOf(lux_handle player) {
    size_t size = 0;
    const lux_status probe = lux_theme_read_report(player, nullptr, &size);
    if (size == 0) {
      EXPECT_EQ(probe, LUX_STATUS_OK);
      return {};
    }
    EXPECT_EQ(probe, LUX_STATUS_BUFFER_TOO_SMALL);
    std::string text(size, '\0');
    EXPECT_EQ(lux_theme_read_report(player, text.data(), &size), LUX_STATUS_OK);
    EXPECT_EQ(size, text.size());
    return text;
  }

  [[nodiscard]] std::string ReportText() const { return ReportTextOf(player_); }

  [[nodiscard]] Json Report() const { return Parsed(ReportText()); }

  static bool Reports(const Json& report, std::string_view rule) {
    const Json* listed = report.Find("diagnostics");
    const auto* diagnostics =
        listed == nullptr ? nullptr : std::get_if<Json::Array>(&listed->value);
    if (diagnostics == nullptr) {
      return false;
    }
    return std::ranges::any_of(*diagnostics, [rule](const Json& diagnostic) {
      return StringOf(diagnostic.Find("rule")) == rule;
    });
  }

  static lux_theme_registration Registration(const std::string& bundle,
                                             uint32_t flags = 0,
                                             const std::string& digest = {}) {
    lux_theme_registration registration{};
    registration.struct_size = sizeof(registration);
    registration.flags = flags;
    registration.bundle = BytesOf(bundle);
    registration.bundle_size = bundle.size();
    registration.expected_digest = digest.empty() ? nullptr : digest.data();
    registration.expected_digest_size = digest.size();
    return registration;
  }

  static const uint8_t* BytesOf(const std::string& text) {
    return reinterpret_cast<const uint8_t*>(text.data());
  }

  [[nodiscard]] bool Register(const std::string& bundle, uint32_t flags = 0,
                              const std::string& digest = {}) const {
    const lux_theme_registration registration =
        Registration(bundle, flags, digest);
    uint8_t registered = 7;
    EXPECT_EQ(lux_theme_register(player_, &registration, &registered),
              LUX_STATUS_OK);
    return registered == 1;
  }

  void Set(std::string_view key, std::string_view value) const {
    ASSERT_EQ(lux_settings_set_app(player_, key.data(), key.size(),
                                   value.data(), value.size()),
              LUX_STATUS_OK)
        << key;
  }

  void Select(std::string_view id) const { Set("ui.theme.id", id); }

  [[nodiscard]] std::string Setting(std::string_view key) const {
    std::array<char, 128> value{};
    std::size_t size = value.size();
    EXPECT_EQ(
        lux_settings_get(player_, key.data(), key.size(), value.data(), &size),
        LUX_STATUS_OK)
        << key;
    return {value.data(), std::min(size, value.size())};
  }

  [[nodiscard]] bool HasEvent() const {
    lux_event event{};
    event.struct_size = sizeof(event);
    uint8_t available = 0;
    EXPECT_EQ(lux_player_poll_event(player_, &event, &available),
              LUX_STATUS_OK);
    return available != 0;
  }

  void StartPlayback(lux_ui_handle ui) {
    source_->description.streams = {VideoStreamConfig()};
    source_->description.duration = penumbra::MediaTime::FromSeconds(60);
    ASSERT_EQ(lux_player_set_source(player_, kUrl.data(), kUrl.size()),
              LUX_STATUS_OK);
    source_->CompleteOpen();
    Take(ui);
    penumbra::test::FakePlayer* port_player = ports_.back()->LatestPlayer();
    ASSERT_NE(port_player, nullptr);
    ASSERT_TRUE(port_player->RequestData(7, 3).ok());
    const auto pending = source_->queued;
    source_->queued.clear();
    for (const auto& request : pending) {
      if (request.ticket == port_player->Ticket()) {
        source_->Deliver(request);
      }
    }
    ASSERT_TRUE(port_player->EmitState(penumbra::PlayerState::kReady).ok());
    ASSERT_EQ(lux_player_play(player_), LUX_STATUS_OK);
    Take(ui);
    while (HasEvent()) {
    }
  }

  std::vector<std::shared_ptr<penumbra::test::FakePort>> ports_;
  std::shared_ptr<RecordingProvider> crypto_ =
      std::make_shared<RecordingProvider>();
  lux_handle player_ = 0;
  int notifications_ = 0;
  std::shared_ptr<umbra::pipeline::test::SourceControl> source_ =
      std::make_shared<umbra::pipeline::test::SourceControl>();
};

TEST_F(CApiThemeTest, SettingTheThemeIdSwitchesTheThemeBetweenTwoFrames) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kClassic);
  EXPECT_EQ(LayoutOf(ui), "two_row");
  const int before = notifications_;

  Select(kEdge);

  EXPECT_GT(notifications_, before);
  const lux_ui_frame frame = Take(ui);
  EXPECT_NE(frame.changed_sections & (1U << LUX_UI_SECTION_THEME_PALETTE), 0U);
  EXPECT_NE(frame.changed_sections & (1U << LUX_UI_SECTION_THEME_SURFACES), 0U);
  EXPECT_NE(frame.changed_sections & (1U << LUX_UI_SECTION_LAYOUT), 0U);
  EXPECT_EQ(ThemeOf(ui), kEdge);
  EXPECT_EQ(LayoutOf(ui), "edge");
  const Json report = Report();
  EXPECT_EQ(StringOf(report.Find("operation")), "selection");
  EXPECT_EQ(BoolOf(report.Find("applied")), true);
  EXPECT_EQ(StringOf(report.Find("id")), kEdge);
  EXPECT_EQ(report.Find("registered"), nullptr);

  Select("");
  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kClassic);
  EXPECT_EQ(LayoutOf(ui), "two_row");
}

TEST_F(CApiThemeTest, ALiveSwitchReplacesTheSettingsOfTheTheme) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_EQ(Setting("ui.time.mode"), "elapsed_total");

  Select(kEdge);
  EXPECT_EQ(Setting("ui.time.mode"), "remaining");

  Select("");
  EXPECT_EQ(Setting("ui.time.mode"), "elapsed_total");
}

TEST_F(CApiThemeTest, ThemeOptionsApplyLive) {
  Select(kEdge);
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  const std::string blue = Tokens(ui);

  Set("ui.theme.options", "accent=amber");

  const lux_ui_frame frame = Take(ui);
  EXPECT_NE(frame.changed_sections & (1U << LUX_UI_SECTION_THEME_TOKENS), 0U);
  EXPECT_TRUE(Tokens(ui) != blue);
  EXPECT_EQ(ThemeOf(ui), kEdge);
}

TEST_F(CApiThemeTest, AnUnknownThemeIdKeepsTheCurrentThemeAndSaysWhy) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  const std::string tokens = Tokens(ui);

  Select("cat.example.theme.nowhere");

  EXPECT_EQ(Take(ui).changed_sections & kThemeBits, 0U);
  EXPECT_EQ(ThemeOf(ui), kClassic);
  EXPECT_TRUE(Tokens(ui) == tokens);
  const Json report = Report();
  EXPECT_EQ(StringOf(report.Find("operation")), "selection");
  EXPECT_EQ(BoolOf(report.Find("applied")), false);
  EXPECT_EQ(StringOf(report.Find("id")), "cat.example.theme.nowhere");
  EXPECT_TRUE(Reports(report, "theme.registry.unknown")) << ReportText();

  Select(kEdge);
  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kEdge);
}

TEST_F(CApiThemeTest, AUiIsRefusedWithTheReasonWhenItsThemeIsUnknown) {
  Select(kDusk);
  lux_ui_handle ui = 9;
  EXPECT_EQ(TryCreateUi(&ui), LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(ui, 0U);
  const Json report = Report();
  EXPECT_EQ(BoolOf(report.Find("applied")), false);
  EXPECT_EQ(StringOf(report.Find("id")), kDusk);
  EXPECT_TRUE(Reports(report, "theme.registry.unknown")) << ReportText();
}

TEST_F(CApiThemeTest, SwitchingDuringPlaybackLeavesThePipelineAlone) {
  const lux_ui_handle ui = CreateUi();
  StartPlayback(ui);
  const penumbra::test::FakePlayer* playing = ports_.back()->LatestPlayer();
  uint8_t paused = 1;
  ASSERT_EQ(lux_player_get_paused(player_, &paused), LUX_STATUS_OK);
  ASSERT_EQ(paused, 0);
  const std::size_t requests = source_->queued.size();

  Select(kEdge);
  Take(ui);

  EXPECT_EQ(ThemeOf(ui), kEdge);
  EXPECT_FALSE(HasEvent());
  EXPECT_EQ(ports_.back()->LatestPlayer(), playing);
  EXPECT_EQ(source_->queued.size(), requests);
  ASSERT_EQ(lux_player_get_paused(player_, &paused), LUX_STATUS_OK);
  EXPECT_EQ(paused, 0);
}

TEST_F(CApiThemeTest, RegisterValidatesItsArguments) {
  const std::string bundle = Bundle(kDusk, "1.0.0");
  lux_theme_registration registration = Registration(bundle);
  uint8_t registered = 7;
  EXPECT_EQ(lux_theme_register(0, &registration, &registered),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(registered, 0);
  EXPECT_EQ(lux_theme_register(player_, nullptr, &registered),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_theme_register(player_, &registration, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  registration.struct_size = sizeof(registration) - 1U;
  EXPECT_EQ(lux_theme_register(player_, &registration, &registered),
            LUX_STATUS_INVALID_ARGUMENT);
  registration = Registration(bundle, 4U);
  EXPECT_EQ(lux_theme_register(player_, &registration, &registered),
            LUX_STATUS_INVALID_ARGUMENT);
  registration = Registration(bundle);
  registration.bundle = nullptr;
  EXPECT_EQ(lux_theme_register(player_, &registration, &registered),
            LUX_STATUS_INVALID_ARGUMENT);
  registration = Registration(bundle);
  registration.bundle_size = 0;
  EXPECT_EQ(lux_theme_register(player_, &registration, &registered),
            LUX_STATUS_INVALID_ARGUMENT);
  registration = Registration(bundle);
  registration.expected_digest_size = 64;
  EXPECT_EQ(lux_theme_register(player_, &registration, &registered),
            LUX_STATUS_INVALID_ARGUMENT);
  registration = Registration(bundle);
  registration.expected_digest = "";
  EXPECT_EQ(lux_theme_register(player_, &registration, &registered),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(registered, 0);
  EXPECT_TRUE(ReportText().empty());
}

TEST_F(CApiThemeTest, ReadReportValidatesItsArguments) {
  size_t size = 4;
  EXPECT_EQ(lux_theme_read_report(0, nullptr, &size),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_theme_read_report(player_, nullptr, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_theme_read_report(player_, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  size = 0;
  EXPECT_EQ(lux_theme_read_report(player_, nullptr, &size), LUX_STATUS_OK);
  EXPECT_EQ(size, 0U);
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0")));
  std::string small(4, '\0');
  size = small.size();
  EXPECT_EQ(lux_theme_read_report(player_, small.data(), &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_GT(size, small.size());
}

TEST_F(CApiThemeTest, ARegisteredThemeIsReportedAndSelectedLive) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);

  ASSERT_TRUE(Register(Bundle(kDusk, "1.2.0"))) << ReportText();

  Json report = Report();
  EXPECT_EQ(StringOf(report.Find("operation")), "registration");
  EXPECT_EQ(BoolOf(report.Find("registered")), true);
  EXPECT_EQ(BoolOf(report.Find("applied")), false);
  EXPECT_EQ(StringOf(report.Find("id")), kDusk);
  EXPECT_EQ(StringOf(report.Find("version")), "1.2.0");
  EXPECT_EQ(Take(ui).changed_sections & kThemeBits, 0U);
  EXPECT_EQ(ThemeOf(ui), kClassic);

  Select(kDusk);

  EXPECT_NE(Take(ui).changed_sections & (1U << LUX_UI_SECTION_THEME_PALETTE),
            0U);
  EXPECT_EQ(ThemeOf(ui), kDusk);
  report = Report();
  EXPECT_EQ(StringOf(report.Find("operation")), "selection");
  EXPECT_EQ(BoolOf(report.Find("applied")), true);
}

TEST_F(CApiThemeTest, TheDesignGuideSampleRegistersAndSelectsItsTheme) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  const std::string refused = "not a bundle";
  EXPECT_EQ(UseDuskTheme(player_, BytesOf(refused), refused.size()), 0);
  EXPECT_EQ(ThemeOf(ui), kClassic);

  const std::string bundle = Bundle("com.example.theme.dusk", "1.0.0");
  EXPECT_EQ(UseDuskTheme(player_, BytesOf(bundle), bundle.size()), 1);

  Take(ui);
  EXPECT_EQ(ThemeOf(ui), "com.example.theme.dusk");
  EXPECT_EQ(BoolOf(Report().Find("applied")), true);
  EXPECT_EQ(lux_ui_destroy(ui), LUX_STATUS_OK);
}

TEST_F(CApiThemeTest, AUiCanStartWithAThemeRegisteredBeforeIt) {
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << ReportText();
  Select(kDusk);
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kDusk);
  EXPECT_EQ(LayoutOf(ui), "two_row");
}

TEST_F(CApiThemeTest, ASelectionMadeBeforeItsRegistrationAppliesWithIt) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  Select(kDusk);
  Take(ui);
  ASSERT_EQ(ThemeOf(ui), kClassic);
  const int before = notifications_;

  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << ReportText();

  EXPECT_GT(notifications_, before);
  EXPECT_EQ(BoolOf(Report().Find("applied")), true);
  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kDusk);
}

TEST_F(CApiThemeTest, ADigestMismatchFailsRegistrationWithTheReason) {
  const std::string bundle = Bundle(kDusk, "1.0.0");
  const absl::StatusOr<std::string> digest =
      umbra::theme::BundleDigest(*crypto_, bundle);
  ASSERT_TRUE(digest.ok());

  EXPECT_FALSE(Register(bundle, 0, std::string(64, '0')));

  const Json report = Report();
  EXPECT_EQ(BoolOf(report.Find("registered")), false);
  EXPECT_EQ(BoolOf(report.Find("applied")), false);
  EXPECT_TRUE(Reports(report, "theme.registry.digest"));
  EXPECT_NE(ReportText().find(*digest), std::string::npos);
  Select(kDusk);
  lux_ui_handle ui = 9;
  EXPECT_EQ(TryCreateUi(&ui), LUX_STATUS_INVALID_ARGUMENT);

  EXPECT_TRUE(Register(bundle, 0, *digest)) << ReportText();
  EXPECT_EQ(TryCreateUi(&ui), LUX_STATUS_OK);
}

TEST_F(CApiThemeTest, ALowerVersionFailsUnlessADowngradeIsPassed) {
  ASSERT_TRUE(Register(Bundle(kDusk, "2.0.0"))) << ReportText();

  EXPECT_FALSE(Register(Bundle(kDusk, "1.9.0")));
  EXPECT_TRUE(Reports(Report(), "theme.registry.version")) << ReportText();

  EXPECT_TRUE(
      Register(Bundle(kDusk, "1.9.0"), LUX_THEME_REGISTRATION_ALLOW_DOWNGRADE))
      << ReportText();
  EXPECT_EQ(StringOf(Report().Find("version")), "1.9.0");
}

TEST_F(CApiThemeTest, ARefusedDowngradeOfTheDrawnThemeNamesItsBundle) {
  const lux_ui_handle ui = CreateUi();
  Select(kDusk);
  ASSERT_TRUE(Register(Bundle(kDusk, "2.0.0"))) << ReportText();
  Take(ui);
  ASSERT_EQ(ThemeOf(ui), kDusk);

  EXPECT_FALSE(Register(Bundle(kDusk, "1.9.0")));

  const Json report = Report();
  EXPECT_EQ(StringOf(report.Find("operation")), "registration");
  EXPECT_EQ(BoolOf(report.Find("registered")), false);
  EXPECT_EQ(BoolOf(report.Find("applied")), false);
  EXPECT_EQ(StringOf(report.Find("id")), kDusk);
  EXPECT_EQ(StringOf(report.Find("version")), "1.9.0");
  EXPECT_TRUE(Reports(report, "theme.registry.version")) << ReportText();
  EXPECT_EQ(Take(ui).changed_sections & kThemeBits, 0U);
  EXPECT_EQ(ThemeOf(ui), kDusk);
}

TEST_F(CApiThemeTest, ReplacingABuiltInThemeNeedsAChangeOfPublisher) {
  const lux_ui_handle ui = CreateUi();
  ReportLightScheme(ui);
  Take(ui);
  const std::string tokens = Tokens(ui);
  const std::string bundle =
      WithLightText(kClassic, "1.0.0", "{color.neutral.1000}");

  EXPECT_FALSE(Register(bundle));
  EXPECT_TRUE(Reports(Report(), "theme.registry.publisher")) << ReportText();
  EXPECT_EQ(Take(ui).changed_sections & kThemeBits, 0U);

  EXPECT_TRUE(Register(bundle, LUX_THEME_REGISTRATION_ALLOW_PUBLISHER_CHANGE))
      << ReportText();
  EXPECT_EQ(BoolOf(Report().Find("applied")), true);
  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kClassic);
  EXPECT_TRUE(Tokens(ui) != tokens);
}

TEST_F(CApiThemeTest, AThemeThatFailsContrastLeavesTheCurrentThemeActive) {
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << ReportText();
  Select(kDusk);
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  const std::string tokens = Tokens(ui);

  EXPECT_FALSE(Register(WithLightText(kDusk, "2.0.0", "{color.neutral.0}")));

  const Json report = Report();
  EXPECT_EQ(BoolOf(report.Find("registered")), false);
  EXPECT_EQ(BoolOf(report.Find("applied")), false);
  EXPECT_TRUE(Reports(report, "theme.contrast.error")) << ReportText();
  EXPECT_EQ(Take(ui).changed_sections & kThemeBits, 0U);
  EXPECT_EQ(ThemeOf(ui), kDusk);
  EXPECT_TRUE(Tokens(ui) == tokens);
}

TEST_F(CApiThemeTest, RegisteringTheSelectedThemeAgainAppliesItAtOnce) {
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << ReportText();
  Select(kDusk);
  const lux_ui_handle ui = CreateUi();
  ReportLightScheme(ui);
  Take(ui);
  const std::string tokens = Tokens(ui);
  const int before = notifications_;

  ASSERT_TRUE(Register(WithLightText(kDusk, "1.1.0", "{color.neutral.1000}")))
      << ReportText();

  EXPECT_GT(notifications_, before);
  const Json report = Report();
  EXPECT_EQ(StringOf(report.Find("operation")), "registration");
  EXPECT_EQ(BoolOf(report.Find("applied")), true);
  const lux_ui_frame frame = Take(ui);
  EXPECT_NE(frame.changed_sections & (1U << LUX_UI_SECTION_THEME_TOKENS), 0U);
  EXPECT_TRUE(Tokens(ui) != tokens);
  EXPECT_EQ(ThemeOf(ui), kDusk);
}

TEST_F(CApiThemeTest, ARequiredSignatureRefusesAnUnsignedBundle) {
  Set("ui.theme.signature", "required");
  EXPECT_FALSE(Register(Bundle(kDusk, "1.0.0")));
  EXPECT_TRUE(Reports(Report(), "theme.registry.signature")) << ReportText();
}

TEST_F(CApiThemeTest, RequiringASignatureReturnsToTheThemeOfTheBuild) {
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << ReportText();
  Select(kDusk);
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  ASSERT_EQ(ThemeOf(ui), kDusk);

  Set("ui.theme.signature", "required");

  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kClassic);
  const Json report = Report();
  EXPECT_EQ(BoolOf(report.Find("applied")), true);
  EXPECT_EQ(StringOf(report.Find("id")), kClassic);
  EXPECT_TRUE(Reports(report, "theme.registry.signature")) << ReportText();

  Select(kEdge);
  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kEdge);
  Select(kDusk);
  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kEdge);
  EXPECT_TRUE(Reports(Report(), "theme.registry.signature")) << ReportText();

  Set("ui.theme.signature", "optional");
  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kDusk);
}

TEST_F(CApiThemeTest,
       ARequiredSignatureDropsAnUnsignedThemeWhenTheOptionsFail) {
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << ReportText();
  Select(kDusk);
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  Set("ui.theme.options", "invalid");
  Take(ui);
  ASSERT_EQ(BoolOf(Report().Find("applied")), false) << ReportText();
  ASSERT_EQ(ThemeOf(ui), kDusk);

  Set("ui.theme.signature", "required");

  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kClassic);
  EXPECT_EQ(BoolOf(Report().Find("applied")), true) << ReportText();
}

TEST_F(CApiThemeTest, ARequiredSignatureDrawsTheBuildsThemeUnderAReplacedId) {
  const lux_ui_handle ui = CreateUi();
  ReportLightScheme(ui);
  Take(ui);
  const std::string built_in = Tokens(ui);
  ASSERT_TRUE(Register(WithLightText(kClassic, "1.0.0", "{color.neutral.1000}"),
                       LUX_THEME_REGISTRATION_ALLOW_PUBLISHER_CHANGE))
      << ReportText();
  Take(ui);
  ASSERT_TRUE(Tokens(ui) != built_in);

  Set("ui.theme.signature", "required");

  Take(ui);
  EXPECT_EQ(ThemeOf(ui), kClassic);
  EXPECT_TRUE(Tokens(ui) == built_in);
}

TEST_F(CApiThemeTest, AThemeStoreIsInstalledBeforeTheUi) {
  EXPECT_EQ(umbra::c_api::internal::InstallThemeStore(
                0, umbra::theme::MakeRuntimeThemeStore(
                       umbra::theme::EmbeddedThemes(), crypto_)),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(umbra::c_api::internal::InstallThemeStore(player_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  const lux_ui_handle ui = CreateUi();
  EXPECT_EQ(umbra::c_api::internal::InstallThemeStore(
                player_, umbra::theme::MakeRuntimeThemeStore(
                             umbra::theme::EmbeddedThemes(), crypto_)),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_destroy(ui), LUX_STATUS_OK);
}

TEST_F(CApiThemeTest, EachPlayerHoldsItsOwnThemes) {
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << ReportText();
  const lux_handle other = CreatePlayer();
  ASSERT_EQ(umbra::c_api::internal::InstallThemeStore(
                other, umbra::theme::MakeRuntimeThemeStore(
                           umbra::theme::EmbeddedThemes(), crypto_)),
            LUX_STATUS_OK);
  constexpr std::string_view kKey = "ui.theme.id";
  ASSERT_EQ(lux_settings_set_app(other, kKey.data(), kKey.size(), kDusk.data(),
                                 kDusk.size()),
            LUX_STATUS_OK);
  lux_ui_config config{};
  config.struct_size = sizeof(config);
  lux_ui_handle ui = 0;
  EXPECT_EQ(lux_ui_create(other, &config, &ui), LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_player_destroy(other), LUX_STATUS_OK);
}

TEST_F(CApiThemeTest, APlayerOfThisBuildRegistersOnlyWithTheRuntimeLoader) {
  const lux_handle plain = CreatePlayer();
  const std::string bundle = Bundle(kDusk, "1.0.0");
  const lux_theme_registration registration = Registration(bundle);
  uint8_t registered = 7;
  const lux_status status =
      lux_theme_register(plain, &registration, &registered);
  if (LUX_TEST_THEME_RUNTIME_LOADER != 0) {
    EXPECT_EQ(status, LUX_STATUS_OK);
    EXPECT_EQ(registered, 1);
  } else {
    EXPECT_EQ(status, LUX_STATUS_UNSUPPORTED);
    EXPECT_EQ(registered, 0);
    const Json report = Parsed(ReportTextOf(plain));
    EXPECT_EQ(StringOf(report.Find("operation")), "registration");
    EXPECT_TRUE(Reports(report, "theme.registry.unavailable"));
  }
  EXPECT_EQ(lux_player_destroy(plain), LUX_STATUS_OK);
}

}
