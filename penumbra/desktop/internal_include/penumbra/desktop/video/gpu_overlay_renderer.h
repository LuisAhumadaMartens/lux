#ifndef PENUMBRA_DESKTOP_VIDEO_GPU_OVERLAY_RENDERER_H_
#define PENUMBRA_DESKTOP_VIDEO_GPU_OVERLAY_RENDERER_H_

#include <SDL3/SDL_gpu.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/tone_mapping.h"
#include "penumbra/desktop/video/video_geometry.h"

namespace penumbra::desktop {

template <typename T, void (*Release)(SDL_GPUDevice*, T*)>
struct GpuObjectDeleter {
  std::shared_ptr<GpuContext> context;
  std::atomic<int64_t> GpuResourceCounters::* counter = nullptr;

  void operator()(T* object) const {
    Release(context->device, object);
    (context->counters.*counter).fetch_sub(1);
  }
};

class GpuOverlayRenderer {
 public:
  explicit GpuOverlayRenderer(std::shared_ptr<GpuContext> context);
  ~GpuOverlayRenderer();
  GpuOverlayRenderer(const GpuOverlayRenderer&) = delete;
  GpuOverlayRenderer& operator=(const GpuOverlayRenderer&) = delete;

  absl::Status Prepare(SDL_GPUCommandBuffer* commands,
                       const OverlayFrame& frame,
                       SDL_GPUTextureFormat target_format);
  void Draw(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass,
            const OverlayFrame& frame, PixelSize target, HdrOutput output,
            float sdr_white_level);

  absl::Status PrepareBackdrop(SDL_GPUCommandBuffer* commands,
                               SDL_GPUTextureFormat target_format,
                               bool constant_opacity = true);
  void DrawBackdrop(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass,
                    SDL_GPUTexture* texture, const PixelRect& box,
                    float opacity, PixelSize target, HdrOutput output,
                    float sdr_white_level);

  struct LayerTarget {
    PixelSize size;
    HdrOutput output = HdrOutput::kSdr;
    float sdr_white_level = 1.0F;
  };
  void DrawGlassBackdrop(SDL_GPUCommandBuffer* commands,
                         SDL_GPURenderPass* pass, const OverlayGlass& glass,
                         SDL_GPUTexture* texture, float opacity,
                         const LayerTarget& target);
  void DrawGlassSolid(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass,
                      const OverlayVertexRange& layer, const PixelRect& scissor,
                      const LayerTarget& target);

 private:
  using TexturePtr =
      std::unique_ptr<SDL_GPUTexture,
                      GpuObjectDeleter<SDL_GPUTexture, SDL_ReleaseGPUTexture>>;
  using BufferPtr =
      std::unique_ptr<SDL_GPUBuffer,
                      GpuObjectDeleter<SDL_GPUBuffer, SDL_ReleaseGPUBuffer>>;
  using TransferPtr = std::unique_ptr<
      SDL_GPUTransferBuffer,
      GpuObjectDeleter<SDL_GPUTransferBuffer, SDL_ReleaseGPUTransferBuffer>>;
  using ShaderPtr =
      std::unique_ptr<SDL_GPUShader,
                      GpuObjectDeleter<SDL_GPUShader, SDL_ReleaseGPUShader>>;
  using PipelinePtr =
      std::unique_ptr<SDL_GPUGraphicsPipeline,
                      GpuObjectDeleter<SDL_GPUGraphicsPipeline,
                                       SDL_ReleaseGPUGraphicsPipeline>>;
  using SamplerPtr =
      std::unique_ptr<SDL_GPUSampler,
                      GpuObjectDeleter<SDL_GPUSampler, SDL_ReleaseGPUSampler>>;

  struct AtlasTexture {
    TexturePtr texture;
    PixelSize size;
  };

  absl::Status EnsureShadersAndSampler();
  absl::StatusOr<SDL_GPUGraphicsPipeline*> PipelineFor(
      SDL_GPUTextureFormat format, bool constant_opacity);
  absl::Status EnsureBackdropQuad(SDL_GPUCommandBuffer* commands);
  absl::Status EnsureGlassLayers(SDL_GPUTextureFormat target_format);
  void DrawLayer(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass,
                 SDL_GPUGraphicsPipeline* pipeline,
                 const OverlayVertexRange& layer, const PixelRect& scissor,
                 SDL_GPUTexture* image, const LayerTarget& target);
  absl::Status EnsureAtlasTextures(const OverlayFrame& frame);
  absl::StatusOr<TexturePtr> CreateAtlasTexture(PixelSize size,
                                                SDL_GPUTextureFormat format);
  absl::Status EnsureImageTextures(const OverlayFrame& frame);
  absl::Status CheckBatchImages(const OverlayFrame& frame) const;
  [[nodiscard]] SDL_GPUTexture* ImageTextureFor(uint64_t image) const;
  absl::StatusOr<TransferPtr> CreateTransfer(std::size_t size);
  absl::Status EnsureTransfer(TransferPtr& transfer, std::size_t& capacity,
                              std::size_t bytes);
  absl::Status EnsureVertexBuffer(std::size_t bytes);
  absl::Status StageAtlasUpdates(const OverlayFrame& frame);
  absl::Status StageVertices(const OverlayFrame& frame);
  void RecordCopies(SDL_GPUCopyPass* copy, const OverlayFrame& frame);
  [[nodiscard]] AtlasTexture& AtlasFor(OverlayAtlas atlas);

  std::shared_ptr<GpuContext> context_;
  ShaderPtr vertex_shader_;
  ShaderPtr fragment_shader_;
  SamplerPtr sampler_;
  std::array<AtlasTexture, 2> atlases_;
  std::vector<std::size_t> update_offsets_;
  std::vector<std::size_t> image_offsets_;
  std::unordered_map<uint64_t, AtlasTexture> images_;
  TransferPtr atlas_transfer_;
  std::size_t atlas_transfer_capacity_ = 0;
  TransferPtr vertex_transfer_;
  std::size_t vertex_transfer_capacity_ = 0;
  BufferPtr vertex_buffer_;
  std::size_t vertex_buffer_capacity_ = 0;
  std::map<std::pair<SDL_GPUTextureFormat, bool>, PipelinePtr> pipelines_;
  SDL_GPUGraphicsPipeline* current_pipeline_ = nullptr;
  SDL_GPUGraphicsPipeline* backdrop_pipeline_ = nullptr;
  SDL_GPUGraphicsPipeline* glass_solid_pipeline_ = nullptr;
  SDL_GPUGraphicsPipeline* glass_backdrop_pipeline_ = nullptr;
  TexturePtr unused_sampler_texture_;
  BufferPtr backdrop_quad_;
};

}

#endif
