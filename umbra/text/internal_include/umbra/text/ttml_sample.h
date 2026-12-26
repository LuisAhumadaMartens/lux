#ifndef UMBRA_TEXT_TTML_SAMPLE_H_
#define UMBRA_TEXT_TTML_SAMPLE_H_

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace umbra::text {

struct TtmlSample {
  std::string_view document;
  std::map<std::string, std::string, std::less<>> images;
};

[[nodiscard]] TtmlSample SplitTtmlSample(std::string_view sample,
                                         std::size_t max_images);

}

#endif
