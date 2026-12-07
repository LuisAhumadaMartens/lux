#include "penumbra/desktop/video/gpu_overlay_renderer.h"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_gpu.h>
#include <SDL3/SDL_rect.h>
#include <SDL3/SDL_stdinc.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/shader_blobs.h"
#include "penumbra/desktop/video/video_geometry.h"

namespace penumbra::desktop {
namespace {

constexpr std::size_t kMinimumVertexBytes = 65536;
constexpr std::size_t kTransferAlignment = 16;
constexpr SDL_GPUTextureFormat kAtlasFormat = SDL_GPU_TEXTUREFORMAT_R8_UNORM;
constexpr Uint32 kFragmentSamplerCount = 2;
constexpr std::size_t kGlyphSlot = 0;
constexpr std::size_t kIconSlot = 1;
constexpr std::size_t kVertexFloats = 19;
constexpr std::size_t kVertexAttributeCount = 5;

static_assert(sizeof(OverlayVertex) == kVertexFloats * sizeof(float));

absl::Status SdlError(absl::string_view what) {
  return absl::UnavailableError(absl::StrCat(what, ": ", SDL_GetError()));
}

std::size_t SlotOf(OverlayAtlas atlas) {
  return atlas == OverlayAtlas::kGlyphs ? kGlyphSlot : kIconSlot;
}

std::size_t AlignUp(std::size_t value) {
  return (value + kTransferAlignment - 1) / kTransferAlignment *
         kTransferAlignment;
}

bool CoversWholeAtlas(const OverlayAtlasUpdate& update) {
  return update.region.x == 0 && update.region.y == 0 &&
         update.region.width == update.atlas_size.width &&
         update.region.height == update.atlas_size.height;
}

}

GpuOverlayRenderer::GpuOverlayRenderer(std::shared_ptr<GpuContext> context)
    : context_(std::move(context)) {}

GpuOverlayRenderer::~GpuOverlayRenderer() {
  if (context_ != nullptr && context_->device != nullptr) {
    SDL_WaitForGPUIdle(context_->device);
  }
  current_pipeline_ = nullptr;
  pipelines_.clear();
}

GpuOverlayRenderer::AtlasTexture& GpuOverlayRenderer::AtlasFor(
    OverlayAtlas atlas) {
  return atlases_.at(SlotOf(atlas));
}

absl::Status GpuOverlayRenderer::EnsureShadersAndSampler() {
  if (vertex_shader_ != nullptr) {
    return absl::OkStatus();
  }
  const SDL_GPUShaderFormat supported =
      SDL_GetGPUShaderFormats(context_->device);
  const auto make = [this, supported](
                        const ShaderBinaries& binaries,
                        SDL_GPUShaderStage stage, Uint32 samplers,
                        Uint32 uniform_buffers) -> absl::StatusOr<ShaderPtr> {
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
      return SdlError("SDL_CreateGPUShader (overlay)");
    }
    context_->counters.shaders.fetch_add(1);
    return ShaderPtr(
        shader,
        GpuObjectDeleter<SDL_GPUShader, SDL_ReleaseGPUShader>{
            .context = context_, .counter = &GpuResourceCounters::shaders});
  };
  absl::StatusOr<ShaderPtr> vertex =
      make(UiVertexShader(), SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
  if (!vertex.ok()) {
    return vertex.status();
  }
  absl::StatusOr<ShaderPtr> fragment =
      make(UiFragmentShader(), SDL_GPU_SHADERSTAGE_FRAGMENT,
           kFragmentSamplerCount, 0);
  if (!fragment.ok()) {
    return fragment.status();
  }
  SDL_GPUSamplerCreateInfo info{};
  info.min_filter = SDL_GPU_FILTER_LINEAR;
  info.mag_filter = SDL_GPU_FILTER_LINEAR;
  info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
  info.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
  info.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
  info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
  SDL_GPUSampler* sampler = SDL_CreateGPUSampler(context_->device, &info);
  if (sampler == nullptr) {
    return SdlError("SDL_CreateGPUSampler (overlay)");
  }
  context_->counters.samplers.fetch_add(1);
  sampler_ = SamplerPtr(
      sampler,
      GpuObjectDeleter<SDL_GPUSampler, SDL_ReleaseGPUSampler>{
          .context = context_, .counter = &GpuResourceCounters::samplers});
  vertex_shader_ = *std::move(vertex);
  fragment_shader_ = *std::move(fragment);
  return absl::OkStatus();
}

absl::StatusOr<SDL_GPUGraphicsPipeline*> GpuOverlayRenderer::PipelineFor(
    SDL_GPUTextureFormat format) {
  const auto found = pipelines_.find(format);
  if (found != pipelines_.end()) {
    return found->second.get();
  }
  constexpr Uint32 kFloatSize = sizeof(float);
  SDL_GPUVertexBufferDescription buffer{};
  buffer.slot = 0;
  buffer.pitch = sizeof(OverlayVertex);
  buffer.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
  std::array<SDL_GPUVertexAttribute, kVertexAttributeCount> attributes{};
  constexpr std::array<SDL_GPUVertexElementFormat, kVertexAttributeCount>
      kFormats = {SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
                  SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
                  SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
                  SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
                  SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3};
  constexpr std::array<Uint32, kVertexAttributeCount> kOffsets = {0, 4, 8, 12,
                                                                  16};
  for (std::size_t index = 0; index < attributes.size(); ++index) {
    attributes.at(index).location = static_cast<Uint32>(index);
    attributes.at(index).buffer_slot = 0;
    attributes.at(index).format = kFormats.at(index);
    attributes.at(index).offset = kOffsets.at(index) * kFloatSize;
  }
  SDL_GPUColorTargetDescription target{};
  target.format = format;
  target.blend_state.enable_blend = true;
  target.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
  target.blend_state.dst_color_blendfactor =
      SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
  target.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
  target.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
  target.blend_state.dst_alpha_blendfactor =
      SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
  target.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
  SDL_GPUGraphicsPipelineCreateInfo info{};
  info.vertex_shader = vertex_shader_.get();
  info.fragment_shader = fragment_shader_.get();
  info.vertex_input_state.vertex_buffer_descriptions = &buffer;
  info.vertex_input_state.num_vertex_buffers = 1;
  info.vertex_input_state.vertex_attributes = attributes.data();
  info.vertex_input_state.num_vertex_attributes =
      static_cast<Uint32>(attributes.size());
  info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
  info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
  info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
  info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
  info.target_info.color_target_descriptions = &target;
  info.target_info.num_color_targets = 1;
  SDL_GPUGraphicsPipeline* pipeline =
      SDL_CreateGPUGraphicsPipeline(context_->device, &info);
  if (pipeline == nullptr) {
    return SdlError("SDL_CreateGPUGraphicsPipeline (overlay)");
  }
  context_->counters.pipelines.fetch_add(1);
  const auto inserted = pipelines_.emplace(
      format,
      PipelinePtr(pipeline, GpuObjectDeleter<SDL_GPUGraphicsPipeline,
                                             SDL_ReleaseGPUGraphicsPipeline>{
                                .context = context_,
                                .counter = &GpuResourceCounters::pipelines}));
  return inserted.first->second.get();
}

absl::StatusOr<GpuOverlayRenderer::TexturePtr>
GpuOverlayRenderer::CreateAtlasTexture(PixelSize size) {
  SDL_GPUTextureCreateInfo info{};
  info.type = SDL_GPU_TEXTURETYPE_2D;
  info.format = kAtlasFormat;
  info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
  info.width = static_cast<Uint32>(size.width);
  info.height = static_cast<Uint32>(size.height);
  info.layer_count_or_depth = 1;
  info.num_levels = 1;
  info.sample_count = SDL_GPU_SAMPLECOUNT_1;
  SDL_GPUTexture* texture = SDL_CreateGPUTexture(context_->device, &info);
  if (texture == nullptr) {
    return SdlError("SDL_CreateGPUTexture (overlay atlas)");
  }
  context_->counters.textures.fetch_add(1);
  return TexturePtr(
      texture,
      GpuObjectDeleter<SDL_GPUTexture, SDL_ReleaseGPUTexture>{
          .context = context_, .counter = &GpuResourceCounters::textures});
}

absl::StatusOr<GpuOverlayRenderer::TransferPtr>
GpuOverlayRenderer::CreateTransfer(std::size_t size) {
  SDL_GPUTransferBufferCreateInfo info{};
  info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
  info.size = static_cast<Uint32>(size);
  SDL_GPUTransferBuffer* buffer =
      SDL_CreateGPUTransferBuffer(context_->device, &info);
  if (buffer == nullptr) {
    return SdlError("SDL_CreateGPUTransferBuffer (overlay)");
  }
  context_->counters.transfer_buffers.fetch_add(1);
  return TransferPtr(
      buffer,
      GpuObjectDeleter<SDL_GPUTransferBuffer, SDL_ReleaseGPUTransferBuffer>{
          .context = context_,
          .counter = &GpuResourceCounters::transfer_buffers});
}

absl::Status GpuOverlayRenderer::EnsureTransfer(TransferPtr& transfer,
                                                std::size_t& capacity,
                                                std::size_t bytes) {
  if (bytes <= capacity) {
    return absl::OkStatus();
  }
  const std::size_t wanted = std::max({bytes, capacity * 2});
  absl::StatusOr<TransferPtr> created = CreateTransfer(wanted);
  if (!created.ok()) {
    return created.status();
  }
  SDL_WaitForGPUIdle(context_->device);
  transfer = *std::move(created);
  capacity = wanted;
  return absl::OkStatus();
}

absl::Status GpuOverlayRenderer::EnsureVertexBuffer(std::size_t bytes) {
  if (bytes <= vertex_buffer_capacity_) {
    return absl::OkStatus();
  }
  const std::size_t capacity =
      std::max({bytes, vertex_buffer_capacity_ * 2, kMinimumVertexBytes});
  SDL_GPUBufferCreateInfo info{};
  info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
  info.size = static_cast<Uint32>(capacity);
  SDL_GPUBuffer* buffer = SDL_CreateGPUBuffer(context_->device, &info);
  if (buffer == nullptr) {
    return SdlError("SDL_CreateGPUBuffer (overlay)");
  }
  context_->counters.buffers.fetch_add(1);
  BufferPtr owned(buffer, GpuObjectDeleter<SDL_GPUBuffer, SDL_ReleaseGPUBuffer>{
                              .context = context_,
                              .counter = &GpuResourceCounters::buffers});
  SDL_WaitForGPUIdle(context_->device);
  vertex_buffer_ = std::move(owned);
  vertex_buffer_capacity_ = capacity;
  return absl::OkStatus();
}

absl::Status GpuOverlayRenderer::EnsureAtlasTextures(
    const OverlayFrame& frame) {
  for (const OverlayAtlasUpdate& update : frame.atlas_updates) {
    AtlasTexture& atlas = AtlasFor(update.atlas);
    if (atlas.texture != nullptr && atlas.size == update.atlas_size) {
      continue;
    }
    if (!CoversWholeAtlas(update)) {
      return absl::FailedPreconditionError(
          "An overlay atlas needs a whole-atlas update before a partial one");
    }
    absl::StatusOr<TexturePtr> texture = CreateAtlasTexture(update.atlas_size);
    if (!texture.ok()) {
      return texture.status();
    }
    atlas.texture = *std::move(texture);
    atlas.size = update.atlas_size;
  }
  return absl::OkStatus();
}

absl::Status GpuOverlayRenderer::StageAtlasUpdates(const OverlayFrame& frame) {
  update_offsets_.clear();
  std::size_t total = 0;
  for (const OverlayAtlasUpdate& update : frame.atlas_updates) {
    update_offsets_.push_back(total);
    total += AlignUp(update.coverage.size());
  }
  if (total == 0) {
    return absl::OkStatus();
  }
  if (absl::Status status =
          EnsureTransfer(atlas_transfer_, atlas_transfer_capacity_, total);
      !status.ok()) {
    return status;
  }
  void* mapped =
      SDL_MapGPUTransferBuffer(context_->device, atlas_transfer_.get(), true);
  if (mapped == nullptr) {
    return SdlError("SDL_MapGPUTransferBuffer (overlay atlas)");
  }
  const std::span<std::uint8_t> bytes(static_cast<std::uint8_t*>(mapped),
                                      atlas_transfer_capacity_);
  std::size_t index = 0;
  for (const OverlayAtlasUpdate& update : frame.atlas_updates) {
    std::ranges::copy(update.coverage,
                      bytes.subspan(update_offsets_.at(index)).begin());
    ++index;
  }
  SDL_UnmapGPUTransferBuffer(context_->device, atlas_transfer_.get());
  return absl::OkStatus();
}

absl::Status GpuOverlayRenderer::StageVertices(const OverlayFrame& frame) {
  if (frame.vertices.empty()) {
    return absl::OkStatus();
  }
  const std::size_t bytes = frame.vertices.size_bytes();
  if (absl::Status status = EnsureVertexBuffer(bytes); !status.ok()) {
    return status;
  }
  if (absl::Status status =
          EnsureTransfer(vertex_transfer_, vertex_transfer_capacity_, bytes);
      !status.ok()) {
    return status;
  }
  void* mapped =
      SDL_MapGPUTransferBuffer(context_->device, vertex_transfer_.get(), true);
  if (mapped == nullptr) {
    return SdlError("SDL_MapGPUTransferBuffer (overlay vertices)");
  }
  const std::span<OverlayVertex> destination(
      static_cast<OverlayVertex*>(mapped), frame.vertices.size());
  std::ranges::copy(frame.vertices, destination.begin());
  SDL_UnmapGPUTransferBuffer(context_->device, vertex_transfer_.get());
  return absl::OkStatus();
}

void GpuOverlayRenderer::RecordCopies(SDL_GPUCopyPass* copy,
                                      const OverlayFrame& frame) {
  std::size_t index = 0;
  for (const OverlayAtlasUpdate& update : frame.atlas_updates) {
    SDL_GPUTextureTransferInfo source{};
    source.transfer_buffer = atlas_transfer_.get();
    source.offset = static_cast<Uint32>(update_offsets_.at(index));
    source.pixels_per_row = static_cast<Uint32>(update.region.width);
    source.rows_per_layer = static_cast<Uint32>(update.region.height);
    SDL_GPUTextureRegion destination{};
    destination.texture = AtlasFor(update.atlas).texture.get();
    destination.x = static_cast<Uint32>(update.region.x);
    destination.y = static_cast<Uint32>(update.region.y);
    destination.w = static_cast<Uint32>(update.region.width);
    destination.h = static_cast<Uint32>(update.region.height);
    destination.d = 1;
    SDL_UploadToGPUTexture(copy, &source, &destination,
                           CoversWholeAtlas(update));
    ++index;
  }
  if (!frame.vertices.empty()) {
    SDL_GPUTransferBufferLocation source{};
    source.transfer_buffer = vertex_transfer_.get();
    SDL_GPUBufferRegion destination{};
    destination.buffer = vertex_buffer_.get();
    destination.size = static_cast<Uint32>(frame.vertices.size_bytes());
    SDL_UploadToGPUBuffer(copy, &source, &destination, true);
  }
}

absl::Status GpuOverlayRenderer::Prepare(SDL_GPUCommandBuffer* commands,
                                         const OverlayFrame& frame,
                                         SDL_GPUTextureFormat target_format) {
  current_pipeline_ = nullptr;
  if (frame.vertices.empty() && frame.atlas_updates.empty()) {
    return absl::OkStatus();
  }
  if (absl::Status status = EnsureShadersAndSampler(); !status.ok()) {
    return status;
  }
  if (absl::Status status = EnsureAtlasTextures(frame); !status.ok()) {
    return status;
  }
  if (!frame.batches.empty()) {
    if (atlases_.at(kGlyphSlot).texture == nullptr ||
        atlases_.at(kIconSlot).texture == nullptr) {
      return absl::FailedPreconditionError(
          "The overlay never supplied both atlases it draws from");
    }
    const absl::StatusOr<SDL_GPUGraphicsPipeline*> pipeline =
        PipelineFor(target_format);
    if (!pipeline.ok()) {
      return pipeline.status();
    }
    current_pipeline_ = *pipeline;
  }
  if (absl::Status status = StageAtlasUpdates(frame); !status.ok()) {
    current_pipeline_ = nullptr;
    return status;
  }
  if (absl::Status status = StageVertices(frame); !status.ok()) {
    current_pipeline_ = nullptr;
    return status;
  }
  if (frame.atlas_updates.empty() && frame.vertices.empty()) {
    return absl::OkStatus();
  }
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(commands);
  if (copy == nullptr) {
    current_pipeline_ = nullptr;
    return SdlError("SDL_BeginGPUCopyPass (overlay)");
  }
  RecordCopies(copy, frame);
  SDL_EndGPUCopyPass(copy);
  return absl::OkStatus();
}

void GpuOverlayRenderer::Draw(SDL_GPUCommandBuffer* commands,
                              SDL_GPURenderPass* pass,
                              const OverlayFrame& frame, PixelSize target) {
  if (current_pipeline_ == nullptr || frame.batches.empty()) {
    return;
  }
  SDL_BindGPUGraphicsPipeline(pass, current_pipeline_);
  SDL_GPUViewport viewport{};
  viewport.w = static_cast<float>(target.width);
  viewport.h = static_cast<float>(target.height);
  viewport.max_depth = 1.0F;
  SDL_SetGPUViewport(pass, &viewport);
  SDL_GPUBufferBinding vertex_binding{};
  vertex_binding.buffer = vertex_buffer_.get();
  SDL_BindGPUVertexBuffers(pass, 0, &vertex_binding, 1);
  std::array<SDL_GPUTextureSamplerBinding, kFragmentSamplerCount> samplers{};
  samplers.at(0).texture = atlases_.at(kGlyphSlot).texture.get();
  samplers.at(0).sampler = sampler_.get();
  samplers.at(1).texture = atlases_.at(kIconSlot).texture.get();
  samplers.at(1).sampler = sampler_.get();
  SDL_BindGPUFragmentSamplers(pass, 0, samplers.data(), kFragmentSamplerCount);
  const std::array<float, 4> uniform = {viewport.w, viewport.h, 0.0F, 0.0F};
  SDL_PushGPUVertexUniformData(commands, 0, uniform.data(), sizeof(uniform));
  for (const OverlayBatch& batch : frame.batches) {
    const SDL_Rect scissor{.x = batch.scissor.x,
                           .y = batch.scissor.y,
                           .w = batch.scissor.width,
                           .h = batch.scissor.height};
    SDL_SetGPUScissor(pass, &scissor);
    SDL_DrawGPUPrimitives(pass, batch.vertex_count, 1, batch.first_vertex, 0);
  }
}

}
