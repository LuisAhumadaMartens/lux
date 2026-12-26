#include "umbra/theme/registry.h"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "theme_test_support.h"
#include "umbra/theme/bundle.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contexts.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/embedded_themes.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/library.h"
#include "umbra/theme/runtime_loader.h"
#include "umbra/theme/store.h"
#include "umbra/theme/theme_files.h"

namespace umbra::theme {
namespace {

using testing_support::Describe;
using testing_support::HasRule;
using testing_support::RecordingProvider;

constexpr std::string_view kClassic = "cat.lux.theme.classic";
constexpr std::string_view kDusk = "cat.example.theme.dusk";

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

ThemeFiles ClassicFiles() {
  std::vector<Diagnostic> diagnostics;
  const std::optional<ThemeFiles> files =
      UnpackBundle(ReadOfficial("classic.lux"), diagnostics);
  EXPECT_TRUE(files.has_value()) << Describe(diagnostics);
  return files.value_or(ThemeFiles{});
}

std::string Pack(const ThemeFiles& files) {
  std::vector<Diagnostic> diagnostics;
  const std::optional<std::string> bundle = PackBundle(files, diagnostics);
  EXPECT_TRUE(bundle.has_value()) << Describe(diagnostics);
  return bundle.value_or(std::string());
}

ThemeFiles Files(std::string_view id, std::string_view version) {
  ThemeFiles files = ClassicFiles();
  Replace(files["theme.json"], kClassic, id);
  Replace(files["theme.json"], R"("version":"1.0.0")",
          R"("version":")" + std::string(version) + "\"");
  return files;
}

std::string Bundle(std::string_view id, std::string_view version) {
  return Pack(Files(id, version));
}

std::string WithLightText(std::string_view id, std::string_view version,
                          std::string_view colour) {
  ThemeFiles files = Files(id, version);
  std::string& scheme = files["tokens/scheme-light.tokens.json"];
  Replace(scheme, "{color.neutral.900}", colour,
          scheme.find("\"text_primary\""));
  return Pack(files);
}

SectionBodies InLight(ThemeFeed* feed) {
  EXPECT_NE(feed, nullptr);
  if (feed == nullptr) {
    return {};
  }
  Contexts light;
  light.scheme = "light";
  std::vector<Diagnostic> diagnostics;
  EXPECT_TRUE(feed->Select(Palette::kSrgb, light, diagnostics))
      << Describe(diagnostics);
  return feed->Bodies();
}

class ThemeRegistryTest : public testing::Test {
 protected:
  ThemeLibrary BuiltIn() {
    if (compiled_.empty()) {
      const std::string compiled = ReadOfficial("classic.luxc");
      compiled_.assign(compiled.begin(), compiled.end());
    }
    const std::vector<EmbeddedTheme> themes = {
        EmbeddedTheme{.id = kClassic, .compiled = compiled_}};
    ThemeLibrary library;
    EXPECT_TRUE(library.AddEmbedded(themes, diagnostics_));
    return library;
  }

  bool Register(const RegistrationRequest& request) {
    diagnostics_.clear();
    return registry_.Register(request, diagnostics_);
  }

  bool Register(std::string_view bundle) {
    return Register(RegistrationRequest{.bundle = bundle,
                                        .expected_digest = {},
                                        .require_signature = false,
                                        .allow_downgrade = false,
                                        .allow_publisher_change = false});
  }

  std::unique_ptr<ThemeFeed> Open(
      std::string_view id, const std::vector<std::string>& options = {}) {
    diagnostics_.clear();
    return registry_.Open(id, options, Palette::kSrgb, diagnostics_);
  }

  [[nodiscard]] std::optional<PublisherState> PublisherOf(
      std::string_view id) const {
    for (const ThemeInfo& theme : registry_.Themes()) {
      if (theme.id == id) {
        return theme.publisher;
      }
    }
    return std::nullopt;
  }

