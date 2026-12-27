cmake_minimum_required(VERSION 3.24)
project(RawProcessing VERSION 1.3.7 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
include(CTest)
option(RAWDEV_BUILD_GUI "Build the Qt desktop editor" ON)
if(RAWDEV_BUILD_GUI)
    set(desktop_backend "${CMAKE_CURRENT_SOURCE_DIR}/cmake/platform/${CMAKE_SYSTEM_NAME}Desktop.cmake")
    if(NOT EXISTS "${desktop_backend}")
        message(FATAL_ERROR "The editor requires a hardware GPU backend for ${CMAKE_SYSTEM_NAME}. "
            "Use -DRAWDEV_BUILD_GUI=OFF to build the shared engine and CLI.")
    endif()
endif()
include(cmake/Dependencies.cmake)
include(cmake/ProcessingDependencies.cmake)

add_library(rawdev_engine
    src/editor.cpp
    src/auto_estimate.cpp
    src/masks.cpp
    src/mask_edges.cpp
    src/bracket.cpp
    src/pixelshift.cpp
    src/platform/engine_files.cpp
    src/adjustments.cpp
    src/patch_denoise.cpp
    src/optics.cpp
    src/coordinates.cpp
    src/embedded_lens.cpp
    src/image.cpp
    src/raw.cpp
    src/classical_demosaic.cpp
    src/reconstruction.cpp
    src/exr.cpp)
target_include_directories(rawdev_engine PUBLIC include)
target_link_libraries(rawdev_engine PUBLIC nlohmann_json::nlohmann_json
    PRIVATE rawdev_libraw rawdev_rtprocess OpenEXR::OpenEXR rawdev_lensfun rawdev_zlib ${OpenCV_LIBS})
target_include_directories(rawdev_engine SYSTEM PRIVATE ${OpenCV_INCLUDE_DIRS})
target_compile_definitions(rawdev_engine PRIVATE RAWDEV_LENSFUN_DB="${rawdev_lensfun_database}")
target_compile_definitions(rawdev_engine PRIVATE NOMINMAX)
if(APPLE)
    enable_language(OBJCXX)
    set_target_properties(rawdev_engine PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES)
    target_sources(rawdev_engine PRIVATE src/platform/macos/apple_raw.mm)
    set_source_files_properties(src/platform/macos/apple_raw.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(rawdev_engine PRIVATE "-framework CoreImage" "-framework CoreGraphics" "-framework Foundation")
endif()
if(MSVC)
    target_compile_options(rawdev_engine PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(rawdev_engine PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(RAWDEV_BUILD_GUI)
    if(EXISTS "${CMAKE_SOURCE_DIR}/.deps/qt/lib/cmake/Qt6/Qt6Config.cmake")
        list(APPEND CMAKE_PREFIX_PATH "${CMAKE_SOURCE_DIR}/.deps/qt")
    endif()
    find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets Concurrent Network)
    if(BUILD_TESTING)
        find_package(Qt6 6.8 REQUIRED COMPONENTS Test)
    endif()
    qt_standard_project_setup()
    add_library(rawdev_desktop STATIC
        src/gui/workspace_style.cpp src/gui/menu_caption.hpp
        src/gui/backend.cpp src/gui/backend.hpp
        src/gui/defaults.cpp src/gui/defaults.hpp
        src/gui/bracket_dialog.cpp src/gui/bracket_dialog.hpp
        src/gui/pixelshift_dialog.cpp src/gui/pixelshift_dialog.hpp
        src/gui/export.cpp src/gui/export.hpp src/gui/heic_export.cpp src/gui/export_internal.hpp src/gui/export_dialog.cpp src/gui/export_dialog.hpp
        src/gui/export_metadata.cpp src/gui/export_metadata.hpp
        src/gui/hdr_renderer.hpp
        src/gui/gpu_processor.hpp src/gui/gpu_frame.cpp
        src/gui/adjustment_panel.cpp src/gui/adjustment_panel.hpp src/gui/inspector_groups.cpp
        src/gui/control_help.cpp src/gui/control_help.hpp
        src/gui/export_preferences.cpp src/gui/export_preferences.hpp
        src/gui/adjustment_help.cpp
        src/gui/curve_editor.cpp src/gui/curve_editor.hpp
        src/gui/pixel_editor.cpp src/gui/pixel_editor.hpp
        src/gui/scopes.cpp src/gui/scopes.hpp
        src/gui/viewport.cpp src/gui/viewport.hpp
        src/gui/crop_overlay.cpp src/gui/crop_overlay.hpp
        src/gui/mask_overlay.cpp src/gui/mask_overlay.hpp
        src/gui/gradient_editor.cpp src/gui/gradient_editor.hpp
        src/gui/mask_panel.cpp src/gui/mask_panel.hpp
        src/gui/layer_panel.cpp src/gui/layer_panel.hpp
        src/gui/mask_edge_controls.cpp src/gui/mask_edge_controls.hpp
        src/gui/window.cpp src/gui/window.hpp src/gui/raw_help.hpp
        src/gui/agent_control.cpp src/gui/agent_control.hpp src/gui/agent_protocol.cpp
        src/gui/project_storage.cpp src/gui/project_storage.hpp
        src/gui/project_codec.cpp src/gui/project_codec.hpp
        src/gui/model_store.cpp src/gui/model_store.hpp
        src/gui/sam_engine.cpp src/gui/sam_engine.hpp
        src/gui/vitmatte.cpp src/gui/vitmatte.hpp src/gui/vitmatte_precision.cpp
        src/gui/segmentation_dialog.cpp src/gui/segmentation_dialog.hpp)
    target_include_directories(rawdev_desktop PUBLIC src/gui)
    target_include_directories(rawdev_desktop SYSTEM PRIVATE ${OpenCV_INCLUDE_DIRS})
    target_link_libraries(rawdev_desktop PRIVATE Imath::Imath rawdev_zlib ${OpenCV_LIBS})
    target_link_libraries(rawdev_desktop PUBLIC rawdev_engine Qt6::Widgets Qt6::Concurrent Qt6::Network)
    include(cmake/ExportDependencies.cmake)
    include("${desktop_backend}")
    target_link_libraries(rawdev_desktop PRIVATE rawdev_avif rawdev_jxl rawdev_jxl_threads rawdev_turbojpeg rawdev_exiv2 heif)
    if(MSVC)
        target_compile_options(rawdev_desktop PRIVATE /W4 /utf-8)
    endif()
    qt_add_executable(rawdev_editor WIN32 src/gui/main.cpp)
    if(APPLE)
        set(macos_icon "${CMAKE_CURRENT_BINARY_DIR}/bayer.icns")
        add_custom_command(OUTPUT "${macos_icon}"
            COMMAND /usr/bin/sips -s format icns "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/bayer.ico" --out "${macos_icon}"
            DEPENDS assets/icons/bayer.ico VERBATIM)
        set(project_icon "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/RawProject.icns")
        set_source_files_properties("${macos_icon}" "${project_icon}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
        target_sources(rawdev_editor PRIVATE "${macos_icon}" "${project_icon}")
        set(RAWDEV_LAB_NAME "" CACHE STRING "Optional name for a separate developer build, e.g. Layers 01")
        set(mac_app_name "Raw Processing")
        set(mac_app_id "org.rawprocessing.editor")
        set(mac_handler_rank "Alternate")
        set(mac_project_rank "Owner")
        set(mac_minimum_os "")
        if(CMAKE_OSX_DEPLOYMENT_TARGET)
            set(mac_minimum_os "<key>LSMinimumSystemVersion</key><string>${CMAKE_OSX_DEPLOYMENT_TARGET}</string>")
        endif()
        if(RAWDEV_LAB_NAME)
            if(NOT RAWDEV_LAB_NAME MATCHES "^[A-Za-z0-9][A-Za-z0-9 -]*$")
                message(FATAL_ERROR "Use letters, digits, spaces and hyphens for RAWDEV_LAB_NAME")
            endif()
            string(REPLACE " " "-" lab_id "${RAWDEV_LAB_NAME}")
            set(mac_app_name "Raw Processing Lab – ${RAWDEV_LAB_NAME}")
            set(mac_app_id "org.rawprocessing.lab.${lab_id}")
            set(mac_handler_rank "None")
            set(mac_project_rank "None")
            target_compile_definitions(rawdev_editor PRIVATE RAWDEV_LAB_NAME="${mac_app_name}")
        endif()
        set_target_properties(rawdev_editor PROPERTIES MACOSX_BUNDLE TRUE OUTPUT_NAME "${mac_app_name}"
            MACOSX_BUNDLE_BUNDLE_NAME "${mac_app_name}"
            MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in"
            MACOSX_BUNDLE_GUI_IDENTIFIER "${mac_app_id}" MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
            MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
    endif()
    target_compile_definitions(rawdev_editor PRIVATE RAWDEV_VERSION="${PROJECT_VERSION}")
    qt_add_resources(rawdev_editor application_icon PREFIX "/icons" BASE "assets/icons" FILES assets/icons/bayer.ico)
    if(WIN32)
        option(RAWDEV_WINDOWS_LAB "Build the separate Windows Layers developer app" OFF)
        set(rawdev_product "Raw Processing")
        set(rawdev_filename "rawdev_editor")
        if(RAWDEV_WINDOWS_LAB)
            set(rawdev_product "Raw Processing Lab - Layers")
            set(rawdev_filename "${rawdev_product}")
            set_target_properties(rawdev_editor PROPERTIES OUTPUT_NAME "${rawdev_filename}")
            target_compile_definitions(rawdev_editor PRIVATE RAWDEV_WINDOWS_LAB="${rawdev_product}")
        endif()
        configure_file(src/gui/windows.rc.in "${CMAKE_BINARY_DIR}/rawprocessing.rc" @ONLY)
        target_sources(rawdev_editor PRIVATE "${CMAKE_BINARY_DIR}/rawprocessing.rc")
    endif()
    target_link_libraries(rawdev_editor PRIVATE rawdev_desktop)
    rawdev_deploy_processing(rawdev_editor)
    rawdev_deploy_segmentation(rawdev_editor)
    set(RAWDEV_EDITOR_OUTPUT_DIRECTORY "" CACHE PATH "Optional editor output directory for testing alongside a running build")
    if(RAWDEV_EDITOR_OUTPUT_DIRECTORY)
        set_target_properties(rawdev_editor PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${RAWDEV_EDITOR_OUTPUT_DIRECTORY}/$<CONFIG>")
    endif()
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/editor-path-$<CONFIG>.txt" CONTENT "$<TARGET_FILE:rawdev_editor>\n")
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/editor-version.txt" CONTENT "${PROJECT_VERSION}\n")
    if(WIN32)
        get_target_property(qt_qmake Qt6::qmake IMPORTED_LOCATION)
        get_filename_component(qt_bin "${qt_qmake}" DIRECTORY)
        add_custom_command(TARGET rawdev_editor POST_BUILD
            COMMAND "${qt_bin}/windeployqt.exe" --release --no-translations
                --no-opengl-sw --no-compiler-runtime "$<TARGET_FILE:rawdev_editor>"
            COMMENT "Deploy Qt runtime beside the desktop editor")
    endif()
    if(BUILD_TESTING)
        qt_add_executable(rawdev_model_tests tests/model_tests.cpp src/gui/workspace_style.cpp ${rawdev_native_appearance} src/gui/model_store.cpp src/gui/model_store.hpp)
        target_sources(rawdev_model_tests PRIVATE src/gui/vitmatte_precision.cpp)
        target_link_libraries(rawdev_model_tests PRIVATE Imath::Imath)
        target_include_directories(rawdev_model_tests PRIVATE src/gui)
        target_link_libraries(rawdev_model_tests PRIVATE Qt6::Widgets Qt6::Network Qt6::Concurrent Qt6::Test)
        target_compile_definitions(rawdev_model_tests PRIVATE RAWDEV_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
        if(MSVC)
            target_compile_options(rawdev_model_tests PRIVATE /utf-8)
        endif()
        if(WIN32)
            target_link_libraries(rawdev_model_tests PRIVATE dwmapi)
            add_custom_command(TARGET rawdev_model_tests POST_BUILD
                COMMAND "${qt_bin}/windeployqt.exe" --release --no-translations --no-opengl-sw --no-compiler-runtime "$<TARGET_FILE:rawdev_model_tests>")
        endif()
        add_test(NAME model_installer COMMAND rawdev_model_tests installer background_verification -o "${CMAKE_BINARY_DIR}/model-installer.log,txt")
        if(WIN32)
            set(rawdev_model_platform windows)
        elseif(APPLE)
            set(rawdev_model_platform cocoa)
        else()
            set(rawdev_model_platform offscreen)
        endif()
        set_tests_properties(model_installer PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${rawdev_model_platform}" TIMEOUT 30)
        qt_add_executable(rawdev_desktop_tests tests/gui_tests.cpp)
        if(APPLE)
            target_sources(rawdev_desktop_tests PRIVATE tests/mac_window_header.mm)
        endif()
        set_target_properties(rawdev_desktop_tests PROPERTIES WIN32_EXECUTABLE OFF)
        target_link_libraries(rawdev_desktop_tests PRIVATE rawdev_desktop Qt6::Test rawdev_exiv2)
        rawdev_deploy_processing(rawdev_desktop_tests)
        rawdev_deploy_segmentation(rawdev_desktop_tests)
        target_compile_definitions(rawdev_desktop_tests PRIVATE RAWDEV_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
        if(MSVC)
            target_compile_options(rawdev_desktop_tests PRIVATE /utf-8)
        endif()
        if(WIN32)
            add_custom_command(TARGET rawdev_desktop_tests POST_BUILD
                COMMAND "${qt_bin}/windeployqt.exe" --release --no-translations
                    --no-opengl-sw --no-compiler-runtime --include-plugins qoffscreen "$<TARGET_FILE:rawdev_desktop_tests>")
        endif()
        option(RAWDEV_TEST_WITH_PHOTOS "Run the full desktop suite including local camera captures" OFF)
        set(rawdev_workflow_cases "")
        if(NOT RAWDEV_TEST_WITH_PHOTOS)
            set(rawdev_workflow_cases numeric_commit edge_commit_on_close edge_controls
                ellipse_coverage_and_storage ellipse_interaction gradient_strength_preview gradient_points_and_within mask_drawing brush_duplicate_delete
                compact_project_storage gpu_processing crop_interaction curve_interaction
                precise_curve_interaction repair_overlay_geometry matte_consent_on_repair)
        endif()
        if(WIN32 AND NOT RAWDEV_TEST_WITH_PHOTOS)
            list(APPEND rawdev_workflow_cases windows_white_session display_white_dropdown
                parallel_sam_guide windows_ellipse_field curve_band curve_influence_preview
                selective_layers cancelled_mask_export tiled_gpu_development)
        endif()
        add_test(NAME desktop_workflow COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:rawdev_desktop_tests>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/desktop-workflow.log"
            "-DTEST_FUNCTIONS=${rawdev_workflow_cases}"
            -P "${CMAKE_SOURCE_DIR}/cmake/RunQtTests.cmake")
        if(WIN32)
            set(rawdev_test_platform windows)
        elseif(APPLE)
            set(rawdev_test_platform cocoa)
        else()
            set(rawdev_test_platform offscreen)
        endif()
        set_tests_properties(desktop_workflow PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=${rawdev_test_platform};OMP_NUM_THREADS=8" TIMEOUT 900)
        add_test(NAME desktop_high_dpi COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:rawdev_desktop_tests>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/desktop-high-dpi.log"
            "-DTEST_FUNCTIONS=viewport_geometry;hdr_viewport;region_manipulation;grouped_inspector;inspector_geometry;export_dialog_options"
            -P "${CMAKE_SOURCE_DIR}/cmake/RunQtTests.cmake")
        set_tests_properties(desktop_high_dpi PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=${rawdev_test_platform};QT_SCALE_FACTOR=2;OMP_NUM_THREADS=8" TIMEOUT 30)
    endif()
endif()

add_executable(rawdev src/main.cpp)
target_link_libraries(rawdev PRIVATE rawdev_engine)
rawdev_deploy_processing(rawdev)

if(WIN32)
    add_executable(hdr_probe tools/hdr_probe.cpp)
    target_compile_definitions(hdr_probe PRIVATE NOMINMAX UNICODE _UNICODE)
    target_link_libraries(hdr_probe PRIVATE d3d11 dxgi user32 nlohmann_json::nlohmann_json)
endif()

if(BUILD_TESTING)
    add_executable(rawdev_pixelshift_tests tests/pixelshift_tests.cpp)
    target_link_libraries(rawdev_pixelshift_tests PRIVATE rawdev_engine)
    rawdev_deploy_processing(rawdev_pixelshift_tests)
    add_test(NAME pixel_shift COMMAND rawdev_pixelshift_tests)
    set_tests_properties(pixel_shift PROPERTIES ENVIRONMENT "OMP_NUM_THREADS=8" TIMEOUT 180)
    add_executable(rawdev_pixelshift_probe tools/pixelshift_probe.cpp)
    target_link_libraries(rawdev_pixelshift_probe PRIVATE rawdev_engine)
    rawdev_deploy_processing(rawdev_pixelshift_probe)
    add_executable(rawdev_denoise_probe EXCLUDE_FROM_ALL tools/denoise_lab/native.cpp)
    target_link_libraries(rawdev_denoise_probe PRIVATE rawdev_engine)
    rawdev_deploy_processing(rawdev_denoise_probe)
    add_executable(rawdev_reconstruction_probe tools/reconstruction_probe.cpp)
    target_link_libraries(rawdev_reconstruction_probe PRIVATE rawdev_engine)
    rawdev_deploy_processing(rawdev_reconstruction_probe)
    add_executable(rawdev_bracket_tests tests/bracket_tests.cpp)
    target_link_libraries(rawdev_bracket_tests PRIVATE rawdev_engine)
    rawdev_deploy_processing(rawdev_bracket_tests)
    add_test(NAME exposure_brackets COMMAND rawdev_bracket_tests)
    add_executable(rawdev_editor_tests tests/editor_tests.cpp)
    target_link_libraries(rawdev_editor_tests PRIVATE rawdev_engine)
    target_compile_definitions(rawdev_editor_tests PRIVATE RAWDEV_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    rawdev_deploy_processing(rawdev_editor_tests)
    add_test(NAME editor_numerics COMMAND rawdev_editor_tests)
    set_tests_properties(editor_numerics PROPERTIES ENVIRONMENT "OMP_NUM_THREADS=8")
    add_executable(rawdev_tests tests/core_tests.cpp)
    target_link_libraries(rawdev_tests PRIVATE rawdev_engine)
    rawdev_deploy_processing(rawdev_tests)
    add_executable(rawdev_adjustment_tests tests/adjustment_tests.cpp)
    target_link_libraries(rawdev_adjustment_tests PRIVATE rawdev_engine)
    rawdev_deploy_processing(rawdev_adjustment_tests)
    add_test(NAME adjustments COMMAND rawdev_adjustment_tests)
    add_executable(rawdev_embedded_tests tests/embedded_tests.cpp)
    target_link_libraries(rawdev_embedded_tests PRIVATE rawdev_engine)
    rawdev_deploy_processing(rawdev_embedded_tests)
    add_test(NAME embedded_optics COMMAND rawdev_embedded_tests "${CMAKE_SOURCE_DIR}")
    add_test(NAME core COMMAND rawdev_tests)
    add_test(NAME cli_help COMMAND rawdev --help)
endif()
