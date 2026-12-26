#include "penumbra/desktop/video/metal_presenter.h"

#import <AppKit/AppKit.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalDisplayLink.h>
#import <QuartzCore/CAMetalLayer.h>

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_metal.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "penumbra/desktop/video/ambient_filter.h"
#include "penumbra/desktop/video/color_conversion.h"
#include "penumbra/desktop/video/core_video_surface.h"
#include "penumbra/desktop/video/glass_backdrop.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/plane_layout.h"
#include "penumbra/desktop/video/present_feedback.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/refresh_sequencer.h"
#include "penumbra/desktop/video/shader_blobs.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/desktop/video/tone_mapping.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/rational.h"

API_AVAILABLE(macos(14.0))
@interface LuxMetalLinkDelegate : NSObject <CAMetalDisplayLinkDelegate>
@property(nonatomic, copy) void (^handler)(CAMetalDisplayLinkUpdate* update);
@end

@implementation LuxMetalLinkDelegate
- (void)metalDisplayLink:(CAMetalDisplayLink*)link needsUpdate:(CAMetalDisplayLinkUpdate*)update {
  static_cast<void>(link);
  void (^current)(CAMetalDisplayLinkUpdate*) = self.handler;
  if (current != nil) {
    current(update);
  }
}
@end

namespace penumbra::desktop {
namespace {

constexpr MTLPixelFormat kOffscreenFormat = MTLPixelFormatRGBA8Unorm;
constexpr MTLPixelFormat kWindowFormat = MTLPixelFormatBGRA8Unorm;
constexpr MTLPixelFormat kExtendedFormat = MTLPixelFormatBGR10_XR;
constexpr uint32_t kExtendedChannelBits = 10;
constexpr uint32_t kExtendedChannelMask = (1U << kExtendedChannelBits) - 1U;
constexpr float kExtendedZero = 384.0F;
constexpr float kExtendedScale = 510.0F;
constexpr NSUInteger kWindowDrawableCount = 3;
constexpr size_t kMinimumVertexBytes = 65536;
constexpr size_t kOverlayVertexFloats = 19;
constexpr size_t kOverlayAttributeCount = 5;
constexpr NSUInteger kOverlayVertexSlot = 1;
constexpr NSUInteger kOverlayUniformSlot = 0;
constexpr NSUInteger kOverlayAtlasCount = 2;
constexpr size_t kGlyphSlot = 0;
constexpr size_t kIconSlot = 1;
constexpr NSUInteger kOverlayImageSlot = 2;

static_assert(sizeof(OverlayVertex) == kOverlayVertexFloats * sizeof(float));
constexpr size_t kRgbaBytesPerPixel = 4;
constexpr size_t kMaxPlaneSets = 3;
constexpr int kMaxFramesInFlight = 3;
constexpr NSUInteger kFragmentTextureCount = 3;
constexpr NSUInteger kFragmentUniformSlot = 0;
constexpr NSUInteger kToneMapUniformSlot = 1;

absl::Status SdlError(absl::string_view what) {
  return absl::UnavailableError(absl::StrCat(what, ": ", SDL_GetError()));
}

absl::Status MetalError(absl::string_view what, NSError* error) {
  const char* reason = error == nil ? "unknown error" : error.localizedDescription.UTF8String;
  return absl::UnavailableError(absl::StrCat(what, ": ", reason == nullptr ? "" : reason));
}

int64_t NowTicks() { return static_cast<int64_t>(SDL_GetTicksNS()); }

constexpr double kNanosecondsPerSecond = 1e9;
constexpr int kRateMatchSamples = 8;
constexpr double kRateMatchTolerance = 0.03;
constexpr int64_t kContinuousGapNs = 250'000'000;
constexpr std::array<double, 10> kCandidateHertz = {48.0, 50.0, 60.0, 72.0,  75.0,
                                                    80.0, 90.0, 96.0, 100.0, 120.0};

int64_t SecondsToNanoseconds(CFTimeInterval seconds) {
  return static_cast<int64_t>(seconds * kNanosecondsPerSecond);
}

HostTimeBridge SampleHostTimeBridge() {
  const int64_t host_ns = SecondsToNanoseconds(CACurrentMediaTime());
  return HostTimeBridge{.host_ns_at_sample = host_ns, .ticks_ns_at_sample = NowTicks()};
}

struct ScreenRates {
  std::vector<Rational> rates;
  bool variable = false;
};

Rational RationalOfHertz(double hertz) {
  constexpr int64_t kScale = 1000;
  return Rational::Create(static_cast<int64_t>(std::llround(hertz * kScale)), kScale)
      .value_or(Rational());
}

ScreenRates DescribeScreenRates(SDL_Window* window) {
  ScreenRates described;
  if (window == nullptr) {
    return described;
  }
  const auto* const handle = SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                                    SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
  const auto native = (__bridge NSWindow*)handle;
  NSScreen* const screen = native.screen;
  if (screen == nil) {
    return described;
  }
  const double fastest = 1.0 / screen.minimumRefreshInterval;
  const double slowest = 1.0 / screen.maximumRefreshInterval;
  if (!(fastest > slowest) || !std::isfinite(fastest) || !std::isfinite(slowest)) {
    return described;
  }
  described.variable = true;
  for (const double candidate : kCandidateHertz) {
    if (candidate >= slowest && candidate <= fastest) {
      described.rates.push_back(RationalOfHertz(candidate));
    }
  }
  return described;
}

class MetalLinkSwitch final : public DisplayLinkSwitch {
 public:
  explicit MetalLinkSwitch(id link) : link_(link) {}

  void SetPaused(bool paused) override {
    if (@available(macOS 14.0, *)) {
      static_cast<CAMetalDisplayLink*>(link_).paused = paused ? YES : NO;
    }
  }

 private:
  id link_;
};

struct FeedbackTicket {
  std::mutex mutex;
  std::shared_ptr<PresentFeedbackQueue> queue;
  HostTimeBridge bridge;
  uint64_t sequence = 0;
};

MTLPixelFormat PlanePixelFormatOf(PlaneTexelFormat format) {
  switch (format) {
    case PlaneTexelFormat::kR8:
      return MTLPixelFormatR8Unorm;
    case PlaneTexelFormat::kR8G8:
      return MTLPixelFormatRG8Unorm;
    case PlaneTexelFormat::kR16:
      return MTLPixelFormatR16Unorm;
    case PlaneTexelFormat::kR16G16:
      return MTLPixelFormatRG16Unorm;
  }
  return MTLPixelFormatInvalid;
}

template <typename Object>
class Tracked {
 public:
  using Kind = std::atomic<int64_t> MetalResourceCounters::*;

  Tracked(Object object, std::shared_ptr<MetalResourceCounters> counters, Kind kind)
      : object_(object), counters_(std::move(counters)), kind_(kind) {
    (counters_.get()->*kind_).fetch_add(1);
  }
  ~Tracked() {
    object_ = nil;
    (counters_.get()->*kind_).fetch_sub(1);
  }
  Tracked(const Tracked&) = delete;
  Tracked& operator=(const Tracked&) = delete;

  [[nodiscard]] Object Get() const { return object_; }

 private:
  Object object_;
  std::shared_ptr<MetalResourceCounters> counters_;
  Kind kind_;
};

using TextureRef = Tracked<id<MTLTexture>>;
using BufferRef = Tracked<id<MTLBuffer>>;
using LibraryRef = Tracked<id<MTLLibrary>>;
using PipelineRef = Tracked<id<MTLRenderPipelineState>>;
using SamplerRef = Tracked<id<MTLSamplerState>>;
using TexturePlanes = std::array<std::shared_ptr<TextureRef>, DecodedVideoFrame::kMaxPlanes>;

struct FlightGate {
  std::mutex mutex;
  std::condition_variable changed;
  int in_flight = 0;
  int64_t completed_gpu_ns = 0;
  int64_t failed_command_buffers = 0;
};

struct BoundFrame {
  PixelFormat format = PixelFormat::kUnknown;
  PixelSize size;
  ColorSpace color;
  TexturePlanes textures;
  std::shared_ptr<const void> keep_alive;
};

class MetalTextureSurface final : public GpuSurfaceHandle {
 public:
  MetalTextureSurface(const void* owner, PixelFormat format, PixelSize size, TexturePlanes textures)
      : owner_(owner), format_(format), size_(size), textures_(std::move(textures)) {}

  [[nodiscard]] SurfaceKind Kind() const override { return SurfaceKind::kTexturePlanes; }
  [[nodiscard]] SurfaceLayout Layout() const override {
    return SurfaceLayout{.format = format_, .size = size_};
  }
  [[nodiscard]] const void* Owner() const { return owner_; }
  [[nodiscard]] PixelFormat Format() const { return format_; }
  [[nodiscard]] PixelSize Size() const { return size_; }
  [[nodiscard]] const TexturePlanes& Textures() const { return textures_; }

 private:
  const void* owner_;
  PixelFormat format_;
  PixelSize size_;
  TexturePlanes textures_;
};

struct PlaneSet {
  TexturePlanes textures;
};

struct Completion {
  std::mutex mutex;
  std::optional<BoundFrame> held;
  std::shared_ptr<FlightGate> gate;
  std::shared_ptr<MetalResourceCounters> counters;
};

struct FramePlan {
  std::optional<PlaneLayout> layout;
  const MetalTextureSurface* surface = nullptr;
  const CoreVideoSurface* core_video = nullptr;
  std::optional<DecodedVideoFrame> mapped_frame;
  std::shared_ptr<const void> mapping;
};

absl::Status CoreVideoError(absl::string_view what, CVReturn result) {
  return absl::UnavailableError(
      absl::StrCat(what, " failed with CVReturn ", static_cast<int64_t>(result)));
}

absl::StatusOr<FramePlan> PlanCoreVideo(const CoreVideoSurface& surface,
                                        const DecodedVideoFrame& frame) {
  FramePlan plan;
  if (surface.HasIoSurface()) {
    plan.core_video = &surface;
    return plan;
  }
  const SurfaceLayout layout = surface.Layout();
  absl::StatusOr<SurfaceMapping> mapping = surface.Map();
  if (!mapping.ok()) {
    return mapping.status();
  }
  plan.layout = DescribePlanes(layout.format, layout.size.width, layout.size.height);
  if (!plan.layout.has_value()) {
    return absl::InvalidArgumentError("Unsupported Core Video surface layout");
  }
  DecodedVideoFrame mapped = frame;
  mapped.format = mapping->format;
  mapped.width = mapping->size.width;
  mapped.height = mapping->size.height;
  mapped.planes = mapping->planes;
  mapped.storage = nullptr;
  if (!HasUsablePlanes(mapped, *plan.layout)) {
    return absl::InvalidArgumentError("Core Video mapping has a missing or narrow plane");
  }
  plan.mapped_frame = std::move(mapped);
  plan.mapping = std::move(mapping->keep_alive);
  return plan;
}

struct CoreVideoTextureHandle {
  explicit CoreVideoTextureHandle(CVMetalTextureRef handle) : ref(handle) {}
  ~CoreVideoTextureHandle() { CFRelease(ref); }
  CoreVideoTextureHandle(const CoreVideoTextureHandle&) = delete;
  CoreVideoTextureHandle& operator=(const CoreVideoTextureHandle&) = delete;

  CVMetalTextureRef ref;
};

struct ImportedTexture {
  ImportedTexture(CVMetalTextureRef texture_handle, id<MTLTexture> texture_object,
                  std::shared_ptr<MetalResourceCounters> counters)
      : handle(texture_handle),
        texture(texture_object, std::move(counters), &MetalResourceCounters::textures) {}

  CoreVideoTextureHandle handle;
  TextureRef texture;
};

absl::StatusOr<std::shared_ptr<LibraryRef>> CompileMsl(
    id<MTLDevice> device, const ShaderBinaries& binaries,
    const std::shared_ptr<MetalResourceCounters>& counters) {
  if (binaries.msl.empty()) {
    return absl::UnavailableError("The shader has no Metal source");
  }
  NSString* const source = [[NSString alloc] initWithBytes:binaries.msl.data()
                                                    length:binaries.msl.size()
                                                  encoding:NSUTF8StringEncoding];
  if (source == nil) {
    return absl::InternalError("The Metal shader source is not UTF-8");
  }
  NSError* error = nil;
  id<MTLLibrary> const library = [device newLibraryWithSource:source
                                                      options:[[MTLCompileOptions alloc] init]
                                                        error:&error];
  if (library == nil) {
    return MetalError("newLibraryWithSource", error);
  }
  return std::make_shared<LibraryRef>(library, counters, &MetalResourceCounters::libraries);
}

NSString* EntryPointName() {
  return [[NSString alloc] initWithBytes:kMslEntryPoint.data()
                                  length:kMslEntryPoint.size()
                                encoding:NSUTF8StringEncoding];
}

bool CoversWholeAtlas(const OverlayAtlasUpdate& update) {
  return update.region.x == 0 && update.region.y == 0 &&
         update.region.width == update.atlas_size.width &&
         update.region.height == update.atlas_size.height;
}

size_t OverlaySlotOf(OverlayAtlas atlas) {
  return atlas == OverlayAtlas::kGlyphs ? kGlyphSlot : kIconSlot;
}

class MetalOverlay {
 public:
  static absl::StatusOr<std::unique_ptr<MetalOverlay>> Create(
      id<MTLDevice> device, MTLPixelFormat target_format,
      std::shared_ptr<MetalResourceCounters> counters, std::function<void()> wait_idle,
      bool constant_opacity = false) {
    std::unique_ptr<MetalOverlay> overlay(
        new MetalOverlay(device, std::move(counters), std::move(wait_idle)));
    overlay->constant_opacity_ = constant_opacity;
    if (absl::Status status = overlay->CreatePipeline(target_format); !status.ok()) {
      return status;
    }
    return overlay;
  }

  ~MetalOverlay() = default;
  MetalOverlay(const MetalOverlay&) = delete;
  MetalOverlay& operator=(const MetalOverlay&) = delete;

  absl::Status Prepare(const OverlayFrame& frame) {
    current_slot_ = (current_slot_ + 1) % kVertexRingSize;
    if (absl::Status status = UpdateAtlases(frame); !status.ok()) {
      return status;
    }
    if (absl::Status status = UpdateImages(frame); !status.ok()) {
      return status;
    }
    if (!frame.batches.empty() &&
        (atlases_.at(kGlyphSlot).texture == nullptr || atlases_.at(kIconSlot).texture == nullptr)) {
      return absl::FailedPreconditionError("The overlay never supplied both atlases it draws from");
    }
    if (!frame.glass.empty()) {
      if (absl::Status status = EnsureGlassLayers(); !status.ok()) {
        return status;
      }
    }
    return UploadVertices(frame);
  }

  void DrawGlassBackdrop(id<MTLRenderCommandEncoder> encoder, const OverlayGlass& glass,
                         id<MTLTexture> texture, float opacity, PixelSize target) {
    if (texture == nil || opacity <= 0.0F || glass_backdrop_pipeline_ == nullptr) {
      return;
    }
    [encoder setBlendColorRed:opacity green:opacity blue:opacity alpha:opacity];
    DrawLayer(encoder, glass_backdrop_pipeline_->Get(), glass.backdrop, glass.scissor, texture,
              target);
  }

