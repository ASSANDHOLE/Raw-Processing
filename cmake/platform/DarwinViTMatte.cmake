# Only the arm64 runtime and the weight-free graph are build dependencies.
set(_ort_version "1.24.4")
set(_ort_name "onnxruntime-osx-arm64-${_ort_version}")
set(_ort_sha "93787795f47e1eee369182e43ed51b9e5da0878ab0346aecf4258979b8bba989")
set(_ort_archive "${CMAKE_CURRENT_BINARY_DIR}/_deps/${_ort_name}.tgz")
set(_ort_dir "${CMAKE_CURRENT_BINARY_DIR}/_deps/${_ort_name}")
set(_ort_lib "${_ort_dir}/lib/libonnxruntime.${_ort_version}.dylib")
if(NOT EXISTS "${_ort_archive}")
    file(DOWNLOAD
        "https://github.com/microsoft/onnxruntime/releases/download/v${_ort_version}/${_ort_name}.tgz"
        "${_ort_archive}" EXPECTED_HASH "SHA256=${_ort_sha}" TLS_VERIFY ON)
endif()
file(SHA256 "${_ort_archive}" _actual)
if(NOT _actual STREQUAL _ort_sha)
    message(FATAL_ERROR "Invalid ONNX Runtime package at ${_ort_archive}")
endif()
if(NOT EXISTS "${_ort_lib}" OR NOT EXISTS "${_ort_dir}/include/onnxruntime_cxx_api.h")
    file(ARCHIVE_EXTRACT INPUT "${_ort_archive}" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/_deps")
endif()
add_library(rawdev_matte_ort SHARED IMPORTED)
set_target_properties(rawdev_matte_ort PROPERTIES IMPORTED_LOCATION "${_ort_lib}"
    INTERFACE_INCLUDE_DIRECTORIES "${_ort_dir}/include")
target_link_libraries(rawdev_desktop PRIVATE rawdev_matte_ort)

set(_matte_assets "${PROJECT_SOURCE_DIR}/assets/vitmatte-base")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_matte_assets}/alpha.onnx")
set(_half_graph "${_matte_assets}/alpha-fp16.onnx")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_half_graph}")
file(SHA256 "${_half_graph}" _half_sha)
if(NOT _half_sha STREQUAL "78713893d2ce0bb12bed14b5f58bdd041120374e26a7caa7d3f1263269a43237")
    message(FATAL_ERROR "ViTMatte FP16 graph checksum mismatch")
endif()
file(SHA256 "${_matte_assets}/alpha.onnx" _graph_sha)
if(NOT _graph_sha STREQUAL "e12032c4b25c5378a42b71fe30b9d783d5e4bfd733b3f898af731693b2a4e6e6")
    message(FATAL_ERROR "ViTMatte graph checksum mismatch")
endif()
function(rawdev_deploy_matte target resources)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${_matte_assets}/alpha.onnx" "${_half_graph}")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${resources}/models/vitmatte-base"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_matte_assets}/alpha.onnx"
            "${_half_graph}" "${_matte_assets}/NOTICE.txt" "${resources}/models/vitmatte-base"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${resources}/licenses/onnxruntime-macos"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_ort_dir}/LICENSE"
            "${_ort_dir}/ThirdPartyNotices.txt" "${resources}/licenses/onnxruntime-macos"
        VERBATIM)
endfunction()
