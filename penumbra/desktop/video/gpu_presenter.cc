#include "penumbra/desktop/video/gpu_presenter.h"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gpu.h>
#include <SDL3/SDL_pixels.h>
#include <SDL3/SDL_platform.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_rect.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "penumbra/desktop/video/ambient_fill.h"
#include "penumbra/desktop/video/ambient_filter.h"
#include "penumbra/desktop/video/color_conversion.h"
#include "penumbra/desktop/video/glass_backdrop.h"
#include "penumbra/desktop/video/gpu_overlay_renderer.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/plane_layout.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/shader_blobs.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/desktop/video/tone_mapping.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"

namespace penumbra::desktop {
namespace {

constexpr SDL_GPUTextureFormat kSdrOffscreenFormat =
    SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
constexpr SDL_GPUTextureFormat kHdr10Format =
    SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM;
constexpr SDL_GPUTextureFormat kExtendedLinearFormat =
    SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
constexpr SDL_GPUTextureUsageFlags kHdr10SceneUsage =
    SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
constexpr size_t kHalfFloatBytesPerPixel = 8;
constexpr uint32_t kHalfSignShift = 15U;
constexpr uint32_t kHalfExponentShift = 10U;
constexpr uint32_t kHalfExponentMask = 0x1FU;
constexpr uint32_t kHalfMantissaMask = 0x3FFU;
constexpr uint32_t kHalfExponentMax = 0x1FU;
constexpr int kHalfExponentBias = 15;
constexpr int kHalfMantissaBits = 10;
constexpr float kHalfMantissaScale = 1024.0F;
constexpr uint32_t kTenBitMask = 0x3FFU;
constexpr uint32_t kTenBitMax = 1023U;
constexpr uint32_t kTwoBitMax = 3U;
constexpr uint32_t kEightBitMax = 255U;
constexpr uint32_t kGreenShift = 10U;
constexpr uint32_t kBlueShift = 20U;
constexpr uint32_t kAlphaShift = 30U;
constexpr size_t kRgbaBytesPerPixel = 4;
constexpr uint32_t kMinFramesInFlight = 1;
constexpr uint32_t kMaxFramesInFlight = 3;
constexpr Uint32 kFragmentTextureCount = 3;

absl::Status SdlError(absl::string_view what) {
  return absl::UnavailableError(absl::StrCat(what, ": ", SDL_GetError()));
}

SDL_GPUTextureFormat TextureFormatOf(PlaneTexelFormat format) {
  switch (format) {
    case PlaneTexelFormat::kR8:
      return SDL_GPU_TEXTUREFORMAT_R8_UNORM;
    case PlaneTexelFormat::kR8G8:
      return SDL_GPU_TEXTUREFORMAT_R8G8_UNORM;
    case PlaneTexelFormat::kR16:
      return SDL_GPU_TEXTUREFORMAT_R16_UNORM;
    case PlaneTexelFormat::kR16G16:
      return SDL_GPU_TEXTUREFORMAT_R16G16_UNORM;
  }
  return SDL_GPU_TEXTUREFORMAT_INVALID;
}

int64_t NowTicks() { return static_cast<int64_t>(SDL_GetTicksNS()); }

void CopyPlane(const VideoPlane& source, const PlaneSpec& spec,
               std::span<uint8_t> destination) {
  const size_t row_bytes = spec.RowBytes();
  const auto stride = static_cast<size_t>(source.stride);
  const auto rows = static_cast<size_t>(spec.height);
  const std::span<const uint8_t> input(source.data,
                                       ((rows - 1) * stride) + row_bytes);
  for (size_t row = 0; row < rows; ++row) {
    const std::span<const uint8_t> line =
        input.subspan(row * stride, row_bytes);
    std::ranges::copy(line, destination.subspan(row * row_bytes).begin());
  }
}

uint8_t ScaleToEightBits(uint32_t value, uint32_t maximum) {
  return static_cast<uint8_t>(((value * kEightBitMax) + (maximum / 2)) /
                              maximum);
}

void UnpackTenBitPixels(std::span<const uint8_t> packed,
                        std::vector<uint8_t>& output) {
  output.resize(packed.size());
  for (size_t offset = 0; offset + kRgbaBytesPerPixel <= packed.size();
       offset += kRgbaBytesPerPixel) {
    uint32_t word = 0;
    std::memcpy(&word, packed.subspan(offset, kRgbaBytesPerPixel).data(),
                kRgbaBytesPerPixel);
    output.at(offset) = ScaleToEightBits(word & kTenBitMask, kTenBitMax);
    output.at(offset + 1) =
        ScaleToEightBits((word >> kGreenShift) & kTenBitMask, kTenBitMax);
    output.at(offset + 2) =
        ScaleToEightBits((word >> kBlueShift) & kTenBitMask, kTenBitMax);
    output.at(offset + 3) = ScaleToEightBits(word >> kAlphaShift, kTwoBitMax);
  }
}

float HalfToFloat(uint16_t half) {
  const uint32_t bits = half;
  const float sign = ((bits >> kHalfSignShift) & 1U) != 0U ? -1.0F : 1.0F;
  const uint32_t exponent = (bits >> kHalfExponentShift) & kHalfExponentMask;
  const auto mantissa = static_cast<float>(bits & kHalfMantissaMask);
  if (exponent == 0U) {
    return sign *
           std::ldexp(mantissa, 1 - kHalfExponentBias - kHalfMantissaBits);
  }
  if (exponent == kHalfExponentMax) {
    return mantissa == 0.0F ? sign * std::numeric_limits<float>::infinity()
                            : std::numeric_limits<float>::quiet_NaN();
  }
  return sign * std::ldexp(1.0F + (mantissa / kHalfMantissaScale),
                           static_cast<int>(exponent) - kHalfExponentBias);
}

std::vector<float> UnpackHalfFloats(std::span<const uint8_t> packed) {
  std::vector<float> values(packed.size() / sizeof(uint16_t));
  for (size_t index = 0; index < values.size(); ++index) {
    uint16_t half = 0;
    std::memcpy(
        &half,
        packed.subspan(index * sizeof(uint16_t), sizeof(uint16_t)).data(),
        sizeof(uint16_t));
    values.at(index) = HalfToFloat(half);
  }
  return values;
}

uint8_t LinearToEightBits(float value) {
  return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0F, 1.0F) *
                                          static_cast<float>(kEightBitMax)));
}

SDL_GPUTextureFormat FormatFor(HdrOutput output) {
  if (output == HdrOutput::kHdr10) {
    return kHdr10Format;
  }
  if (output == HdrOutput::kExtendedLinear) {
    return kExtendedLinearFormat;
  }
  return kSdrOffscreenFormat;
}

SDL_GPUSwapchainComposition CompositionFor(HdrOutput output) {
  if (output == HdrOutput::kHdr10) {
    return SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084;
  }
  if (output == HdrOutput::kExtendedLinear) {
    return SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR;
  }
  return SDL_GPU_SWAPCHAINCOMPOSITION_SDR;
}

bool SupportsColourTarget(SDL_GPUDevice* device, SDL_GPUTextureFormat format) {
  return SDL_GPUTextureSupportsFormat(device, format, SDL_GPU_TEXTURETYPE_2D,
                                      SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
}

constexpr SDL_GPUTextureFormat kAmbientFormat =
    SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;

SDL_FColor ClearColourOf(const VideoColour& colour) {
  constexpr float kMaxChannel = 255.0F;
  return SDL_FColor{.r = static_cast<float>(colour.red) / kMaxChannel,
                    .g = static_cast<float>(colour.green) / kMaxChannel,
                    .b = static_cast<float>(colour.blue) / kMaxChannel,
                    .a = static_cast<float>(colour.alpha) / kMaxChannel};
}

SDL_GPURenderPass* BeginClearedPass(SDL_GPUCommandBuffer* commands,
                                    SDL_GPUTexture* texture, bool cycle,
                                    const VideoColour& fill) {
  SDL_GPUColorTargetInfo color_target{};
  color_target.texture = texture;
  color_target.clear_color = ClearColourOf(fill);
  color_target.load_op = SDL_GPU_LOADOP_CLEAR;
  color_target.store_op = SDL_GPU_STOREOP_STORE;
  color_target.cycle = cycle;
  return SDL_BeginGPURenderPass(commands, &color_target, 1, nullptr);
}

void SubmitFailedPresentation(SDL_GPUCommandBuffer* commands,
                              SDL_GPUTexture* swapchain,
                              const VideoColour& fill) {
  if (swapchain != nullptr) {
    if (SDL_GPURenderPass* pass =
            BeginClearedPass(commands, swapchain, false, fill);
        pass != nullptr) {
      SDL_EndGPURenderPass(pass);
    }
  }
  SDL_SubmitGPUCommandBuffer(commands);
}

SDL_GPUTextureRegion WholeTexture(SDL_GPUTexture* texture, PixelSize size) {
  return SDL_GPUTextureRegion{.texture = texture,
                              .mip_level = 0,
                              .layer = 0,
                              .x = 0,
                              .y = 0,
                              .z = 0,
                              .w = static_cast<Uint32>(size.width),
                              .h = static_cast<Uint32>(size.height),
                              .d = 1};
}

SDL_GPUTextureTransferInfo WholeTransfer(SDL_GPUTransferBuffer* buffer,
                                         PixelSize size) {
  return SDL_GPUTextureTransferInfo{
      .transfer_buffer = buffer,
      .offset = 0,
      .pixels_per_row = static_cast<Uint32>(size.width),
      .rows_per_layer = static_cast<Uint32>(size.height)};
}

}

GpuContext::~GpuContext() {
  if (device == nullptr) {
    return;
  }
  SDL_WaitForGPUIdle(device);
  if (claimed_window != nullptr) {
    SDL_ReleaseWindowFromGPUDevice(device, claimed_window);
  }
  SDL_DestroyGPUDevice(device);
}