  void DrawGlassSolid(id<MTLRenderCommandEncoder> encoder, const OverlayVertexRange& layer,
                      const PixelRect& scissor, PixelSize target) {
    DrawLayer(encoder, pipeline_->Get(), layer, scissor, nil, target);
  }

  void Draw(id<MTLRenderCommandEncoder> encoder, const OverlayFrame& frame, PixelSize target) {
    if (frame.batches.empty() || target.width <= 0 || target.height <= 0) {
      return;
    }
    [encoder setRenderPipelineState:pipeline_->Get()];
    const MTLViewport viewport = {.originX = 0.0,
                                  .originY = 0.0,
                                  .width = static_cast<double>(target.width),
                                  .height = static_cast<double>(target.height),
                                  .znear = 0.0,
                                  .zfar = 1.0};
    [encoder setViewport:viewport];
    [encoder setVertexBuffer:vertex_ring_.at(current_slot_).buffer->Get()
                      offset:0
                     atIndex:kOverlayVertexSlot];
    const std::array<float, 4> uniform = {static_cast<float>(target.width),
                                          static_cast<float>(target.height), 0.0F, 0.0F};
    [encoder setVertexBytes:uniform.data() length:sizeof(uniform) atIndex:kOverlayUniformSlot];
    const std::array<float, 4> sdr_encoding = {0.0F, 0.0F, 0.0F, 0.0F};
    [encoder setFragmentBytes:sdr_encoding.data() length:sizeof(sdr_encoding) atIndex:0];
    for (NSUInteger index = 0; index < kOverlayAtlasCount; ++index) {
      [encoder setFragmentTexture:atlases_.at(index).texture->Get() atIndex:index];
      [encoder setFragmentSamplerState:sampler_->Get() atIndex:index];
    }
    [encoder setFragmentTexture:atlases_.at(kGlyphSlot).texture->Get() atIndex:kOverlayImageSlot];
    [encoder setFragmentSamplerState:sampler_->Get() atIndex:kOverlayImageSlot];
    uint64_t bound_image = kNoOverlayImage;
    const std::array<float, 4> output_encoding = {0.0F, 0.0F, 0.0F, 0.0F};
    [encoder setFragmentBytes:output_encoding.data()
                       length:sizeof(output_encoding)
                      atIndex:kFragmentUniformSlot];
    for (const OverlayBatch& batch : frame.batches) {
      if (batch.image != bound_image) {
        const auto found = images_.find(batch.image);
        [encoder setFragmentTexture:(found == images_.end() ? atlases_.at(kGlyphSlot).texture->Get()
                                                            : found->second.texture->Get())
                            atIndex:kOverlayImageSlot];
        bound_image = batch.image;
      }
      const int32_t left = std::max(batch.scissor.x, 0);
      const int32_t top = std::max(batch.scissor.y, 0);
      const int32_t right = std::min(batch.scissor.x + batch.scissor.width, target.width);
      const int32_t bottom = std::min(batch.scissor.y + batch.scissor.height, target.height);
      if (right <= left || bottom <= top || batch.vertex_count == 0) {
        continue;
      }
      const MTLScissorRect scissor = {.x = static_cast<NSUInteger>(left),
                                      .y = static_cast<NSUInteger>(top),
                                      .width = static_cast<NSUInteger>(right - left),
                                      .height = static_cast<NSUInteger>(bottom - top)};
      [encoder setScissorRect:scissor];
      [encoder drawPrimitives:MTLPrimitiveTypeTriangle
                  vertexStart:batch.first_vertex
                  vertexCount:batch.vertex_count];
    }
  }

  void DrawBackdrop(id<MTLRenderCommandEncoder> encoder, id<MTLTexture> texture,
                    const PixelRect& box, float opacity, PixelSize target) {
    const PixelRect visible = IntersectPixelRects(
        box, PixelRect{.x = 0, .y = 0, .width = target.width, .height = target.height});
    if (texture == nil || visible.width <= 0 || visible.height <= 0 || opacity <= 0.0F) {
      return;
    }
    [encoder setRenderPipelineState:pipeline_->Get()];
    const MTLViewport viewport = {.originX = static_cast<double>(box.x),
                                  .originY = static_cast<double>(box.y),
                                  .width = static_cast<double>(box.width),
                                  .height = static_cast<double>(box.height),
                                  .znear = 0.0,
                                  .zfar = 1.0};
    [encoder setViewport:viewport];
    const MTLScissorRect scissor = {.x = static_cast<NSUInteger>(visible.x),
                                    .y = static_cast<NSUInteger>(visible.y),
                                    .width = static_cast<NSUInteger>(visible.width),
                                    .height = static_cast<NSUInteger>(visible.height)};
    [encoder setScissorRect:scissor];
    [encoder setBlendColorRed:opacity green:opacity blue:opacity alpha:opacity];
    const std::array<OverlayVertex, kAmbientQuadVertexCount> vertices = AmbientQuad();
    [encoder setVertexBytes:vertices.data() length:sizeof(vertices) atIndex:kOverlayVertexSlot];
    const std::array<float, 4> uniform = {1.0F, 1.0F, 0.0F, 0.0F};
    [encoder setVertexBytes:uniform.data() length:sizeof(uniform) atIndex:kOverlayUniformSlot];
    const std::array<float, 4> output_encoding = {0.0F, 0.0F, 0.0F, 0.0F};
    [encoder setFragmentBytes:output_encoding.data()
                       length:sizeof(output_encoding)
                      atIndex:kFragmentUniformSlot];
    for (NSUInteger index = 0; index <= kOverlayImageSlot; ++index) {
      [encoder setFragmentTexture:texture atIndex:index];
      [encoder setFragmentSamplerState:sampler_->Get() atIndex:index];
    }
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle
                vertexStart:0
                vertexCount:kAmbientQuadVertexCount];
  }

 private:
  static constexpr size_t kVertexRingSize = 3;

  absl::Status EnsureGlassLayers() {
    if (glass_backdrop_pipeline_ == nullptr) {
      absl::StatusOr<std::shared_ptr<PipelineRef>> pipeline = MakePipeline(true);
      if (!pipeline.ok()) {
        return pipeline.status();
      }
      glass_backdrop_pipeline_ = *std::move(pipeline);
    }
    if (unused_sampler_texture_ == nullptr) {
      absl::StatusOr<std::shared_ptr<TextureRef>> texture =
          CreateAtlasTexture(PixelSize{.width = 1, .height = 1});
      if (!texture.ok()) {
        return texture.status();
      }
      unused_sampler_texture_ = *std::move(texture);
    }
    return absl::OkStatus();
  }

  void DrawLayer(id<MTLRenderCommandEncoder> encoder, id<MTLRenderPipelineState> pipeline,
                 const OverlayVertexRange& layer, const PixelRect& scissor, id<MTLTexture> image,
                 PixelSize target) {
    const PixelRect visible = IntersectPixelRects(
        scissor, PixelRect{.x = 0, .y = 0, .width = target.width, .height = target.height});
    if (layer.Empty() || visible.width <= 0 || visible.height <= 0 ||
        unused_sampler_texture_ == nullptr || vertex_ring_.at(current_slot_).buffer == nullptr) {
      return;
    }
    [encoder setRenderPipelineState:pipeline];
    const MTLViewport viewport = {.originX = 0.0,
                                  .originY = 0.0,
                                  .width = static_cast<double>(target.width),
                                  .height = static_cast<double>(target.height),
                                  .znear = 0.0,
                                  .zfar = 1.0};
    [encoder setViewport:viewport];
    const MTLScissorRect clip = {.x = static_cast<NSUInteger>(visible.x),
                                 .y = static_cast<NSUInteger>(visible.y),
                                 .width = static_cast<NSUInteger>(visible.width),
                                 .height = static_cast<NSUInteger>(visible.height)};
    [encoder setScissorRect:clip];
    [encoder setVertexBuffer:vertex_ring_.at(current_slot_).buffer->Get()
                      offset:0
                     atIndex:kOverlayVertexSlot];
    const std::array<float, 4> uniform = {static_cast<float>(target.width),
                                          static_cast<float>(target.height), 0.0F, 0.0F};
    [encoder setVertexBytes:uniform.data() length:sizeof(uniform) atIndex:kOverlayUniformSlot];
    const std::array<float, 4> output_encoding = {0.0F, 0.0F, 0.0F, 0.0F};
    [encoder setFragmentBytes:output_encoding.data()
                       length:sizeof(output_encoding)
                      atIndex:kFragmentUniformSlot];
    id<MTLTexture> const unused = unused_sampler_texture_->Get();
    for (NSUInteger index = 0; index < kOverlayAtlasCount; ++index) {
      const std::shared_ptr<TextureRef>& atlas = atlases_.at(index).texture;
      [encoder setFragmentTexture:(atlas != nullptr ? atlas->Get() : unused) atIndex:index];
      [encoder setFragmentSamplerState:sampler_->Get() atIndex:index];
    }
    [encoder setFragmentTexture:(image != nil ? image : unused) atIndex:kOverlayImageSlot];
    [encoder setFragmentSamplerState:sampler_->Get() atIndex:kOverlayImageSlot];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle
                vertexStart:layer.first_vertex
                vertexCount:layer.vertex_count];
  }

  struct AtlasTexture {
    std::shared_ptr<TextureRef> texture;
    PixelSize size;
  };

  struct VertexSlot {
    std::shared_ptr<BufferRef> buffer;
    size_t capacity = 0;
  };

  MetalOverlay(id<MTLDevice> device, std::shared_ptr<MetalResourceCounters> counters,
               std::function<void()> wait_idle)
      : device_(device), counters_(std::move(counters)), wait_idle_(std::move(wait_idle)) {}

  absl::Status CreatePipeline(MTLPixelFormat target_format) {
    absl::StatusOr<std::shared_ptr<LibraryRef>> vertex =
        CompileMsl(device_, UiVertexShader(), counters_);
    if (!vertex.ok()) {
      return vertex.status();
    }
    absl::StatusOr<std::shared_ptr<LibraryRef>> fragment =
        CompileMsl(device_, UiFragmentShader(), counters_);
    if (!fragment.ok()) {
      return fragment.status();
    }
    vertex_library_ = *std::move(vertex);
    fragment_library_ = *std::move(fragment);
    target_format_ = target_format;
    absl::StatusOr<std::shared_ptr<PipelineRef>> pipeline = MakePipeline(constant_opacity_);
    if (!pipeline.ok()) {
      return pipeline.status();
    }
    pipeline_ = *std::move(pipeline);
    MTLSamplerDescriptor* const sampler = [[MTLSamplerDescriptor alloc] init];
    sampler.minFilter = MTLSamplerMinMagFilterLinear;
    sampler.magFilter = MTLSamplerMinMagFilterLinear;
    sampler.mipFilter = MTLSamplerMipFilterNotMipmapped;
    sampler.sAddressMode = MTLSamplerAddressModeClampToEdge;
    sampler.tAddressMode = MTLSamplerAddressModeClampToEdge;
    id<MTLSamplerState> const sampler_state = [device_ newSamplerStateWithDescriptor:sampler];
    if (sampler_state == nil) {
      return absl::UnavailableError("newSamplerStateWithDescriptor failed (overlay)");
    }
    sampler_ =
        std::make_shared<SamplerRef>(sampler_state, counters_, &MetalResourceCounters::samplers);
    return absl::OkStatus();
  }

  absl::StatusOr<std::shared_ptr<PipelineRef>> MakePipeline(bool constant_opacity) {
    NSString* const entry = EntryPointName();
    id<MTLFunction> const vertex_function = [vertex_library_->Get() newFunctionWithName:entry];
    id<MTLFunction> const fragment_function = [fragment_library_->Get() newFunctionWithName:entry];
    if (vertex_function == nil || fragment_function == nil) {
      return absl::InternalError("The Metal overlay shader has no entry point");
    }
    MTLVertexDescriptor* const layout = [MTLVertexDescriptor vertexDescriptor];
    constexpr std::array<MTLVertexFormat, kOverlayAttributeCount> kFormats = {
        MTLVertexFormatFloat4, MTLVertexFormatFloat4, MTLVertexFormatFloat4, MTLVertexFormatFloat4,
        MTLVertexFormatFloat3};
    constexpr std::array<NSUInteger, kOverlayAttributeCount> kOffsets = {0, 4, 8, 12, 16};
    for (NSUInteger index = 0; index < kOverlayAttributeCount; ++index) {
      layout.attributes[index].format = kFormats.at(index);
      layout.attributes[index].offset = kOffsets.at(index) * sizeof(float);
      layout.attributes[index].bufferIndex = kOverlayVertexSlot;
    }
    layout.layouts[kOverlayVertexSlot].stride = sizeof(OverlayVertex);
    layout.layouts[kOverlayVertexSlot].stepFunction = MTLVertexStepFunctionPerVertex;
    MTLRenderPipelineDescriptor* const descriptor = [[MTLRenderPipelineDescriptor alloc] init];
    descriptor.vertexFunction = vertex_function;
    descriptor.fragmentFunction = fragment_function;
    descriptor.vertexDescriptor = layout;
    MTLRenderPipelineColorAttachmentDescriptor* const color = descriptor.colorAttachments[0];
    color.pixelFormat = target_format_;
    color.blendingEnabled = YES;
    color.sourceRGBBlendFactor = MTLBlendFactorOne;
    color.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    color.rgbBlendOperation = MTLBlendOperationAdd;
    color.sourceAlphaBlendFactor = MTLBlendFactorOne;
    color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    color.alphaBlendOperation = MTLBlendOperationAdd;
    if (constant_opacity) {
      color.sourceRGBBlendFactor = MTLBlendFactorBlendColor;
      color.destinationRGBBlendFactor = MTLBlendFactorOneMinusBlendColor;
      color.sourceAlphaBlendFactor = MTLBlendFactorBlendAlpha;
      color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusBlendAlpha;
    }
    NSError* error = nil;
    id<MTLRenderPipelineState> const state =
        [device_ newRenderPipelineStateWithDescriptor:descriptor error:&error];
    if (state == nil) {
      return MetalError("newRenderPipelineStateWithDescriptor (overlay)", error);
    }
    return std::make_shared<PipelineRef>(state, counters_, &MetalResourceCounters::pipelines);
  }

