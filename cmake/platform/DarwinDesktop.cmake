enable_language(OBJCXX)
set_target_properties(rawdev_desktop PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES)
set(CMAKE_OBJCXX_STANDARD 20)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
set_target_properties(rawdev_engine PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES)
target_sources(rawdev_engine PRIVATE src/rawnind.cpp src/platform/macos/rawnind_metal.mm)
target_compile_definitions(rawdev_engine PUBLIC RAWDEV_HAS_RAWNIND)
target_compile_options(rawdev_engine PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
target_link_libraries(rawdev_engine PRIVATE "-framework MetalPerformanceShadersGraph" "-framework Metal" "-framework Foundation")
set(rawnind_assets "${PROJECT_SOURCE_DIR}/assets/rawnind-bayer-v1")
file(COPY "${rawnind_assets}" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/models")
function(rawdev_deploy_rawnind target)
    get_target_property(bundle ${target} MACOSX_BUNDLE)
    if(bundle)
        add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${rawnind_assets}" "$<TARGET_BUNDLE_CONTENT_DIR:${target}>/Resources/models/rawnind-bayer-v1" VERBATIM)
    endif()
endfunction()
set(rawdev_native_appearance src/platform/qt/appearance.cpp)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(RAWDEV_GLSLANG NAMES glslangValidator glslang REQUIRED)
find_program(RAWDEV_SPIRV_CROSS NAMES spirv-cross REQUIRED)
set(metal_sources_header "${CMAKE_CURRENT_BINARY_DIR}/generated/rawdev_metal_shaders.hpp")
add_custom_command(OUTPUT "${metal_sources_header}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/compile-metal-shaders.py"
        "${CMAKE_CURRENT_SOURCE_DIR}" "${metal_sources_header}" "${RAWDEV_GLSLANG}" "${RAWDEV_SPIRV_CROSS}"
    DEPENDS scripts/compile-metal-shaders.py src/gui/patch_denoise_shader.hpp src/gui/gpu_shaders.hpp src/gui/gpu_masks.hpp
        src/platform/windows/optics_shader.hpp VERBATIM)
target_sources(rawdev_desktop PRIVATE ${rawdev_native_appearance} src/gui/menu_caption.cpp
    src/platform/macos/metal_processor.mm src/platform/macos/metal_renderer.mm
    src/platform/macos/reference_presets.mm src/platform/macos/preset_session.cpp
    src/platform/macos/preferred_presets.cpp src/platform/macos/preferred_presets.hpp
    src/platform/macos/vitmatte_precision.cpp src/platform/macos/arw_handler.mm
    src/platform/macos/sam_coreml.mm src/platform/macos/project_picker.mm src/platform/macos/window_header.mm "${metal_sources_header}")
target_include_directories(rawdev_desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_options(rawdev_desktop PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
target_link_libraries(rawdev_desktop PRIVATE "-framework AppKit" "-framework Metal"
    "-framework QuartzCore" "-framework CoreGraphics" "-framework CoreML" "-framework UniformTypeIdentifiers")
include("${CMAKE_CURRENT_LIST_DIR}/DarwinViTMatte.cmake")
function(rawdev_deploy_segmentation target)
    get_target_property(bundle ${target} MACOSX_BUNDLE)
    if(bundle)
        set(resources "$<TARGET_BUNDLE_CONTENT_DIR:${target}>/Resources")
    else()
        set(resources "$<TARGET_FILE_DIR:${target}>")
    endif()
    rawdev_deploy_matte(${target} "${resources}")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PROJECT_SOURCE_DIR}/assets/sam2-coreml"
            "${resources}/models/sam2-coreml"
        VERBATIM)
    if(rawdev_lensfun_database)
        add_custom_command(TARGET ${target} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${rawdev_lensfun_database}" "${resources}/lensfun/version_1" VERBATIM)
    endif()
endfunction()
