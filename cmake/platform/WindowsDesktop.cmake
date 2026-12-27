# The graphics, presentation, caption and inference implementations for this platform.
set(rawdev_native_appearance src/platform/windows/appearance.cpp)
target_sources(rawdev_desktop PRIVATE ${rawdev_native_appearance}
    src/platform/windows/sdr_white.cpp src/platform/windows/sdr_white.hpp
    src/gui/gpu_processor.cpp src/gui/gpu_shaders.hpp src/gui/gpu_masks.hpp
    src/gui/hdr_renderer.cpp src/gui/menu_caption.cpp
    src/platform/windows/gpu_optics.cpp src/platform/windows/optics_shader.hpp
    src/platform/windows/graphics_device.cpp src/platform/windows/segmentation.cpp src/platform/windows/sam_ort.cpp)
target_include_directories(rawdev_desktop PRIVATE src/platform/windows)
include(cmake/SegmentationDependencies.cmake)
target_sources(rawdev_engine PRIVATE src/rawnind.cpp src/platform/windows/rawnind_dml.cpp)
target_compile_definitions(rawdev_engine PUBLIC RAWDEV_HAS_RAWNIND)
target_link_libraries(rawdev_engine PRIVATE rawdev_ort)
target_sources(rawdev_engine PRIVATE src/linear_dng_jxl.cpp)
target_link_libraries(rawdev_engine PRIVATE rawdev_jxl)
target_compile_definitions(rawdev_engine PRIVATE RAWDEV_HAS_JXL_DNG)
target_compile_definitions(rawdev_desktop PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(rawdev_desktop PRIVATE rawdev_ort d3d11 dxgi d3dcompiler user32 dwmapi)