  absl::StatusOr<std::shared_ptr<TextureRef>> CreateAtlasTexture(PixelSize size) {
    MTLTextureDescriptor* const descriptor = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
                                     width:static_cast<NSUInteger>(size.width)
                                    height:static_cast<NSUInteger>(size.height)
                                 mipmapped:NO];
    descriptor.usage = MTLTextureUsageShaderRead;
    descriptor.storageMode = MTLStorageModeShared;
    id<MTLTexture> const texture = [device_ newTextureWithDescriptor:descriptor];
    if (texture == nil) {
      return absl::UnavailableError("newTextureWithDescriptor failed (overlay atlas)");
    }
    return std::make_shared<TextureRef>(texture, counters_, &MetalResourceCounters::textures);
  }

  absl::Status UpdateAtlases(const OverlayFrame& frame) {
    bool idle = false;
    for (const OverlayAtlasUpdate& update : frame.atlas_updates) {
      AtlasTexture& atlas = atlases_.at(OverlaySlotOf(update.atlas));
      if (atlas.texture == nullptr || atlas.size != update.atlas_size) {
        if (!CoversWholeAtlas(update)) {
          return absl::FailedPreconditionError(
              "An overlay atlas needs a whole-atlas update before a partial one");
        }
        absl::StatusOr<std::shared_ptr<TextureRef>> texture = CreateAtlasTexture(update.atlas_size);
        if (!texture.ok()) {
          return texture.status();
        }
        atlas.texture = *std::move(texture);
        atlas.size = update.atlas_size;
      } else if (!idle) {
        wait_idle_();
        idle = true;
      }
      const MTLRegion region = MTLRegionMake2D(static_cast<NSUInteger>(update.region.x),
                                               static_cast<NSUInteger>(update.region.y),
                                               static_cast<NSUInteger>(update.region.width),
                                               static_cast<NSUInteger>(update.region.height));
      [atlas.texture->Get() replaceRegion:region
                              mipmapLevel:0
                                withBytes:update.coverage.data()
                              bytesPerRow:static_cast<NSUInteger>(update.region.width)];
    }
    return absl::OkStatus();
  }

  absl::Status UpdateImages(const OverlayFrame& frame) {
    for (const uint64_t released : frame.released_images) {
      images_.erase(released);
    }
    for (const OverlayImageUpdate& update : frame.image_updates) {
      MTLTextureDescriptor* const descriptor = [MTLTextureDescriptor
          texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                       width:static_cast<NSUInteger>(update.size.width)
                                      height:static_cast<NSUInteger>(update.size.height)
                                   mipmapped:NO];
      descriptor.usage = MTLTextureUsageShaderRead;
      descriptor.storageMode = MTLStorageModeShared;
      id<MTLTexture> const texture = [device_ newTextureWithDescriptor:descriptor];
      if (texture == nil) {
        return absl::UnavailableError("newTextureWithDescriptor failed (overlay image)");
      }
      const MTLRegion region = MTLRegionMake2D(0, 0, static_cast<NSUInteger>(update.size.width),
                                               static_cast<NSUInteger>(update.size.height));
      [texture replaceRegion:region
                 mipmapLevel:0
                   withBytes:update.rgba.data()
                 bytesPerRow:static_cast<NSUInteger>(update.size.width) * kRgbaBytesPerPixel];
      AtlasTexture& image = images_[update.id];
      image.texture =
          std::make_shared<TextureRef>(texture, counters_, &MetalResourceCounters::textures);
      image.size = update.size;
    }
    for (const OverlayBatch& batch : frame.batches) {
      if (batch.image != kNoOverlayImage && !images_.contains(batch.image)) {
        return absl::FailedPreconditionError(
            "An overlay batch draws an image that was never supplied");
      }
    }
    return absl::OkStatus();
  }

  absl::Status UploadVertices(const OverlayFrame& frame) {
    if (frame.vertices.empty()) {
      return absl::OkStatus();
    }
    const size_t bytes = frame.vertices.size_bytes();
    VertexSlot& slot = vertex_ring_.at(current_slot_);
    if (slot.buffer == nullptr || slot.capacity < bytes) {
      const size_t capacity = std::max({bytes, slot.capacity * 2, kMinimumVertexBytes});
      id<MTLBuffer> const buffer = [device_ newBufferWithLength:capacity
                                                        options:MTLResourceStorageModeShared];
      if (buffer == nil) {
        return absl::UnavailableError("newBufferWithLength failed (overlay vertices)");
      }
      slot.buffer = std::make_shared<BufferRef>(buffer, counters_, &MetalResourceCounters::buffers);
      slot.capacity = capacity;
    }
    std::memcpy(slot.buffer->Get().contents, frame.vertices.data(), bytes);
    return absl::OkStatus();
  }

  id<MTLDevice> device_;
  std::shared_ptr<MetalResourceCounters> counters_;
  std::function<void()> wait_idle_;
  std::shared_ptr<LibraryRef> vertex_library_;
  std::shared_ptr<LibraryRef> fragment_library_;
  std::shared_ptr<PipelineRef> pipeline_;
  std::shared_ptr<PipelineRef> glass_backdrop_pipeline_;
  std::shared_ptr<TextureRef> unused_sampler_texture_;
  std::shared_ptr<SamplerRef> sampler_;
  MTLPixelFormat target_format_ = MTLPixelFormatInvalid;
  std::array<AtlasTexture, kOverlayAtlasCount> atlases_;
  std::unordered_map<uint64_t, AtlasTexture> images_;
  std::array<VertexSlot, kVertexRingSize> vertex_ring_;
  size_t current_slot_ = 0;
  bool constant_opacity_ = false;
};
}

class MetalPresenter::Impl {
 public:
  static absl::StatusOr<std::unique_ptr<Impl>> Create(const MetalPresenterOptions& options);

  ~Impl();
  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;

  absl::Status Present(const PresentRequest& request);
  absl::Status SetScalingFilter(ScalingFilter filter);
  void SetObserver(std::shared_ptr<PresenterObserver> observer) { observer_ = std::move(observer); }
  void SetContentFrameRate(Rational frame_rate) {
    content_frame_rate_ = frame_rate;
    RefreshRateMatchPlan();
  }
  void SetDisplayRateMatch(DisplayRateMatch mode) {
    options_.display_rate_match = mode;
    RefreshRateMatchPlan();
  }
  void RequestRefresh(RefreshDemand demand);
  [[nodiscard]] bool CanPresent() const { return link_ == nil || sequencer_->IsOpen(); }
  void SetOverlaySource(std::shared_ptr<OverlaySource> source);
  void SetAmbientEffects(const AmbientEffects& effects);
  void SetWindowLifetime(std::shared_ptr<void> lifetime) { window_lifetime_ = std::move(lifetime); }
  bool HandleEvent(const SDL_Event& event);
  [[nodiscard]] RefreshRate CurrentRefreshRate() const { return refresh_rate_; }
  [[nodiscard]] PresenterStats Stats() const;
  [[nodiscard]] PresenterCapabilities Capabilities() const;

  absl::Status ResizeOffscreen(PixelSize logical_size, float pixel_density);
  absl::StatusOr<RgbaImage> ReadbackTarget();
  absl::StatusOr<ExtendedRgbaImage> ReadbackExtendedTarget();
  absl::StatusOr<RgbaImage> ReadbackTargetBytes();
  absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>> CreateTestSurface(
      const DecodedVideoFrame& frame);
  absl::StatusOr<RgbaImage> FilterImage(const RgbaImage& input,
                                        std::span<const AmbientFilterPass> passes);

  [[nodiscard]] std::shared_ptr<MetalResourceCounters> Counters() const { return counters_; }
  [[nodiscard]] PixelSize TargetPixels() const { return published_target_.Load(); }
  [[nodiscard]] float PixelDensity() const { return pixel_density_; }
  [[nodiscard]] PixelRect VideoRect() const;
  [[nodiscard]] std::string DeviceName() const;
  [[nodiscard]] std::vector<MetalBoundPlane> BoundPlanes() const;
  [[nodiscard]] PresentFeedbackCounters FeedbackCounters() const { return feedback_->Counters(); }
  void WaitIdle();
  [[nodiscard]] int64_t CompletedGpuTimeNs() const;
  [[nodiscard]] int64_t FailedCommandBuffers() const;

 private:
  explicit Impl(const MetalPresenterOptions& options);

  absl::Status Initialize();
  absl::StatusOr<std::shared_ptr<LibraryRef>> CompileLibrary(const ShaderBinaries& binaries);
  absl::StatusOr<std::shared_ptr<PipelineRef>> CreatePipeline(const LibraryRef& fragment_library);
  absl::Status CreateWindowTarget();
  void CreateDisplayLink();
  void DestroyDisplayLink();
  void OnLinkUpdate(CAMetalDisplayLinkUpdate* update) API_AVAILABLE(macos(14.0));
  void DeliverFeedback();
  void NoteLinkInterval(int64_t target_ns);
  void ApplyRateMatch();
  void RefreshWindowState();
  void RefreshOverlayGamut();
  void SetTargetPixels(PixelSize size) {
    target_pixels_ = size;
    published_target_.Store(size);
  }
  absl::Status SyncDrawableSize();
  absl::StatusOr<bool> SyncPresentTarget();
  absl::Status CreateSamplers();
  absl::StatusOr<std::shared_ptr<SamplerRef>> MakeSampler(MTLSamplerMinMagFilter filter);
  absl::StatusOr<std::shared_ptr<TextureRef>> MakePlaneTexture(const PlaneSpec& spec);
  absl::StatusOr<std::shared_ptr<TextureRef>> MakeRenderTarget(PixelSize size);
  absl::Status CreateTextureCache();
  void FlushTextureCache();
  absl::StatusOr<std::shared_ptr<TextureRef>> ImportPlane(CVPixelBufferRef buffer,
                                                          const PlaneSpec& spec, size_t plane);
  absl::StatusOr<BoundFrame> ImportCoreVideo(const CoreVideoSurface& surface,
                                             const ColorSpace& color,
                                             const std::shared_ptr<const void>& storage);
  absl::StatusOr<FramePlan> PlanFrame(const DecodedVideoFrame& frame) const;
  absl::StatusOr<OverlayFrame> BuildOverlay();
  absl::Status PrepareOverlay(const OverlayFrame& frame);
  absl::StatusOr<PlaneSet*> AcquirePlaneSet(PixelFormat format, PixelSize size,
                                            const PlaneLayout& layout);
  absl::Status BindFrame(const DecodedVideoFrame& frame, const FramePlan& plan);
  static void UploadPlanes(const DecodedVideoFrame& frame, const PlaneLayout& layout,
                           const PlaneSet& set);
  struct AmbientDraw {
    AmbientPlan plan;
    PixelRect box;
  };
  using ScratchSet = std::array<std::shared_ptr<TextureRef>, kAmbientMaxFilterPasses>;
  struct GlassSlot {
    std::shared_ptr<TextureRef> backdrop;
    ScratchSet scratch;
  };
  struct GlassDraw {
    float backdrop_opacity = 0;
  };
  struct SampleConversion {
    ConversionParams params;
    std::optional<ToneMapParams> tone_map;
  };

  AmbientDraw PrepareAmbient(id<MTLCommandBuffer> commands, const PresentRequest& request);
  absl::Status EncodeAmbientSample(id<MTLCommandBuffer> commands, const PresentRequest& request,
                                   const AmbientDraw& ambient);
  void ReleaseAmbient();
  absl::StatusOr<std::shared_ptr<TextureRef>> MakeAmbientTexture(PixelSize size);
  absl::StatusOr<id<MTLTexture>> ScratchTexture(ScratchSet& set, size_t index, PixelSize size);
  absl::Status EnsureFilterPipeline();
  struct EffectPipeline {
    std::shared_ptr<LibraryRef> library;
    std::shared_ptr<PipelineRef> pipeline;
  };
  [[nodiscard]] PipelineRef* EffectPipelineFor(const std::shared_ptr<const AmbientEffect>& effect);
  absl::Status EncodeAmbientFilter(id<MTLCommandBuffer> commands, id<MTLTexture> source,
                                   id<MTLTexture> destination,
                                   std::span<const AmbientFilterPass> passes, ScratchSet& scratch);
  absl::StatusOr<SampleConversion> ConvertForSample(const PresentRequest& request) const;
  absl::Status EnsureBackdrop(std::unique_ptr<MetalOverlay>& backdrop, bool constant_opacity);
  std::vector<GlassDraw> PrepareGlass(id<MTLCommandBuffer> commands, const PresentRequest& request,
                                      const OverlayFrame& overlay, const AmbientDraw& ambient);
  absl::Status EncodeGlassSample(id<MTLCommandBuffer> commands, const PresentRequest& request,
                                 const AmbientDraw& ambient, const PixelRect& box,
                                 const VideoFilterStack& filter, GlassSlot& slot);
  void DrawGlass(id<MTLRenderCommandEncoder> encoder, const OverlayFrame& overlay,
                 std::span<const GlassDraw> glass);
  PixelRect EncodeVideoPass(id<MTLCommandBuffer> commands, id<MTLTexture> target,
                            const PresentRequest& request, const OverlayFrame& overlay,
                            const AmbientDraw& ambient, std::span<const GlassDraw> glass);
  void DrawVideo(id<MTLRenderCommandEncoder> encoder, const BoundFrame& frame,
                 const ConversionParams& params, const std::optional<ToneMapParams>& tone_map,
                 const VideoPlacement& placement, PixelSize extent);
  void Commit(id<MTLCommandBuffer> commands);
  bool WaitForCompletion(int seen);
  void WaitForRoom();
  void CountDrop(const PresentRequest& request);
  void RecordPresented(const PresentRequest& request, int64_t acquire_ticks, int64_t submit_ticks,
                       const PixelRect& video_rect);
  void WatchPresented(id<CAMetalDrawable> drawable);
  void RefreshRateMatchPlan();

  MetalPresenterOptions options_;
  std::shared_ptr<void> window_lifetime_;
  SDL_MetalView metal_view_ = nullptr;
  CAMetalLayer* layer_ = nil;
  MTLPixelFormat target_format_ = kOffscreenFormat;
  OverlayGamut overlay_gamut_ = OverlayGamut::kSrgb;
  std::unique_ptr<MetalOverlay> overlay_;
  std::unique_ptr<MetalOverlay> backdrop_;
  AmbientFill ambient_;
  std::array<std::shared_ptr<TextureRef>, kAmbientSlotCount> ambient_slots_;
  PixelSize ambient_size_;
  ScratchSet ambient_scratch_;
  std::array<GlassSlot, kMaxOverlayGlass> glass_slots_;
  std::shared_ptr<LibraryRef> filter_library_;
  std::shared_ptr<PipelineRef> filter_pipeline_;
  AmbientEffects ambient_effects_;
  std::map<std::shared_ptr<const AmbientEffect>, EffectPipeline> effect_pipelines_;
  std::shared_ptr<MetalResourceCounters> counters_ = std::make_shared<MetalResourceCounters>();
  std::shared_ptr<FlightGate> gate_ = std::make_shared<FlightGate>();
  id<MTLDevice> device_ = nil;
  id<MTLCommandQueue> queue_ = nil;
  std::shared_ptr<LibraryRef> vertex_library_;
  std::shared_ptr<LibraryRef> fragment_library_;
  std::shared_ptr<LibraryRef> tone_map_library_;
  std::shared_ptr<PipelineRef> pipeline_;
  std::shared_ptr<PipelineRef> tone_map_pipeline_;
  std::shared_ptr<SamplerRef> luma_sampler_;
  std::shared_ptr<SamplerRef> chroma_sampler_;
  std::shared_ptr<TextureRef> target_;
  PixelSize target_pixels_;
  PublishedPixelSize published_target_;
  float pixel_density_ = 1.0F;
  CVMetalTextureCacheRef texture_cache_ = nullptr;
  std::vector<PlaneSet> pool_;
  PixelFormat pool_format_ = PixelFormat::kUnknown;
  PixelSize pool_size_;
  std::optional<BoundFrame> current_;
  uint64_t current_source_ = 0;
  Rational sample_aspect_ratio_ = Rational::Of(1, 1);
  std::optional<PixelRect> bounds_;
  VideoFit fit_ = VideoFit::kContain;
  RefreshRate refresh_rate_;
  Rational content_frame_rate_;
  DisplayRateMatchPlan rate_match_;
  PresenterStats stats_;
  std::shared_ptr<std::atomic<uint64_t>> shown_refreshes_ =
      std::make_shared<std::atomic<uint64_t>>(0);
  std::shared_ptr<std::atomic<uint64_t>> discarded_refreshes_ =
      std::make_shared<std::atomic<uint64_t>>(0);
  std::shared_ptr<PresenterObserver> observer_;
  std::shared_ptr<OverlaySource> overlay_source_;
  uint64_t refresh_sequence_ = 0;
  id link_ = nil;
  id link_delegate_ = nil;
  std::string link_fallback_reason_;
  std::unique_ptr<MetalLinkSwitch> link_switch_;
  std::unique_ptr<RefreshSequencer> sequencer_;
  std::shared_ptr<PresentFeedbackQueue> feedback_ = std::make_shared<PresentFeedbackQueue>();
  HostTimeBridge bridge_;
  id<CAMetalDrawable> open_drawable_ = nil;
  std::optional<RefreshDeadline> open_deadline_;
  std::optional<double> requested_hertz_;
  int64_t last_link_target_ns_ = 0;
  int64_t interval_sum_ns_ = 0;
  int interval_samples_ = 0;
  bool rate_match_effective_ = false;
  bool screen_variable_ = false;
};

