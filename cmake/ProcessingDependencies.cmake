if(WIN32)
    set(RAWDEV_PROCESSING_ROOT "${CMAKE_SOURCE_DIR}/.deps/processing-installed/x64-windows" CACHE PATH
        "Pinned OpenCV/Lensfun installation from scripts/setup-processing.ps1")
    find_package(OpenCV 4.12 CONFIG REQUIRED COMPONENTS core imgproc video
        PATHS "${RAWDEV_PROCESSING_ROOT}/share/opencv4" NO_DEFAULT_PATH)
    find_library(RAWDEV_ZLIB_LIBRARY NAMES z zlib PATHS "${RAWDEV_PROCESSING_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
    add_library(rawdev_zlib UNKNOWN IMPORTED)
    set_target_properties(rawdev_zlib PROPERTIES IMPORTED_LOCATION "${RAWDEV_ZLIB_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${RAWDEV_PROCESSING_ROOT}/include")
    find_path(RAWDEV_LENSFUN_INCLUDE lensfun.h PATHS "${RAWDEV_PROCESSING_ROOT}/include/lensfun" NO_DEFAULT_PATH REQUIRED)
    find_library(RAWDEV_LENSFUN_LIBRARY NAMES lensfun PATHS "${RAWDEV_PROCESSING_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
    add_library(rawdev_lensfun UNKNOWN IMPORTED)
    set_target_properties(rawdev_lensfun PROPERTIES
        IMPORTED_LOCATION "${RAWDEV_LENSFUN_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${RAWDEV_LENSFUN_INCLUDE}")
    file(GLOB rawdev_processing_dlls CONFIGURE_DEPENDS "${RAWDEV_PROCESSING_ROOT}/bin/*.dll")
    set(rawdev_lensfun_database "${RAWDEV_PROCESSING_ROOT}/share/lensfun/version_1")
else()
    find_package(OpenCV 4.12 CONFIG REQUIRED COMPONENTS core imgproc video)
    find_package(ZLIB REQUIRED)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LENSFUN REQUIRED IMPORTED_TARGET lensfun)
    add_library(rawdev_lensfun ALIAS PkgConfig::LENSFUN)
    add_library(rawdev_zlib ALIAS ZLIB::ZLIB)
    set(rawdev_lensfun_database "" CACHE PATH "Optional Lensfun database directory")
endif()

function(rawdev_deploy_processing target)
    if(COMMAND rawdev_deploy_rawnind)
        rawdev_deploy_rawnind(${target})
    endif()
    if(WIN32)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${rawdev_processing_dlls} "$<TARGET_FILE_DIR:${target}>"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${RAWDEV_PROCESSING_ROOT}/share/lensfun/version_1"
                "$<TARGET_FILE_DIR:${target}>/lensfun/version_1"
            COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/licenses"
                "$<TARGET_FILE_DIR:${target}>/licenses"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/LICENSE"
                "$<TARGET_FILE_DIR:${target}>/licenses/RawProcessing-GPL-3.0.txt"
            COMMENT "Deploy processing runtime and lens profiles")
    endif()
endfunction()
