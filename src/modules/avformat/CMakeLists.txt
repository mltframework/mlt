add_library(mltavformat MODULE
  common.c common.h
  factory.c
  filter_avcolour_space.c
  filter_avdeinterlace.c
  filter_swscale.c
  filter_sws_colortransform.c
  # avformat
  producer_avformat.c
  conceal.c
  conceal.h
  vulkan_avfilter.c
  vulkan_image.c
  vulkan_image.h
  vulkan_video.h
  consumer_avformat.c
  # avfilter
  filter_avfilter.c
  link_avdeinterlace.c
  link_avfilter.c
  # swresample
  common_swr.c
  common_swr.h
  filter_swresample.c
  link_swresample.c
)

file(GLOB YML "*.yml")
add_custom_target(Other_avformat_Files SOURCES
  ${YML}
  allowlist.txt
  blacklist.txt
  yuv_only.txt
)

include(GenerateExportHeader)
generate_export_header(mltavformat)
target_compile_options(mltavformat PRIVATE ${MLT_COMPILE_OPTIONS})

target_include_directories(mltavformat SYSTEM PRIVATE ${FFMPEG_INCLUDE_DIRS})
find_path(MLT_VULKAN_INCLUDE_DIR NAMES vulkan/vulkan.h)
if(MLT_VULKAN_INCLUDE_DIR)
  target_include_directories(mltavformat SYSTEM PRIVATE ${MLT_VULKAN_INCLUDE_DIR})
endif()
target_include_directories(mltavformat PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(mltavformat PRIVATE
  mlt
  Threads::Threads
  ${FFMPEG_LIBRARIES}
)

if(APPLE)
  enable_language(OBJC)
  target_sources(mltavformat PRIVATE videotoolbox_vulkan.m)
  target_link_libraries(mltavformat PRIVATE
    "-framework CoreFoundation"
    "-framework CoreVideo"
    "-framework Metal"
    "-framework Foundation")
endif()

if(MSVC)
  target_link_libraries(mltavformat PRIVATE PThreads4W::PThreads4W msvccompat)
else()
   target_link_libraries(mltavformat PRIVATE m)
endif()

if(WIN32)
  target_compile_definitions(mltavformat PRIVATE AVDATADIR="share/ffmpeg/")
endif()

if(USE_AVDEVICE AND AVDEVICE_FOUND)
  target_compile_definitions(mltavformat PRIVATE USE_AVDEVICE)
endif()

if(CPU_MMX)
  target_compile_definitions(mltavformat PRIVATE USE_MMX)
endif()

set_target_properties(mltavformat PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${MLT_MODULE_OUTPUT_DIRECTORY}")

install(TARGETS mltavformat LIBRARY DESTINATION ${MLT_INSTALL_MODULE_DIR})

install(FILES
  consumer_avformat.yml
  filter_avcolour_space.yml
  filter_avdeinterlace.yml
  filter_swresample.yml
  filter_swscale.yml
  filter_sws_colortransform.yml
  link_avdeinterlace.yml
  link_swresample.yml
  producer_avformat.yml
  producer_avformat-novalidate.yml
  filter_info.yml
  resolution_scale.yml
  allowlist.txt
  blacklist.txt
  yuv_only.txt
  DESTINATION ${MLT_INSTALL_DATA_DIR}/avformat
)