MetalPresenter::Impl::Impl(const MetalPresenterOptions& options)
    : options_(options), ambient_(WithSystemAmbientConditions(options.ambient)) {}

absl::StatusOr<std::unique_ptr<MetalPresenter::Impl>> MetalPresenter::Impl::Create(
    const MetalPresenterOptions& options) {
  @autoreleasepool {
    std::unique_ptr<Impl> impl(new Impl(options));
    if (absl::Status status = impl->Initialize(); !status.ok()) {
      return status;
    }
    return impl;
  }
}

MetalPresenter::Impl::~Impl() {
  @autoreleasepool {
    DestroyDisplayLink();
    WaitIdle();
    current_.reset();
    FlushTextureCache();
    if (texture_cache_ != nullptr) {
      CFRelease(texture_cache_);
      texture_cache_ = nullptr;
    }
    pool_.clear();
    target_.reset();
    overlay_.reset();
    backdrop_.reset();
    glass_slots_ = {};
    ReleaseAmbient();
    filter_pipeline_.reset();
    filter_library_.reset();
    effect_pipelines_.clear();
    layer_ = nil;
    if (metal_view_ != nullptr) {
      SDL_Metal_DestroyView(metal_view_);
      metal_view_ = nullptr;
    }
    luma_sampler_.reset();
    chroma_sampler_.reset();
    tone_map_pipeline_.reset();
    pipeline_.reset();
    tone_map_library_.reset();
    fragment_library_.reset();
    vertex_library_.reset();
    queue_ = nil;
    device_ = nil;
  }
}

absl::Status MetalPresenter::Impl::Initialize() {
  device_ = MTLCreateSystemDefaultDevice();
  if (device_ == nil) {
    return absl::UnavailableError("No Metal device is available");
  }
  queue_ = [device_ newCommandQueue];
  if (queue_ == nil) {
    return absl::UnavailableError("The Metal device has no command queue");
  }
  const bool wide_offscreen =
      options_.window == nullptr && options_.offscreen_display_gamut != OverlayGamut::kSrgb;
  const bool extended_target = [device_ supportsFamily:MTLGPUFamilyApple2];
  if (wide_offscreen && !extended_target) {
    return absl::UnavailableError("The Metal device has no extended-range target");
  }
  target_format_ = options_.window == nullptr ? kOffscreenFormat : kWindowFormat;
  if (extended_target && (options_.window != nullptr || wide_offscreen)) {
    target_format_ = kExtendedFormat;
  }
  absl::StatusOr<std::shared_ptr<LibraryRef>> vertex =
      CompileLibrary(FullscreenTriangleVertexShader());
  if (!vertex.ok()) {
    return vertex.status();
  }
  absl::StatusOr<std::shared_ptr<LibraryRef>> fragment = CompileLibrary(YuvToRgbFragmentShader());
  if (!fragment.ok()) {
    return fragment.status();
  }
  absl::StatusOr<std::shared_ptr<LibraryRef>> tone_map = CompileLibrary(YuvToneMapFragmentShader());
  if (!tone_map.ok()) {
    return tone_map.status();
  }
  vertex_library_ = *std::move(vertex);
  fragment_library_ = *std::move(fragment);
  tone_map_library_ = *std::move(tone_map);
  absl::StatusOr<std::shared_ptr<PipelineRef>> pipeline = CreatePipeline(*fragment_library_);
  if (!pipeline.ok()) {
    return pipeline.status();
  }
  absl::StatusOr<std::shared_ptr<PipelineRef>> tone_map_pipeline =
      CreatePipeline(*tone_map_library_);
  if (!tone_map_pipeline.ok()) {
    return tone_map_pipeline.status();
  }
  pipeline_ = *std::move(pipeline);
  tone_map_pipeline_ = *std::move(tone_map_pipeline);
  if (absl::Status status = CreateSamplers(); !status.ok()) {
    return status;
  }
  if (absl::Status status = CreateTextureCache(); !status.ok()) {
    return status;
  }
  if (options_.window != nullptr) {
    if (absl::Status status = CreateWindowTarget(); !status.ok()) {
      return status;
    }
  } else if (absl::Status status =
                 ResizeOffscreen(options_.offscreen_logical_size, options_.offscreen_pixel_density);
             !status.ok()) {
    return status;
  }
  RefreshOverlayGamut();
  RefreshRateMatchPlan();
  return absl::OkStatus();
}

void MetalPresenter::Impl::RefreshOverlayGamut() {
  if (target_format_ != kExtendedFormat) {
    overlay_gamut_ = OverlayGamut::kSrgb;
    return;
  }
  const OverlayGamut display = options_.window == nullptr ? options_.offscreen_display_gamut
                                                          : ReadCocoaWindowGamut(options_.window);
  overlay_gamut_ = NarrowerOverlayGamut(display, OverlayGamut::kDisplayP3);
}

absl::StatusOr<std::shared_ptr<LibraryRef>> MetalPresenter::Impl::CompileLibrary(
    const ShaderBinaries& binaries) {
  return CompileMsl(device_, binaries, counters_);
}

absl::StatusOr<std::shared_ptr<PipelineRef>> MetalPresenter::Impl::CreatePipeline(
    const LibraryRef& fragment_library) {
  NSString* const entry = EntryPointName();
  id<MTLFunction> const vertex = [vertex_library_->Get() newFunctionWithName:entry];
  id<MTLFunction> const fragment = [fragment_library.Get() newFunctionWithName:entry];
  if (vertex == nil || fragment == nil) {
    return absl::InternalError("The Metal shader has no entry point");
  }
  MTLRenderPipelineDescriptor* const descriptor = [[MTLRenderPipelineDescriptor alloc] init];
  descriptor.vertexFunction = vertex;
  descriptor.fragmentFunction = fragment;
  descriptor.colorAttachments[0].pixelFormat = target_format_;
  NSError* error = nil;
  id<MTLRenderPipelineState> const state = [device_ newRenderPipelineStateWithDescriptor:descriptor
                                                                                   error:&error];
  if (state == nil) {
    return MetalError("newRenderPipelineStateWithDescriptor", error);
  }
  return std::make_shared<PipelineRef>(state, counters_, &MetalResourceCounters::pipelines);
}

absl::StatusOr<std::shared_ptr<SamplerRef>> MetalPresenter::Impl::MakeSampler(
    MTLSamplerMinMagFilter filter) {
  MTLSamplerDescriptor* const descriptor = [[MTLSamplerDescriptor alloc] init];
  descriptor.minFilter = filter;
  descriptor.magFilter = filter;
  descriptor.mipFilter = MTLSamplerMipFilterNotMipmapped;
  descriptor.sAddressMode = MTLSamplerAddressModeClampToEdge;
  descriptor.tAddressMode = MTLSamplerAddressModeClampToEdge;
  descriptor.rAddressMode = MTLSamplerAddressModeClampToEdge;
  id<MTLSamplerState> const sampler = [device_ newSamplerStateWithDescriptor:descriptor];
  if (sampler == nil) {
    return absl::UnavailableError("newSamplerStateWithDescriptor failed");
  }
  return std::make_shared<SamplerRef>(sampler, counters_, &MetalResourceCounters::samplers);
}

absl::Status MetalPresenter::Impl::CreateSamplers() {
  absl::StatusOr<std::shared_ptr<SamplerRef>> luma = MakeSampler(
      options_.scaling_filter == ScalingFilter::kLinear ? MTLSamplerMinMagFilterLinear
                                                        : MTLSamplerMinMagFilterNearest);
  if (!luma.ok()) {
    return luma.status();
  }
  if (chroma_sampler_ == nullptr) {
    absl::StatusOr<std::shared_ptr<SamplerRef>> chroma = MakeSampler(MTLSamplerMinMagFilterLinear);
    if (!chroma.ok()) {
      return chroma.status();
    }
    chroma_sampler_ = *std::move(chroma);
  }
  luma_sampler_ = *std::move(luma);
  return absl::OkStatus();
}

absl::Status MetalPresenter::Impl::SetScalingFilter(ScalingFilter filter) {
  if (options_.scaling_filter == filter) {
    return absl::OkStatus();
  }
  @autoreleasepool {
    const ScalingFilter previous = options_.scaling_filter;
    options_.scaling_filter = filter;
    if (absl::Status status = CreateSamplers(); !status.ok()) {
      options_.scaling_filter = previous;
      return status;
    }
  }
  return absl::OkStatus();
}

PresenterCapabilities MetalPresenter::Impl::Capabilities() const {
  PresenterCapabilities capabilities;
  capabilities.backend = "metal";
  capabilities.offscreen = options_.window == nullptr;
  const PresenterCapabilities surfaces = MetalSurfaceCapabilities();
  capabilities.imported_surface_kinds = surfaces.imported_surface_kinds;
  if (link_ != nil) {
    capabilities.refresh_drive = RefreshDrive::kDisplayLink;
    capabilities.present_timing = PresentTimingSupport::kPlatform;
  } else {
    capabilities.refresh_drive = RefreshDrive::kBlockingPresent;
    capabilities.present_timing = PresentTimingSupport::kNone;
    capabilities.present_timing_fallback_reason =
        options_.window == nullptr
            ? "The offscreen Metal presenter has no display link, so it has no display timing "
              "source"
            : link_fallback_reason_;
  }
  capabilities.rate_match = rate_match_;
  capabilities.rate_match_effective = rate_match_effective_;
  capabilities.variable_refresh = link_ != nil && screen_variable_;
  capabilities.cpu_formats = surfaces.cpu_formats;
  capabilities.overlay_gamut = overlay_gamut_;
  return capabilities;
}

std::string MetalPresenter::Impl::DeviceName() const {
  if (device_ == nil) {
    return {};
  }
  const char* name = device_.name.UTF8String;
  return name == nullptr ? std::string() : std::string(name);
}

void MetalPresenter::Impl::RefreshRateMatchPlan() {
  ScreenRates screen = DescribeScreenRates(options_.window);
  if (refresh_rate_.is_known()) {
    screen.rates.push_back(refresh_rate_.hertz);
  }
  screen_variable_ = screen.variable;
  const bool can_follow = link_ != nil && screen.variable;
  rate_match_ = PlanDisplayRateMatch(options_.display_rate_match, content_frame_rate_,
                                     refresh_rate_.hertz, screen.rates, can_follow, false);
  if (link_ != nil && !can_follow && rate_match_.status == DisplayRateMatchStatus::kUnsupported) {
    rate_match_.reason = "The display has no variable refresh rate, so the link cannot follow the "
                         "content rate";
  }
  ApplyRateMatch();
}

void MetalPresenter::Impl::ApplyRateMatch() {
  if (link_ == nil) {
    return;
  }
  std::optional<double> hertz;
  if (rate_match_.requested_rate.has_value() && rate_match_.requested_rate->is_positive()) {
    hertz = static_cast<double>(rate_match_.requested_rate->numerator()) /
            static_cast<double>(rate_match_.requested_rate->denominator());
  }
  if (hertz == requested_hertz_) {
    return;
  }
  requested_hertz_ = hertz;
  last_link_target_ns_ = 0;
  interval_sum_ns_ = 0;
  interval_samples_ = 0;
  rate_match_effective_ = false;
  if (@available(macOS 14.0, *)) {
    const auto link = static_cast<CAMetalDisplayLink*>(link_);
    link.preferredFrameRateRange =
        hertz.has_value()
            ? CAFrameRateRangeMake(static_cast<float>(*hertz), static_cast<float>(*hertz),
                                   static_cast<float>(*hertz))
            : CAFrameRateRangeDefault;
  }
}

void MetalPresenter::Impl::NoteLinkInterval(int64_t target_ns) {
  if (last_link_target_ns_ != 0) {
    const int64_t gap = target_ns - last_link_target_ns_;
    if (gap > 0 && gap < kContinuousGapNs) {
      interval_sum_ns_ += gap;
      ++interval_samples_;
    } else {
      interval_sum_ns_ = 0;
      interval_samples_ = 0;
    }
  }
  last_link_target_ns_ = target_ns;
  if (!requested_hertz_.has_value() || interval_samples_ < kRateMatchSamples) {
    return;
  }
  const double expected = kNanosecondsPerSecond / *requested_hertz_;
  const double measured = static_cast<double>(interval_sum_ns_) / interval_samples_;
  rate_match_effective_ = std::abs(measured - expected) <= expected * kRateMatchTolerance;
}

absl::StatusOr<std::shared_ptr<TextureRef>> MetalPresenter::Impl::MakePlaneTexture(
    const PlaneSpec& spec) {
  MTLTextureDescriptor* const descriptor =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:PlanePixelFormatOf(spec.format)
                                                         width:static_cast<NSUInteger>(spec.width)
                                                        height:static_cast<NSUInteger>(spec.height)
                                                     mipmapped:NO];
  descriptor.usage = MTLTextureUsageShaderRead;
  descriptor.storageMode = MTLStorageModeShared;
  id<MTLTexture> const texture = [device_ newTextureWithDescriptor:descriptor];
  if (texture == nil) {
    return absl::UnavailableError("newTextureWithDescriptor failed (plane)");
  }
  return std::make_shared<TextureRef>(texture, counters_, &MetalResourceCounters::textures);
}

