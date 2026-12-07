#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

#include "fuzz_target.h"
#include "umbra/source/cmcd.h"
#include "umbra/source/url.h"

namespace {

void CheckNoDotSegments(std::string_view path) {
  std::size_t start = 0;
  while (start <= path.size()) {
    const std::size_t end = path.find('/', start);
    const std::string_view segment = path.substr(
        start,
        end == std::string_view::npos ? std::string_view::npos : end - start);
    if (segment == "." || segment == "..") {
      std::abort();
    }
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
}

void CheckStable(const umbra::source::UrlReference& url) {
  const std::string text = url.ToString();
  const auto reparsed = umbra::source::UrlReference::Parse(text);
  if (!reparsed.ok() || reparsed->ToString() != text) {
    std::abort();
  }
}

void CheckCmcdRemoval(std::string_view url, std::string_view cmcd) {
  const auto result = umbra::source::RemoveInjectedCmcdQuery(std::string(url),
                                                             std::string(cmcd));
  if (!result.ok()) {
    return;
  }
  const std::string_view cleaned = *result;
  if (cleaned.size() > url.size()) {
    std::abort();
  }
  std::size_t prefix = 0;
  while (prefix < cleaned.size() && cleaned[prefix] == url[prefix]) {
    ++prefix;
  }
  if (cleaned.substr(prefix) !=
      url.substr(prefix + url.size() - cleaned.size())) {
    std::abort();
  }
  const auto fragment = url.find('#');
  if (fragment != std::string_view::npos &&
      (cleaned.find('#') == std::string_view::npos ||
       cleaned.substr(cleaned.find('#')) != url.substr(fragment))) {
    std::abort();
  }
  const auto repeated =
      umbra::source::RemoveInjectedCmcdQuery(*result, std::string(cmcd));
  if (repeated.ok() && *repeated != *result) {
    std::abort();
  }
}

void CheckCmcdQueries(std::string_view url, std::string_view supplied_cmcd) {
  constexpr std::string_view kCmcd = "CMCD=ot%3Dm%2Csf%3Dd%2Csid%3D%22fuzz%22";
  CheckCmcdRemoval(url, kCmcd);
  CheckCmcdRemoval(url, supplied_cmcd);
  std::string injected(url);
  const auto status = umbra::source::AddCmcdQuery(injected, std::string(kCmcd));
  if (!status.ok()) {
    if (injected != url) {
      std::abort();
    }
    return;
  }
  const auto removed =
      umbra::source::RemoveInjectedCmcdQuery(injected, std::string(kCmcd));
  if (!removed.ok()) {
    std::abort();
  }
  const std::size_t fragment = url.find('#');
  const std::size_t end =
      fragment == std::string_view::npos ? url.size() : fragment;
  if ((end == 0 || (url[end - 1] != '?' && url[end - 1] != '&')) &&
      *removed != url) {
    std::abort();
  }
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  const std::string_view input(reinterpret_cast<const char*>(data), size);
  const std::size_t split = input.find('\n');
  const std::string_view base_text = input.substr(0, split);
  const std::string_view reference_text = split == std::string_view::npos
                                              ? std::string_view()
                                              : input.substr(split + 1);
  CheckCmcdQueries(base_text, reference_text);

  const std::string cleaned = umbra::source::RemoveDotSegments(input);
  if (umbra::source::RemoveDotSegments(cleaned) != cleaned) {
    std::abort();
  }
  CheckNoDotSegments(cleaned);

  const auto base = umbra::source::UrlReference::Parse(base_text);
  const auto reference = umbra::source::UrlReference::Parse(reference_text);
  if (base.ok()) {
    CheckStable(*base);
    static_cast<void>(base->Origin());
    static_cast<void>(base->PathExtension());
    CheckStable(base->WithoutUserInfo());
  }
  if (reference.ok()) {
    CheckStable(*reference);
  }
  if (!base.ok() || !reference.ok() || !base->is_absolute()) {
    return 0;
  }
  const auto resolved = umbra::source::ResolveReference(*base, *reference);
  if (!resolved.ok() || !resolved->is_absolute()) {
    std::abort();
  }
  CheckStable(*resolved);
  if (reference->is_absolute() || reference->has_authority() ||
      !reference->path.empty()) {
    CheckNoDotSegments(resolved->path);
  }
  return 0;
}
