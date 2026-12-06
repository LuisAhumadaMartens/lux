add_library(umbra_demux STATIC
  byte_queue.cc
  caption_extractor.cc
  ebml.cc
  fallback_policy.cc
  mkv_block.cc
  mkv_demuxer.cc
  mkv_elements.cc
  mkv_emit.cc
  mkv_seek_map.cc
  mkv_tracks.cc
  mp4_box.cc
  mp4_demuxer.cc
  mp4_fragment.cc
  mp4_movie.cc
  mp4_samples.cc
  mp4_sample_entry.cc
  mp4_seek_map.cc
  ts_demuxer.cc
  ts_framing.cc
  ts_packet.cc
  ts_seek_map.cc
  packed_audio_demuxer.cc
  progressive_demuxer_registry.cc)
add_library(umbra::demux ALIAS umbra_demux)
set_target_properties(umbra_demux PROPERTIES EXPORT_NAME "umbra::demux")
target_include_directories(umbra_demux PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/internal_include>")
target_link_libraries(umbra_demux
  PUBLIC
    umbra::base
    umbra::codec
    "$<BUILD_INTERFACE:umbra::settings>"
    penumbra::interface
    umbra::source
    "$<BUILD_INTERFACE:absl::status>"
    "$<BUILD_INTERFACE:absl::statusor>"
  PRIVATE "$<BUILD_INTERFACE:umbra::observability>" absl::strings)
lux_target_options(umbra_demux)
target_compile_options(umbra_demux PRIVATE -fno-exceptions)
if(LUX_FUZZING)
  target_compile_options(umbra_demux PRIVATE
    -fprofile-instr-generate -fcoverage-mapping)
endif()
install(TARGETS umbra_demux EXPORT LuxTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