absl::StatusOr<std::shared_ptr<TextureRef>> MetalPresenter::Impl::MakeRenderTarget(PixelSize size) {
  MTLTextureDescriptor* const descriptor =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:target_format_
                                                         width:static_cast<NSUInteger>(size.width)
                                                        height:static_cast<NSUInteger>(size.height)
                                                     mipmapped:NO];
  descriptor.usage = MTLTextureUsageRenderTarget;
  descriptor.storageMode = MTLStorageModePrivate;
  id<MTLTexture> const texture = [device_ newTextureWithDescriptor:descriptor];
  if (texture == nil) {
    return absl::UnavailableError("newTextureWithDescriptor failed (target)");
  }
  return std::make_shared<TextureRef>(texture, counters_, &MetalResourceCounters::textures);
}

absl::Status MetalPresenter::Impl::ResizeOffscreen(PixelSize logical_size, float pixel_density) {
  if (options_.window != nullptr) {
    return absl::FailedPreconditionError("A window target cannot be resized offscreen");
  }
  const PixelSize pixels = ScaleToPixels(logical_size, pixel_density);
  if (pixels.width <= 0 || pixels.height <= 0) {
    return absl::InvalidArgumentError("Offscreen size must be positive");
  }
  @autoreleasepool {
    absl::StatusOr<std::shared_ptr<TextureRef>> target = MakeRenderTarget(pixels);
    if (!target.ok()) {
      return target.status();
    }
    WaitIdle();
    target_ = *std::move(target);
    FlushTextureCache();
  }
  SetTargetPixels(pixels);
  pixel_density_ = pixel_density;
  return absl::OkStatus();
}

absl::Status MetalPresenter::Impl::CreateWindowTarget() {
  metal_view_ = SDL_Metal_CreateView(options_.window);
  if (metal_view_ == nullptr) {
    return SdlError("SDL_Metal_CreateView");
  }
  auto* const layer = (__bridge CAMetalLayer*)SDL_Metal_GetLayer(metal_view_);
  if (![layer isKindOfClass:[CAMetalLayer class]]) {
    return absl::UnavailableError("The SDL Metal view has no CAMetalLayer");
  }
  layer.device = device_;
  layer.pixelFormat = target_format_;
  layer.framebufferOnly = YES;
  layer.displaySyncEnabled = YES;
  layer.maximumDrawableCount = kWindowDrawableCount;
  layer.opaque = YES;
  CGColorSpaceRef colour_space = CGColorSpaceCreateWithName(
      target_format_ == kExtendedFormat ? kCGColorSpaceExtendedSRGB : kCGColorSpaceSRGB);
  layer.colorspace = colour_space;
  CGColorSpaceRelease(colour_space);
  layer_ = layer;
  CreateDisplayLink();
  RefreshWindowState();
  return absl::OkStatus();
}

void MetalPresenter::Impl::CreateDisplayLink() {
  if (@available(macOS 14.0, *)) {
    bridge_ = SampleHostTimeBridge();
    LuxMetalLinkDelegate* const delegate = [[LuxMetalLinkDelegate alloc] init];
    Impl* const self = this;
    delegate.handler = ^(CAMetalDisplayLinkUpdate* update) {
      self->OnLinkUpdate(update);
    };
    CAMetalDisplayLink* const link = [[CAMetalDisplayLink alloc] initWithMetalLayer:layer_];
    link.delegate = delegate;
    link.preferredFrameLatency = 2.0F;
    link_ = link;
    link_delegate_ = delegate;
    link_switch_ = std::make_unique<MetalLinkSwitch>(link_);
    sequencer_ = std::make_unique<RefreshSequencer>(*link_switch_);
    [link addToRunLoop:[NSRunLoop currentRunLoop] forMode:NSRunLoopCommonModes];
    return;
  }
  link_fallback_reason_ =
      "CAMetalDisplayLink needs macOS 14, so the Metal presenter is paced by blocking presents";
}

void MetalPresenter::Impl::DestroyDisplayLink() {
  if (link_ == nil) {
    return;
  }
  if (@available(macOS 14.0, *)) {
    static_cast<LuxMetalLinkDelegate*>(link_delegate_).handler = nil;
    [static_cast<CAMetalDisplayLink*>(link_) invalidate];
  }
  sequencer_.reset();
  link_switch_.reset();
  link_delegate_ = nil;
  link_ = nil;
}

void MetalPresenter::Impl::RequestRefresh(RefreshDemand demand) {
  if (sequencer_ != nullptr) {
    sequencer_->Request(demand);
  }
}

PresenterStats MetalPresenter::Impl::Stats() const {
  PresenterStats stats = stats_;
  stats.shown_refreshes = shown_refreshes_->load();
  stats.discarded_refreshes = discarded_refreshes_->load();
  stats.refresh_link_running = sequencer_ != nullptr && sequencer_->State() != RefreshState::kIdle;
  return stats;
}

void MetalPresenter::Impl::DeliverFeedback() {
  const std::vector<PresentFeedback> ready = feedback_->TakeReady();
  if (observer_ == nullptr) {
    return;
  }
  const std::shared_ptr<PresenterObserver> observer = observer_;
  for (const PresentFeedback& feedback : ready) {
    observer->OnPresentFeedback(feedback);
  }
}

void MetalPresenter::Impl::OnLinkUpdate(CAMetalDisplayLinkUpdate* update) {
  @autoreleasepool {
    if (sequencer_ == nullptr || !sequencer_->Open()) {
      return;
    }
    const int64_t target_ns = SecondsToNanoseconds(update.targetPresentationTimestamp);
    NoteLinkInterval(target_ns);
    DeliverFeedback();
    open_drawable_ = update.drawable;
    open_deadline_ = RefreshDeadline{
        .deadline_ticks_ns = bridge_.ToTicks(SecondsToNanoseconds(update.targetTimestamp)),
        .target_present_ticks_ns = bridge_.ToTicks(target_ns)};
    const std::shared_ptr<PresenterObserver> observer = observer_;
    if (observer != nullptr) {
      observer->OnRefreshDue(*open_deadline_);
    }
    open_drawable_ = nil;
    open_deadline_.reset();
    sequencer_->Close();
  }
}

absl::Status MetalPresenter::Impl::SyncDrawableSize() {
  int width = 0;
  int height = 0;
  if (!SDL_GetWindowSizeInPixels(options_.window, &width, &height)) {
    return SdlError("SDL_GetWindowSizeInPixels");
  }
  const float density = SDL_GetWindowPixelDensity(options_.window);
  if (density > 0.0F) {
    pixel_density_ = density;
  }
  if (layer_.contentsScale != pixel_density_) {
    layer_.contentsScale = pixel_density_;
  }
  const CGSize drawable = layer_.drawableSize;
  if (width > 0 && height > 0 && (drawable.width != width || drawable.height != height)) {
    layer_.drawableSize = CGSizeMake(width, height);
  }
  SetTargetPixels(PixelSize{.width = width, .height = height});
  return absl::OkStatus();
}

void MetalPresenter::Impl::RefreshWindowState() {
  static_cast<void>(SyncDrawableSize());
  const RefreshRate rate = ReadWindowRefreshRate(options_.window);
  if (rate.hertz != refresh_rate_.hertz) {
    refresh_rate_ = rate;
    if (observer_ != nullptr) {
      observer_->OnRefreshRateChanged(refresh_rate_);
    }
  }
  RefreshOverlayGamut();
  RefreshRateMatchPlan();
}

bool MetalPresenter::Impl::HandleEvent(const SDL_Event& event) {
  if (!IsDisplayStateEvent(event)) {
    return false;
  }
  if (options_.window != nullptr) {
    @autoreleasepool {
      RefreshWindowState();
    }
  }
  return true;
}

void MetalPresenter::Impl::SetOverlaySource(std::shared_ptr<OverlaySource> source) {
  WaitIdle();
  overlay_.reset();
  overlay_source_ = std::move(source);
}

absl::Status MetalPresenter::Impl::PrepareOverlay(const OverlayFrame& frame) {
  if (frame.vertices.empty() && frame.atlas_updates.empty() && frame.image_updates.empty() &&
      frame.released_images.empty()) {
    return absl::OkStatus();
  }
  if (overlay_ == nullptr) {
    absl::StatusOr<std::unique_ptr<MetalOverlay>> created =
        MetalOverlay::Create(device_, target_format_, counters_, [this] { WaitIdle(); });
    if (!created.ok()) {
      return created.status();
    }
    overlay_ = *std::move(created);
  }
  return overlay_->Prepare(frame);
}

int64_t MetalPresenter::Impl::CompletedGpuTimeNs() const {
  const std::scoped_lock lock(gate_->mutex);
  return gate_->completed_gpu_ns;
}

int64_t MetalPresenter::Impl::FailedCommandBuffers() const {
  const std::scoped_lock lock(gate_->mutex);
  return gate_->failed_command_buffers;
}

void MetalPresenter::Impl::WaitIdle() {
  std::unique_lock<std::mutex> lock(gate_->mutex);
  gate_->changed.wait(lock, [this] { return gate_->in_flight == 0; });
}

void MetalPresenter::Impl::WaitForRoom() {
  std::unique_lock<std::mutex> lock(gate_->mutex);
  gate_->changed.wait(lock, [this] { return gate_->in_flight < kMaxFramesInFlight; });
}

bool MetalPresenter::Impl::WaitForCompletion(int seen) {
  std::unique_lock<std::mutex> lock(gate_->mutex);
  if (gate_->in_flight == 0) {
    return false;
  }
  gate_->changed.wait(lock, [this, seen] { return gate_->in_flight < seen; });
  return true;
}

absl::StatusOr<FramePlan> MetalPresenter::Impl::PlanFrame(const DecodedVideoFrame& frame) const {
  FramePlan plan;
  if (frame.format == PixelFormat::kOpaque) {
    if (frame.storage == nullptr) {
      return absl::InvalidArgumentError("Opaque frame has no surface storage");
    }
    const GpuSurfaceHandle* const handle = SurfaceOf(frame);
    if (const auto* core_video = dynamic_cast<const CoreVideoSurface*>(handle);
        core_video != nullptr) {
      return PlanCoreVideo(*core_video, frame);
    }
    const auto* surface = dynamic_cast<const MetalTextureSurface*>(handle);
    if (surface == nullptr) {
      return absl::UnimplementedError("Surface kind has no import path");
    }
    if (surface->Owner() != counters_.get()) {
      return absl::InvalidArgumentError("Surface belongs to another Metal device");
    }
    plan.surface = surface;
    return plan;
  }
  plan.layout = DescribePlanes(frame.format, frame.width, frame.height);
  if (!plan.layout.has_value()) {
    return absl::InvalidArgumentError("Unsupported frame format or size");
  }
  if (!HasUsablePlanes(frame, *plan.layout)) {
    return absl::InvalidArgumentError("Frame plane is missing or too narrow");
  }
  return plan;
}

absl::Status MetalPresenter::Impl::CreateTextureCache() {
  const CVReturn result =
      CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, device_, nil, &texture_cache_);
  if (result != kCVReturnSuccess) {
    texture_cache_ = nullptr;
    return CoreVideoError("CVMetalTextureCacheCreate", result);
  }
  return absl::OkStatus();
}

void MetalPresenter::Impl::FlushTextureCache() {
  if (texture_cache_ != nullptr) {
    CVMetalTextureCacheFlush(texture_cache_, 0);
  }
}

absl::StatusOr<std::shared_ptr<TextureRef>> MetalPresenter::Impl::ImportPlane(
    CVPixelBufferRef buffer, const PlaneSpec& spec, size_t plane) {
  CVMetalTextureRef imported = nullptr;
  const CVReturn result = CVMetalTextureCacheCreateTextureFromImage(
      kCFAllocatorDefault, texture_cache_, buffer, nil, PlanePixelFormatOf(spec.format),
      CVPixelBufferGetWidthOfPlane(buffer, plane), CVPixelBufferGetHeightOfPlane(buffer, plane),
      plane, &imported);
  if (result != kCVReturnSuccess || imported == nullptr) {
    return CoreVideoError("CVMetalTextureCacheCreateTextureFromImage", result);
  }
  id<MTLTexture> const texture = CVMetalTextureGetTexture(imported);
  if (texture == nil) {
    CFRelease(imported);
    return absl::UnavailableError("The imported Core Video plane has no Metal texture");
  }
  const auto owner = std::make_shared<ImportedTexture>(imported, texture, counters_);
  return std::shared_ptr<TextureRef>(owner, &owner->texture);
}

absl::StatusOr<BoundFrame> MetalPresenter::Impl::ImportCoreVideo(
    const CoreVideoSurface& surface, const ColorSpace& color,
    const std::shared_ptr<const void>& storage) {
  const SurfaceLayout layout = surface.Layout();
  const std::optional<PlaneLayout> planes =
      DescribePlanes(layout.format, layout.size.width, layout.size.height);
  if (!planes.has_value()) {
    return absl::InvalidArgumentError("Unsupported Core Video surface layout");
  }
  auto* const buffer = static_cast<CVPixelBufferRef>(surface.PixelBuffer());
  BoundFrame bound;
  bound.format = layout.format;
  bound.size = layout.size;
  bound.color = color;
  for (size_t index = 0; index < planes->plane_count; ++index) {
    absl::StatusOr<std::shared_ptr<TextureRef>> texture =
        ImportPlane(buffer, planes->planes.at(index), index);
    if (!texture.ok()) {
      return texture.status();
    }
    bound.textures.at(index) = *std::move(texture);
  }
  bound.keep_alive = storage;
  return bound;
}

absl::StatusOr<OverlayFrame> MetalPresenter::Impl::BuildOverlay() {
  if (overlay_source_ == nullptr) {
    return OverlayFrame{};
  }
  OverlayTargetInfo info;
  info.pixels = target_pixels_;
  info.pixel_density = pixel_density_;
  info.gamut = overlay_gamut_;
  absl::StatusOr<OverlayFrame> frame = overlay_source_->BuildOverlay(info);
  if (!frame.ok()) {
    return frame.status();
  }
  if (absl::Status status = ValidateOverlayFrame(*frame, info); !status.ok()) {
    overlay_source_->DiscardOverlay();
    return status;
  }
  return frame;
}

absl::StatusOr<PlaneSet*> MetalPresenter::Impl::AcquirePlaneSet(PixelFormat format, PixelSize size,
                                                                const PlaneLayout& layout) {
  if (pool_format_ != format || pool_size_ != size) {
    WaitIdle();
    pool_.clear();
    pool_format_ = format;
    pool_size_ = size;
  }
  for (;;) {
    for (PlaneSet& set : pool_) {
      if (set.textures.at(0).use_count() == 1) {
        return &set;
      }
    }
    if (pool_.size() < kMaxPlaneSets) {
      PlaneSet fresh;
      for (size_t index = 0; index < layout.plane_count; ++index) {
        absl::StatusOr<std::shared_ptr<TextureRef>> texture =
            MakePlaneTexture(layout.planes.at(index));
        if (!texture.ok()) {
          return texture.status();
        }
        fresh.textures.at(index) = *std::move(texture);
      }
      pool_.push_back(std::move(fresh));
      return &pool_.back();
    }
    int seen = 0;
    {
      const std::scoped_lock lock(gate_->mutex);
      seen = gate_->in_flight;
    }
    if (!WaitForCompletion(seen)) {
      return absl::InternalError("Every plane set is held outside a command buffer");
    }
  }
}