  std::vector<std::uint8_t> compiled_;
  std::vector<Diagnostic> diagnostics_;
  RecordingProvider crypto_;
  ThemeRegistry registry_{BuiltIn(), EmbeddedContract(), &crypto_};
};

TEST_F(ThemeRegistryTest, ARegisteredThemeIsListedAsUnverifiedAfterTheBuilds) {
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << Describe(diagnostics_);

  const std::vector<ThemeInfo> themes = registry_.Themes();
  ASSERT_EQ(themes.size(), 2U);
  EXPECT_EQ(themes[0].id, kClassic);
  EXPECT_EQ(themes[0].publisher, PublisherState::kEmbedded);
  EXPECT_EQ(themes[1].id, kDusk);
  EXPECT_EQ(themes[1].publisher, PublisherState::kUnverified);
  EXPECT_EQ(registry_.DefaultId(), kClassic);
}

TEST_F(ThemeRegistryTest, ARegisteredThemeGivesTheFeedOfTheRuntimeLoader) {
  const std::string bundle = Bundle(kDusk, "1.0.0");
  ASSERT_TRUE(Register(bundle)) << Describe(diagnostics_);

  const std::unique_ptr<ThemeFeed> opened = Open(kDusk);
  ASSERT_NE(opened, nullptr) << Describe(diagnostics_);
  const std::unique_ptr<ThemeFeed> loaded =
      LoadThemeBundle(bundle, EmbeddedContract(), {}, diagnostics_);
  ASSERT_NE(loaded, nullptr) << Describe(diagnostics_);
  EXPECT_EQ(opened->Bodies(), loaded->Bodies());
}

TEST_F(ThemeRegistryTest, TheBuildsThemesStillOpen) {
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << Describe(diagnostics_);

  EXPECT_NE(Open(kClassic), nullptr) << Describe(diagnostics_);
  EXPECT_NE(Open(""), nullptr) << Describe(diagnostics_);
}

TEST_F(ThemeRegistryTest, WithoutBuiltInThemesTheFirstRegisteredIsTheDefault) {
  ThemeRegistry registry(ThemeLibrary{}, EmbeddedContract(), nullptr);
  EXPECT_TRUE(registry.DefaultId().empty());

  const std::string bundle = Bundle(kDusk, "1.0.0");
  ASSERT_TRUE(registry.Register({.bundle = bundle,
                                 .expected_digest = {},
                                 .require_signature = false,
                                 .allow_downgrade = false,
                                 .allow_publisher_change = false},
                                diagnostics_))
      << Describe(diagnostics_);
  const std::string first = registry.DefaultId();
  EXPECT_EQ(first, kDusk);
  const std::string second = Bundle("cat.example.theme.dawn", "1.0.0");
  ASSERT_TRUE(registry.Register({.bundle = second,
                                 .expected_digest = {},
                                 .require_signature = false,
                                 .allow_downgrade = false,
                                 .allow_publisher_change = false},
                                diagnostics_))
      << Describe(diagnostics_);
  EXPECT_EQ(first, kDusk);
  EXPECT_EQ(registry.DefaultId(), kDusk);
  EXPECT_NE(registry.Open("", {}, Palette::kSrgb, diagnostics_), nullptr)
      << Describe(diagnostics_);
}

TEST_F(ThemeRegistryTest, AnUnknownIdentifierOpensNothingAndSaysSo) {
  EXPECT_EQ(Open(kDusk), nullptr);
  EXPECT_TRUE(HasRule(diagnostics_, "theme.registry.unknown"))
      << Describe(diagnostics_);
}

TEST_F(ThemeRegistryTest, AMalformedOptionEntryIsRefused) {
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << Describe(diagnostics_);

  EXPECT_EQ(Open(kDusk, {"malformed"}), nullptr);
  EXPECT_TRUE(HasRule(diagnostics_, "theme.option.entry"))
      << Describe(diagnostics_);
}

TEST_F(ThemeRegistryTest, ABundleThatCannotBeReadIsRefused) {
  EXPECT_FALSE(Register("{}"));
  EXPECT_TRUE(HasErrors(diagnostics_));
  EXPECT_EQ(registry_.Themes().size(), 1U);
}

TEST_F(ThemeRegistryTest, TheExpectedDigestIsAcceptedInEitherCase) {
  const std::string bundle = Bundle(kDusk, "1.0.0");
  const absl::StatusOr<std::string> digest = BundleDigest(crypto_, bundle);
  ASSERT_TRUE(digest.ok());
  std::string upper = *digest;
  for (char& value : upper) {
    value = value >= 'a' && value <= 'f' ? static_cast<char>(value - 'a' + 'A')
                                         : value;
  }

  for (const std::string& expected : {*digest, upper}) {
    EXPECT_TRUE(Register({.bundle = bundle,
                          .expected_digest = expected,
                          .require_signature = false,
                          .allow_downgrade = false,
                          .allow_publisher_change = false}))
        << Describe(diagnostics_);
  }
}

TEST_F(ThemeRegistryTest, ADigestMismatchFailsRegistrationWithTheReason) {
  const std::string bundle = Bundle(kDusk, "1.0.0");
  const std::string expected(64, '0');

  EXPECT_FALSE(Register({.bundle = bundle,
                         .expected_digest = expected,
                         .require_signature = false,
                         .allow_downgrade = false,
                         .allow_publisher_change = false}));
  ASSERT_TRUE(HasRule(diagnostics_, "theme.registry.digest"))
      << Describe(diagnostics_);
  const absl::StatusOr<std::string> digest = BundleDigest(crypto_, bundle);
  ASSERT_TRUE(digest.ok());
  EXPECT_NE(diagnostics_[0].message.find(*digest), std::string::npos);
  EXPECT_EQ(PublisherOf(kDusk), std::nullopt);
}

TEST_F(ThemeRegistryTest, AnAlteredBundleIsNotParsed) {
  const std::string expected(64, '0');

  EXPECT_FALSE(Register({.bundle = "not a bundle",
                         .expected_digest = expected,
                         .require_signature = false,
                         .allow_downgrade = false,
                         .allow_publisher_change = false}));
  ASSERT_EQ(diagnostics_.size(), 1U) << Describe(diagnostics_);
  EXPECT_EQ(diagnostics_[0].rule, "theme.registry.digest");
}

TEST_F(ThemeRegistryTest, AnExpectedDigestNeedsAProviderThatCanHash) {
  const std::string bundle = Bundle(kDusk, "1.0.0");
  const std::string expected(64, '0');
  const RegistrationRequest request = {.bundle = bundle,
                                       .expected_digest = expected,
                                       .require_signature = false,
                                       .allow_downgrade = false,
                                       .allow_publisher_change = false};
  RecordingProvider unavailable(false);
  ThemeRegistry without(BuiltIn(), EmbeddedContract(), nullptr);
  ThemeRegistry failing(BuiltIn(), EmbeddedContract(), &unavailable);

  for (ThemeRegistry* registry : {&without, &failing}) {
    diagnostics_.clear();
    EXPECT_FALSE(registry->Register(request, diagnostics_));
    EXPECT_TRUE(HasRule(diagnostics_, "theme.registry.digest"))
        << Describe(diagnostics_);
  }
}

TEST_F(ThemeRegistryTest, ARequiredSignatureRefusesAnUnsignedBundle) {
  const std::string bundle = Bundle(kDusk, "1.0.0");

  EXPECT_FALSE(Register({.bundle = bundle,
                         .expected_digest = {},
                         .require_signature = true,
                         .allow_downgrade = false,
                         .allow_publisher_change = false}));
  EXPECT_TRUE(HasRule(diagnostics_, "theme.registry.signature"))
      << Describe(diagnostics_);
  EXPECT_EQ(PublisherOf(kDusk), std::nullopt);
}

TEST_F(ThemeRegistryTest, AnEqualOrHigherVersionReplacesTheRegisteredOne) {
  for (const std::string_view version : {"1.0.0", "1.0.0", "1.1.0"}) {
    EXPECT_TRUE(Register(Bundle(kDusk, version))) << version << "\n"
                                                  << Describe(diagnostics_);
  }
  EXPECT_EQ(registry_.Themes().size(), 2U);
}

TEST_F(ThemeRegistryTest, ALowerVersionFailsUnlessTheAppAsksForADowngrade) {
  ASSERT_TRUE(Register(Bundle(kDusk, "2.0.0"))) << Describe(diagnostics_);
  const std::string lower = Bundle(kDusk, "1.0.0");

  EXPECT_FALSE(Register(lower));
  EXPECT_TRUE(HasRule(diagnostics_, "theme.registry.version"))
      << Describe(diagnostics_);
  EXPECT_FALSE(Register(Bundle(kDusk, "1.5.0")));

  EXPECT_TRUE(Register({.bundle = lower,
                        .expected_digest = {},
                        .require_signature = false,
                        .allow_downgrade = true,
                        .allow_publisher_change = false}))
      << Describe(diagnostics_);
  EXPECT_TRUE(Register(Bundle(kDusk, "1.5.0"))) << Describe(diagnostics_);
}

TEST_F(ThemeRegistryTest, ARefusedReplacementStillNamesItsBundle) {
  ASSERT_TRUE(Register(Bundle(kDusk, "2.0.0"))) << Describe(diagnostics_);
  const std::string lower = Bundle(kDusk, "1.0.0");
  const std::string builtin = Bundle(kClassic, "3.0.0");
  const auto refuse = [this](std::string_view bundle) {
    RegisteredTheme refused;
    diagnostics_.clear();
    EXPECT_FALSE(
        registry_.Register(RegistrationRequest{.bundle = bundle,
                                               .expected_digest = {},
                                               .require_signature = false,
                                               .allow_downgrade = false,
                                               .allow_publisher_change = false},
                           diagnostics_, &refused));
    return refused;
  };

  const RegisteredTheme downgrade = refuse(lower);
  EXPECT_EQ(downgrade.id, kDusk);
  EXPECT_EQ(downgrade.version, "1.0.0");
  EXPECT_TRUE(HasRule(diagnostics_, "theme.registry.version"))
      << Describe(diagnostics_);

  const RegisteredTheme publisher = refuse(builtin);
  EXPECT_EQ(publisher.id, kClassic);
  EXPECT_EQ(publisher.version, "3.0.0");
  EXPECT_TRUE(HasRule(diagnostics_, "theme.registry.publisher"))
      << Describe(diagnostics_);

  const RegisteredTheme unread = refuse("not a bundle");
  EXPECT_TRUE(unread.id.empty());
  EXPECT_TRUE(unread.version.empty());
}

TEST_F(ThemeRegistryTest, ReplacingABuiltInThemeNeedsAChangeOfPublisher) {
  const std::string bundle =
      WithLightText(kClassic, "1.0.0", "{color.neutral.1000}");
  const std::unique_ptr<ThemeFeed> builtin = Open(kClassic);
  const SectionBodies embedded = InLight(builtin.get());

  EXPECT_FALSE(Register(bundle));
  EXPECT_TRUE(HasRule(diagnostics_, "theme.registry.publisher"))
      << Describe(diagnostics_);
  EXPECT_EQ(PublisherOf(kClassic), PublisherState::kEmbedded);

  EXPECT_TRUE(Register({.bundle = bundle,
                        .expected_digest = {},
                        .require_signature = false,
                        .allow_downgrade = false,
                        .allow_publisher_change = true}))
      << Describe(diagnostics_);
  EXPECT_EQ(PublisherOf(kClassic), PublisherState::kUnverified);
  EXPECT_EQ(registry_.Themes().size(), 1U);
  const std::unique_ptr<ThemeFeed> replaced = Open("");
  const std::unique_ptr<ThemeFeed> loaded =
      LoadThemeBundle(bundle, EmbeddedContract(), {}, diagnostics_);
  const SectionBodies shown = InLight(replaced.get());
  EXPECT_EQ(shown, InLight(loaded.get()));
  EXPECT_NE(shown, embedded);
}

TEST_F(ThemeRegistryTest, AThemeThatFailsContrastLeavesTheCurrentOneActive) {
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << Describe(diagnostics_);
  const std::unique_ptr<ThemeFeed> current = Open(kDusk);
  ASSERT_NE(current, nullptr) << Describe(diagnostics_);
  const SectionBodies shown = current->Bodies();

  EXPECT_FALSE(Register(WithLightText(kDusk, "2.0.0", "{color.neutral.0}")));
  EXPECT_TRUE(HasRule(diagnostics_, "theme.contrast.error"))
      << Describe(diagnostics_);

  EXPECT_EQ(current->Bodies(), shown);
  const std::unique_ptr<ThemeFeed> reopened = Open(kDusk);
  ASSERT_NE(reopened, nullptr) << Describe(diagnostics_);
  EXPECT_EQ(reopened->Bodies(), shown);
  EXPECT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << Describe(diagnostics_);
}

TEST_F(ThemeRegistryTest, AnOpenFeedOutlivesTheReplacementOfItsTheme) {
  ASSERT_TRUE(Register(Bundle(kDusk, "1.0.0"))) << Describe(diagnostics_);
  const std::unique_ptr<ThemeFeed> first = Open(kDusk);
  const SectionBodies before = InLight(first.get());

  ASSERT_TRUE(Register(WithLightText(kDusk, "1.1.0", "{color.neutral.1000}")))
      << Describe(diagnostics_);

  EXPECT_EQ(InLight(first.get()), before);
  const std::unique_ptr<ThemeFeed> second = Open(kDusk);
  EXPECT_NE(InLight(second.get()), before);
}

}
}
