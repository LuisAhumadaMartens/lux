#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include "scene.h"

namespace {

struct Options {
  int width = 3840;
  int height = 2160;
  int fps = 120;
  int seconds = 30;
};

bool Parse(std::span<char*> arguments, Options& options) {
  for (std::size_t i = 1; i < arguments.size(); i += 2) {
    const std::string_view name = arguments[i];
    int* target = nullptr;
    if (name == "--width") {
      target = &options.width;
    } else if (name == "--height") {
      target = &options.height;
    } else if (name == "--fps") {
      target = &options.fps;
    } else if (name == "--seconds") {
      target = &options.seconds;
    }
    if (target == nullptr || i + 1 >= arguments.size()) {
      return false;
    }
    const std::string_view text = arguments[i + 1];
    const auto result = std::from_chars(std::to_address(text.begin()),
                                        std::to_address(text.end()), *target);
    if (result.ec != std::errc{} || result.ptr != std::to_address(text.end()) ||
        *target < 1) {
      return false;
    }
  }
  return options.seconds <= 600;
}

void Complain(const std::string& message) {
  static_cast<void>(std::fputs(message.c_str(), stderr));
}

}

int main(int argc, char** argv) {
  Options options;
  if (!Parse(std::span<char*>(argv, static_cast<std::size_t>(argc)), options)) {
    Complain(
        "usage: lux_render_clip [--width N] [--height N] [--fps N] "
        "[--seconds N]\n"
        "Writes BT.2020 PQ rgb48 frames to standard output.\n");
    return 2;
  }
#ifdef _WIN32
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  try {
    const lux::media::Scene scene(options.width, options.height, options.fps);
    std::vector<std::uint16_t> frame(scene.SamplesPerFrame());
    const unsigned threads = std::max(std::thread::hardware_concurrency(), 1U);
    const std::int64_t frames =
        std::int64_t{options.fps} * std::int64_t{options.seconds};
    for (std::int64_t index = 0; index < frames; ++index) {
      scene.Render(index, threads, frame);
      if (std::fwrite(frame.data(), sizeof(std::uint16_t), frame.size(),
                      stdout) != frame.size()) {
        Complain("lux_render_clip: cannot write the frame\n");
        return 1;
      }
    }
    return std::fflush(stdout) == 0 ? 0 : 1;
  } catch (const std::exception& error) {
    Complain(std::string("lux_render_clip: ") + error.what() + "\n");
    return 1;
  }
}