void MetalPresenter::Impl::UploadPlanes(const DecodedVideoFrame& frame, const PlaneLayout& layout,
                                        const PlaneSet& set) {
  for (size_t index = 0; index < layout.plane_count; ++index) {
    const PlaneSpec& spec = layout.planes.at(index);
    const VideoPlane& plane = frame.planes.at(index);
    const MTLRegion region = MTLRegionMake2D(0, 0, static_cast<NSUInteger>(spec.width),
                                             static_cast<NSUInteger>(spec.height));
    [set.textures.at(index)->Get() replaceRegion:region
                                     mipmapLevel:0
                                       withBytes:plane.data
                                     bytesPerRow:static_cast<NSUInteger>(plane.stride)];
  }
}

absl::Status MetalPresenter::Impl::BindFrame(const DecodedVideoFrame& frame,
                                             const FramePlan& plan) {
  BoundFrame bound;
  bound.color = frame.color;
  if (plan.surface != nullptr) {
    bound.format = plan.surface->Format();
    bound.size = plan.surface->Size();
    bound.textures = plan.surface->Textures();
    bound.keep_alive = frame.storage;
    current_ = std::move(bound);
    return absl::OkStatus();
  }
  if (plan.core_video != nullptr) {
    absl::StatusOr<BoundFrame> imported =
        ImportCoreVideo(*plan.core_video, frame.color, frame.storage);
    if (!imported.ok()) {
      return imported.status();
    }
    current_ = *std::move(imported);
    return absl::OkStatus();
  }
  const DecodedVideoFrame& source = plan.mapped_frame.has_value() ? *plan.mapped_frame : frame;
  const PixelSize size{.width = source.width, .height = source.height};
  current_.reset();
  absl::StatusOr<PlaneSet*> set = AcquirePlaneSet(source.format, size, *plan.layout);
  if (!set.ok()) {
    return set.status();
  }
  UploadPlanes(source, *plan.layout, **set);
  bound.format = source.format;
  bound.size = size;
  bound.textures = (*set)->textures;
  current_ = std::move(bound);
  return absl::OkStatus();
}

void MetalPresenter::Impl::DrawVideo(id<MTLRenderCommandEncoder> encoder, const BoundFrame& frame,
                                     const ConversionParams& params,
                                     const std::optional<ToneMapParams>& tone_map,
                                     const VideoPlacement& placement, PixelSize extent) {
  [encoder setRenderPipelineState:(tone_map.has_value() ? tone_map_pipeline_ : pipeline_)->Get()];
  const MTLViewport viewport = {.originX = static_cast<double>(placement.picture.x),
                                .originY = static_cast<double>(placement.picture.y),
                                .width = static_cast<double>(placement.picture.width),
                                .height = static_cast<double>(placement.picture.height),
                                .znear = 0.0,
                                .zfar = 1.0};
  [encoder setViewport:viewport];
  const PixelRect clipped = IntersectPixelRects(
      placement.visible, PixelRect{.x = 0, .y = 0, .width = extent.width, .height = extent.height});
  const int32_t left = clipped.x;
  const int32_t top = clipped.y;
  const int32_t right = clipped.x + clipped.width;
  const int32_t bottom = clipped.y + clipped.height;
  if (right <= left || bottom <= top) {
    return;
  }
  const MTLScissorRect scissor = {.x = static_cast<NSUInteger>(left),
                                  .y = static_cast<NSUInteger>(top),
                                  .width = static_cast<NSUInteger>(right - left),
                                  .height = static_cast<NSUInteger>(bottom - top)};
  [encoder setScissorRect:scissor];
  const bool semi_planar = frame.format == PixelFormat::kNv12 || frame.format == PixelFormat::kP010;
  const std::array<id<MTLTexture>, kFragmentTextureCount> textures = {
      frame.textures.at(0)->Get(), frame.textures.at(1)->Get(),
      frame.textures.at(semi_planar ? 1 : 2)->Get()};
  for (NSUInteger index = 0; index < kFragmentTextureCount; ++index) {
    [encoder setFragmentTexture:textures.at(index) atIndex:index];
    [encoder setFragmentSamplerState:(index == 0 ? luma_sampler_ : chroma_sampler_)->Get()
                             atIndex:index];
  }
  [encoder setFragmentBytes:&params length:sizeof(params) atIndex:kFragmentUniformSlot];
  if (tone_map.has_value()) {
    [encoder setFragmentBytes:&*tone_map length:sizeof(*tone_map) atIndex:kToneMapUniformSlot];
  }
  [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
}

void MetalPresenter::Impl::ReleaseAmbient() {
  for (std::shared_ptr<TextureRef>& slot : ambient_slots_) {
    slot.reset();
  }
  for (std::shared_ptr<TextureRef>& scratch : ambient_scratch_) {
    scratch.reset();
  }
  ambient_size_ = PixelSize{};
}

absl::StatusOr<std::shared_ptr<TextureRef>> MetalPresenter::Impl::MakeAmbientTexture(
    PixelSize size) {
  MTLTextureDescriptor* const descriptor =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:target_format_
                                                         width:static_cast<NSUInteger>(size.width)
                                                        height:static_cast<NSUInteger>(size.height)
                                                     mipmapped:NO];
  descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
  descriptor.storageMode = MTLStorageModePrivate;
  id<MTLTexture> const texture = [device_ newTextureWithDescriptor:descriptor];
  if (texture == nil) {
    return absl::UnavailableError("newTextureWithDescriptor failed (ambient)");
  }
  return std::make_shared<TextureRef>(texture, counters_, &MetalResourceCounters::textures);
}

absl::StatusOr<id<MTLTexture>> MetalPresenter::Impl::ScratchTexture(ScratchSet& set, size_t index,
                                                                    PixelSize size) {
  std::shared_ptr<TextureRef>& scratch = set.at(index);
  if (scratch == nullptr || scratch->Get().width != static_cast<NSUInteger>(size.width) ||
      scratch->Get().height != static_cast<NSUInteger>(size.height)) {
    absl::StatusOr<std::shared_ptr<TextureRef>> texture = MakeAmbientTexture(size);
    if (!texture.ok()) {
      return texture.status();
    }
    scratch = *std::move(texture);
  }
  return scratch->Get();
}

absl::Status MetalPresenter::Impl::EnsureFilterPipeline() {
  if (filter_pipeline_ != nullptr) {
    return absl::OkStatus();
  }
  absl::StatusOr<std::shared_ptr<LibraryRef>> library =
      CompileLibrary(AmbientFilterFragmentShader());
  if (!library.ok()) {
    return library.status();
  }
  absl::StatusOr<std::shared_ptr<PipelineRef>> pipeline = CreatePipeline(**library);
  if (!pipeline.ok()) {
    return pipeline.status();
  }
  filter_library_ = *std::move(library);
  filter_pipeline_ = *std::move(pipeline);
  return absl::OkStatus();
}

void MetalPresenter::Impl::SetAmbientEffects(const AmbientEffects& effects) {
  WaitIdle();
  std::erase_if(effect_pipelines_, [&effects](const auto& entry) {
    return std::ranges::find(effects, entry.first) == effects.end();
  });
  ambient_effects_ = effects;
  ambient_.Restyle();
}

PipelineRef* MetalPresenter::Impl::EffectPipelineFor(
    const std::shared_ptr<const AmbientEffect>& effect) {
  if (effect == nullptr) {
    return nullptr;
  }
  const auto found = effect_pipelines_.find(effect);
  if (found != effect_pipelines_.end()) {
    return found->second.pipeline.get();
  }
  EffectPipeline built;
  if (!effect->msl.empty()) {
    @autoreleasepool {
      absl::StatusOr<std::shared_ptr<LibraryRef>> library =
          CompileLibrary(ShaderBinaries{.spirv = {}, .msl = effect->msl});
      if (library.ok()) {
        absl::StatusOr<std::shared_ptr<PipelineRef>> pipeline = CreatePipeline(**library);
        if (pipeline.ok()) {
          built.library = *std::move(library);
          built.pipeline = *std::move(pipeline);
        }
      }
    }
  }
  return effect_pipelines_.emplace(effect, std::move(built)).first->second.pipeline.get();
}

absl::Status MetalPresenter::Impl::EncodeAmbientFilter(id<MTLCommandBuffer> commands,
                                                       id<MTLTexture> source,
                                                       id<MTLTexture> destination,
                                                       std::span<const AmbientFilterPass> passes,
                                                       ScratchSet& scratches) {
  if (passes.empty() || passes.size() >= kAmbientMaxFilterPasses) {
    return absl::InternalError("The ambient filter plan has an unusable length");
  }
  if (absl::Status status = EnsureFilterPipeline(); !status.ok()) {
    return status;
  }
  id<MTLTexture> input = source;
  for (size_t index = 0; index < passes.size(); ++index) {
    const AmbientFilterPass& step = passes[index];
    const PipelineRef* const drawn =
        step.effect.has_value() ? EffectPipelineFor(step.effect->effect) : filter_pipeline_.get();
    if (drawn == nullptr) {
      return absl::UnavailableError("The registered effect has no pipeline");
    }
    id<MTLTexture> output = destination;
    if (index + 1 < passes.size()) {
      absl::StatusOr<id<MTLTexture>> scratch = ScratchTexture(scratches, index + 1, step.size);
      if (!scratch.ok()) {
        return scratch.status();
      }
      output = *scratch;
    }
    MTLRenderPassDescriptor* const pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = output;
    pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> const encoder = [commands renderCommandEncoderWithDescriptor:pass];
    if (encoder == nil) {
      return absl::UnavailableError("The Metal queue returned no ambient filter encoder");
    }
    [encoder setRenderPipelineState:drawn->Get()];
    [encoder setFragmentTexture:input atIndex:0];
    [encoder setFragmentSamplerState:chroma_sampler_->Get() atIndex:0];
    if (step.effect.has_value()) {
      [encoder setFragmentBytes:&step.effect->uniforms
                         length:sizeof(step.effect->uniforms)
                        atIndex:0];
    } else {
      [encoder setFragmentBytes:&step.uniforms length:sizeof(step.uniforms) atIndex:0];
    }
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [encoder endEncoding];
    input = output;
  }
  return absl::OkStatus();
}

absl::StatusOr<RgbaImage> MetalPresenter::Impl::FilterImage(
    const RgbaImage& input, std::span<const AmbientFilterPass> passes) {
  const size_t byte_count = static_cast<size_t>(input.size.width) *
                            static_cast<size_t>(input.size.height) * kRgbaBytesPerPixel;
  if (input.size.width <= 0 || input.size.height <= 0 || input.pixels.size() != byte_count ||
      passes.empty() || target_format_ != kOffscreenFormat) {
    return absl::InvalidArgumentError("Filtering needs an offscreen presenter, pixels and passes");
  }
  const size_t row_bytes = static_cast<size_t>(input.size.width) * kRgbaBytesPerPixel;
  const PixelSize size = passes.back().size;
  const size_t output_row_bytes = static_cast<size_t>(size.width) * kRgbaBytesPerPixel;
  const size_t output_bytes = output_row_bytes * static_cast<size_t>(size.height);
  @autoreleasepool {
    MTLTextureDescriptor* const descriptor = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:kOffscreenFormat
                                     width:static_cast<NSUInteger>(input.size.width)
                                    height:static_cast<NSUInteger>(input.size.height)
                                 mipmapped:NO];
    descriptor.usage = MTLTextureUsageShaderRead;
    descriptor.storageMode = MTLStorageModeShared;
    id<MTLTexture> const raw_source = [device_ newTextureWithDescriptor:descriptor];
    id<MTLBuffer> const raw_output = [device_ newBufferWithLength:output_bytes
                                                          options:MTLResourceStorageModeShared];
    if (raw_source == nil || raw_output == nil) {
      return absl::UnavailableError("The Metal device could not allocate the filter images");
    }
    const TextureRef source(raw_source, counters_, &MetalResourceCounters::textures);
    const BufferRef output(raw_output, counters_, &MetalResourceCounters::buffers);
    [source.Get() replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(input.size.width),
                                                static_cast<NSUInteger>(input.size.height))
                    mipmapLevel:0
                      withBytes:input.pixels.data()
                    bytesPerRow:row_bytes];
    absl::StatusOr<std::shared_ptr<TextureRef>> destination = MakeAmbientTexture(size);
    if (!destination.ok()) {
      return destination.status();
    }
    id<MTLCommandBuffer> const commands = [queue_ commandBuffer];
    if (commands == nil) {
      return absl::UnavailableError("The Metal queue returned no command buffer");
    }
    if (absl::Status status = EncodeAmbientFilter(commands, source.Get(), (*destination)->Get(),
                                                  passes, ambient_scratch_);
        !status.ok()) {
      return status;
    }
    id<MTLBlitCommandEncoder> const blit = [commands blitCommandEncoder];
    if (blit == nil) {
      return absl::UnavailableError("The Metal queue returned no blit encoder");
    }
    [blit copyFromTexture:(*destination)->Get()
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(static_cast<NSUInteger>(size.width),
                                             static_cast<NSUInteger>(size.height), 1)
                        toBuffer:output.Get()
               destinationOffset:0
          destinationBytesPerRow:output_row_bytes
        destinationBytesPerImage:output_bytes];
    [blit endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    if (commands.status != MTLCommandBufferStatusCompleted) {
      return MetalError("Filter command buffer", commands.error);
    }
    RgbaImage image;
    image.size = size;
    image.pixels.resize(output_bytes);
    std::memcpy(image.pixels.data(), output.Get().contents, output_bytes);
    return image;
  }
}

absl::Status MetalPresenter::Impl::EncodeAmbientSample(id<MTLCommandBuffer> commands,
                                                       const PresentRequest& request,
                                                       const AmbientDraw& ambient) {
  const PixelSize working = ambient.plan.working;
  if (working != ambient_size_) {
    ReleaseAmbient();
    ambient_size_ = working;
  }
  std::shared_ptr<TextureRef>& slot = ambient_slots_.at(*ambient.plan.sample);
  if (slot == nullptr) {
    absl::StatusOr<std::shared_ptr<TextureRef>> texture = MakeAmbientTexture(working);
    if (!texture.ok()) {
      return texture.status();
    }
    slot = *std::move(texture);
  }
  std::shared_ptr<const AmbientEffect> effect =
      FindAmbientEffect(ambient_effects_, request.fill.filter.effect.name);
  if (EffectPipelineFor(effect) == nullptr) {
    effect.reset();
  }
  const std::vector<AmbientFilterPass> filter = PlanAmbientFilter(
      request.fill.filter, request.fill.colour, working,
      PixelSize{.width = ambient.box.width, .height = ambient.box.height}, effect);
  id<MTLTexture> sampled = slot->Get();
  if (!filter.empty()) {
    absl::StatusOr<id<MTLTexture>> scratch = ScratchTexture(ambient_scratch_, 0, working);
    if (!scratch.ok()) {
      return scratch.status();
    }
    sampled = *scratch;
  }
  const absl::StatusOr<SampleConversion> conversion = ConvertForSample(request);
  if (!conversion.ok()) {
    return conversion.status();
  }
  MTLRenderPassDescriptor* const pass = [MTLRenderPassDescriptor renderPassDescriptor];
  pass.colorAttachments[0].texture = sampled;
  pass.colorAttachments[0].loadAction = MTLLoadActionClear;
  pass.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLRenderCommandEncoder> const encoder = [commands renderCommandEncoderWithDescriptor:pass];
  if (encoder == nil) {
    return absl::UnavailableError("The Metal queue returned no ambient encoder");
  }
  const VideoPlacement placement = PlaceAmbientSample(
      current_->size, request.sample_aspect_ratio,
      PixelSize{.width = ambient.box.width, .height = ambient.box.height}, working);
  if (placement.visible.width > 0 && placement.visible.height > 0) {
    DrawVideo(encoder, *current_, conversion->params, conversion->tone_map, placement, working);
    ++stats_.picture_samples;
  }
  [encoder endEncoding];
  if (filter.empty()) {
    return absl::OkStatus();
  }
  return EncodeAmbientFilter(commands, sampled, slot->Get(), filter, ambient_scratch_);
}