TexturePlanesSurface::~TexturePlanesSurface() {
  for (SDL_GPUTexture* texture : textures_) {
    if (texture != nullptr) {
      SDL_ReleaseGPUTexture(context_->device, texture);
      context_->counters.textures.fetch_sub(1);
    }
  }
}

void GpuPresenter::TextureDeleter::operator()(SDL_GPUTexture* texture) const {
  SDL_ReleaseGPUTexture(context->device, texture);
  context->counters.textures.fetch_sub(1);
}

void GpuPresenter::TransferBufferDeleter::operator()(
    SDL_GPUTransferBuffer* buffer) const {
  SDL_ReleaseGPUTransferBuffer(context->device, buffer);
  context->counters.transfer_buffers.fetch_sub(1);
}

void GpuPresenter::ShaderDeleter::operator()(SDL_GPUShader* shader) const {
  SDL_ReleaseGPUShader(context->device, shader);
  context->counters.shaders.fetch_sub(1);
}

void GpuPresenter::PipelineDeleter::operator()(
    SDL_GPUGraphicsPipeline* pipeline) const {
  SDL_ReleaseGPUGraphicsPipeline(context->device, pipeline);
  context->counters.pipelines.fetch_sub(1);
}

void GpuPresenter::SamplerDeleter::operator()(SDL_GPUSampler* sampler) const {
  SDL_ReleaseGPUSampler(context->device, sampler);
  context->counters.samplers.fetch_sub(1);
}

absl::StatusOr<std::unique_ptr<GpuPresenter>> GpuPresenter::Create(
    const GpuPresenterOptions& options) {
  if (options.frames_in_flight < kMinFramesInFlight ||
      options.frames_in_flight > kMaxFramesInFlight) {
    return absl::InvalidArgumentError("frames_in_flight must be 1 to 3");
  }
  auto context = std::make_shared<GpuContext>();
  context->device =
      SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL,
                          options.debug_mode, nullptr);
  if (context->device == nullptr) {
    return SdlError("SDL_CreateGPUDevice");
  }
  std::unique_ptr<GpuPresenter> presenter(
      new GpuPresenter(std::move(context), options));
  if (absl::Status status = presenter->Initialize(); !status.ok()) {
    return status;
  }
  return presenter;
}

GpuPresenter::GpuPresenter(std::shared_ptr<GpuContext> context,
                           const GpuPresenterOptions& options)
    : context_(std::move(context)),
      options_(options),
      ambient_(WithSystemAmbientConditions(options.ambient)) {}

GpuPresenter::~GpuPresenter() {
  if (context_ != nullptr && context_->device != nullptr) {
    SDL_WaitForGPUIdle(context_->device);
  }
  overlay_renderer_.reset();
  overlay_source_.reset();
  backdrop_renderer_.reset();
  glass_solid_renderer_.reset();
  glass_sample_renderer_.reset();
  glass_slots_ = {};
  ReleaseAmbient();
  current_.reset();
  planes_ = PlaneTextures{};
  offscreen_target_.reset();
  hdr10_scene_.reset();
  pipelines_.clear();
  effect_pipelines_.clear();
  vertex_shader_.reset();
  fragment_shader_.reset();
  tone_map_shader_.reset();
  hdr10_encode_shader_.reset();
  ambient_filter_shader_.reset();
  luma_sampler_.reset();
  chroma_sampler_.reset();
}

absl::Status GpuPresenter::Initialize() {
  if (!SDL_SetGPUAllowedFramesInFlight(context_->device,
                                       options_.frames_in_flight)) {
    return SdlError("SDL_SetGPUAllowedFramesInFlight");
  }
  if (absl::Status status = CreateShaders(); !status.ok()) {
    return status;
  }
  if (absl::Status status = CreateSamplers(); !status.ok()) {
    return status;
  }
  if (options_.window != nullptr) {
    if (!SDL_ClaimWindowForGPUDevice(context_->device, options_.window)) {
      return SdlError("SDL_ClaimWindowForGPUDevice");
    }
    context_->claimed_window = options_.window;
    if (!SDL_WindowSupportsGPUPresentMode(context_->device, options_.window,
                                          SDL_GPU_PRESENTMODE_VSYNC)) {
      return SdlError("SDL_WindowSupportsGPUPresentMode");
    }
    if (!SDL_SetGPUSwapchainParameters(context_->device, options_.window,
                                       SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
                                       SDL_GPU_PRESENTMODE_VSYNC)) {
      return SdlError("SDL_SetGPUSwapchainParameters");
    }
  } else if (absl::Status status =
                 ResizeOffscreen(options_.offscreen_logical_size,
                                 options_.offscreen_pixel_density);
             !status.ok()) {
    return status;
  }
  RefreshDisplayState();
  return absl::OkStatus();
}

absl::StatusOr<GpuPresenter::ShaderPtr> GpuPresenter::MakeShader(
    const ShaderBinaries& binaries, SDL_GPUShaderStage stage, Uint32 samplers,
    Uint32 uniform_buffers) {
  const SDL_GPUShaderFormat supported =
      SDL_GetGPUShaderFormats(context_->device);
  SDL_GPUShaderCreateInfo info{};
  if ((supported & SDL_GPU_SHADERFORMAT_MSL) != 0 && !binaries.msl.empty()) {
    info.code = binaries.msl.data();
    info.code_size = binaries.msl.size();
    info.entrypoint = kMslEntryPoint.data();
    info.format = SDL_GPU_SHADERFORMAT_MSL;
  } else if ((supported & SDL_GPU_SHADERFORMAT_SPIRV) != 0 &&
             !binaries.spirv.empty()) {
    info.code = binaries.spirv.data();
    info.code_size = binaries.spirv.size();
    info.entrypoint = kSpirvEntryPoint.data();
    info.format = SDL_GPU_SHADERFORMAT_SPIRV;
  } else {
    return absl::UnavailableError(
        "The GPU device accepts neither SPIR-V nor MSL shaders");
  }
  info.stage = stage;
  info.num_samplers = samplers;
  info.num_uniform_buffers = uniform_buffers;
  SDL_GPUShader* shader = SDL_CreateGPUShader(context_->device, &info);
  if (shader == nullptr) {
    return SdlError("SDL_CreateGPUShader");
  }
  context_->counters.shaders.fetch_add(1);
  return ShaderPtr(shader, ShaderDeleter{context_});
}

