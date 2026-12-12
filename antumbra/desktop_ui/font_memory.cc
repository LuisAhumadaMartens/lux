#include "lux/desktop_ui/font_memory.h"

#include <SDL3/SDL_stdinc.h>
#include <freetype/ftsystem.h>
#include <freetype/fttypes.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <utility>

namespace lux::desktop_ui {
namespace {

struct alignas(std::max_align_t) Allocation {
  std::size_t size;
  std::size_t charged;
};

Allocation* Header(void* block) {
  return std::prev(static_cast<Allocation*>(block));
}

}

FontMemory::FontMemory(std::size_t limit)
    : remaining_(limit),
      memory_{.user = this,
              .alloc = [](FT_Memory memory, FT_Long size) -> void* {
                if (size <= 0 || !std::in_range<std::size_t>(size)) {
                  return nullptr;
                }
                return static_cast<FontMemory*>(memory->user)
                    ->Allocate(static_cast<std::size_t>(size));
              },
              .free =
                  [](FT_Memory memory, void* block) {
                    static_cast<FontMemory*>(memory->user)->Release(block);
                  },
              .realloc = [](FT_Memory memory, FT_Long, FT_Long size,
                            void* block) -> void* {
                void* replacement = memory->alloc(memory, size);
                if (replacement != nullptr && block != nullptr) {
                  std::memcpy(replacement, block,
                              std::min(Header(block)->size,
                                       static_cast<std::size_t>(size)));
                  memory->free(memory, block);
                }
                return replacement;
              }} {}

void* FontMemory::Allocate(std::size_t size) {
  const std::scoped_lock lock(mutex_);
  constexpr auto kAlignment = alignof(Allocation);
  const std::size_t padding = (kAlignment - size % kAlignment) % kAlignment;
  const std::size_t overhead = sizeof(Allocation) + padding;
  if (remaining_ < overhead || size > remaining_ - overhead) {
    return nullptr;
  }
  const std::size_t total = overhead + size;
  auto* storage =
      static_cast<Allocation*>(SDL_aligned_alloc(alignof(Allocation), total));
  if (storage == nullptr) {
    return nullptr;
  }
  remaining_ -= total;
  return std::next(
      std::construct_at(storage, Allocation{.size = size, .charged = total}));
}

void FontMemory::Release(void* block) {
  if (block != nullptr) {
    const std::scoped_lock lock(mutex_);
    Allocation* storage = Header(block);
    remaining_ += storage->charged;
    SDL_aligned_free(storage);
  }
}

}
