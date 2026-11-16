cmake_minimum_required(VERSION 3.21)
project(GrainTextureGenerator VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

if(APPLE)
  list(APPEND CMAKE_PREFIX_PATH /opt/homebrew /usr/local)
endif()

find_package(TIFF REQUIRED)
find_package(PNG REQUIRED)
find_package(JPEG REQUIRED)
find_package(ZLIB REQUIRED)
find_package(nlohmann_json REQUIRED)

# FFTW single precision
find_path(FFTW_INCLUDE_DIR fftw3.h PATH_SUFFIXES include)
find_library(FFTWF_LIBRARY fftw3f)
if(NOT FFTW_INCLUDE_DIR OR NOT FFTWF_LIBRARY)
  message(FATAL_ERROR "FFTW (single precision, fftw3f) not found")
endif()

# Little CMS 2
find_path(LCMS2_INCLUDE_DIR lcms2.h PATH_SUFFIXES include)
find_library(LCMS2_LIBRARY lcms2)
if(NOT LCMS2_INCLUDE_DIR OR NOT LCMS2_LIBRARY)
  message(FATAL_ERROR "Little CMS 2 not found")
endif()

# LibRaw (camera RAW decoding)
find_path(LIBRAW_INCLUDE_DIR libraw/libraw.h PATH_SUFFIXES include)
find_library(LIBRAW_LIBRARY raw)
if(NOT LIBRAW_INCLUDE_DIR OR NOT LIBRAW_LIBRARY)
  message(FATAL_ERROR "LibRaw not found")
endif()

add_library(graincore STATIC
  src/core/color.cpp
  src/core/curve.cpp
  src/core/base_adjust.cpp
  src/core/stack.cpp
  src/core/preset_validation.cpp
  src/core/parameter_spec.cpp
  src/core/numeric_edit.cpp
  src/core/numeric_control.cpp
  src/core/source_document.cpp
  src/core/pipeline.cpp
  src/core/working_pixels.cpp
  src/core/render_plan.cpp
  src/core/raster_store.cpp
  src/io/tiff_io.cpp
  src/io/png_io.cpp
  src/io/jpeg_io.cpp
  src/io/raw_io.cpp
  src/io/image_io.cpp
  src/io/test_chart.cpp
  src/grain/film_grain.cpp
  src/grain/physical_grain.cpp
  src/grain/wavelet_noise.cpp
  src/grain/gabor_noise.cpp
  src/grain/cellular_noise.cpp
  src/grain/stochastic.cpp
  src/grain/spectral.cpp
  src/grain/crystal.cpp
  src/grain/halation.cpp
  src/grain/clarity.cpp
  src/grain/pointillist.cpp
  src/grain/ink_stipple.cpp
  src/grain/high_pass.cpp
  src/grain/blur_layer.cpp
  src/grain/salt_pepper.cpp
  src/grain/voronoi_stipple.cpp
  src/grain/voronoi_solver.cpp
  src/grain/voronoi_raster.cpp
  src/grain/voronoi_global.cpp
  src/grain/voronoi_state_store.cpp
  src/io/resample_reader.cpp
  src/io/pdf_io.cpp
  src/io/print_cups.cpp
  src/tile/layout.cpp
  src/tile/layout_optimizer.cpp
  src/tile/marks.cpp
  src/tile/sheet_raster.cpp
  src/tile/cal_sheet.cpp
  src/screen/screen.cpp
  src/screen/plane_writer.cpp
  src/screen/gray_space.cpp
  src/screen/tone.cpp
  src/screen/transfer.cpp
  src/screen/linearize.cpp
  src/screen/printer_profile.cpp
)
target_include_directories(graincore PUBLIC src ${FFTW_INCLUDE_DIR}
  ${LCMS2_INCLUDE_DIR} ${LIBRAW_INCLUDE_DIR})
target_link_libraries(graincore PUBLIC
  TIFF::TIFF PNG::PNG JPEG::JPEG ZLIB::ZLIB nlohmann_json::nlohmann_json
  ${FFTWF_LIBRARY} ${LCMS2_LIBRARY} ${LIBRAW_LIBRARY}
)
if(APPLE)
  # Link the system print framework without FindCups' SDK include directory:
  # adding that directory explicitly after libc++ breaks the standard header
  # search order on current Xcode toolchains.
  target_link_libraries(graincore PUBLIC cups)
  target_compile_definitions(graincore PUBLIC GRAIN_HAS_CUPS)
endif()

if(APPLE)
  target_sources(graincore PRIVATE src/gpu/voronoi_metal.mm)
  set_source_files_properties(src/gpu/voronoi_metal.mm
    PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_link_libraries(graincore PUBLIC
    "-framework Metal" "-framework Foundation")
else()
  target_sources(graincore PRIVATE src/gpu/voronoi_gpu_stub.cpp)
endif()
target_compile_options(graincore PRIVATE -Wall -Wextra)

# Every target we author gets the same warnings. This used to be set on
# graincore alone, which left both GUIs, the two CLIs and both test binaries
# — most of the tree — compiling with no warning flags at all, so "builds
# clean" was a claim nobody could actually check. Applied via a helper rather
# than per-target so a new executable cannot quietly opt out.
function(grain_warnings tgt)
  if(TARGET ${tgt})
    target_compile_options(${tgt} PRIVATE -Wall -Wextra)
  endif()
endfunction()

add_executable(graingen src/cli/main.cpp)
target_link_libraries(graingen PRIVATE graincore)

# LRE CLI — tiled-poster RIP (separate app on the shared engine)
add_executable(lre src/tilerip/main.cpp)
target_link_libraries(lre PRIVATE graincore)

# Icon generator (renders the app icon with the grain engine itself)
add_executable(make_icon tools/make_icon.cpp)
target_link_libraries(make_icon PRIVATE graincore)

add_executable(make_tile_icon tools/make_tile_icon.cpp)
target_link_libraries(make_tile_icon PRIVATE graincore)

# Manual performance harness.  Real camera files live in the ignored local
# corpus described by benchmarks/images/manifest.json.
add_executable(grain_source_benchmark benchmarks/source_load_benchmark.cpp)
target_link_libraries(grain_source_benchmark PRIVATE graincore)

# GUI (Grain Studio) — built when Qt 6 is available
find_package(Qt6 COMPONENTS Widgets QUIET)
if(Qt6_FOUND)
  set(CMAKE_AUTOMOC ON)
  set(CMAKE_AUTORCC ON)  # compile resources/fonts.qrc (bundled DIN 1451)
  set(STUDIO_FONTS "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts.qrc")
  if(APPLE)
    set(GRAINSTUDIO_ICON "${CMAKE_CURRENT_SOURCE_DIR}/resources/GrainStudio.icns")
  elseif(WIN32)
    # Windows icon via a generated resource script.
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/GrainStudio.rc"
         "IDI_ICON1 ICON \"${CMAKE_CURRENT_SOURCE_DIR}/resources/GrainStudio.ico\"\n")
    set(GRAINSTUDIO_ICON "${CMAKE_CURRENT_BINARY_DIR}/GrainStudio.rc")
  endif()
  add_executable(GrainStudio MACOSX_BUNDLE WIN32
    src/gui/app_main.cpp
    src/gui/main_window.cpp
    src/gui/main_window.h
    src/gui/file_safety.cpp
    src/gui/file_safety.h
    src/gui/style_kit.cpp
    src/gui/style_kit.h
    src/gui/viewport.cpp
    src/gui/viewport.h
    src/gui/levels_widget.cpp
    src/gui/levels_widget.h
    src/gui/curve_widget.cpp
    src/gui/curve_widget.h
    src/gui/histogram_panel.cpp
    src/gui/histogram_panel.h
    src/gui/panel_stack.cpp
    src/gui/panel_stack.h
    src/gui/flow_diagram.cpp
    src/gui/flow_diagram.h
    src/gui/blendif_bar.cpp
    src/gui/blendif_bar.h
    src/gui/seed_edit.cpp
    src/gui/seed_edit.h
    src/gui/numeric_control.cpp
    src/gui/numeric_control.h
    src/gui/image_document.cpp
    src/gui/color_picker.cpp
    src/gui/color_picker.h
    ${STUDIO_FONTS}
    ${GRAINSTUDIO_ICON}
  )
  if(APPLE)
    set_source_files_properties(${GRAINSTUDIO_ICON} PROPERTIES
      MACOSX_PACKAGE_LOCATION "Resources")
  endif()
  set_target_properties(GrainStudio PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "Grain Studio"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.graintexturegenerator.grainstudio"
    MACOSX_BUNDLE_ICON_FILE "GrainStudio.icns"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    # Custom plist: declares document types so Finder/Dock accept drops.
    MACOSX_BUNDLE_INFO_PLIST
      "${CMAKE_CURRENT_SOURCE_DIR}/resources/GrainStudioInfo.plist.in")
  target_link_libraries(GrainStudio PRIVATE graincore Qt6::Widgets)

  # Laser Raster Engine — the LRE GUI, sharing the studio design system.
  if(APPLE)
    set(TILESTUDIO_ICON "${CMAKE_CURRENT_SOURCE_DIR}/resources/TileStudio.icns")
  elseif(WIN32)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/TileStudio.rc"
         "IDI_ICON1 ICON \"${CMAKE_CURRENT_SOURCE_DIR}/resources/TileStudio.ico\"\n")
    set(TILESTUDIO_ICON "${CMAKE_CURRENT_BINARY_DIR}/TileStudio.rc")
  endif()
  add_executable(LaserRasterEngine MACOSX_BUNDLE WIN32
    src/tilegui/app_main.cpp
    src/tilegui/tile_window.cpp
    src/tilegui/tile_window.h
    src/tilegui/poster_viewport.cpp
    src/tilegui/poster_viewport.h
    src/tilegui/print_settings_form.cpp
    src/tilegui/print_settings_form.h
    src/tilegui/cal_sheet_widget.cpp
    src/tilegui/cal_sheet_widget.h
    src/tilegui/calibration_window.cpp
    src/tilegui/calibration_window.h
    src/gui/style_kit.cpp
    src/gui/style_kit.h
    src/gui/viewport.cpp
    src/gui/viewport.h
    src/gui/levels_widget.cpp
    src/gui/levels_widget.h
    src/gui/curve_widget.cpp
    src/gui/curve_widget.h
    src/gui/panel_stack.cpp
    src/gui/panel_stack.h
    ${STUDIO_FONTS}
    ${TILESTUDIO_ICON}
  )
  if(APPLE)
    set_source_files_properties(${TILESTUDIO_ICON} PROPERTIES
      MACOSX_PACKAGE_LOCATION "Resources")
  endif()
  set_target_properties(LaserRasterEngine PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "Laser Raster Engine"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.graintexturegenerator.lre"
    MACOSX_BUNDLE_ICON_FILE "TileStudio.icns"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    # Custom plist: declares document types so Finder/Dock accept drops.
    MACOSX_BUNDLE_INFO_PLIST
      "${CMAKE_CURRENT_SOURCE_DIR}/resources/TileStudioInfo.plist.in")
  find_package(Qt6 COMPONENTS Pdf QUIET)
  if (Qt6Pdf_FOUND)
    target_link_libraries(LaserRasterEngine PRIVATE Qt6::Pdf)
    target_compile_definitions(LaserRasterEngine PRIVATE TILESTUDIO_HAS_QTPDF)
  endif()
  target_link_libraries(LaserRasterEngine PRIVATE graincore Qt6::Widgets)
  message(STATUS "Qt6 found — building Grain Studio + Laser Raster Engine GUIs")