absl::StatusOr<MetalPresenter::Impl::SampleConversion> MetalPresenter::Impl::ConvertForSample(
    const PresentRequest& request) const {
  const std::optional<ConversionParams> params = ComputeConversionParams(
      current_->format, current_->color, current_->size.width, current_->size.height);
  if (!params.has_value()) {
    return absl::InternalError("The frame has no colour conversion");
  }
  SampleConversion conversion{.params = *params, .tone_map = std::nullopt};
  const HdrTransfer transfer = ClassifyTransfer(current_->color.transfer);
  if (transfer != HdrTransfer::kSdr) {
    conversion.tone_map =
        ComputeToneMapParams(transfer, SourceRange(transfer, request.hdr_static_metadata),
                             request.tone_mapping, kReferenceWhiteNits);
  }
  return conversion;
}

absl::Status MetalPresenter::Impl::EnsureBackdrop(std::unique_ptr<MetalOverlay>& backdrop,
                                                  bool constant_opacity) {
  if (backdrop != nullptr) {
    return absl::OkStatus();
  }
  absl::StatusOr<std::unique_ptr<MetalOverlay>> created = MetalOverlay::Create(
      device_, target_format_, counters_, [this] { WaitIdle(); }, constant_opacity);
  if (!created.ok()) {
    return created.status();
  }
  backdrop = *std::move(created);
  return absl::OkStatus();
}

absl::Status MetalPresenter::Impl::EncodeGlassSample(
    id<MTLCommandBuffer> commands, const PresentRequest& request, const AmbientDraw& ambient,
    const PixelRect& box, const VideoFilterStack& filter, GlassSlot& slot) {
  const PixelSize size{.width = box.width, .height = box.height};
  const PixelSize working = AmbientWorkingSize(size);
  const absl::StatusOr<SampleConversion> conversion = ConvertForSample(request);
  if (!conversion.ok()) {
    return conversion.status();
  }
  if (slot.backdrop == nullptr ||
      slot.backdrop->Get().width != static_cast<NSUInteger>(working.width) ||
      slot.backdrop->Get().height != static_cast<NSUInteger>(working.height)) {
    absl::StatusOr<std::shared_ptr<TextureRef>> texture = MakeAmbientTexture(working);
    if (!texture.ok()) {
      return texture.status();
    }
    slot.backdrop = *std::move(texture);
  }
  const std::vector<AmbientFilterPass> passes =
      PlanAmbientFilter(filter, request.fill.colour, working, size);
  id<MTLTexture> sampled = slot.backdrop->Get();
  if (!passes.empty()) {
    absl::StatusOr<id<MTLTexture>> scratch = ScratchTexture(slot.scratch, 0, working);
    if (!scratch.ok()) {
      return scratch.status();
    }
    sampled = *scratch;
  }
  constexpr double kMaxChannel = 255.0;
  const VideoColour& fill = request.fill.colour;
  MTLRenderPassDescriptor* const pass = [MTLRenderPassDescriptor renderPassDescriptor];
  pass.colorAttachments[0].texture = sampled;
  pass.colorAttachments[0].loadAction = MTLLoadActionClear;
  pass.colorAttachments[0].storeAction = MTLStoreActionStore;
  pass.colorAttachments[0].clearColor =
      MTLClearColorMake(fill.red / kMaxChannel, fill.green / kMaxChannel, fill.blue / kMaxChannel,
                        fill.alpha / kMaxChannel);
  id<MTLRenderCommandEncoder> const encoder = [commands renderCommandEncoderWithDescriptor:pass];
  if (encoder == nil) {
    return absl::UnavailableError("The Metal queue returned no glass encoder");
  }
  if (ambient.plan.Draws()) {
    const PixelRect behind = PlaceInGlass(ambient.box, box, working);
    if (ambient.plan.under.has_value()) {
      backdrop_->DrawBackdrop(encoder, ambient_slots_.at(*ambient.plan.under)->Get(), behind, 1.0F,
                              working);
    }
    if (ambient.plan.over.has_value()) {
      backdrop_->DrawBackdrop(encoder, ambient_slots_.at(*ambient.plan.over)->Get(), behind,
                              ambient.plan.over_opacity, working);
    }
  }
  const VideoPlacement placement =
      PlaceGlassSample(PlaceVideoInTarget(current_->size, target_pixels_,
                                          request.sample_aspect_ratio, request.bounds, request.fit),
                       box, working);
  if (placement.visible.width > 0 && placement.visible.height > 0) {
    DrawVideo(encoder, *current_, conversion->params, conversion->tone_map, placement, working);
    ++stats_.picture_samples;
  }
  [encoder endEncoding];
  if (passes.empty()) {
    return absl::OkStatus();
  }
  return EncodeAmbientFilter(commands, sampled, slot.backdrop->Get(), passes, slot.scratch);
}

std::vector<MetalPresenter::Impl::GlassDraw> MetalPresenter::Impl::PrepareGlass(
    id<MTLCommandBuffer> commands, const PresentRequest& request, const OverlayFrame& overlay,
    const AmbientDraw& ambient) {
  std::vector<GlassDraw> draws;
  const bool can_sample = !overlay.glass.empty() && current_.has_value() &&
                          current_source_ == request.source && !request.protected_content &&
                          !ambient_.SourceProtected() && GlassMaySample(ambient_.Conditions());
  for (size_t index = 0; index < glass_slots_.size(); ++index) {
    GlassSlot& slot = glass_slots_.at(index);
    if (index >= overlay.glass.size()) {
      slot = GlassSlot{};
      continue;
    }
    const OverlayGlass& glass = overlay.glass[index];
    const GlassLook look = PlanGlassLook(glass, can_sample);
    GlassDraw draw{.backdrop_opacity = 0};
    if (look.Samples() && EnsureBackdrop(backdrop_, true).ok() &&
        EncodeGlassSample(commands, request, ambient, glass.box, look.filter, slot).ok()) {
      draw.backdrop_opacity = look.backdrop_opacity;
    }
    if (draw.backdrop_opacity <= 0.0F) {
      slot = GlassSlot{};
    }
    draws.push_back(draw);
  }
  return draws;
}

void MetalPresenter::Impl::DrawGlass(id<MTLRenderCommandEncoder> encoder,
                                     const OverlayFrame& overlay,
                                     std::span<const GlassDraw> glass) {
  if (overlay_ == nullptr) {
    return;
  }
  for (size_t index = 0; index < glass.size(); ++index) {
    const OverlayGlass& surface = overlay.glass[index];
    const float opacity = glass[index].backdrop_opacity;
    if (opacity <= 0.0F) {
      overlay_->DrawGlassSolid(encoder, surface.fallback, surface.scissor, target_pixels_);
      continue;
    }
    overlay_->DrawGlassBackdrop(encoder, surface, glass_slots_.at(index).backdrop->Get(), opacity,
                                target_pixels_);
    overlay_->DrawGlassSolid(encoder, surface.tint, surface.scissor, target_pixels_);
  }
}

MetalPresenter::Impl::AmbientDraw MetalPresenter::Impl::PrepareAmbient(
    id<MTLCommandBuffer> commands, const PresentRequest& request) {
  AmbientBox found;
  if (current_.has_value() && current_source_ == request.source) {
    found = FindAmbientBox(current_->size, request.sample_aspect_ratio, target_pixels_,
                           request.bounds, request.fit);
  }
  AmbientPresentation presentation;
  presentation.requested = request.fill.mode == VideoFillMode::kAmbient;
  presentation.source = request.source;
  presentation.protected_content = request.protected_content;
  presentation.new_frame = request.frame != nullptr;
  if (request.frame != nullptr) {
    presentation.media_time = request.frame->presentation_time;
  }
  presentation.content_frame_rate = content_frame_rate_;
  presentation.box = found.exposed;
  presentation.filter = request.fill.filter;
  presentation.colour = request.fill.colour;
  AmbientDraw ambient{.plan = ambient_.Advance(presentation), .box = found.box};
  if (!ambient.plan.over.has_value()) {
    ReleaseAmbient();
    return ambient;
  }
  absl::Status status = EnsureBackdrop(backdrop_, true);
  if (status.ok() && ambient.plan.sample.has_value()) {
    status = EncodeAmbientSample(commands, request, ambient);
  }
  if (!status.ok()) {
    ambient_.Disable();
    ReleaseAmbient();
    ambient.plan = AmbientPlan{};
  }
  return ambient;
}

PixelRect MetalPresenter::Impl::EncodeVideoPass(
    id<MTLCommandBuffer> commands, id<MTLTexture> target, const PresentRequest& request,
    const OverlayFrame& overlay, const AmbientDraw& ambient, std::span<const GlassDraw> glass) {
  MTLRenderPassDescriptor* const pass = [MTLRenderPassDescriptor renderPassDescriptor];
  pass.colorAttachments[0].texture = target;
  pass.colorAttachments[0].loadAction = MTLLoadActionClear;
  pass.colorAttachments[0].storeAction = MTLStoreActionStore;
  constexpr double kMaxChannel = 255.0;
  const VideoColour& fill = request.fill.colour;
  pass.colorAttachments[0].clearColor =
      MTLClearColorMake(fill.red / kMaxChannel, fill.green / kMaxChannel, fill.blue / kMaxChannel,
                        fill.alpha / kMaxChannel);
  id<MTLRenderCommandEncoder> const encoder = [commands renderCommandEncoderWithDescriptor:pass];
  if (ambient.plan.Draws()) {
    if (ambient.plan.under.has_value()) {
      backdrop_->DrawBackdrop(encoder, ambient_slots_.at(*ambient.plan.under)->Get(), ambient.box,
                              1.0F, target_pixels_);
    }
    if (ambient.plan.over.has_value()) {
      backdrop_->DrawBackdrop(encoder, ambient_slots_.at(*ambient.plan.over)->Get(), ambient.box,
                              ambient.plan.over_opacity, target_pixels_);
    }
  }
  VideoPlacement placement;
  if (current_.has_value()) {
    placement = PlaceVideoInTarget(current_->size, target_pixels_, request.sample_aspect_ratio,
                                   request.bounds, request.fit);
    const std::optional<ConversionParams> params = ComputeConversionParams(
        current_->format, current_->color, current_->size.width, current_->size.height);
    const HdrTransfer transfer = ClassifyTransfer(current_->color.transfer);
    std::optional<ToneMapParams> tone_map;
    if (ChooseHdrOutput(transfer, DisplayHdrSupport{}, request.hdr_output) ==
        HdrOutput::kToneMapped) {
      tone_map = ComputeToneMapParams(transfer, SourceRange(transfer, request.hdr_static_metadata),
                                      request.tone_mapping, kReferenceWhiteNits);
    }
    if (params.has_value() && placement.visible.width > 0 && placement.visible.height > 0) {
      DrawVideo(encoder, *current_, *params, tone_map, placement, target_pixels_);
    }
  }
  DrawGlass(encoder, overlay, glass);
  if (overlay_ != nullptr) {
    overlay_->Draw(encoder, overlay, target_pixels_);
  }
  [encoder endEncoding];
  return IntersectPixelRects(
      placement.visible,
      PixelRect{.x = 0, .y = 0, .width = target_pixels_.width, .height = target_pixels_.height});
}

void MetalPresenter::Impl::Commit(id<MTLCommandBuffer> commands) {
  auto completion = std::make_unique<Completion>();
  {
    const std::scoped_lock lock(completion->mutex);
    completion->held = current_;
    completion->gate = gate_;
    completion->counters = counters_;
  }
  {
    const std::scoped_lock lock(gate_->mutex);
    ++gate_->in_flight;
  }
  counters_->command_buffers.fetch_add(1);
  Completion* const raw = completion.release();
  [commands addCompletedHandler:^(id<MTLCommandBuffer> finished) {
    constexpr double kNanosecondsPerSecond = 1e9;
    const auto gpu_ns = static_cast<int64_t>(
        std::max(0.0, finished.GPUEndTime - finished.GPUStartTime) * kNanosecondsPerSecond);
    const std::unique_ptr<Completion> owned(raw);
    std::shared_ptr<FlightGate> gate;
    {
      const std::scoped_lock lock(owned->mutex);
      owned->held = std::nullopt;
      owned->counters->command_buffers.fetch_sub(1);
      gate = owned->gate;
    }
    {
      const std::scoped_lock lock(gate->mutex);
      --gate->in_flight;
      gate->completed_gpu_ns += gpu_ns;
      if (finished.status == MTLCommandBufferStatusError) {
        ++gate->failed_command_buffers;
      }
    }
    gate->changed.notify_all();
  }];
  [commands commit];
}

void MetalPresenter::Impl::CountDrop(const PresentRequest& request) {
  if (request.frame != nullptr) {
    ++stats_.dropped_frames;
  }
}

void MetalPresenter::Impl::WatchPresented(id<CAMetalDrawable> drawable) {
  auto ticket = std::make_shared<FeedbackTicket>();
  {
    const std::scoped_lock lock(ticket->mutex);
    ticket->queue = feedback_;
    ticket->bridge = bridge_;
    ticket->sequence = refresh_sequence_ + 1;
  }
  static_cast<void>(feedback_->Submitted(ticket->sequence));
  const std::shared_ptr<std::atomic<uint64_t>> shown_count = shown_refreshes_;
  const std::shared_ptr<std::atomic<uint64_t>> discarded_count = discarded_refreshes_;
  [drawable addPresentedHandler:^(id<MTLDrawable> shown) {
    const CFTimeInterval presented = shown.presentedTime;
    const std::scoped_lock lock(ticket->mutex);
    if (presented > 0.0) {
      shown_count->fetch_add(1);
      ticket->queue->Presented(ticket->sequence,
                               ticket->bridge.ToTicks(SecondsToNanoseconds(presented)));
    } else {
      discarded_count->fetch_add(1);
      ticket->queue->Discarded(ticket->sequence);
    }
  }];
}

