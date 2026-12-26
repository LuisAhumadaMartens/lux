#ifndef PENUMBRA_DESKTOP_VIDEO_GPU_PRESENTER_H_
#define PENUMBRA_DESKTOP_VIDEO_GPU_PRESENTER_H_

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gpu.h>
#include <SDL3/SDL_video.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/ambient_fill.h"
#include "penumbra/desktop/video/ambient_filter.h"
#include "penumbra/desktop/video/color_conversion.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/plane_layout.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/shader_blobs.h"
#include "penumbra/desktop/video/tone_mapping.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::desktop {

class GpuOverlayRenderer;

struct GpuResourceCounters {
  std::atomic<int64_t> textures{0};
  std::atomic<int64_t> transfer_buffers{0};
  std::atomic<int64_t> shaders{0};
  std::atomic<int64_t> pipelines{0};
  std::atomic<int64_t> samplers{0};
  std::atomic<int64_t> fences{0};
  std::atomic<int64_t> buffers{0};

  [[nodiscard]] int64_t Live() const {
    return textures.load() + transfer_buffers.load() + shaders.load() +
           pipelines.load() + samplers.load() + fences.load() + buffers.load();
  }
};

struct GpuContext {
  GpuContext() = default;
  ~GpuContext();
  GpuContext(const GpuContext&) = delete;
  GpuContext& operator=(const GpuContext&) = delete;

  SDL_GPUDevice* device = nullptr;
  SDL_Window* claimed_window = nullptr;
  std::shared_ptr<void> window_lifetime;
  GpuResourceCounters counters;
};

using SurfaceTextures =
    std::array<SDL_GPUTexture*, DecodedVideoFrame::kMaxPlanes>;

class TexturePlanesSurface final : public GpuSurfaceHandle {
 public:
  TexturePlanesSurface(std::shared_ptr<GpuContext> context,
                       PixelFormat pixel_format, PixelSize size,
                       SurfaceTextures textures)
      : context_(std::move(context)),
        pixel_format_(pixel_format),
        size_(size),
        textures_(textures) {}
  ~TexturePlanesSurface() override;
  TexturePlanesSurface(const TexturePlanesSurface&) = delete;
  TexturePlanesSurface& operator=(const TexturePlanesSurface&) = delete;

  [[nodiscard]] SurfaceKind Kind() const override {
    return SurfaceKind::kTexturePlanes;
  }
  [[nodiscard]] SurfaceLayout Layout() const override {
    return SurfaceLayout{.format = pixel_format_, .size = size_};
  }
  [[nodiscard]] const GpuContext* Context() const { return context_.get(); }
  [[nodiscard]] PixelFormat Format() const { return pixel_format_; }
  [[nodiscard]] PixelSize Size() const { return size_; }
  [[nodiscard]] const SurfaceTextures& Textures() const { return textures_; }

 private:
  std::shared_ptr<GpuContext> context_;
  PixelFormat pixel_format_;
  PixelSize size_;
  SurfaceTextures textures_;
};

struct GpuPresenterOptions {
  SDL_Window* window = nullptr;
  PixelSize offscreen_logical_size{.width = 640, .height = 360};
  float offscreen_pixel_density = 1.0F;
  ScalingFilter scaling_filter = ScalingFilter::kLinear;
  uint32_t frames_in_flight = 1;
  DisplayRateMatch display_rate_match = DisplayRateMatch::kSeamless;
  bool debug_mode = false;
  bool offscreen_hdr10 = false;
  bool offscreen_extended_linear = false;
  float offscreen_sdr_white_level = 1.0F;
  float offscreen_hdr_headroom = 0.0F;
  OverlayGamut offscreen_display_gamut = OverlayGamut::kSrgb;
  AmbientFillOptions ambient = {};
};

struct LinearRgbaImage {
  PixelSize size;
  std::vector<float> pixels;
};

class GpuPresenter final : public WindowPresenter {
 public:
  static absl::StatusOr<std::unique_ptr<GpuPresenter>> Create(
      const GpuPresenterOptions& options);

  ~GpuPresenter() override;
  GpuPresenter(const GpuPresenter&) = delete;
  GpuPresenter& operator=(const GpuPresenter&) = delete;