absl::Status GpuPresenter::CreateShaders() {
  const auto make = [this](const ShaderBinaries& binaries,
                           SDL_GPUShaderStage stage, Uint32 samplers,
                           Uint32 uniform_buffers) {
    return MakeShader(binaries, stage, samplers, uniform_buffers);
  };
  absl::StatusOr<ShaderPtr> vertex =
      make(FullscreenTriangleVertexShader(), SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
  if (!vertex.ok()) {
    return vertex.status();
  }
  absl::StatusOr<ShaderPtr> fragment =
      make(YuvToRgbFragmentShader(), SDL_GPU_SHADERSTAGE_FRAGMENT,
           kFragmentTextureCount, 1);
  if (!fragment.ok()) {
    return fragment.status();
  }
  absl::StatusOr<ShaderPtr> tone_map =
      make(YuvToneMapFragmentShader(), SDL_GPU_SHADERSTAGE_FRAGMENT,
           kFragmentTextureCount, 2);
  if (!tone_map.ok()) {
    return tone_map.status();
  }
  absl::StatusOr<ShaderPtr> hdr10_encode =
      make(Hdr10EncodeFragmentShader(), SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
  absl::StatusOr<ShaderPtr> ambient_filter =
      make(AmbientFilterFragmentShader(), SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
  if (!ambient_filter.ok()) {
    return ambient_filter.status();
  }
  ambient_filter_shader_ = *std::move(ambient_filter);
  if (!hdr10_encode.ok()) {
    return hdr10_encode.status();
  }
  vertex_shader_ = *std::move(vertex);
  fragment_shader_ = *std::move(fragment);
  tone_map_shader_ = *std::move(tone_map);
  hdr10_encode_shader_ = *std::move(hdr10_encode);
  return absl::OkStatus();
}

absl::Status GpuPresenter::CreateSamplers() {
  const auto make = [this](SDL_GPUFilter filter) -> absl::StatusOr<SamplerPtr> {
    SDL_GPUSamplerCreateInfo info{};
    info.min_filter = filter;
    info.mag_filter = filter;
    info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    info.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    info.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    SDL_GPUSampler* sampler = SDL_CreateGPUSampler(context_->device, &info);
    if (sampler == nullptr) {
      return SdlError("SDL_CreateGPUSampler");
    }
    context_->counters.samplers.fetch_add(1);
    return SamplerPtr(sampler, SamplerDeleter{context_});
  };
  const SDL_GPUFilter luma_filter =
      options_.scaling_filter == ScalingFilter::kLinear
          ? SDL_GPU_FILTER_LINEAR
          : SDL_GPU_FILTER_NEAREST;
  absl::StatusOr<SamplerPtr> luma = make(luma_filter);
  if (!luma.ok()) {
    return luma.status();
  }
  absl::StatusOr<SamplerPtr> chroma = make(SDL_GPU_FILTER_LINEAR);
  if (!chroma.ok()) {
    return chroma.status();
  }
  SDL_WaitForGPUIdle(context_->device);
  luma_sampler_ = *std::move(luma);
  chroma_sampler_ = *std::move(chroma);
  return absl::OkStatus();
}

absl::Status GpuPresenter::SetScalingFilter(ScalingFilter filter) {
  if (options_.scaling_filter == filter) {
    return absl::OkStatus();
  }
  options_.scaling_filter = filter;
  return CreateSamplers();
}

void GpuPresenter::SetObserver(std::shared_ptr<PresenterObserver> observer) {
  observer_ = std::move(observer);
}

void GpuPresenter::SetContentFrameRate(Rational frame_rate) {
  content_frame_rate_ = frame_rate;
  RefreshRateMatchPlan();
}

void GpuPresenter::SetDisplayRateMatch(DisplayRateMatch mode) {
  options_.display_rate_match = mode;
  RefreshRateMatchPlan();
}

void GpuPresenter::RequestRefresh(RefreshDemand demand) {
  static_cast<void>(demand);
}

void GpuPresenter::SetWindowLifetime(std::shared_ptr<void> lifetime) {
  context_->window_lifetime = std::move(lifetime);
}

void GpuPresenter::SetOverlaySource(std::shared_ptr<OverlaySource> source) {
  if (context_ != nullptr && context_->device != nullptr) {
    SDL_WaitForGPUIdle(context_->device);
  }
  overlay_renderer_.reset();
  overlay_source_ = std::move(source);
  if (overlay_source_ != nullptr) {
    overlay_renderer_ = std::make_unique<GpuOverlayRenderer>(context_);
  }
}

OverlayTargetInfo GpuPresenter::OverlayTargetOf(
    const TargetSurface& target) const {
  OverlayTargetInfo info;
  info.pixels = target.size;
  info.pixel_density = pixel_density_;
  info.gamut = OverlayGamutFor(display_gamut_, target.output);
  return info;
}

absl::StatusOr<OverlayFrame> GpuPresenter::BuildOverlayFrame(
    SDL_GPUCommandBuffer* commands, const TargetSurface& target) {
  if (overlay_source_ == nullptr) {
    return OverlayFrame{};
  }
  const OverlayTargetInfo info = OverlayTargetOf(target);
  absl::StatusOr<OverlayFrame> frame = overlay_source_->BuildOverlay(info);
  if (!frame.ok()) {
    return frame.status();
  }
  if (absl::Status status = ValidateOverlayFrame(*frame, info); !status.ok()) {
    overlay_source_->DiscardOverlay();
    return status;
  }
  const SDL_GPUTextureFormat overlay_format = target.output == HdrOutput::kHdr10
                                                  ? kExtendedLinearFormat
                                                  : target.format;
  if (absl::Status status =
          overlay_renderer_->Prepare(commands, *frame, overlay_format);
      !status.ok()) {
    overlay_source_->DiscardOverlay();
    return status;
  }
  return frame;
}

RefreshRate GpuPresenter::CurrentRefreshRate() const { return refresh_rate_; }

PresenterStats GpuPresenter::Stats() const { return stats_; }

PresenterCapabilities GpuPresenter::Capabilities() const {
  PresenterCapabilities capabilities;
  capabilities.backend = absl::StrCat("sdl_gpu:", DriverName());
  capabilities.offscreen = options_.window == nullptr;
  capabilities.refresh_drive = RefreshDrive::kBlockingPresent;
  const PresenterCapabilities surfaces = SdlGpuSurfaceCapabilities();
  capabilities.imported_surface_kinds = surfaces.imported_surface_kinds;
  capabilities.present_timing = platform_timing_.available
                                    ? PresentTimingSupport::kPlatform
                                    : PresentTimingSupport::kNone;
  capabilities.present_timing_fallback_reason =
      platform_timing_.fallback_reason;
  capabilities.rate_match = rate_match_;
  capabilities.cpu_formats = surfaces.cpu_formats;
  capabilities.hdr10_output = hdr_support_.hdr10_st2084;
  capabilities.extended_linear_output = hdr_support_.extended_linear;
  capabilities.overlay_gamut = OverlayGamutFor(display_gamut_, active_output_);
  return capabilities;
}

std::string GpuPresenter::DriverName() const {
  const char* driver = SDL_GetGPUDeviceDriver(context_->device);
  return driver == nullptr ? std::string() : std::string(driver);
}

void GpuPresenter::RefreshDisplayState() {
  if (options_.window != nullptr) {
    const float density = SDL_GetWindowPixelDensity(options_.window);
    if (density > 0.0F) {
      pixel_density_ = density;
    }
    int width = 0;
    int height = 0;
    if (SDL_GetWindowSizeInPixels(options_.window, &width, &height) &&
        width > 0 && height > 0) {
      published_target_.Store(PixelSize{.width = width, .height = height});
    }
    const RefreshRate rate = ReadWindowRefreshRate(options_.window);
    if (rate.hertz != refresh_rate_.hertz) {
      refresh_rate_ = rate;
      if (observer_ != nullptr) {
        observer_->OnRefreshRateChanged(refresh_rate_);
      }
    }
  }
  const char* const platform = SDL_GetPlatform();
  const char* const driver = SDL_GetCurrentVideoDriver();
  platform_timing_ =
      DescribePlatformTiming(options_.window == nullptr,
                             platform == nullptr ? std::string() : platform,
                             driver == nullptr ? std::string() : driver);
  RefreshHdrSupport();
  RefreshRateMatchPlan();
}

void GpuPresenter::RefreshHdrSupport() {
  const bool hdr10_scene_supported =
      SDL_GPUTextureSupportsFormat(context_->device, kExtendedLinearFormat,
                                   SDL_GPU_TEXTURETYPE_2D, kHdr10SceneUsage);
  if (options_.window != nullptr) {
    hdr_support_.hdr10_st2084 =
        hdr10_scene_supported && SDL_WindowSupportsGPUSwapchainComposition(
                                     context_->device, options_.window,
                                     SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084);
    hdr_support_.extended_linear = SDL_WindowSupportsGPUSwapchainComposition(
        context_->device, options_.window,
        SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR);
    const SDL_PropertiesID properties =
        SDL_GetWindowProperties(options_.window);
    const float white = SDL_GetFloatProperty(
        properties, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT, 1.0F);
    sdr_white_level_ = white > 0.0F ? white : 1.0F;
    hdr_headroom_ = SDL_GetFloatProperty(
        properties, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 0.0F);
    display_gamut_ = ReadWindowDisplayGamut(options_.window);
    return;
  }
  hdr_support_.hdr10_st2084 =
      options_.offscreen_hdr10 && hdr10_scene_supported &&
      SupportsColourTarget(context_->device, kHdr10Format);
  hdr_support_.extended_linear =
      options_.offscreen_extended_linear &&
      SupportsColourTarget(context_->device, kExtendedLinearFormat);
  sdr_white_level_ = options_.offscreen_sdr_white_level > 0.0F
                         ? options_.offscreen_sdr_white_level
                         : 1.0F;
  hdr_headroom_ = options_.offscreen_hdr_headroom;
  display_gamut_ = options_.offscreen_display_gamut;
}

HdrOutput GpuPresenter::OutputFor(const PresentRequest& request) const {
  uint8_t transfer = 0;
  if (request.frame != nullptr) {
    transfer = request.frame->color.transfer;
  } else if (current_.has_value()) {
    transfer = current_->color.transfer;
  } else {
    return HdrOutput::kSdr;
  }
  const HdrOutput output = ChooseHdrOutput(ClassifyTransfer(transfer),
                                           hdr_support_, request.hdr_output);
  if (output == HdrOutput::kHdr10 || output == HdrOutput::kExtendedLinear) {
    return output;
  }
  return HdrOutput::kSdr;
}

absl::Status GpuPresenter::ApplyOutputComposition(HdrOutput output) {
  if (output == active_output_) {
    return absl::OkStatus();
  }
  if (options_.window == nullptr) {
    const SDL_GPUTextureFormat format = FormatFor(output);
    absl::StatusOr<TexturePtr> target =
        CreateRenderTarget(target_pixels_, format);
    if (!target.ok()) {
      return target.status();
    }
    SDL_WaitForGPUIdle(context_->device);
    offscreen_target_ = *std::move(target);
    offscreen_format_ = format;
    active_output_ = output;
    return absl::OkStatus();
  }
  if (!SDL_WaitForGPUSwapchain(context_->device, options_.window)) {
    return SdlError("SDL_WaitForGPUSwapchain");
  }
  if (!SDL_SetGPUSwapchainParameters(context_->device, options_.window,
                                     CompositionFor(output),
                                     SDL_GPU_PRESENTMODE_VSYNC)) {
    if (output == HdrOutput::kSdr) {
      return SdlError("SDL_SetGPUSwapchainParameters");
    }
    if (output == HdrOutput::kHdr10) {
      hdr_support_.hdr10_st2084 = false;
    } else {
      hdr_support_.extended_linear = false;
    }
    return absl::OkStatus();
  }
  active_output_ = output;
  return absl::OkStatus();
}

void GpuPresenter::RefreshRateMatchPlan() {
  std::vector<Rational> rates;
  if (refresh_rate_.is_known()) {
    rates.push_back(refresh_rate_.hertz);
  }
  rate_match_ =
      PlanDisplayRateMatch(options_.display_rate_match, content_frame_rate_,
                           refresh_rate_.hertz, rates, false, false);
}

bool GpuPresenter::HandleEvent(const SDL_Event& event) {
  if (!IsDisplayStateEvent(event)) {
    return false;
  }
  RefreshDisplayState();
  return true;
}

absl::StatusOr<GpuPresenter::TexturePtr> GpuPresenter::CreatePlaneTexture(
    const PlaneSpec& spec) {
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = TextureFormatOf(spec.format);
  info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
  info.width = static_cast<Uint32>(spec.width);
  info.height = static_cast<Uint32>(spec.height);
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  info.sample_count = SDL_GPU_SAMPLECOUNT_1;
  SDL_GPUTexture* texture = SDL_CreateGPUTexture(context_->device, &info);
  if (texture == nullptr) {
    return SdlError("SDL_CreateGPUTexture (plane)");
  }
  context_->counters.textures.fetch_add(1);
  return TexturePtr(texture, TextureDeleter{context_});
}

absl::StatusOr<GpuPresenter::TransferBufferPtr>
GpuPresenter::CreateTransferBuffer(SDL_GPUTransferBufferUsage usage,
                                   size_t size) {
  SDL_GPUTransferBufferCreateInfo info{};
  info.usage = usage;
  info.size = static_cast<Uint32>(size);
  SDL_GPUTransferBuffer* buffer =
      SDL_CreateGPUTransferBuffer(context_->device, &info);
  if (buffer == nullptr) {
    return SdlError("SDL_CreateGPUTransferBuffer");
  }
  context_->counters.transfer_buffers.fetch_add(1);
  return TransferBufferPtr(buffer, TransferBufferDeleter{context_});
}

absl::StatusOr<GpuPresenter::TexturePtr> GpuPresenter::CreateRenderTarget(
    PixelSize size, SDL_GPUTextureFormat format,
    SDL_GPUTextureUsageFlags usage) {
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = format;
  info.usage = usage;
  info.width = static_cast<Uint32>(size.width);
  info.height = static_cast<Uint32>(size.height);
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  info.sample_count = SDL_GPU_SAMPLECOUNT_1;
  SDL_GPUTexture* texture = SDL_CreateGPUTexture(context_->device, &info);
  if (texture == nullptr) {
    return SdlError("SDL_CreateGPUTexture (target)");
  }
  context_->counters.textures.fetch_add(1);
  return TexturePtr(texture, TextureDeleter{context_});
}

absl::Status GpuPresenter::ResizeOffscreen(PixelSize logical_size,
                                           float pixel_density) {
  if (options_.window != nullptr) {
    return absl::FailedPreconditionError(
        "ResizeOffscreen needs an offscreen presenter");
  }
  const PixelSize pixels = ScaleToPixels(logical_size, pixel_density);
  if (pixels.width <= 0 || pixels.height <= 0) {
    return absl::InvalidArgumentError("Offscreen size must be positive");
  }
  absl::StatusOr<TexturePtr> target =
      CreateRenderTarget(pixels, offscreen_format_);
  if (!target.ok()) {
    return target.status();
  }
  SDL_WaitForGPUIdle(context_->device);
  offscreen_target_ = *std::move(target);
  target_pixels_ = pixels;
  published_target_.Store(pixels);
  pixel_density_ = pixel_density;
  return absl::OkStatus();
}

absl::StatusOr<SDL_GPUGraphicsPipeline*> GpuPresenter::PipelineFor(
    SDL_GPUTextureFormat format, FullscreenPass pass) {
  const auto key = std::pair{format, pass};
  const auto found = pipelines_.find(key);
  if (found != pipelines_.end()) {
    return found->second.get();
  }
  SDL_GPUShader* fragment = nullptr;
  switch (pass) {
    case FullscreenPass::kConversion:
      fragment = fragment_shader_.get();
      break;
    case FullscreenPass::kToneMap:
      fragment = tone_map_shader_.get();
      break;
    case FullscreenPass::kHdr10Encode:
      fragment = hdr10_encode_shader_.get();
      break;
    case FullscreenPass::kAmbientFilter:
      fragment = ambient_filter_shader_.get();
      break;
  }
  absl::StatusOr<PipelinePtr> pipeline = MakePipeline(format, fragment);
  if (!pipeline.ok()) {
    return pipeline.status();
  }
  const auto inserted = pipelines_.emplace(key, *std::move(pipeline));
  return inserted.first->second.get();
}

absl::StatusOr<GpuPresenter::PipelinePtr> GpuPresenter::MakePipeline(
    SDL_GPUTextureFormat format, SDL_GPUShader* fragment) {
  SDL_GPUColorTargetDescription target{};
  target.format = format;
  SDL_GPUGraphicsPipelineCreateInfo info{};
  info.vertex_shader = vertex_shader_.get();
  info.fragment_shader = fragment;
  info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
  info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
  info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
  info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
  info.target_info.color_target_descriptions = &target;
  info.target_info.num_color_targets = 1;
  SDL_GPUGraphicsPipeline* pipeline =
      SDL_CreateGPUGraphicsPipeline(context_->device, &info);
  if (pipeline == nullptr) {
    return SdlError("SDL_CreateGPUGraphicsPipeline");
  }
  context_->counters.pipelines.fetch_add(1);
  return PipelinePtr(pipeline, PipelineDeleter{context_});
}

void GpuPresenter::SetAmbientEffects(const AmbientEffects& effects) {
  if (context_ != nullptr && context_->device != nullptr) {
    SDL_WaitForGPUIdle(context_->device);
  }
  std::erase_if(effect_pipelines_, [&effects](const auto& entry) {
    return std::ranges::find(effects, entry.first) == effects.end();
  });
  ambient_effects_ = effects;
  ambient_.Restyle();
}

SDL_GPUGraphicsPipeline* GpuPresenter::EffectPipelineFor(
    const std::shared_ptr<const AmbientEffect>& effect) {
  if (effect == nullptr) {
    return nullptr;
  }
  const auto found = effect_pipelines_.find(effect);
  if (found != effect_pipelines_.end()) {
    return found->second.pipeline.get();
  }
  EffectPipeline built;
  absl::StatusOr<ShaderPtr> shader =
      MakeShader(ShaderBinaries{.spirv = effect->spirv, .msl = effect->msl},
                 SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
  if (shader.ok()) {
    absl::StatusOr<PipelinePtr> pipeline =
        MakePipeline(kAmbientFormat, shader->get());
    if (pipeline.ok()) {
      built.shader = *std::move(shader);
      built.pipeline = *std::move(pipeline);
    }
  }
  return effect_pipelines_.emplace(effect, std::move(built))
      .first->second.pipeline.get();
}

absl::Status GpuPresenter::PrepareCpuFrame(const DecodedVideoFrame& frame) {
  const std::optional<PlaneLayout> layout =
      DescribePlanes(frame.format, frame.width, frame.height);
  if (!layout.has_value()) {
    return absl::InvalidArgumentError("Unsupported frame format or size");
  }
  if (!HasUsablePlanes(frame, *layout)) {
    return absl::InvalidArgumentError("Frame plane is missing or too narrow");
  }
  const PixelSize size{.width = frame.width, .height = frame.height};
  if (planes_.format == frame.format && planes_.size == size) {
    return absl::OkStatus();
  }
  PlaneTextures fresh;
  fresh.format = frame.format;
  fresh.size = size;
  for (size_t index = 0; index < layout->plane_count; ++index) {
    PlaneResource resource;
    resource.spec = layout->planes.at(index);
    absl::StatusOr<TexturePtr> texture = CreatePlaneTexture(resource.spec);
    if (!texture.ok()) {
      return texture.status();
    }
    resource.texture = *std::move(texture);
    absl::StatusOr<TransferBufferPtr> upload = CreateTransferBuffer(
        SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, resource.spec.ByteSize());
    if (!upload.ok()) {
      return upload.status();
    }
    resource.upload = *std::move(upload);
    fresh.planes.push_back(std::move(resource));
  }
  SDL_WaitForGPUIdle(context_->device);
  current_.reset();
  planes_ = std::move(fresh);
  return absl::OkStatus();
}

absl::Status GpuPresenter::UploadPlanes(SDL_GPUCommandBuffer* commands,
                                        const DecodedVideoFrame& frame) {
  size_t index = 0;
  for (const PlaneResource& plane : planes_.planes) {
    void* mapped =
        SDL_MapGPUTransferBuffer(context_->device, plane.upload.get(), true);
    if (mapped == nullptr) {
      return SdlError("SDL_MapGPUTransferBuffer");
    }
    CopyPlane(frame.planes.at(index), plane.spec,
              std::span<uint8_t>(static_cast<uint8_t*>(mapped),
                                 plane.spec.ByteSize()));
    SDL_UnmapGPUTransferBuffer(context_->device, plane.upload.get());
    ++index;
  }
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(commands);
  if (copy == nullptr) {
    return SdlError("SDL_BeginGPUCopyPass");
  }
  for (const PlaneResource& plane : planes_.planes) {
    const PixelSize size{.width = plane.spec.width,
                         .height = plane.spec.height};
    const SDL_GPUTextureTransferInfo source =
        WholeTransfer(plane.upload.get(), size);
    const SDL_GPUTextureRegion destination =
        WholeTexture(plane.texture.get(), size);
    SDL_UploadToGPUTexture(copy, &source, &destination, true);
  }
  SDL_EndGPUCopyPass(copy);
  return absl::OkStatus();
}

absl::Status GpuPresenter::BindOpaqueFrame(const DecodedVideoFrame& frame) {
  if (frame.storage == nullptr) {
    return absl::InvalidArgumentError("Opaque frame has no surface storage");
  }
  const auto* surface =
      dynamic_cast<const TexturePlanesSurface*>(SurfaceOf(frame));
  if (surface == nullptr) {
    return absl::UnimplementedError("Surface kind has no import path");
  }
  if (surface->Context() != context_.get()) {
    return absl::InvalidArgumentError("Surface belongs to another GPU device");
  }
  BoundFrame bound;
  bound.format = surface->Format();
  bound.size = surface->Size();
  bound.color = frame.color;
  bound.textures = surface->Textures();
  bound.keep_alive = frame.storage;
  current_ = std::move(bound);
  return absl::OkStatus();
}

absl::Status GpuPresenter::BindNewFrame(const DecodedVideoFrame& frame) {
  if (frame.format == PixelFormat::kOpaque) {
    return BindOpaqueFrame(frame);
  }
  return PrepareCpuFrame(frame);
}

absl::StatusOr<GpuPresenter::TargetSurface> GpuPresenter::AcquireTarget(
    SDL_GPUCommandBuffer* commands) {
  TargetSurface target;
  target.output = active_output_;
  target.sdr_white_level = sdr_white_level_;
  target.hdr_headroom = hdr_headroom_;
  if (options_.window == nullptr) {
    target.texture = offscreen_target_.get();
    target.format = offscreen_format_;
    target.size = target_pixels_;
    return target;
  }
  Uint32 width = 0;
  Uint32 height = 0;
  if (!SDL_WaitAndAcquireGPUSwapchainTexture(
          commands, options_.window, &target.texture, &width, &height)) {
    return SdlError("SDL_WaitAndAcquireGPUSwapchainTexture");
  }
  target.format =
      SDL_GetGPUSwapchainTextureFormat(context_->device, options_.window);
  target.size = PixelSize{.width = static_cast<int32_t>(width),
                          .height = static_cast<int32_t>(height)};
  return target;
}

void GpuPresenter::DrawVideo(SDL_GPURenderPass* pass,
                             SDL_GPUCommandBuffer* commands,
                             const BoundFrame& frame,
                             const ConversionParams& params,
                             const std::optional<ToneMapParams>& tone_map,
                             SDL_GPUGraphicsPipeline* pipeline,
                             const VideoPlacement& placement) {
  SDL_BindGPUGraphicsPipeline(pass, pipeline);
  const SDL_GPUViewport viewport{
      .x = static_cast<float>(placement.picture.x),
      .y = static_cast<float>(placement.picture.y),
      .w = static_cast<float>(placement.picture.width),
      .h = static_cast<float>(placement.picture.height),
      .min_depth = 0.0F,
      .max_depth = 1.0F};
  SDL_SetGPUViewport(pass, &viewport);
  const SDL_Rect scissor{.x = placement.visible.x,
                         .y = placement.visible.y,
                         .w = placement.visible.width,
                         .h = placement.visible.height};
  SDL_SetGPUScissor(pass, &scissor);
  const bool semi_planar =
      frame.format == PixelFormat::kNv12 || frame.format == PixelFormat::kP010;
  const std::array<SDL_GPUTextureSamplerBinding, kFragmentTextureCount>
      bindings = {
          SDL_GPUTextureSamplerBinding{.texture = frame.textures.at(0),
                                       .sampler = luma_sampler_.get()},
          SDL_GPUTextureSamplerBinding{.texture = frame.textures.at(1),
                                       .sampler = chroma_sampler_.get()},
          SDL_GPUTextureSamplerBinding{
              .texture = frame.textures.at(semi_planar ? 1 : 2),
              .sampler = chroma_sampler_.get()}};
  SDL_BindGPUFragmentSamplers(pass, 0, bindings.data(),
                              static_cast<Uint32>(bindings.size()));
  SDL_PushGPUFragmentUniformData(commands, 0, &params, sizeof(params));
  if (tone_map.has_value()) {
    SDL_PushGPUFragmentUniformData(commands, 1, &*tone_map, sizeof(*tone_map));
  }
  SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
}

PixelRect GpuPresenter::VideoRect() const {
  if (!current_.has_value()) {
    return PixelRect{.x = 0, .y = 0, .width = 0, .height = 0};
  }
  return IntersectPixelRects(
      PlaceVideoInTarget(current_->size, target_pixels_, sample_aspect_ratio_,
                         bounds_, fit_)
          .visible,
      PixelRect{.x = 0,
                .y = 0,
                .width = target_pixels_.width,
                .height = target_pixels_.height});
}

std::optional<ToneMapParams> GpuPresenter::ToneMappingFor(
    const TargetSurface& target, const BoundFrame& frame,
    ToneMappingAlgorithm algorithm, bool compose_hdr10) {
  const HdrTransfer transfer = ClassifyTransfer(frame.color.transfer);
  if (transfer == HdrTransfer::kSdr) {
    return std::nullopt;
  }
  if (compose_hdr10) {
    return ComputeHdr10SceneParams(transfer);
  }
  if (target.output == HdrOutput::kHdr10) {
    if (transfer == HdrTransfer::kHlg) {
      return ComputeHdr10Params(transfer);
    }
    return std::nullopt;
  }
  const LuminanceRange source =
      SourceRange(transfer, frame.hdr_static_metadata);
  if (target.output == HdrOutput::kExtendedLinear) {
    return ComputeExtendedLinearParams(
        transfer, source, algorithm,
        {.sdr_white_level = target.sdr_white_level,
         .hdr_headroom = target.hdr_headroom});
  }
  return ComputeToneMapParams(transfer, source, algorithm, kReferenceWhiteNits);
}

void GpuPresenter::ReleaseAmbient() {
  for (TexturePtr& slot : ambient_slots_) {
    slot.reset();
  }
  ambient_scratch_ = ScratchSet{};
  ambient_size_ = PixelSize{};
}

absl::StatusOr<SDL_GPUTexture*> GpuPresenter::ScratchTexture(ScratchSet& set,
                                                             size_t index,
                                                             PixelSize size) {
  TexturePtr& scratch = set.textures.at(index);
  if (scratch == nullptr || set.sizes.at(index) != size) {
    absl::StatusOr<TexturePtr> texture = CreateRenderTarget(
        size, kAmbientFormat,
        SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    if (!texture.ok()) {
      return texture.status();
    }
    scratch = *std::move(texture);
    set.sizes.at(index) = size;
  }
  return scratch.get();
}

absl::Status GpuPresenter::RecordAmbientFilter(
    SDL_GPUCommandBuffer* commands, SDL_GPUTexture* source,
    SDL_GPUTexture* destination, std::span<const AmbientFilterPass> passes,
    ScratchSet& scratches) {
  if (passes.empty() || passes.size() >= kAmbientMaxFilterPasses) {
    return absl::InternalError(
        "The ambient filter plan has an unusable length");
  }
  const absl::StatusOr<SDL_GPUGraphicsPipeline*> pipeline =
      PipelineFor(kAmbientFormat, FullscreenPass::kAmbientFilter);
  if (!pipeline.ok()) {
    return pipeline.status();
  }
  SDL_GPUTexture* input = source;
  for (size_t index = 0; index < passes.size(); ++index) {
    const AmbientFilterPass& step = passes[index];
    SDL_GPUGraphicsPipeline* const drawn =
        step.effect.has_value() ? EffectPipelineFor(step.effect->effect)
                                : *pipeline;
    if (drawn == nullptr) {
      return absl::UnavailableError("The registered effect has no pipeline");
    }
    SDL_GPUTexture* output = destination;
    if (index + 1 < passes.size()) {
      const absl::StatusOr<SDL_GPUTexture*> scratch =
          ScratchTexture(scratches, index + 1, step.size);
      if (!scratch.ok()) {
        return scratch.status();
      }
      output = *scratch;
    }
    SDL_GPUColorTargetInfo target{};
    target.texture = output;
    target.load_op = SDL_GPU_LOADOP_DONT_CARE;
    target.store_op = SDL_GPU_STOREOP_STORE;
    target.cycle = true;
    SDL_GPURenderPass* pass =
        SDL_BeginGPURenderPass(commands, &target, 1, nullptr);
    if (pass == nullptr) {
      return SdlError("SDL_BeginGPURenderPass (ambient filter)");
    }
    SDL_BindGPUGraphicsPipeline(pass, drawn);
    const SDL_GPUTextureSamplerBinding binding{
        .texture = input, .sampler = chroma_sampler_.get()};
    SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);
    if (step.effect.has_value()) {
      SDL_PushGPUFragmentUniformData(commands, 0, &step.effect->uniforms,
                                     sizeof(step.effect->uniforms));
    } else {
      SDL_PushGPUFragmentUniformData(commands, 0, &step.uniforms,
                                     sizeof(step.uniforms));
    }
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
    input = output;
  }
  return absl::OkStatus();
}

absl::StatusOr<RgbaImage> GpuPresenter::FilterImage(
    const RgbaImage& input, std::span<const AmbientFilterPass> passes) {
  const size_t byte_count = static_cast<size_t>(input.size.width) *
                            static_cast<size_t>(input.size.height) *
                            kRgbaBytesPerPixel;
  if (input.size.width <= 0 || input.size.height <= 0 ||
      input.pixels.size() != byte_count || passes.empty()) {
    return absl::InvalidArgumentError("Filtering needs pixels and passes");
  }
  const absl::StatusOr<TexturePtr> source = CreateRenderTarget(
      input.size, kAmbientFormat, SDL_GPU_TEXTUREUSAGE_SAMPLER);
  const absl::StatusOr<TexturePtr> destination = CreateRenderTarget(
      passes.back().size, kAmbientFormat,
      SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
  const absl::StatusOr<TransferBufferPtr> upload =
      CreateTransferBuffer(SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, byte_count);
  if (!source.ok() || !destination.ok() || !upload.ok()) {
    return absl::UnavailableError(
        "The GPU device could not allocate the filter images");
  }
  void* const mapped =
      SDL_MapGPUTransferBuffer(context_->device, upload->get(), false);
  if (mapped == nullptr) {
    return SdlError("SDL_MapGPUTransferBuffer (filter)");
  }
  std::ranges::copy(input.pixels, static_cast<uint8_t*>(mapped));
  SDL_UnmapGPUTransferBuffer(context_->device, upload->get());
  SDL_GPUCommandBuffer* commands =
      SDL_AcquireGPUCommandBuffer(context_->device);
  if (commands == nullptr) {
    return SdlError("SDL_AcquireGPUCommandBuffer (filter)");
  }
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(commands);
  if (copy == nullptr) {
    SDL_CancelGPUCommandBuffer(commands);
    return SdlError("SDL_BeginGPUCopyPass (filter)");
  }
  const SDL_GPUTextureTransferInfo from =
      WholeTransfer(upload->get(), input.size);
  const SDL_GPUTextureRegion to = WholeTexture(source->get(), input.size);
  SDL_UploadToGPUTexture(copy, &from, &to, false);
  SDL_EndGPUCopyPass(copy);
  absl::Status recorded = RecordAmbientFilter(
      commands, source->get(), destination->get(), passes, ambient_scratch_);
  absl::Status submitted = WaitForSubmitted(commands);
  if (!recorded.ok()) {
    return recorded;
  }
  if (!submitted.ok()) {
    return submitted;
  }
  absl::StatusOr<std::vector<uint8_t>> pixels = DownloadTexture(
      destination->get(), passes.back().size, kRgbaBytesPerPixel);
  if (!pixels.ok()) {
    return pixels.status();
  }
  return RgbaImage{.size = passes.back().size, .pixels = *std::move(pixels)};
}

absl::Status GpuPresenter::RecordAmbientSample(SDL_GPUCommandBuffer* commands,
                                               const PresentRequest& request,
                                               const AmbientDraw& ambient) {
  const PixelSize working = ambient.plan.working;
  if (!current_.has_value() || !ambient.plan.sample.has_value()) {
    return absl::InternalError("There is no picture to sample");
  }
  const BoundFrame frame = *current_;
  if (working != ambient_size_) {
    ReleaseAmbient();
    ambient_size_ = working;
  }
  TexturePtr& slot = ambient_slots_.at(*ambient.plan.sample);
  if (slot == nullptr) {
    absl::StatusOr<TexturePtr> texture = CreateRenderTarget(
        working, kAmbientFormat,
        SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    if (!texture.ok()) {
      return texture.status();
    }
    slot = *std::move(texture);
  }
  const absl::StatusOr<SampleSetup> setup = PrepareSample(frame, request);
  if (!setup.ok()) {
    return setup.status();
  }
  std::shared_ptr<const AmbientEffect> effect =
      FindAmbientEffect(ambient_effects_, request.fill.filter.effect.name);
  if (EffectPipelineFor(effect) == nullptr) {
    effect.reset();
  }
  const std::vector<AmbientFilterPass> filter = PlanAmbientFilter(
      request.fill.filter, request.fill.colour, working,
      PixelSize{.width = ambient.box.width, .height = ambient.box.height},
      effect);
  SDL_GPUTexture* sampled = slot.get();
  if (!filter.empty()) {
    const absl::StatusOr<SDL_GPUTexture*> scratch =
        ScratchTexture(ambient_scratch_, 0, working);
    if (!scratch.ok()) {
      return scratch.status();
    }
    sampled = *scratch;
  }
  SDL_GPURenderPass* pass =
      BeginClearedPass(commands, sampled, true, request.fill.colour);
  if (pass == nullptr) {
    return SdlError("SDL_BeginGPURenderPass (ambient)");
  }
  const VideoPlacement placement = PlaceAmbientSample(
      frame.size, request.sample_aspect_ratio,
      PixelSize{.width = ambient.box.width, .height = ambient.box.height},
      working);
  if (placement.visible.width > 0 && placement.visible.height > 0) {
    DrawVideo(pass, commands, frame, setup->params, setup->tone_map,
              setup->pipeline, placement);
    ++stats_.picture_samples;
  }
  SDL_EndGPURenderPass(pass);
  if (filter.empty()) {
    return absl::OkStatus();
  }
  return RecordAmbientFilter(commands, sampled, slot.get(), filter,
                             ambient_scratch_);
}

absl::StatusOr<GpuPresenter::SampleSetup> GpuPresenter::PrepareSample(
    const BoundFrame& frame, const PresentRequest& request) {
  const std::optional<ConversionParams> params = ComputeConversionParams(
      frame.format, frame.color, frame.size.width, frame.size.height);
  if (!params.has_value()) {
    return absl::InternalError("The frame has no colour conversion");
  }
  SampleSetup setup{.params = *params, .tone_map = std::nullopt};
  const HdrTransfer transfer = ClassifyTransfer(frame.color.transfer);
  if (transfer != HdrTransfer::kSdr) {
    setup.tone_map = ComputeToneMapParams(
        transfer, SourceRange(transfer, frame.hdr_static_metadata),
        request.tone_mapping, kReferenceWhiteNits);
  }
  const absl::StatusOr<SDL_GPUGraphicsPipeline*> pipeline = PipelineFor(
      kAmbientFormat, setup.tone_map.has_value() ? FullscreenPass::kToneMap
                                                 : FullscreenPass::kConversion);
  if (!pipeline.ok()) {
    return pipeline.status();
  }
  setup.pipeline = *pipeline;
  return setup;
}

absl::Status GpuPresenter::RecordGlassSample(
    SDL_GPUCommandBuffer* commands, const TargetSurface& target,
    const PresentRequest& request, const AmbientDraw& ambient,
    const PixelRect& box, const VideoFilterStack& filter, GlassSlot& slot) {
  if (!current_.has_value()) {
    return absl::InternalError("There is no picture behind the glass");
  }
  const BoundFrame frame = *current_;
  const PixelSize size{.width = box.width, .height = box.height};
  const PixelSize working = AmbientWorkingSize(size);
  if (slot.backdrop == nullptr || slot.backdrop_size != working) {
    absl::StatusOr<TexturePtr> texture = CreateRenderTarget(
        working, kAmbientFormat,
        SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    if (!texture.ok()) {
      return texture.status();
    }
    slot.backdrop = *std::move(texture);
    slot.backdrop_size = working;
  }
  const absl::StatusOr<SampleSetup> setup = PrepareSample(frame, request);
  if (!setup.ok()) {
    return setup.status();
  }
  if (ambient.plan.Draws()) {
    if (glass_sample_renderer_ == nullptr) {
      glass_sample_renderer_ = std::make_unique<GpuOverlayRenderer>(context_);
    }
    if (absl::Status status =
            glass_sample_renderer_->PrepareBackdrop(commands, kAmbientFormat);
        !status.ok()) {
      return status;
    }
  }
  const std::vector<AmbientFilterPass> passes =
      PlanAmbientFilter(filter, request.fill.colour, working, size);
  SDL_GPUTexture* sampled = slot.backdrop.get();
  if (!passes.empty()) {
    const absl::StatusOr<SDL_GPUTexture*> scratch =
        ScratchTexture(slot.scratch, 0, working);
    if (!scratch.ok()) {
      return scratch.status();
    }
    sampled = *scratch;
  }
  SDL_GPURenderPass* pass =
      BeginClearedPass(commands, sampled, true, request.fill.colour);
  if (pass == nullptr) {
    return SdlError("SDL_BeginGPURenderPass (glass)");
  }
  if (ambient.plan.Draws()) {
    const PixelRect behind = PlaceInGlass(ambient.box, box, working);
    const auto draw = [&](size_t index, float opacity) {
      glass_sample_renderer_->DrawBackdrop(
          commands, pass, ambient_slots_.at(index).get(), behind, opacity,
          working, HdrOutput::kSdr, 1.0F);
    };
    if (ambient.plan.under.has_value()) {
      draw(*ambient.plan.under, 1.0F);
    }
    if (ambient.plan.over.has_value()) {
      draw(*ambient.plan.over, ambient.plan.over_opacity);
    }
  }
  const VideoPlacement placement = PlaceGlassSample(
      PlaceVideoInTarget(frame.size, target.size, request.sample_aspect_ratio,
                         request.bounds, request.fit),
      box, working);
  if (placement.visible.width > 0 && placement.visible.height > 0) {
    DrawVideo(pass, commands, frame, setup->params, setup->tone_map,
              setup->pipeline, placement);
    ++stats_.picture_samples;
  }
  SDL_EndGPURenderPass(pass);
  if (passes.empty()) {
    return absl::OkStatus();
  }
  return RecordAmbientFilter(commands, sampled, slot.backdrop.get(), passes,
                             slot.scratch);
}

absl::Status GpuPresenter::RecordGlassSolid(SDL_GPUCommandBuffer* commands,
                                            const std::array<float, 4>& colour,
                                            GlassSlot& slot) {
  if (slot.solid == nullptr) {
    absl::StatusOr<TexturePtr> texture = CreateRenderTarget(
        PixelSize{.width = 1, .height = 1}, kAmbientFormat,
        SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
    if (!texture.ok()) {
      return texture.status();
    }
    slot.solid = *std::move(texture);
  }
  SDL_GPUColorTargetInfo info{};
  info.texture = slot.solid.get();
  info.clear_color = SDL_FColor{.r = colour.at(0),
                                .g = colour.at(1),
                                .b = colour.at(2),
                                .a = colour.at(3)};
  info.load_op = SDL_GPU_LOADOP_CLEAR;
  info.store_op = SDL_GPU_STOREOP_STORE;
  info.cycle = true;
  SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(commands, &info, 1, nullptr);
  if (pass == nullptr) {
    return SdlError("SDL_BeginGPURenderPass (glass solid)");
  }
  SDL_EndGPURenderPass(pass);
  return absl::OkStatus();
}

std::vector<GpuPresenter::GlassDraw> GpuPresenter::PrepareGlass(
    SDL_GPUCommandBuffer* commands, const TargetSurface& target,
    const PresentRequest& request, const OverlayFrame& overlay,
    const AmbientDraw& ambient, bool linear_scene) {
  std::vector<GlassDraw> draws;
  const bool can_sample =
      !overlay.glass.empty() && current_.has_value() &&
      current_->source == request.source && !request.protected_content &&
      !ambient_.SourceProtected() && GlassMaySample(ambient_.Conditions());
  const SDL_GPUTextureFormat format =
      linear_scene ? kExtendedLinearFormat : target.format;
  const auto prepare = [&](std::unique_ptr<GpuOverlayRenderer>& renderer,
                           bool constant_opacity) {
    if (renderer == nullptr) {
      renderer = std::make_unique<GpuOverlayRenderer>(context_);
    }
    return renderer->PrepareBackdrop(commands, format, constant_opacity);
  };
  for (size_t index = 0; index < glass_slots_.size(); ++index) {
    GlassSlot& slot = glass_slots_.at(index);
    if (index >= overlay.glass.size()) {
      slot = GlassSlot{};
      continue;
    }
    const OverlayGlass& glass = overlay.glass[index];
    GlassLook look = PlanGlassLook(glass, can_sample);
    GlassDraw draw{.box = glass.box, .backdrop_opacity = 0, .solid = false};
    if (look.Samples()) {
      absl::Status status = prepare(backdrop_renderer_, true);
      if (status.ok()) {
        status = RecordGlassSample(commands, target, request, ambient,
                                   glass.box, look.filter, slot);
      }
      if (status.ok()) {
        draw.backdrop_opacity = look.backdrop_opacity;
      } else {
        look = PlanGlassLook(glass, false);
      }
    }
    if (draw.backdrop_opacity <= 0.0F) {
      slot.backdrop.reset();
      slot.scratch = ScratchSet{};
    }
    draw.solid = look.solid.at(3) > 0.0F &&
                 prepare(glass_solid_renderer_, false).ok() &&
                 RecordGlassSolid(commands, look.solid, slot).ok();
    draws.push_back(draw);
  }
  return draws;
}

void GpuPresenter::DrawGlass(SDL_GPUCommandBuffer* commands,
                             SDL_GPURenderPass* pass,
                             const TargetSurface& target,
                             std::span<const GlassDraw> glass) {
  for (size_t index = 0; index < glass.size(); ++index) {
    const GlassDraw& draw = glass[index];
    const GlassSlot& slot = glass_slots_.at(index);
    if (draw.backdrop_opacity > 0.0F) {
      backdrop_renderer_->DrawBackdrop(
          commands, pass, slot.backdrop.get(), draw.box, draw.backdrop_opacity,
          target.size, target.output, target.sdr_white_level);
    }
    if (draw.solid) {
      glass_solid_renderer_->DrawBackdrop(
          commands, pass, slot.solid.get(), draw.box, 1.0F, target.size,
          target.output, target.sdr_white_level);
    }
  }
}

GpuPresenter::AmbientDraw GpuPresenter::PrepareAmbient(
    SDL_GPUCommandBuffer* commands, const TargetSurface& target,
    const PresentRequest& request, bool has_overlay) {
  AmbientBox found;
  if (current_.has_value() && current_->source == request.source) {
    found = FindAmbientBox(current_->size, request.sample_aspect_ratio,
                           target.size, request.bounds, request.fit);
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
  absl::Status status;
  if (ambient.plan.sample.has_value()) {
    status = RecordAmbientSample(commands, request, ambient);
  }
  if (status.ok()) {
    if (backdrop_renderer_ == nullptr) {
      backdrop_renderer_ = std::make_unique<GpuOverlayRenderer>(context_);
    }
    const bool linear_scene = target.output == HdrOutput::kHdr10 &&
                              (has_overlay || ambient.plan.Draws());
    status = backdrop_renderer_->PrepareBackdrop(
        commands, linear_scene ? kExtendedLinearFormat : target.format);
  }
  if (!status.ok()) {
    ambient_.Disable();
    ReleaseAmbient();
    ambient.plan = AmbientPlan{};
  }
  return ambient;
}

void GpuPresenter::DrawAmbient(SDL_GPUCommandBuffer* commands,
                               SDL_GPURenderPass* pass,
                               const TargetSurface& target,
                               const AmbientDraw& ambient) {
  if (!ambient.plan.Draws()) {
    return;
  }
  const auto draw = [&](size_t slot, float opacity) {
    backdrop_renderer_->DrawBackdrop(
        commands, pass, ambient_slots_.at(slot).get(), ambient.box, opacity,
        target.size, target.output, target.sdr_white_level);
  };
  if (ambient.plan.under.has_value()) {
    draw(*ambient.plan.under, 1.0F);
  }
  if (ambient.plan.over.has_value()) {
    draw(*ambient.plan.over, ambient.plan.over_opacity);
  }
}

absl::StatusOr<PixelRect> GpuPresenter::RecordVideoPass(
    SDL_GPUCommandBuffer* commands, const TargetSurface& target,
    const PresentRequest& request, const OverlayFrame& overlay,
    const AmbientDraw& ambient, std::span<const GlassDraw> glass) {
  const bool compose_hdr10 = target.output == HdrOutput::kHdr10 &&
                             (!overlay.batches.empty() ||
                              !overlay.glass.empty() || ambient.plan.Draws());
  if (compose_hdr10) {
    if (absl::Status status = EnsureHdr10Scene(target.size); !status.ok()) {
      return status;
    }
  } else if (target.output != HdrOutput::kHdr10) {
    hdr10_scene_.reset();
  }

  SDL_GPURenderPass* pass = BeginClearedPass(
      commands, compose_hdr10 ? hdr10_scene_.get() : target.texture,
      compose_hdr10, request.fill.colour);
  if (pass == nullptr) {
    return SdlError("SDL_BeginGPURenderPass");
  }
  DrawAmbient(commands, pass, target, ambient);
  VideoPlacement placement;
  if (current_.has_value()) {
    const BoundFrame frame = *current_;
    placement =
        PlaceVideoInTarget(frame.size, target.size, request.sample_aspect_ratio,
                           request.bounds, request.fit);
    placement.visible = IntersectPixelRects(
        placement.visible, PixelRect{.x = 0,
                                     .y = 0,
                                     .width = target.size.width,
                                     .height = target.size.height});
    const std::optional<ConversionParams> params = ComputeConversionParams(
        frame.format, frame.color, frame.size.width, frame.size.height);
    const std::optional<ToneMapParams> tone_map =
        ToneMappingFor(target, frame, request.tone_mapping, compose_hdr10);
    const absl::StatusOr<SDL_GPUGraphicsPipeline*> pipeline =
        PipelineFor(compose_hdr10 ? kExtendedLinearFormat : target.format,
                    tone_map.has_value() ? FullscreenPass::kToneMap
                                         : FullscreenPass::kConversion);
    if (!pipeline.ok()) {
      SDL_EndGPURenderPass(pass);
      return pipeline.status();
    }
    if (params.has_value() && placement.visible.width > 0 &&
        placement.visible.height > 0) {
      DrawVideo(pass, commands, frame, *params, tone_map, *pipeline, placement);
    }
  }
  DrawGlass(commands, pass, target, glass);
  if (overlay_renderer_ != nullptr) {
    overlay_renderer_->Draw(commands, pass, overlay, target.size, target.output,
                            target.sdr_white_level);
  }
  SDL_EndGPURenderPass(pass);
  if (compose_hdr10) {
    if (absl::Status status = RecordHdr10Encode(commands, target);
        !status.ok()) {
      return status;
    }
  }
  return placement.visible;
}

absl::Status GpuPresenter::EnsureHdr10Scene(PixelSize size) {
  if (hdr10_scene_ != nullptr && hdr10_scene_size_ == size) {
    return absl::OkStatus();
  }
  absl::StatusOr<TexturePtr> scene =
      CreateRenderTarget(size, kExtendedLinearFormat, kHdr10SceneUsage);
  if (!scene.ok()) {
    return scene.status();
  }
  hdr10_scene_ = *std::move(scene);
  hdr10_scene_size_ = size;
  return absl::OkStatus();
}

absl::Status GpuPresenter::RecordHdr10Encode(SDL_GPUCommandBuffer* commands,
                                             const TargetSurface& target) {
  const absl::StatusOr<SDL_GPUGraphicsPipeline*> pipeline =
      PipelineFor(target.format, FullscreenPass::kHdr10Encode);
  if (!pipeline.ok()) {
    return pipeline.status();
  }
  SDL_GPUColorTargetInfo color_target{};
  color_target.texture = target.texture;
  color_target.load_op = SDL_GPU_LOADOP_DONT_CARE;
  color_target.store_op = SDL_GPU_STOREOP_STORE;
  SDL_GPURenderPass* pass =
      SDL_BeginGPURenderPass(commands, &color_target, 1, nullptr);
  if (pass == nullptr) {
    return SdlError("SDL_BeginGPURenderPass (HDR10 encode)");
  }
  SDL_BindGPUGraphicsPipeline(pass, *pipeline);
  const SDL_GPUTextureSamplerBinding scene{.texture = hdr10_scene_.get(),
                                           .sampler = chroma_sampler_.get()};
  SDL_BindGPUFragmentSamplers(pass, 0, &scene, 1);
  SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
  SDL_EndGPURenderPass(pass);
  return absl::OkStatus();
}

void GpuPresenter::CountDrop(const PresentRequest& request) {
  if (request.frame != nullptr) {
    ++stats_.dropped_frames;
  }
}

void GpuPresenter::RecordPresented(const PresentRequest& request,
                                   int64_t acquire_ticks, int64_t submit_ticks,
                                   const PixelRect& video_rect) {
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
  record.media_time =
      new_frame ? request.frame->presentation_time : MediaTime::Unknown();
  record.acquire_ticks_ns = acquire_ticks;
  record.submit_ticks_ns = submit_ticks;
  record.target_pixels = target_pixels_;
  record.video_rect = video_rect;
  observer_->OnPresented(record);
}

absl::Status GpuPresenter::Present(const PresentRequest& request) {
  sample_aspect_ratio_ = request.sample_aspect_ratio;
  bounds_ = request.bounds;
  fit_ = request.fit;
  if (request.frame != nullptr) {
    if (absl::Status status = BindNewFrame(*request.frame); !status.ok()) {
      CountDrop(request);
      return status;
    }
    if (request.frame->format == PixelFormat::kOpaque && current_.has_value()) {
      current_->hdr_static_metadata = request.hdr_static_metadata;
      current_->source = request.source;
    }
  }
  if (absl::Status status = ApplyOutputComposition(OutputFor(request));
      !status.ok()) {
    CountDrop(request);
    return status;
  }
  SDL_GPUCommandBuffer* commands =
      SDL_AcquireGPUCommandBuffer(context_->device);
  if (commands == nullptr) {
    CountDrop(request);
    return SdlError("SDL_AcquireGPUCommandBuffer");
  }
  const bool upload =
      request.frame != nullptr && request.frame->format != PixelFormat::kOpaque;
  if (upload) {
    if (absl::Status status = UploadPlanes(commands, *request.frame);
        !status.ok()) {
      SDL_CancelGPUCommandBuffer(commands);
      CountDrop(request);
      return status;
    }
    BoundFrame bound;
    bound.format = request.frame->format;
    bound.size = planes_.size;
    bound.color = request.frame->color;
    bound.hdr_static_metadata = request.hdr_static_metadata;
    bound.source = request.source;
    size_t index = 0;
    for (const PlaneResource& plane : planes_.planes) {
      bound.textures.at(index) = plane.texture.get();
      ++index;
    }
    current_ = std::move(bound);
  }
  const absl::StatusOr<TargetSurface> target = AcquireTarget(commands);
  if (!target.ok()) {
    SDL_CancelGPUCommandBuffer(commands);
    CountDrop(request);
    return target.status();
  }
  const int64_t acquire_ticks = NowTicks();
  if (target->texture == nullptr) {
    SDL_SubmitGPUCommandBuffer(commands);
    CountDrop(request);
    return absl::OkStatus();
  }
  target_pixels_ = target->size;
  published_target_.Store(target_pixels_);
  SDL_GPUTexture* const swapchain =
      options_.window != nullptr ? target->texture : nullptr;
  const absl::StatusOr<OverlayFrame> overlay =
      BuildOverlayFrame(commands, *target);
  if (!overlay.ok()) {
    SubmitFailedPresentation(commands, swapchain, request.fill.colour);
    CountDrop(request);
    return overlay.status();
  }
  const bool has_overlay = !overlay->batches.empty() || !overlay->glass.empty();
  const AmbientDraw ambient =
      PrepareAmbient(commands, *target, request, has_overlay);
  const bool linear_scene = target->output == HdrOutput::kHdr10 &&
                            (has_overlay || ambient.plan.Draws());
  const std::vector<GlassDraw> glass =
      PrepareGlass(commands, *target, request, *overlay, ambient, linear_scene);
  const absl::StatusOr<PixelRect> video_rect =
      RecordVideoPass(commands, *target, request, *overlay, ambient, glass);
  if (!video_rect.ok()) {
    SubmitFailedPresentation(commands, swapchain, request.fill.colour);
    CountDrop(request);
    return video_rect.status();
  }
  if (!SDL_SubmitGPUCommandBuffer(commands)) {
    CountDrop(request);
    return SdlError("SDL_SubmitGPUCommandBuffer");
  }
  RecordPresented(request, acquire_ticks, NowTicks(), *video_rect);
  return absl::OkStatus();
}

absl::Status GpuPresenter::WaitForSubmitted(SDL_GPUCommandBuffer* commands) {
  SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
  if (fence == nullptr) {
    return SdlError("SDL_SubmitGPUCommandBufferAndAcquireFence");
  }
  context_->counters.fences.fetch_add(1);
  const bool waited = SDL_WaitForGPUFences(context_->device, true, &fence, 1);
  SDL_ReleaseGPUFence(context_->device, fence);
  context_->counters.fences.fetch_sub(1);
  if (!waited) {
    return SdlError("SDL_WaitForGPUFences");
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<uint8_t>> GpuPresenter::DownloadTarget(
    size_t bytes_per_pixel) {
  if (options_.window != nullptr || offscreen_target_ == nullptr) {
    return absl::FailedPreconditionError("Readback needs an offscreen target");
  }
  return DownloadTexture(offscreen_target_.get(), target_pixels_,
                         bytes_per_pixel);
}

absl::StatusOr<std::vector<uint8_t>> GpuPresenter::DownloadTexture(
    SDL_GPUTexture* texture, PixelSize size, size_t bytes_per_pixel) {
  const size_t byte_count = static_cast<size_t>(size.width) *
                            static_cast<size_t>(size.height) * bytes_per_pixel;
  const absl::StatusOr<TransferBufferPtr> buffer =
      CreateTransferBuffer(SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, byte_count);
  if (!buffer.ok()) {
    return buffer.status();
  }
  SDL_GPUCommandBuffer* commands =
      SDL_AcquireGPUCommandBuffer(context_->device);
  if (commands == nullptr) {
    return SdlError("SDL_AcquireGPUCommandBuffer (readback)");
  }
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(commands);
  if (copy == nullptr) {
    SDL_CancelGPUCommandBuffer(commands);
    return SdlError("SDL_BeginGPUCopyPass (readback)");
  }
  const SDL_GPUTextureRegion source = WholeTexture(texture, size);
  const SDL_GPUTextureTransferInfo destination =
      WholeTransfer(buffer->get(), size);
  SDL_DownloadFromGPUTexture(copy, &source, &destination);
  SDL_EndGPUCopyPass(copy);
  if (absl::Status status = WaitForSubmitted(commands); !status.ok()) {
    return status;
  }
  const void* const mapped =
      SDL_MapGPUTransferBuffer(context_->device, buffer->get(), false);
  if (mapped == nullptr) {
    return SdlError("SDL_MapGPUTransferBuffer (download)");
  }
  const std::span<const uint8_t> pixels(static_cast<const uint8_t*>(mapped),
                                        byte_count);
  std::vector<uint8_t> bytes(pixels.begin(), pixels.end());
  SDL_UnmapGPUTransferBuffer(context_->device, buffer->get());
  return bytes;
}

absl::StatusOr<RgbaImage> GpuPresenter::ReadbackTarget() {
  if (offscreen_format_ == kExtendedLinearFormat) {
    absl::StatusOr<LinearRgbaImage> linear = ReadbackLinearTarget();
    if (!linear.ok()) {
      return linear.status();
    }
    RgbaImage image;
    image.size = linear->size;
    image.pixels.reserve(linear->pixels.size());
    for (const float value : linear->pixels) {
      image.pixels.push_back(LinearToEightBits(value));
    }
    return image;
  }
  absl::StatusOr<std::vector<uint8_t>> bytes =
      DownloadTarget(kRgbaBytesPerPixel);
  if (!bytes.ok()) {
    return bytes.status();
  }
  RgbaImage image;
  image.size = target_pixels_;
  if (offscreen_format_ == kHdr10Format) {
    UnpackTenBitPixels(*bytes, image.pixels);
  } else {
    image.pixels = *std::move(bytes);
  }
  return image;
}

absl::StatusOr<LinearRgbaImage> GpuPresenter::ReadbackLinearTarget() {
  if (offscreen_format_ != kExtendedLinearFormat) {
    return absl::FailedPreconditionError(
        "Linear readback needs an extended-linear target");
  }
  absl::StatusOr<std::vector<uint8_t>> bytes =
      DownloadTarget(kHalfFloatBytesPerPixel);
  if (!bytes.ok()) {
    return bytes.status();
  }
  LinearRgbaImage image;
  image.size = target_pixels_;
  image.pixels = UnpackHalfFloats(*bytes);
  return image;
}

absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>>
GpuPresenter::CreateTestSurface(const DecodedVideoFrame& frame) {
  const std::optional<PlaneLayout> layout =
      DescribePlanes(frame.format, frame.width, frame.height);
  if (!layout.has_value()) {
    return absl::InvalidArgumentError("Unsupported frame format or size");
  }
  if (!HasUsablePlanes(frame, *layout)) {
    return absl::InvalidArgumentError("Frame plane is missing or too narrow");
  }
  SDL_GPUCommandBuffer* commands =
      SDL_AcquireGPUCommandBuffer(context_->device);
  if (commands == nullptr) {
    return SdlError("SDL_AcquireGPUCommandBuffer (surface)");
  }
  std::vector<PlaneResource> planes;
  for (size_t index = 0; index < layout->plane_count; ++index) {
    PlaneResource resource;
    resource.spec = layout->planes.at(index);
    absl::StatusOr<TexturePtr> texture = CreatePlaneTexture(resource.spec);
    absl::StatusOr<TransferBufferPtr> upload = CreateTransferBuffer(
        SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, resource.spec.ByteSize());
    if (!texture.ok() || !upload.ok()) {
      SDL_CancelGPUCommandBuffer(commands);
      return texture.ok() ? upload.status() : texture.status();
    }
    resource.texture = *std::move(texture);
    resource.upload = *std::move(upload);
    void* mapped = SDL_MapGPUTransferBuffer(context_->device,
                                            resource.upload.get(), false);
    if (mapped == nullptr) {
      SDL_CancelGPUCommandBuffer(commands);
      return SdlError("SDL_MapGPUTransferBuffer (surface)");
    }
    CopyPlane(frame.planes.at(index), resource.spec,
              std::span<uint8_t>(static_cast<uint8_t*>(mapped),
                                 resource.spec.ByteSize()));
    SDL_UnmapGPUTransferBuffer(context_->device, resource.upload.get());
    planes.push_back(std::move(resource));
  }
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(commands);
  if (copy == nullptr) {
    SDL_CancelGPUCommandBuffer(commands);
    return SdlError("SDL_BeginGPUCopyPass (surface)");
  }
  for (const PlaneResource& plane : planes) {
    const PixelSize size{.width = plane.spec.width,
                         .height = plane.spec.height};
    const SDL_GPUTextureTransferInfo source =
        WholeTransfer(plane.upload.get(), size);
    const SDL_GPUTextureRegion destination =
        WholeTexture(plane.texture.get(), size);
    SDL_UploadToGPUTexture(copy, &source, &destination, false);
  }
  SDL_EndGPUCopyPass(copy);
  SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
  if (fence == nullptr) {
    return SdlError("SDL_SubmitGPUCommandBufferAndAcquireFence (surface)");
  }
  const bool waited = SDL_WaitForGPUFences(context_->device, true, &fence, 1);
  SDL_ReleaseGPUFence(context_->device, fence);
  if (!waited) {
    return SdlError("SDL_WaitForGPUFences (surface)");
  }
  SurfaceTextures textures{};
  size_t index = 0;
  for (PlaneResource& plane : planes) {
    textures.at(index) = plane.texture.release();
    ++index;
  }
  return std::make_shared<TexturePlanesSurface>(
      context_, frame.format,
      PixelSize{.width = frame.width, .height = frame.height}, textures);
}

}
