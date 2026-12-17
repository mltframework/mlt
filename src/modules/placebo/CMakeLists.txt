find_package(PkgConfig REQUIRED)
pkg_check_modules(libplacebo IMPORTED_TARGET libplacebo>=5.229)
if(NOT libplacebo_FOUND)
  return()
endif()

add_library(mltplacebo MODULE
  color_space.c color_space.h
  convert.c convert.h
  deinterlace.c
  deinterlace.h
  factory.c
  filter_placebo_blend_mode.c
  filter_placebo_color_transform.c
  filter_placebo_crop.c
  filter_placebo_deinterlace.c
  filter_placebo_inverse_tonemap.c
  filter_placebo_lut3d.c
  filter_placebo_matte.c
  filter_placebo_rect.c
  filter_placebo_render.c
  filter_placebo_scale.c
  filter_placebo_shader.c
  filter_placebo_source_matte.c
  link_placebo_deinterlace.c
  transition_placebo_blend.c
  transition_placebo_luma_mix.c
  transition_common.c transition_common.h
  gpu_context.c gpu_context.h
  gpu_frame.c gpu_frame.h
  rect_geom.c rect_geom.h
  render_cache.c render_cache.h
  render_params.c render_params.h
  shader_service_id.c shader_service_id.h
  tex_pool.c tex_pool.h
  vulkan_frame.c vulkan_frame.h
  vulkan_device.c vulkan_device.h
  vulkan_publish.c vulkan_publish.h
  display_export.c display_export.h
  display_export_vk.c display_export_vk.h
  display_metal.c display_metal.h
)

file(GLOB YML "*.yml")
add_custom_target(Other_placebo_Files SOURCES
  ${YML}
)

include(GenerateExportHeader)
generate_export_header(mltplacebo)
target_compile_options(mltplacebo PRIVATE ${MLT_COMPILE_OPTIONS})
target_include_directories(mltplacebo PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(mltplacebo PRIVATE mlt Threads::Threads PkgConfig::libplacebo)

# Only link D3D11 if libplacebo was built with D3D11 support
include(CheckCSourceCompiles)
set(CMAKE_REQUIRED_INCLUDES ${libplacebo_INCLUDE_DIRS})
check_c_source_compiles("
  #include <libplacebo/config.h>
  #if !defined(PL_HAVE_D3D11) || !PL_HAVE_D3D11
  #error no d3d11
  #endif
  int main(void) { return 0; }
" PLACEBO_HAS_D3D11)
if(PLACEBO_HAS_D3D11)
  target_link_libraries(mltplacebo PRIVATE d3d11 dxgi)
endif()
if(WIN32)
  target_link_libraries(mltplacebo PRIVATE shell32 ole32)
endif()

if(MSVC)
  target_link_libraries(mltplacebo PRIVATE PThreads4W::PThreads4W)
endif()

if(SDL2_FOUND)
  target_sources(mltplacebo PRIVATE consumer_placebo_sdl.c sdl_display.c sdl_display.h)
  target_compile_definitions(mltplacebo PRIVATE PLACEBO_SDL)
  target_link_libraries(mltplacebo PRIVATE SDL2::SDL2)
endif()

set_target_properties(mltplacebo PROPERTIES
  LIBRARY_OUTPUT_DIRECTORY "${MLT_MODULE_OUTPUT_DIRECTORY}")

install(TARGETS mltplacebo LIBRARY DESTINATION ${MLT_INSTALL_MODULE_DIR})

set(PLACEBO_YML
  filter_placebo_blend_mode.yml
  filter_placebo_color_transform.yml
  filter_placebo_crop.yml
  filter_placebo_deinterlace.yml
  filter_placebo_inverse_tonemap.yml
  filter_placebo_lut3d.yml
  filter_placebo_matte.yml
  filter_placebo_rect.yml
  filter_placebo_render.yml
  filter_placebo_scale.yml
  filter_placebo_shader.yml
  filter_placebo_source_matte.yml
  resolution_scale.yml
  link_placebo_deinterlace.yml
  transition_placebo_blend.yml
  transition_placebo_luma_mix.yml
)
if(SDL2_FOUND)
  list(APPEND PLACEBO_YML consumer_placebo_sdl.yml)
endif()
# blur.hook is generated so its prefilter pass and kernel each have one source.
# The script writes the hook beside the other shader data (the build tree
# symlinks this directory). The hook is not a custom-command OUTPUT, so
# cleaning the build tree does not delete it, and mltplacebo does not relink.
add_custom_target(placebo_movit_blur_hook ALL
  COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/shaders/movit/gen_blur_hook.cmake
  COMMENT "Generating placebo movit blur hook"
  VERBATIM)
# diffusion.hook repeats the same prefilter. A second ALL target runs the
# script again and does not relink mltplacebo.
add_custom_target(placebo_movit_diffusion_hook ALL
  COMMAND ${CMAKE_COMMAND} -DHOOK_KIND=diffusion -P ${CMAKE_CURRENT_SOURCE_DIR}/shaders/movit/gen_blur_hook.cmake
  COMMENT "Generating placebo movit diffusion hook"
  VERBATIM)
# glow.hook repeats the same prefilter. Another ALL target runs the script
# again and does not relink mltplacebo.
add_custom_target(placebo_movit_glow_hook ALL
  COMMAND ${CMAKE_COMMAND} -DHOOK_KIND=glow -P ${CMAKE_CURRENT_SOURCE_DIR}/shaders/movit/gen_blur_hook.cmake
  COMMENT "Generating placebo movit glow hook"
  VERBATIM)

install(FILES ${PLACEBO_YML} DESTINATION ${MLT_INSTALL_DATA_DIR}/placebo)
install(DIRECTORY shaders/ DESTINATION ${MLT_INSTALL_DATA_DIR}/placebo/shaders
        PATTERN "*.cmake" EXCLUDE)
