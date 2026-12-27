set(rawdev_ort "${CMAKE_SOURCE_DIR}/.deps/onnxruntime-directml-1.24.4")
set(rawdev_dml "${CMAKE_SOURCE_DIR}/.deps/directml-1.15.4")
foreach(package IN ITEMS ort dml)
    if(package STREQUAL "ort")
        set(url "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime.directml/1.24.4/microsoft.ml.onnxruntime.directml.1.24.4.nupkg")
        set(hash "57e9f11b73437bef7a309496135d4c1f96b1a8e9ddba60013fa27bfc1d788681")
        set(root "${rawdev_ort}")
        set(marker "runtimes/win-x64/native/onnxruntime.dll")
    else()
        set(url "https://api.nuget.org/v3-flatcontainer/microsoft.ai.directml/1.15.4/microsoft.ai.directml.1.15.4.nupkg")
        set(hash "4e7cb7ddce8cf837a7a75dc029209b520ca0101470fcdf275c1f49736a3615b9")
        set(root "${rawdev_dml}")
        set(marker "bin/x64-win/DirectML.dll")
    endif()
    if(NOT EXISTS "${root}/${marker}")
        file(DOWNLOAD "${url}" "${root}.zip" EXPECTED_HASH "SHA256=${hash}" TLS_VERIFY ON)
        file(ARCHIVE_EXTRACT INPUT "${root}.zip" DESTINATION "${root}")
    endif()
endforeach()
add_library(rawdev_ort SHARED IMPORTED)
set_target_properties(rawdev_ort PROPERTIES
    IMPORTED_IMPLIB "${rawdev_ort}/runtimes/win-x64/native/onnxruntime.lib"
    IMPORTED_LOCATION "${rawdev_ort}/runtimes/win-x64/native/onnxruntime.dll"
    INTERFACE_INCLUDE_DIRECTORIES "${rawdev_ort}/build/native/include")
set(rawdev_rawnind_assets "${CMAKE_SOURCE_DIR}/assets/rawnind-bayer-v1")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${rawdev_rawnind_assets}/model_bayer.onnx")
file(SHA256 "${rawdev_rawnind_assets}/model_bayer.onnx" rawdev_rawnind_hash)
if(NOT rawdev_rawnind_hash STREQUAL "5111f19a66a9377002e2ff4ca87de8e3303085b33e6dc11746e42ce811bf6cc1")
    message(FATAL_ERROR "RawNIND Bayer v1 model checksum mismatch")
endif()
function(rawdev_deploy_rawnind target)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${rawdev_rawnind_assets}/model_bayer.onnx")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${rawdev_ort}/runtimes/win-x64/native/onnxruntime.dll"
            "${rawdev_ort}/runtimes/win-x64/native/onnxruntime_providers_shared.dll"
            "${rawdev_dml}/bin/x64-win/DirectML.dll" "$<TARGET_FILE_DIR:${target}>"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${rawdev_rawnind_assets}"
            "$<TARGET_FILE_DIR:${target}>/models/rawnind-bayer-v1"
        COMMENT "Deploy bundled FP32 RawNIND Bayer and attribution")
endfunction()
set(rawdev_matte_assets "${CMAKE_SOURCE_DIR}/assets/vitmatte-base")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${rawdev_matte_assets}/alpha.onnx")
file(SHA256 "${rawdev_matte_assets}/alpha.onnx" rawdev_matte_hash)
if(NOT rawdev_matte_hash STREQUAL "e12032c4b25c5378a42b71fe30b9d783d5e4bfd733b3f898af731693b2a4e6e6")
    message(FATAL_ERROR "ViTMatte graph checksum mismatch")
endif()
set(rawdev_half_graph "${rawdev_matte_assets}/alpha-fp16-dml.onnx")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${rawdev_half_graph}")
file(SHA256 "${rawdev_half_graph}" rawdev_half_hash)
if(NOT rawdev_half_hash STREQUAL "59ab9c160fc6ed8810eb6ffc7af501af1f53cd7b658bec61f2424104562e8212")
    message(FATAL_ERROR "ViTMatte FP16 graph checksum mismatch")
endif()
function(rawdev_deploy_segmentation target)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${rawdev_matte_assets}/alpha.onnx" "${rawdev_half_graph}")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>/models/vitmatte-base"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${rawdev_matte_assets}/alpha.onnx" "${rawdev_half_graph}"
            "${rawdev_matte_assets}/NOTICE.txt" "$<TARGET_FILE_DIR:${target}>/models/vitmatte-base"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets/sam2-base-plus"
            "$<TARGET_FILE_DIR:${target}>/models/sam2-base-plus"
        COMMENT "Deploy native segmentation runtime and weight-free model graphs")
endfunction()
