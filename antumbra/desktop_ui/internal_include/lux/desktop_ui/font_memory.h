#ifndef LUX_DESKTOP_UI_FONT_MEMORY_H_
#define LUX_DESKTOP_UI_FONT_MEMORY_H_

#include <freetype/freetype.h>

#include <cstddef>
#include <mutex>

namespace lux::desktop_ui {

class FontMemory {
 public:
  explicit FontMemory(std::size_t limit = std::size_t{64} << 20);

  [[nodiscard]] FT_Memory NativeHandle() { return &memory_; }

 private:
  void* Allocate(std::size_t size);
  void Release(void* block);

  std::mutex mutex_;
  std::size_t remaining_;
  FT_MemoryRec_ memory_;
};

}

#endif