void MetalPresenter::Impl::RecordPresented(const PresentRequest& request, int64_t acquire_ticks,
                                           int64_t submit_ticks, const PixelRect& video_rect) {
  if (sequencer_ != nullptr) {
    sequencer_->Submit();
  }
  const bool new_frame = request.frame != nullptr;
  ++refresh_sequence_;
  ++stats_.submitted_refreshes;
  stats_.last_acquire_ticks_ns = acquire_ticks;
  stats_.last_submit_ticks_ns = submit_ticks;
  if (new_frame) {
    ++stats_.presented_frames;
    stats_.last_presented_media_time = request.frame->presentation_time;
  } else {
    ++stats_.repeated_refreshes;
  }
  if (observer_ == nullptr) {
    return;
  }
  PresentRecord record;
  record.refresh_sequence = refresh_sequence_;
  record.new_frame = new_frame;
  record.media_time = new_frame ? request.frame->presentation_time : MediaTime::Unknown();
  record.acquire_ticks_ns = acquire_ticks;
  record.submit_ticks_ns = submit_ticks;
  record.target_pixels = target_pixels_;
  record.video_rect = video_rect;
  if (open_deadline_.has_value()) {
    record.deadline_ticks_ns = open_deadline_->deadline_ticks_ns;
  }
  observer_->OnPresented(record);
}

absl::StatusOr<bool> MetalPresenter::Impl::SyncPresentTarget() {
  if (options_.window == nullptr) {
    return true;
  }
  if (absl::Status status = SyncDrawableSize(); !status.ok()) {
    return status;
  }
  if (open_drawable_ != nil) {
    SetTargetPixels(PixelSize{.width = static_cast<int32_t>(open_drawable_.texture.width),
                              .height = static_cast<int32_t>(open_drawable_.texture.height)});
  }
  return target_pixels_.width > 0 && target_pixels_.height > 0;
}

absl::Status MetalPresenter::Impl::Present(const PresentRequest& request) {
  @autoreleasepool {
    if (!CanPresent()) {
      CountDrop(request);
      return absl::FailedPreconditionError(
          "No refresh is due: a display-link presenter presents from OnRefreshDue");
    }
    sample_aspect_ratio_ = request.sample_aspect_ratio;
    bounds_ = request.bounds;
    fit_ = request.fit;
    const absl::StatusOr<bool> usable = SyncPresentTarget();
    if (!usable.ok()) {
      CountDrop(request);
      return usable.status();
    }
    if (!*usable) {
      CountDrop(request);
      return absl::OkStatus();
    }
    FramePlan plan;
    if (request.frame != nullptr) {
      absl::StatusOr<FramePlan> planned = PlanFrame(*request.frame);
      if (!planned.ok()) {
        CountDrop(request);
        return planned.status();
      }
      plan = *planned;
    }
    WaitForRoom();
    if (request.frame != nullptr) {
      if (absl::Status status = BindFrame(*request.frame, plan); !status.ok()) {
        CountDrop(request);
        return status;
      }
      current_source_ = request.source;
    }
    const absl::StatusOr<OverlayFrame> overlay = BuildOverlay();
    if (!overlay.ok()) {
      CountDrop(request);
      return overlay.status();
    }
    if (absl::Status status = PrepareOverlay(*overlay); !status.ok()) {
      CountDrop(request);
      return status;
    }
    id<CAMetalDrawable> drawable = nil;
    id<MTLTexture> target = target_ == nullptr ? nil : target_->Get();
    if (options_.window != nullptr) {
      drawable = open_drawable_ != nil ? open_drawable_ : [layer_ nextDrawable];
      if (drawable == nil) {
        CountDrop(request);
        return absl::OkStatus();
      }
      target = drawable.texture;
    }
    id<MTLCommandBuffer> const commands = [queue_ commandBuffer];
    if (commands == nil) {
      CountDrop(request);
      return absl::UnavailableError("The Metal queue returned no command buffer");
    }
    const int64_t acquire_ticks = NowTicks();
    const AmbientDraw ambient = PrepareAmbient(commands, request);
    const std::vector<GlassDraw> glass = PrepareGlass(commands, request, *overlay, ambient);
    const PixelRect video_rect =
        EncodeVideoPass(commands, target, request, *overlay, ambient, glass);
    if (drawable != nil) {
      if (open_drawable_ != nil) {
        WatchPresented(drawable);
      }
      [commands presentDrawable:drawable];
    }
    Commit(commands);
    const int64_t submit_ticks = NowTicks();
    if (request.frame != nullptr && ambient.plan.over.has_value() && open_deadline_.has_value() &&
        submit_ticks > open_deadline_->deadline_ticks_ns) {
      ambient_.Disable();
    } else if (ambient.plan.pending && link_ != nil && !sequencer_->Continuous()) {
      RequestRefresh(RefreshDemand::kSingle);
    }
    RecordPresented(request, acquire_ticks, submit_ticks, video_rect);
    return absl::OkStatus();
  }
}

absl::StatusOr<ExtendedRgbaImage> MetalPresenter::Impl::ReadbackExtendedTarget() {
  if (target_ == nullptr || target_format_ != kExtendedFormat) {
    return absl::FailedPreconditionError(
        "Extended readback needs an offscreen extended-range target");
  }
  const absl::StatusOr<RgbaImage> packed = ReadbackTargetBytes();
  if (!packed.ok()) {
    return packed.status();
  }
  ExtendedRgbaImage image;
  image.size = packed->size;
  image.pixels.reserve(packed->pixels.size());
  for (size_t offset = 0; offset + kRgbaBytesPerPixel <= packed->pixels.size();
       offset += kRgbaBytesPerPixel) {
    uint32_t word = 0;
    std::memcpy(&word, &packed->pixels.at(offset), sizeof(word));
    const auto channel = [word](uint32_t index) {
      const uint32_t raw = (word >> (index * kExtendedChannelBits)) & kExtendedChannelMask;
      return (static_cast<float>(raw) - kExtendedZero) / kExtendedScale;
    };
    image.pixels.insert(image.pixels.end(), {channel(2), channel(1), channel(0), 1.0F});
  }
  return image;
}

absl::StatusOr<RgbaImage> MetalPresenter::Impl::ReadbackTarget() {
  if (target_ == nullptr || target_format_ != kOffscreenFormat) {
    return absl::FailedPreconditionError("Readback needs an offscreen 8-bit target");
  }
  return ReadbackTargetBytes();
}

absl::StatusOr<RgbaImage> MetalPresenter::Impl::ReadbackTargetBytes() {
  @autoreleasepool {
    const size_t row_bytes = static_cast<size_t>(target_pixels_.width) * kRgbaBytesPerPixel;
    const size_t byte_count = row_bytes * static_cast<size_t>(target_pixels_.height);
    if (byte_count > device_.maxBufferLength) {
      return absl::ResourceExhaustedError("The target is too large to read back");
    }
    id<MTLBuffer> const raw = [device_ newBufferWithLength:byte_count
                                                   options:MTLResourceStorageModeShared];
    if (raw == nil) {
      return absl::UnavailableError("newBufferWithLength failed (readback)");
    }
    const BufferRef buffer(raw, counters_, &MetalResourceCounters::buffers);
    id<MTLCommandBuffer> const commands = [queue_ commandBuffer];
    id<MTLBlitCommandEncoder> const blit = [commands blitCommandEncoder];
    if (commands == nil || blit == nil) {
      return absl::UnavailableError("The Metal queue returned no blit encoder");
    }
    [blit copyFromTexture:target_->Get()
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(static_cast<NSUInteger>(target_pixels_.width),
                                             static_cast<NSUInteger>(target_pixels_.height), 1)
                        toBuffer:buffer.Get()
               destinationOffset:0
          destinationBytesPerRow:row_bytes
        destinationBytesPerImage:byte_count];
    [blit endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    if (commands.status != MTLCommandBufferStatusCompleted) {
      return MetalError("Readback command buffer", commands.error);
    }
    RgbaImage image;
    image.size = target_pixels_;
    image.pixels.resize(byte_count);
    std::memcpy(image.pixels.data(), buffer.Get().contents, byte_count);
    return image;
  }
}

absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>> MetalPresenter::Impl::CreateTestSurface(
    const DecodedVideoFrame& frame) {
  const std::optional<PlaneLayout> layout = DescribePlanes(frame.format, frame.width, frame.height);
  if (!layout.has_value()) {
    return absl::InvalidArgumentError("Unsupported frame format or size");
  }
  if (!HasUsablePlanes(frame, *layout)) {
    return absl::InvalidArgumentError("Frame plane is missing or too narrow");
  }
  @autoreleasepool {
    PlaneSet set;
    for (size_t index = 0; index < layout->plane_count; ++index) {
      absl::StatusOr<std::shared_ptr<TextureRef>> texture =
          MakePlaneTexture(layout->planes.at(index));
      if (!texture.ok()) {
        return texture.status();
      }
      set.textures.at(index) = *std::move(texture);
    }
    UploadPlanes(frame, *layout, set);
    return std::make_shared<MetalTextureSurface>(
        counters_.get(), frame.format, PixelSize{.width = frame.width, .height = frame.height},
        std::move(set.textures));
  }
}

std::vector<MetalBoundPlane> MetalPresenter::Impl::BoundPlanes() const {
  std::vector<MetalBoundPlane> planes;
  if (!current_.has_value()) {
    return planes;
  }
  for (const auto& plane : current_->textures) {
    if (plane == nullptr) {
      break;
    }
    id<MTLTexture> const texture = plane->Get();
    planes.push_back(
        MetalBoundPlane{.io_surface = static_cast<const void*>(texture.iosurface),
                        .io_surface_plane = static_cast<uint32_t>(texture.iosurfacePlane),
                        .width = static_cast<int32_t>(texture.width),
                        .height = static_cast<int32_t>(texture.height)});
  }
  return planes;
}

PixelRect MetalPresenter::Impl::VideoRect() const {
  if (!current_.has_value()) {
    return PixelRect{.x = 0, .y = 0, .width = 0, .height = 0};
  }
  return IntersectPixelRects(
      PlaceVideoInTarget(current_->size, target_pixels_, sample_aspect_ratio_, bounds_, fit_)
          .visible,
      PixelRect{.x = 0, .y = 0, .width = target_pixels_.width, .height = target_pixels_.height});
}

absl::StatusOr<std::unique_ptr<MetalPresenter>> MetalPresenter::Create(
    const MetalPresenterOptions& options) {
  absl::StatusOr<std::unique_ptr<Impl>> impl = Impl::Create(options);
  if (!impl.ok()) {
    return impl.status();
  }
  return std::unique_ptr<MetalPresenter>(new MetalPresenter(*std::move(impl)));
}

MetalPresenter::MetalPresenter(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

MetalPresenter::~MetalPresenter() = default;

absl::Status MetalPresenter::Present(const PresentRequest& request) {
  return impl_->Present(request);
}

absl::Status MetalPresenter::SetScalingFilter(ScalingFilter filter) {
  return impl_->SetScalingFilter(filter);
}

void MetalPresenter::SetObserver(std::shared_ptr<PresenterObserver> observer) {
  impl_->SetObserver(std::move(observer));
}

void MetalPresenter::SetContentFrameRate(Rational frame_rate) {
  impl_->SetContentFrameRate(frame_rate);
}

void MetalPresenter::SetDisplayRateMatch(DisplayRateMatch mode) {
  impl_->SetDisplayRateMatch(mode);
}

void MetalPresenter::RequestRefresh(RefreshDemand demand) { impl_->RequestRefresh(demand); }

bool MetalPresenter::CanPresent() const { return impl_->CanPresent(); }

bool MetalPresenter::HandleEvent(const SDL_Event& event) { return impl_->HandleEvent(event); }

void MetalPresenter::SetWindowLifetime(std::shared_ptr<void> lifetime) {
  impl_->SetWindowLifetime(std::move(lifetime));
}

void MetalPresenter::SetOverlaySource(std::shared_ptr<OverlaySource> source) {
  impl_->SetOverlaySource(std::move(source));
}

void MetalPresenter::SetAmbientEffects(const AmbientEffects& effects) {
  impl_->SetAmbientEffects(effects);
}

RefreshRate MetalPresenter::CurrentRefreshRate() const { return impl_->CurrentRefreshRate(); }

PresenterStats MetalPresenter::Stats() const { return impl_->Stats(); }

PresenterCapabilities MetalPresenter::Capabilities() const { return impl_->Capabilities(); }

absl::Status MetalPresenter::ResizeOffscreen(PixelSize logical_size, float pixel_density) {
  return impl_->ResizeOffscreen(logical_size, pixel_density);
}

absl::StatusOr<RgbaImage> MetalPresenter::ReadbackTarget() { return impl_->ReadbackTarget(); }

absl::StatusOr<ExtendedRgbaImage> MetalPresenter::ReadbackExtendedTarget() {
  return impl_->ReadbackExtendedTarget();
}

absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>> MetalPresenter::CreateTestSurface(
    const DecodedVideoFrame& frame) {
  return impl_->CreateTestSurface(frame);
}

absl::StatusOr<RgbaImage> MetalPresenter::FilterImage(const RgbaImage& input,
                                                      std::span<const AmbientFilterPass> passes) {
  return impl_->FilterImage(input, passes);
}

std::shared_ptr<MetalResourceCounters> MetalPresenter::Counters() const {
  return impl_->Counters();
}

PixelSize MetalPresenter::TargetPixels() const { return impl_->TargetPixels(); }

float MetalPresenter::PixelDensity() const { return impl_->PixelDensity(); }

PixelRect MetalPresenter::VideoRect() const { return impl_->VideoRect(); }

std::string MetalPresenter::DeviceName() const { return impl_->DeviceName(); }

std::vector<MetalBoundPlane> MetalPresenter::BoundPlanes() const { return impl_->BoundPlanes(); }

void MetalPresenter::WaitIdle() { impl_->WaitIdle(); }

int64_t MetalPresenter::CompletedGpuTimeNs() const { return impl_->CompletedGpuTimeNs(); }

int64_t MetalPresenter::FailedCommandBuffers() const { return impl_->FailedCommandBuffers(); }

PresentFeedbackCounters MetalPresenter::FeedbackCounters() const {
  return impl_->FeedbackCounters();
}

OverlayGamut ReadCocoaWindowGamut(SDL_Window* window) {
  @autoreleasepool {
    auto* const native = (__bridge NSWindow*)SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
    NSScreen* const screen = native.screen;
    return screen != nil && [screen canRepresentDisplayGamut:NSDisplayGamutP3]
               ? OverlayGamut::kDisplayP3
               : OverlayGamut::kSrgb;
  }
}

bool IsCocoaWindowVisible(SDL_Window* window) {
  @autoreleasepool {
    auto* const native = (__bridge NSWindow*)SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
    return native == nil || (native.occlusionState & NSWindowOcclusionStateVisible) != 0;
  }
}

absl::Status CheckMetalAvailable() {
  @autoreleasepool {
    id<MTLDevice> const device = MTLCreateSystemDefaultDevice();
    if (device == nil) {
      return absl::UnavailableError("No Metal device is available");
    }
    return absl::OkStatus();
  }
}

}
