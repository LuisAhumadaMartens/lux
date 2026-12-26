#ifndef UMBRA_THEME_RESOLVER_INTERNAL_H_
#define UMBRA_THEME_RESOLVER_INTERNAL_H_

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "animation_spec.h"
#include "umbra/base/json.h"
#include "umbra/theme/animation.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/resolver.h"
#include "umbra/theme/svg_icon.h"
#include "umbra/theme/theme_files.h"

namespace umbra::theme {

using PaletteColours = std::array<Rgba, 3>;

struct Candidate {
  std::string type;
  base::JsonValue value;
  std::vector<PaletteColours> colours;
};

struct RouteTint {
  std::string name;
  Candidate colour;
};

struct Token {
  std::string type;
  const base::JsonValue* value = nullptr;
  std::string file;
};

using TokenTable = std::map<std::string, Token>;

struct TokenFile {
  base::JsonValue document;
  TokenTable table;
};

struct OptionData {
  std::set<std::string> values;
  std::string default_value;
  std::map<std::string, std::vector<std::string>> files;
  std::map<std::string, std::map<std::string, base::JsonValue>> settings;
};

struct ThemeData {
  Contract contract;
  ThemeFiles files;
  std::string id;
  std::vector<std::string> schemes;
  std::vector<std::string> base_files;
  std::map<std::string, std::map<std::string, std::vector<std::string>>>
      context_files;
  std::map<std::string, OptionData> options;
  std::set<std::string> font_keys;
  std::map<std::string, TokenFile> token_files;
  std::map<std::string, base::JsonValue> settings;
  LayoutSet layouts;
  AnimationSet animations;
  std::map<std::string, std::map<std::string, std::string>> route_controls;
  std::shared_ptr<const std::map<std::string, SvgIcon>> icons;
  std::shared_ptr<const std::map<std::string, SvgIcon>> decorations;
  base::JsonValue::Object filters;
  base::JsonValue::Object surfaces;
};

using ColourResolver = std::function<std::optional<Rgba>(
    const base::JsonValue& value, const std::string& member)>;

void ResolveSurfaces(const ThemeData& data, const ColourResolver& colour,
                     std::map<std::string, ResolvedFilterStack>& filters,
                     std::map<std::string, ResolvedSurface>& surfaces);

bool ResolveAnimations(const ThemeData& data,
                       const std::map<std::string, Candidate>& tokens,
                       Palette palette, bool reduced_motion,
                       std::vector<Diagnostic>& diagnostics,
                       std::map<std::string, ResolvedAnimation>& animations);

bool CheckContrast(const Contract& contract,
                   const std::map<std::string, Candidate>& tokens,
                   const std::string& selection_description, bool draws_media,
                   std::vector<Diagnostic>& diagnostics);

bool CheckRouteContrast(const std::map<std::string, Candidate>& tokens,
                        const std::vector<RouteTint>& tints,
                        const std::string& selection_description,
                        std::vector<Diagnostic>& diagnostics);

}

#endif
