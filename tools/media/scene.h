#ifndef LUX_TOOLS_MEDIA_SCENE_H_
#define LUX_TOOLS_MEDIA_SCENE_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace lux::media {

[[nodiscard]] double PqEncode(double nits);
[[nodiscard]] double PqDecode(double signal);
[[nodiscard]] double CameraPosition(double seconds);

class Scene {
 public:
  Scene(int width, int height, int frames_per_second);

  [[nodiscard]] std::size_t SamplesPerFrame() const;
  void Render(std::int64_t frame, unsigned threads,
              std::span<std::uint16_t> rgb) const;

 private:
  int width_;
  int height_;
  int frames_per_second_;
  std::vector<float> pq_table_;
};

}

#endif