  absl::Status Present(const PresentRequest& request) override;
  absl::Status SetScalingFilter(ScalingFilter filter) override;
  void SetObserver(std::shared_ptr<PresenterObserver> observer) override;
  void SetContentFrameRate(Rational frame_rate) override;
  void SetDisplayRateMatch(DisplayRateMatch mode) override;
  void RequestRefresh(RefreshDemand demand) override;
  void SetOverlaySource(std::shared_ptr<OverlaySource> source) override;
  void SetAmbientEffects(const AmbientEffects& effects) override;
  void SetWindowLifetime(std::shared_ptr<void> lifetime) override;
  [[nodiscard]] RefreshRate CurrentRefreshRate() const override;
  [[nodiscard]] PresenterStats Stats() const override;
  [[nodiscard]] PresenterCapabilities Capabilities() const override;

  bool HandleEvent(const SDL_Event& event) override;

  absl::Status ResizeOffscreen(PixelSize logical_size, float pixel_density);
  absl::StatusOr<RgbaImage> ReadbackTarget();
  absl::StatusOr<LinearRgbaImage> ReadbackLinearTarget();
  absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>> CreateTestSurface(
      const DecodedVideoFrame& frame);
  absl::StatusOr<RgbaImage> FilterImage(
      const RgbaImage& input, std::span<const AmbientFilterPass> passes);

  [[nodiscard]] std::shared_ptr<GpuContext> Context() const { return context_; }
  [[nodiscard]] PixelSize TargetPixels() const override {
    return published_target_.Load();
  }
  [[nodiscard]] float PixelDensity() const override { return pixel_density_; }
  [[nodiscard]] PixelRect VideoRect() const override;
  [[nodiscard]] SDL_Window* Window() const { return options_.window; }
  [[nodiscard]] std::string DriverName() const;

 private:
  struct TextureDeleter {
    std::shared_ptr<GpuContext> context;
    void operator()(SDL_GPUTexture* texture) const;
  };
  struct TransferBufferDeleter {
    std::shared_ptr<GpuContext> context;
    void operator()(SDL_GPUTransferBuffer* buffer) const;
  };
  struct ShaderDeleter {
    std::shared_ptr<GpuContext> context;
    void operator()(SDL_GPUShader* shader) const;
  };
  struct PipelineDeleter {
    std::shared_ptr<GpuContext> context;
    void operator()(SDL_GPUGraphicsPipeline* pipeline) const;
  };
  struct SamplerDeleter {
    std::shared_ptr<GpuContext> context;
    void operator()(SDL_GPUSampler* sampler) const;
  };

  using TexturePtr = std::unique_ptr<SDL_GPUTexture, TextureDeleter>;
  using TransferBufferPtr =
      std::unique_ptr<SDL_GPUTransferBuffer, TransferBufferDeleter>;
  using ShaderPtr = std::unique_ptr<SDL_GPUShader, ShaderDeleter>;
  using PipelinePtr = std::unique_ptr<SDL_GPUGraphicsPipeline, PipelineDeleter>;
  using SamplerPtr = std::unique_ptr<SDL_GPUSampler, SamplerDeleter>;

  struct PlaneResource {
    PlaneSpec spec;
    TexturePtr texture;
    TransferBufferPtr upload;
  };

  struct PlaneTextures {
    PixelFormat format = PixelFormat::kUnknown;
    PixelSize size;
    std::vector<PlaneResource> planes;
  };

  struct BoundFrame {
    PixelFormat format = PixelFormat::kUnknown;
    PixelSize size;
    ColorSpace color;
    HdrStaticMetadata hdr_static_metadata;
    SurfaceTextures textures{};
    std::shared_ptr<const void> keep_alive;
    uint64_t source = 0;
  };

  struct TargetSurface {
    SDL_GPUTexture* texture = nullptr;
    SDL_GPUTextureFormat format = SDL_GPU_TEXTUREFORMAT_INVALID;
    PixelSize size;
    HdrOutput output = HdrOutput::kSdr;
    float sdr_white_level = 1.0F;
    float hdr_headroom = 0.0F;
  };

  enum class FullscreenPass {
    kConversion,
    kToneMap,
    kHdr10Encode,
    kAmbientFilter
  };

  struct AmbientDraw {
    AmbientPlan plan;
    PixelRect box;
  };

  struct EffectPipeline {
    ShaderPtr shader;
    PipelinePtr pipeline;
  };

  GpuPresenter(std::shared_ptr<GpuContext> context,
               const GpuPresenterOptions& options);

