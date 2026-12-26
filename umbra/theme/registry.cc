#include "umbra/theme/registry.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "json_access.h"
#include "umbra/base/json.h"
#include "umbra/theme/bundle.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/library.h"
#include "umbra/theme/projection.h"
#include "umbra/theme/resolver.h"
#include "umbra/theme/semantic_version.h"
#include "umbra/theme/store.h"
#include "umbra/theme/theme_files.h"

namespace umbra::theme {

namespace {

constexpr std::string_view kManifest = "theme.json";

void Refuse(std::vector<Diagnostic>& diagnostics, std::string rule,
            std::string member, std::string message) {
  Report(diagnostics, Severity::kError, std::move(rule), std::string(kManifest),
         std::move(member), std::move(message));
}

std::string Text(const base::JsonValue::Object& object, std::string_view name) {
  const std::string* text = AsString(Member(object, name));
  return text == nullptr ? std::string() : *text;
}

}

bool ThemeRegistry::Register(const RegistrationRequest& request,
                             std::vector<Diagnostic>& diagnostics,
                             RegisteredTheme* registered) {
  if (!DigestMatches(request, diagnostics)) {
    return false;
  }
  if (request.require_signature) {
    Refuse(diagnostics, "theme.registry.signature", "",
           "a signature is required and this bundle has no verified one");
    return false;
  }
  std::optional<ThemeFiles> files = UnpackBundle(request.bundle, diagnostics);
  if (!files.has_value()) {
    return false;
  }
  const auto found = files->find(std::string(kManifest));
  const std::string manifest =
      found == files->end() ? std::string() : found->second;
  Entry next;
  next.resolver =
      ThemeResolver::Create(*std::move(files), contract_, diagnostics);
  if (next.resolver == nullptr) {
    return false;
  }
  const absl::StatusOr<base::JsonValue> document =
      base::ParseJson(manifest, base::JsonLimits{.max_nesting = kMaxJsonNesting,
                                                 .max_entries = kMaxTokens});
  const base::JsonValue::Object* root =
      document.ok() ? AsObject(&*document) : nullptr;
  if (root == nullptr) {
    Refuse(diagnostics, "theme.registry.manifest", "",
           "the manifest cannot be read");
    return false;
  }
  next.id = Text(*root, "id");
  next.version = Text(*root, "version");
  if (registered != nullptr) {
    *registered = RegisteredTheme{.id = next.id, .version = next.version};
  }
  if (!MayReplace(next, request, diagnostics)) {
    return false;
  }
  const auto held = std::ranges::find(entries_, next.id, &Entry::id);
  if (held == entries_.end()) {
    entries_.push_back(std::move(next));
  } else {
    *held = std::move(next);
  }
  return true;
}

bool ThemeRegistry::DigestMatches(const RegistrationRequest& request,
                                  std::vector<Diagnostic>& diagnostics) const {
  if (request.expected_digest.empty()) {
    return true;
  }
  if (crypto_ == nullptr) {
    Refuse(diagnostics, "theme.registry.digest", "",
           "a digest is expected and this player cannot compute one");
    return false;
  }
  const absl::StatusOr<std::string> digest =
      BundleDigest(*crypto_, request.bundle);
  if (!digest.ok()) {
    Refuse(diagnostics, "theme.registry.digest", "",
           std::string(digest.status().message()));
    return false;
  }
  if (!absl::EqualsIgnoreCase(*digest, request.expected_digest)) {
    Refuse(diagnostics, "theme.registry.digest", "",
           absl::StrCat("the bundle has the SHA-256 digest ", *digest,
                        ", which is not the expected one"));
    return false;
  }
  return true;
}

bool ThemeRegistry::MayReplace(const Entry& next,
                               const RegistrationRequest& request,
                               std::vector<Diagnostic>& diagnostics) const {
  const Entry* held = Find(next.id);
  if (held == nullptr) {
    if (IsEmbedded(next.id) && !request.allow_publisher_change) {
      Refuse(diagnostics, "theme.registry.publisher", "/id",
             absl::StrCat("the build embeds the theme ", next.id,
                          ", so replacing it changes its publisher"));
      return false;
    }
    return true;
  }
  if (!request.allow_downgrade &&
      CompareSemanticVersions(next.version, held->version) < 0) {
    Refuse(diagnostics, "theme.registry.version", "/version",
           absl::StrCat("version ", next.version, " is lower than version ",
                        held->version, ", which is registered"));
    return false;
  }
  return true;
}

const ThemeRegistry::Entry* ThemeRegistry::Find(std::string_view id) const {
  const auto found = std::ranges::find(entries_, id, &Entry::id);
  return found == entries_.end() ? nullptr : &*found;
}

bool ThemeRegistry::Holds(std::string_view id) const {
  return Find(id) != nullptr;
}

bool ThemeRegistry::IsEmbedded(std::string_view id) const {
  const std::vector<ThemeInfo> themes = embedded_.Themes();
  return std::ranges::find(themes, id, &ThemeInfo::id) != themes.end();
}

std::vector<ThemeInfo> ThemeRegistry::Themes() const {
  std::vector<ThemeInfo> themes = embedded_.Themes();
  for (const Entry& entry : entries_) {
    const auto shadowed = std::ranges::find(themes, entry.id, &ThemeInfo::id);
    if (shadowed == themes.end()) {
      themes.push_back(
          ThemeInfo{.id = entry.id, .publisher = PublisherState::kUnverified});
    } else {
      shadowed->publisher = PublisherState::kUnverified;
    }
  }
  return themes;
}

std::string ThemeRegistry::DefaultId() const {
  if (!embedded_.DefaultId().empty() || entries_.empty()) {
    return std::string(embedded_.DefaultId());
  }
  return entries_.front().id;
}

std::unique_ptr<ThemeFeed> ThemeRegistry::Open(
    std::string_view id, std::span<const std::string> options, Palette palette,
    std::vector<Diagnostic>& diagnostics) const {
  const std::string wanted = id.empty() ? DefaultId() : std::string(id);
  if (const Entry* entry = Find(wanted)) {
    Selection selection;
    selection.options.assign(options.begin(), options.end());
    selection.palette = palette;
    return MakeThemeFeed(std::make_unique<ThemeResolver>(*entry->resolver),
                         std::move(selection), diagnostics);
  }
  if (!IsEmbedded(wanted)) {
    Refuse(diagnostics, "theme.registry.unknown", "/id",
           absl::StrCat("no theme is registered with the identifier ", wanted));
    return nullptr;
  }
  return embedded_.Open(wanted, options, palette, diagnostics);
}

}
