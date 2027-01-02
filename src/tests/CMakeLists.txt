set(CMAKE_AUTOMOC ON)

function(add_qt_test)
  set(options "")
  set(oneValueArgs TEST_NAME)
  set(multiValueArgs LINK_LIBRARIES INCLUDE_DIRS SOURCE_FILES)
  cmake_parse_arguments(arg "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

  set(_testname test_${arg_TEST_NAME})

  add_executable(${_testname} ${_testname}/${_testname}.cpp ${arg_SOURCE_FILES})

  target_compile_options(${_testname} PRIVATE ${MLT_COMPILE_OPTIONS})

  target_link_libraries(${_testname} PRIVATE
    Qt${QT_MAJOR_VERSION}::Core
    Qt${QT_MAJOR_VERSION}::Test
    mlt
    mlt++
    ${arg_LINK_LIBRARIES}
  )
  if(MSVC)
    target_link_libraries(${_testname} PRIVATE PThreads4W::PThreads4W)
  endif()

  target_include_directories(${_testname} PRIVATE ${arg_INCLUDE_DIRS})
  add_test(NAME "QtTest:${arg_TEST_NAME}" COMMAND ${_testname})

  if(NOT WIN32)
    set_tests_properties("QtTest:${arg_TEST_NAME}" PROPERTIES ENVIRONMENT "LANG=en_US")
  endif()

endfunction()

add_qt_test(TEST_NAME animation)
add_qt_test(TEST_NAME audio)
add_qt_test(TEST_NAME audioconvert)
add_qt_test(TEST_NAME cache)
add_qt_test(TEST_NAME consumer)
add_qt_test(TEST_NAME events)
add_qt_test(TEST_NAME filter)
set_property(
  TEST "QtTest:filter"
  APPEND PROPERTY ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)
add_qt_test(TEST_NAME frame)
if(UNIX AND NOT APPLE AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.22)
  set_property(
    TEST "QtTest:frame"
    APPEND PROPERTY ENVIRONMENT_MODIFICATION
      "LD_LIBRARY_PATH=path_list_prepend:${CMAKE_LIBRARY_OUTPUT_DIRECTORY}"
  )
endif()
add_qt_test(TEST_NAME image)
add_qt_test(TEST_NAME multitrack)
add_qt_test(TEST_NAME playlist)
add_qt_test(TEST_NAME producer)
set_property(
  TEST "QtTest:producer"
  APPEND PROPERTY ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)
add_qt_test(TEST_NAME profile)
add_qt_test(TEST_NAME properties)
add_qt_test(TEST_NAME repository)
add_qt_test(TEST_NAME service)
add_qt_test(TEST_NAME tractor)
if(MOD_XML)
  add_qt_test(TEST_NAME xml LINK_LIBRARIES PkgConfig::xml)
endif()
add_qt_test(
  TEST_NAME dissolve
  INCLUDE_DIRS "${CMAKE_SOURCE_DIR}/src/modules/avformat"
  SOURCE_FILES "${CMAKE_SOURCE_DIR}/src/modules/avformat/conceal.c"
)
add_qt_test(
  TEST_NAME subtitles
  INCLUDE_DIRS "${CMAKE_SOURCE_DIR}/src/modules/plus/subtitles"
  SOURCE_FILES "${CMAKE_SOURCE_DIR}/src/modules/plus/subtitles/subtitles.cpp"
)

if(MOD_AVFORMAT)
  add_qt_test(
    TEST_NAME mod_avformat
    LINK_LIBRARIES ${FFMPEG_LIBRARIES}
    INCLUDE_DIRS ${FFMPEG_INCLUDE_DIRS}
  )
endif()

if(MOD_SOX)
  add_qt_test(TEST_NAME sox)
  add_dependencies(test_sox mltsox mltcore)
  set_property(
    TEST "QtTest:sox"
    APPEND PROPERTY ENVIRONMENT
      "MLT_REPOSITORY=${MLT_MODULE_OUTPUT_DIRECTORY}"
      "MLT_DATA=${MLT_DATA_OUTPUT_DIRECTORY}"
  )
  if(UNIX AND NOT APPLE AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.22)
    set_property(
      TEST "QtTest:sox"
      APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "LD_LIBRARY_PATH=path_list_prepend:${CMAKE_LIBRARY_OUTPUT_DIRECTORY}"
    )
  endif()
endif()

if(MOD_VORBIS)
  add_qt_test(TEST_NAME vorbis)
endif()

if(MOD_PLUS)
  add_qt_test(TEST_NAME wsola)
endif()

if(MOD_QT6)
  add_qt_test(
    TEST_NAME mod_qt_gps
    SOURCE_FILES
      "${CMAKE_SOURCE_DIR}/src/modules/qt/gps_parser.h"
      "${CMAKE_SOURCE_DIR}/src/modules/qt/gps_parser.cpp"
  )
endif()


# Links the placebo module's shader_service_id.c. No libplacebo dependency.
add_executable(test_placebo_shader_id test_placebo_shader_id/test_placebo_shader_id.c
                                       ${CMAKE_SOURCE_DIR}/src/modules/placebo/shader_service_id.c)
target_include_directories(test_placebo_shader_id PRIVATE ${CMAKE_SOURCE_DIR}/src/modules/placebo)
target_compile_options(test_placebo_shader_id PRIVATE ${MLT_COMPILE_OPTIONS})
set_target_properties(test_placebo_shader_id PROPERTIES AUTOMOC OFF)
add_test(NAME placebo_shader_id COMMAND test_placebo_shader_id)

if(MOD_PLACEBO)
  add_qt_test(TEST_NAME placebo_blend)
  add_qt_test(TEST_NAME color_transform LINK_LIBRARIES Threads::Threads)
  if(TARGET mltplacebo)
    add_qt_test(TEST_NAME placebo)
    add_qt_test(
      TEST_NAME placebo_deinterlace
      LINK_LIBRARIES Threads::Threads
      SOURCE_FILES
        test_placebo_deinterlace/test_placebo_deinterlace.h
        test_placebo_deinterlace/test_filter.cpp
        test_placebo_deinterlace/test_link.cpp
    )
    add_qt_test(TEST_NAME placebo_luma_mix LINK_LIBRARIES Threads::Threads)
    add_qt_test(TEST_NAME placebo_movit_blur)
    add_qt_test(TEST_NAME placebo_crop)
    add_qt_test(TEST_NAME placebo_rect)
    add_qt_test(TEST_NAME placebo_lut3d)
    add_qt_test(TEST_NAME placebo_mask)
    foreach(_test placebo placebo_deinterlace placebo_luma_mix placebo_movit_blur placebo_crop placebo_rect placebo_lut3d placebo_mask)
      add_dependencies(test_${_test} mltplacebo mltcore)
    endforeach()
    if(TARGET placebo_movit_blur_hook)
      add_dependencies(test_placebo_movit_blur placebo_movit_blur_hook)
    endif()
    set_property(
      TEST "QtTest:placebo" "QtTest:placebo_deinterlace" "QtTest:placebo_luma_mix"
           "QtTest:placebo_movit_blur" "QtTest:placebo_crop" "QtTest:placebo_rect"
           "QtTest:placebo_lut3d" "QtTest:placebo_mask"
      APPEND PROPERTY ENVIRONMENT
        "MLT_REPOSITORY=${MLT_MODULE_OUTPUT_DIRECTORY}"
        "MLT_DATA=${MLT_DATA_OUTPUT_DIRECTORY}"
    )
    set_tests_properties("QtTest:placebo_movit_blur" PROPERTIES TIMEOUT 180)
    # Load the built libmlt rather than an installed one on the library path.
    if(UNIX AND NOT APPLE AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.22)
      set_property(
        TEST "QtTest:placebo" "QtTest:placebo_deinterlace" "QtTest:placebo_luma_mix"
              "QtTest:placebo_movit_blur" "QtTest:placebo_crop" "QtTest:placebo_rect"
              "QtTest:placebo_lut3d" "QtTest:placebo_mask"
        APPEND PROPERTY ENVIRONMENT_MODIFICATION
          "LD_LIBRARY_PATH=path_list_prepend:${CMAKE_LIBRARY_OUTPUT_DIRECTORY}"
      )
    endif()
  endif()
  set_property(
    TEST "QtTest:placebo_blend" "QtTest:color_transform"
    APPEND PROPERTY ENVIRONMENT
      "MLT_REPOSITORY=${MLT_MODULE_OUTPUT_DIRECTORY}"
      "MLT_DATA=${MLT_DATA_OUTPUT_DIRECTORY}"
  )
endif()

if(MOD_QT6 AND BUILD_TESTS_WITH_QT6)
  add_qt_test(TEST_NAME qtcrop)
  add_qt_test(TEST_NAME mod_qt_blend)
  add_qt_test(TEST_NAME mask_apply)
  add_dependencies(test_qtcrop mltqt6 mltcore)
  add_dependencies(test_mod_qt_blend mltqt6 mltcore)
  add_dependencies(test_mask_apply mltqt6 mltcore)
  set_property(
    TEST "QtTest:qtcrop" "QtTest:mod_qt_blend" "QtTest:mask_apply"
    APPEND PROPERTY ENVIRONMENT
      "MLT_REPOSITORY=${MLT_MODULE_OUTPUT_DIRECTORY}"
      "MLT_DATA=${MLT_DATA_OUTPUT_DIRECTORY}"
      "QT_QPA_PLATFORM=offscreen"
  )
  if(UNIX AND NOT APPLE AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.22)
    set_property(
      TEST "QtTest:qtcrop" "QtTest:mod_qt_blend" "QtTest:mask_apply"
      APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "LD_LIBRARY_PATH=path_list_prepend:${CMAKE_LIBRARY_OUTPUT_DIRECTORY}"
    )
  endif()
  add_qt_test(
    TEST_NAME richtextgradient
    LINK_LIBRARIES Qt6::Gui Qt6::Widgets Qt6::Xml
  )
  add_qt_test(
    TEST_NAME richtextshadow
    LINK_LIBRARIES Qt6::Gui Qt6::Widgets Qt6::Xml
  )
  set_property(
    TEST "QtTest:richtextgradient" "QtTest:richtextshadow"
    APPEND PROPERTY ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
  )
endif()

if(Kwalify_FOUND)
  file(GLOB YML_FILES "${CMAKE_SOURCE_DIR}/src/modules/*/*.yml")
  file(GLOB_RECURSE SHADER_YML_FILES "${CMAKE_SOURCE_DIR}/src/modules/placebo/shaders/*.yml")
  list(APPEND YML_FILES ${SHADER_YML_FILES})
  foreach(YML_FILE ${YML_FILES})
    get_filename_component(FILE_NAME ${YML_FILE} NAME)
    file(RELATIVE_PATH KWALIFY_TEST_NAME "${CMAKE_SOURCE_DIR}/src/modules" ${YML_FILE})
    if(NOT FILE_NAME MATCHES "resolution_scale.yml")
      add_test(NAME "kwalify:${KWALIFY_TEST_NAME}" COMMAND ${Kwalify_EXECUTABLE} -f "${CMAKE_SOURCE_DIR}/src/framework/metaschema.yaml" ${YML_FILE})
    endif()
  endforeach()

  add_test(
    NAME "kwalify:runtime:filters"
    COMMAND
      ${CMAKE_COMMAND}
      -DMLT_EXECUTABLE=$<TARGET_FILE:melt>
      -DKWALIFY_EXECUTABLE=${Kwalify_EXECUTABLE}
      -DMETASCHEMA_FILE=${CMAKE_SOURCE_DIR}/src/framework/metaschema.yaml
      -DLIST_QUERY=filters
      -DQUERY_PREFIX=filter=
      -P ${CMAKE_CURRENT_SOURCE_DIR}/kwalify_runtime_query.cmake
  )
  set_tests_properties("kwalify:runtime:filters" PROPERTIES TIMEOUT 300)

  add_test(
    NAME "kwalify:runtime:transitions"
    COMMAND
      ${CMAKE_COMMAND}
      -DMLT_EXECUTABLE=$<TARGET_FILE:melt>
      -DKWALIFY_EXECUTABLE=${Kwalify_EXECUTABLE}
      -DMETASCHEMA_FILE=${CMAKE_SOURCE_DIR}/src/framework/metaschema.yaml
      -DLIST_QUERY=transitions
      -DQUERY_PREFIX=transition=
      -P ${CMAKE_CURRENT_SOURCE_DIR}/kwalify_runtime_query.cmake
  )
  set_tests_properties("kwalify:runtime:transitions" PROPERTIES TIMEOUT 300)

  add_test(
    NAME "kwalify:runtime:producers"
    COMMAND
      ${CMAKE_COMMAND}
      -DMLT_EXECUTABLE=$<TARGET_FILE:melt>
      -DKWALIFY_EXECUTABLE=${Kwalify_EXECUTABLE}
      -DMETASCHEMA_FILE=${CMAKE_SOURCE_DIR}/src/framework/metaschema.yaml
      -DLIST_QUERY=producers
      -DQUERY_PREFIX=producer=
      -P ${CMAKE_CURRENT_SOURCE_DIR}/kwalify_runtime_query.cmake
  )
  set_tests_properties("kwalify:runtime:producers" PROPERTIES TIMEOUT 300)

  add_test(
    NAME "kwalify:runtime:links"
    COMMAND
      ${CMAKE_COMMAND}
      -DMLT_EXECUTABLE=$<TARGET_FILE:melt>
      -DKWALIFY_EXECUTABLE=${Kwalify_EXECUTABLE}
      -DMETASCHEMA_FILE=${CMAKE_SOURCE_DIR}/src/framework/metaschema.yaml
      -DLIST_QUERY=links
      -DQUERY_PREFIX=link=
      -P ${CMAKE_CURRENT_SOURCE_DIR}/kwalify_runtime_query.cmake
  )
  set_tests_properties("kwalify:runtime:links" PROPERTIES TIMEOUT 300)

  add_test(
    NAME "kwalify:runtime:consumers"
    COMMAND
      ${CMAKE_COMMAND}
      -DMLT_EXECUTABLE=$<TARGET_FILE:melt>
      -DKWALIFY_EXECUTABLE=${Kwalify_EXECUTABLE}
      -DMETASCHEMA_FILE=${CMAKE_SOURCE_DIR}/src/framework/metaschema.yaml
      -DLIST_QUERY=consumers
      -DQUERY_PREFIX=consumer=
      -P ${CMAKE_CURRENT_SOURCE_DIR}/kwalify_runtime_query.cmake
  )
  set_tests_properties("kwalify:runtime:consumers" PROPERTIES TIMEOUT 300)
endif()