else()
  message(STATUS "Qt6 not found — building CLI only")
endif()

enable_testing()
add_executable(grain_tests tests/grain_tests.cpp)
target_link_libraries(grain_tests PRIVATE graincore)
# The source-assertion tests read a few GUI sources (e.g. to check every
# migrated control is descriptor-driven).
target_compile_definitions(grain_tests PRIVATE
  GRAIN_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME grain_tests COMMAND grain_tests)

add_executable(tile_tests tests/tile_tests.cpp)
target_link_libraries(tile_tests PRIVATE graincore)
add_test(NAME tile_tests COMMAND tile_tests)

if(TARGET LaserRasterEngine)
  get_target_property(LRE_UI_SOURCES LaserRasterEngine SOURCES)
  list(REMOVE_ITEM LRE_UI_SOURCES src/tilegui/app_main.cpp ${TILESTUDIO_ICON})
  add_executable(lre_ui_tests tests/lre_ui_tests.cpp ${LRE_UI_SOURCES})
  target_link_libraries(lre_ui_tests PRIVATE graincore Qt6::Widgets)
  if(Qt6Pdf_FOUND)
    target_link_libraries(lre_ui_tests PRIVATE Qt6::Pdf)
    target_compile_definitions(lre_ui_tests PRIVATE TILESTUDIO_HAS_QTPDF)
  endif()
  add_test(NAME lre_ui_tests COMMAND lre_ui_tests)
  set_tests_properties(lre_ui_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(TARGET GrainStudio)
  get_target_property(GRAIN_UI_SOURCES GrainStudio SOURCES)
  list(REMOVE_ITEM GRAIN_UI_SOURCES src/gui/app_main.cpp ${GRAINSTUDIO_ICON})
  add_executable(grain_ui_tests tests/grain_ui_tests.cpp ${GRAIN_UI_SOURCES})
  target_link_libraries(grain_ui_tests PRIVATE graincore Qt6::Widgets)
  add_test(NAME grain_ui_tests COMMAND grain_ui_tests)
  set_tests_properties(grain_ui_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

foreach(t graingen lre make_icon make_tile_icon grain_source_benchmark GrainStudio LaserRasterEngine
          grain_tests tile_tests lre_ui_tests grain_ui_tests)
  grain_warnings(${t})
endforeach()

# Real-file preview performance and pixel-equivalence harness.
add_executable(grain_preview_benchmark benchmarks/preview_benchmark.cpp)
target_link_libraries(grain_preview_benchmark PRIVATE graincore)
grain_warnings(grain_preview_benchmark)

target_compile_definitions(grain_preview_benchmark PRIVATE STREAM_PREVIEW)

add_executable(preview_stream_tests tests/preview_stream_tests.cpp)
target_link_libraries(preview_stream_tests PRIVATE graincore)
add_test(NAME preview_stream_tests COMMAND preview_stream_tests)
grain_warnings(preview_stream_tests)

add_executable(color_parallel_tests tests/color_parallel_tests.cpp)
target_link_libraries(color_parallel_tests PRIVATE graincore)
add_test(NAME color_parallel_tests COMMAND color_parallel_tests)
grain_warnings(color_parallel_tests)

add_executable(tone_controls_tests tests/tone_controls_tests.cpp)
target_link_libraries(tone_controls_tests PRIVATE graincore)
add_test(NAME tone_controls_tests COMMAND tone_controls_tests)
grain_warnings(tone_controls_tests)
