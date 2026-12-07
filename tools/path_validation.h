#ifndef LUX_TOOLS_PATH_VALIDATION_H_
#define LUX_TOOLS_PATH_VALIDATION_H_

#include <algorithm>
#include <filesystem>
#include <stdexcept>

namespace lux::tools {

inline std::filesystem::path ValidatePath(const std::filesystem::path& path,
                                          bool output = false) {
  namespace fs = std::filesystem;
  if (path.empty() || std::ranges::find(path, fs::path("..")) != path.end()) {
    throw std::runtime_error("invalid path");
  }
  const fs::path root = fs::canonical(fs::current_path());
  fs::path resolved;
  if (output) {
    if (path.filename().empty() || path.filename() == "." ||
        fs::is_symlink(fs::symlink_status(path))) {
      throw std::runtime_error("invalid output path");
    }
    const fs::path parent =
        fs::canonical(path.has_parent_path() ? path.parent_path() : ".");
    resolved = parent / path.filename();
  } else {
    resolved = fs::canonical(path);
  }
  const auto mismatch = std::ranges::mismatch(root, resolved);
  if (mismatch.in1 != root.end()) {
    throw std::runtime_error("path must be inside the working directory");
  }
  return resolved;
}

}

#endif