  absl::Status Initialize();
  absl::Status CreateShaders();
  absl::StatusOr<ShaderPtr> MakeShader(const ShaderBinaries& binaries,
                                       SDL_GPUShaderStage stage,
                                       Uint32 samplers, Uint32 uniform_buffers);
  absl::StatusOr<PipelinePtr> MakePipeline(SDL_GPUTextureFormat format,
                                           SDL_GPUShader* fragment);
  absl::Status CreateSamplers();
  absl::StatusOr<SDL_GPUGraphicsPipeline*> PipelineFor(
      SDL_GPUTextureFormat format, FullscreenPass pass);
  absl::StatusOr<TexturePtr> CreatePlaneTexture(const PlaneSpec& spec);
  absl::StatusOr<TransferBufferPtr> CreateTransferBuffer(
      SDL_GPUTransferBufferUsage usage, size_t size);
  absl::StatusOr<TexturePtr> CreateRenderTarget(
      PixelSize size, SDL_GPUTextureFormat format,
      SDL_GPUTextureUsageFlags usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
  absl::Status PrepareCpuFrame(const DecodedVideoFrame& frame);
  absl::Status UploadPlanes(SDL_GPUCommandBuffer* commands,
                            const DecodedVideoFrame& frame);
  absl::Status BindOpaqueFrame(const DecodedVideoFrame& frame);
  absl::Status BindNewFrame(const DecodedVideoFrame& frame);
  absl::StatusOr<TargetSurface> AcquireTarget(SDL_GPUCommandBuffer* commands);
  AmbientDraw PrepareAmbient(SDL_GPUCommandBuffer* commands,
                             const TargetSurface& target,
                             const PresentRequest& request, bool has_overlay);
  absl::Status RecordAmbientSample(SDL_GPUCommandBuffer* commands,
                                   const PresentRequest& request,
                                   const AmbientDraw& ambient);
  void DrawAmbient(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass,
                   const TargetSurface& target, const AmbientDraw& ambient);
  void ReleaseAmbient();
  struct ScratchSet {
    std::array<TexturePtr, kAmbientMaxFilterPasses> textures;
    std::array<PixelSize, kAmbientMaxFilterPasses> sizes{};
  };
  struct GlassSlot {
    TexturePtr backdrop;
    PixelSize backdrop_size;
    TexturePtr solid;
    ScratchSet scratch;
  };
  struct GlassDraw {
    PixelRect box;
    float backdrop_opacity = 0;
    bool solid = false;
  };
  struct SampleSetup {
    ConversionParams params;
    std::optional<ToneMapParams> tone_map;
    SDL_GPUGraphicsPipeline* pipeline = nullptr;
  };

  absl::StatusOr<SDL_GPUTexture*> ScratchTexture(ScratchSet& set, size_t index,
                                                 PixelSize size);
  absl::StatusOr<SampleSetup> PrepareSample(const BoundFrame& frame,
                                            const PresentRequest& request);
  std::vector<GlassDraw> PrepareGlass(SDL_GPUCommandBuffer* commands,
                                      const TargetSurface& target,
                                      const PresentRequest& request,
                                      const OverlayFrame& overlay,
                                      const AmbientDraw& ambient,
                                      bool linear_scene);
  absl::Status RecordGlassSample(
      SDL_GPUCommandBuffer* commands, const TargetSurface& target,
      const PresentRequest& request, const AmbientDraw& ambient,
      const PixelRect& box, const VideoFilterStack& filter, GlassSlot& slot);
  absl::Status RecordGlassSolid(SDL_GPUCommandBuffer* commands,
                                const std::array<float, 4>& colour,
                                GlassSlot& slot);
  absl::StatusOr<PixelRect> RecordVideoPass(SDL_GPUCommandBuffer* commands,
                                            const TargetSurface& target,
                                            const PresentRequest& request,
                                            const OverlayFrame& overlay,
                                            const AmbientDraw& ambient,
                                            std::span<const GlassDraw> glass);
  void DrawGlass(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass,
                 const TargetSurface& target, std::span<const GlassDraw> glass);
  [[nodiscard]] SDL_GPUGraphicsPipeline* EffectPipelineFor(
      const std::shared_ptr<const AmbientEffect>& effect);
  absl::Status RecordAmbientFilter(SDL_GPUCommandBuffer* commands,
                                   SDL_GPUTexture* source,
                                   SDL_GPUTexture* destination,
                                   std::span<const AmbientFilterPass> passes,
                                   ScratchSet& scratch);
  absl::Status WaitForSubmitted(SDL_GPUCommandBuffer* commands);
  absl::StatusOr<std::vector<uint8_t>> DownloadTexture(SDL_GPUTexture* texture,
                                                       PixelSize size,
                                                       size_t bytes_per_pixel);
  absl::Status EnsureHdr10Scene(PixelSize size);
  absl::Status RecordHdr10Encode(SDL_GPUCommandBuffer* commands,
                                 const TargetSurface& target);
  [[nodiscard]] OverlayTargetInfo OverlayTargetOf(
      const TargetSurface& target) const;
  absl::StatusOr<OverlayFrame> BuildOverlayFrame(SDL_GPUCommandBuffer* commands,
                                                 const TargetSurface& target);
  static std::optional<ToneMapParams> ToneMappingFor(
      const TargetSurface& target, const BoundFrame& frame,
      ToneMappingAlgorithm algorithm, bool compose_hdr10);
  void DrawVideo(SDL_GPURenderPass* pass, SDL_GPUCommandBuffer* commands,
                 const BoundFrame& frame, const ConversionParams& params,
                 const std::optional<ToneMapParams>& tone_map,
                 SDL_GPUGraphicsPipeline* pipeline,
                 const VideoPlacement& placement);
  void RecordPresented(const PresentRequest& request, int64_t acquire_ticks,
                       int64_t submit_ticks, const PixelRect& video_rect);
  void CountDrop(const PresentRequest& request);
  void RefreshDisplayState();
  void RefreshHdrSupport();
  [[nodiscard]] HdrOutput OutputFor(const PresentRequest& request) const;
  absl::Status ApplyOutputComposition(HdrOutput output);
  absl::StatusOr<std::vector<uint8_t>> DownloadTarget(size_t bytes_per_pixel);
  void RefreshRateMatchPlan();

  std::shared_ptr<GpuContext> context_;
  GpuPresenterOptions options_;
  ShaderPtr vertex_shader_;
  ShaderPtr fragment_shader_;
  ShaderPtr tone_map_shader_;
  ShaderPtr hdr10_encode_shader_;
  ShaderPtr ambient_filter_shader_;
  AmbientEffects ambient_effects_;
  std::map<std::shared_ptr<const AmbientEffect>, EffectPipeline>
      effect_pipelines_;
  SamplerPtr luma_sampler_;
  SamplerPtr chroma_sampler_;
  std::map<std::pair<SDL_GPUTextureFormat, FullscreenPass>, PipelinePtr>
      pipelines_;
  PlaneTextures planes_;
  std::optional<BoundFrame> current_;
  Rational sample_aspect_ratio_ = Rational::Of(1, 1);
  std::optional<PixelRect> bounds_;
  VideoFit fit_ = VideoFit::kContain;
  TexturePtr offscreen_target_;
  TexturePtr hdr10_scene_;
  PixelSize hdr10_scene_size_;
  SDL_GPUTextureFormat offscreen_format_ = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
  DisplayHdrSupport hdr_support_;
  HdrOutput active_output_ = HdrOutput::kSdr;
  float sdr_white_level_ = 1.0F;
  float hdr_headroom_ = 0.0F;
  OverlayGamut display_gamut_ = OverlayGamut::kSrgb;
  PixelSize target_pixels_;
  PublishedPixelSize published_target_;
  float pixel_density_ = 1.0F;
  RefreshRate refresh_rate_;
  Rational content_frame_rate_;
  PlatformTimingState platform_timing_;
  DisplayRateMatchPlan rate_match_;
  PresenterStats stats_;
  std::shared_ptr<PresenterObserver> observer_;
  std::shared_ptr<OverlaySource> overlay_source_;
  std::unique_ptr<GpuOverlayRenderer> overlay_renderer_;
  AmbientFill ambient_;
  std::array<TexturePtr, kAmbientSlotCount> ambient_slots_;
  PixelSize ambient_size_;
  ScratchSet ambient_scratch_;
  std::unique_ptr<GpuOverlayRenderer> backdrop_renderer_;
  std::unique_ptr<GpuOverlayRenderer> glass_solid_renderer_;
  std::unique_ptr<GpuOverlayRenderer> glass_sample_renderer_;
  std::array<GlassSlot, kMaxOverlayGlass> glass_slots_;
  uint64_t refresh_sequence_ = 0;
};

}

#endif
