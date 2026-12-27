if(NOT WIN32)
    find_package(PkgConfig REQUIRED)
    foreach(codec IN ITEMS avif jxl jxl_threads turbojpeg)
        pkg_check_modules(${codec} REQUIRED IMPORTED_TARGET lib${codec})
        add_library(rawdev_${codec} ALIAS PkgConfig::${codec})
    endforeach()
    find_package(exiv2 0.28.9 CONFIG REQUIRED)
    add_library(rawdev_exiv2 ALIAS Exiv2::exiv2lib)
    pkg_check_modules(HEIF REQUIRED IMPORTED_TARGET libheif>=1.23.1)
    add_library(heif ALIAS PkgConfig::HEIF)
    return()
endif()

foreach(codec IN ITEMS avif jxl jxl_threads turbojpeg)
    find_library(RAWDEV_${codec}_LIBRARY NAMES ${codec}
        PATHS "${RAWDEV_PROCESSING_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
    add_library(rawdev_${codec} UNKNOWN IMPORTED)
    set_target_properties(rawdev_${codec} PROPERTIES
        IMPORTED_LOCATION "${RAWDEV_${codec}_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${RAWDEV_PROCESSING_ROOT}/include")
endforeach()
find_package(exiv2 0.28.9 CONFIG REQUIRED
    PATHS "${RAWDEV_PROCESSING_ROOT}/share/exiv2" NO_DEFAULT_PATH)
add_library(rawdev_exiv2 ALIAS Exiv2::exiv2lib)
set_target_properties(rawdev_avif PROPERTIES INTERFACE_COMPILE_DEFINITIONS AVIF_DLL)
find_package(libheif 1.23.1 EXACT CONFIG REQUIRED PATHS "${RAWDEV_PROCESSING_ROOT}/share/libheif" NO_DEFAULT_PATH)
