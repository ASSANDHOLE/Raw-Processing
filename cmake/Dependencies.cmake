include(FetchContent)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Static dependencies for the prototype" FORCE)
# Upstream algorithm sources are compiled unchanged. SOURCE_SUBDIR prevents their
# older CMake project from changing parent flags or the C++ language standard.
FetchContent_Declare(libraw
    URL https://www.libraw.org/data/LibRaw-0.22.2.tar.gz
    URL_HASH SHA256=de86b035655accff8d4010f1a221fdf50d353cb7b1422ba26f14a0db92612cfa
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(rtprocess
    URL https://codeload.github.com/CarVac/librtprocess/tar.gz/9a858270acb2096e2e403d932760ee688fcac425
    URL_HASH SHA256=a85bac0d67fc08ceaf61a7deeedff5ffaf8edabcebeb9a59924df378efc800f6
    SOURCE_SUBDIR cmake-not-used
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(libraw rtprocess)
# Matches upstream's default decoder build, without optional external SDKs.
file(GLOB_RECURSE libraw_sources CONFIGURE_DEPENDS "${libraw_SOURCE_DIR}/src/*.cpp")
# Upstream *_ph.cpp files are alternate placeholder implementations for builds
# that omit postprocessing. Linking them with the real pipeline duplicates symbols.
list(FILTER libraw_sources EXCLUDE REGEX "_ph\\.cpp$")
add_library(rawdev_libraw STATIC ${libraw_sources})
target_include_directories(rawdev_libraw SYSTEM PUBLIC "${libraw_SOURCE_DIR}")
target_compile_definitions(rawdev_libraw PUBLIC LIBRAW_NODLL)
if(MSVC)
    target_compile_definitions(rawdev_libraw PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(rawdev_libraw PRIVATE /W0)
endif()

add_library(rawdev_rtprocess STATIC
    "${rtprocess_SOURCE_DIR}/src/demosaic/amaze.cc"
    "${rtprocess_SOURCE_DIR}/src/demosaic/markesteijn.cc"
    "${rtprocess_SOURCE_DIR}/src/demosaic/xtransfast.cc"
    "${rtprocess_SOURCE_DIR}/src/demosaic/rcd.cc"
    "${rtprocess_SOURCE_DIR}/src/demosaic/lmmse.cc"
    "${rtprocess_SOURCE_DIR}/src/demosaic/dcb.cc"
    "${rtprocess_SOURCE_DIR}/src/demosaic/igv.cc"
    "${rtprocess_SOURCE_DIR}/src/demosaic/vng4.cc"
    "${rtprocess_SOURCE_DIR}/src/demosaic/ahd.cc"
    "${rtprocess_SOURCE_DIR}/src/demosaic/hphd.cc"
    "${rtprocess_SOURCE_DIR}/src/demosaic/border.cc"
    "${rtprocess_SOURCE_DIR}/src/postprocess/hilite_recon.cc")
target_include_directories(rawdev_rtprocess SYSTEM PUBLIC "${rtprocess_SOURCE_DIR}/src/include")
target_compile_definitions(rawdev_rtprocess PUBLIC LIBRTPROCESS_STATIC)
find_package(OpenMP COMPONENTS CXX)
if(OpenMP_CXX_FOUND)
    target_link_libraries(rawdev_rtprocess PRIVATE OpenMP::OpenMP_CXX)
    if(MSVC)
        # HPHD and Markesteijn use OpenMP SIMD, unsupported by MSVC's default switch.
        set_source_files_properties("${rtprocess_SOURCE_DIR}/src/demosaic/hphd.cc"
            "${rtprocess_SOURCE_DIR}/src/demosaic/markesteijn.cc"
            PROPERTIES COMPILE_OPTIONS /openmp:experimental)
    endif()
endif()

set(IMATH_INSTALL OFF CACHE BOOL "" FORCE)
set(IMATH_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(OPENEXR_INSTALL OFF CACHE BOOL "" FORCE)
set(OPENEXR_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(OPENEXR_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(OPENEXR_BUILD_PYTHON OFF CACHE BOOL "" FORCE)
# Use the copies included in the checksum-pinned OpenEXR archive.
set(OPENEXR_FORCE_INTERNAL_DEFLATE ON CACHE BOOL "" FORCE)
set(OPENEXR_FORCE_INTERNAL_OPENJPH ON CACHE BOOL "" FORCE)
set(OPENEXR_FORCE_INTERNAL_ZSTD ON CACHE BOOL "" FORCE)
# Imath is added below; skip find_package against its not-yet-generated export.
set(OPENEXR_FORCE_INTERNAL_IMATH ON CACHE BOOL "" FORCE)
FetchContent_Declare(Imath
    URL https://codeload.github.com/AcademySoftwareFoundation/Imath/tar.gz/refs/tags/v3.2.3
    URL_HASH SHA256=e10c12b3f21f45bf08e09d4215d9c7691368d747beebd840de0b6fefed2df9f8
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(OpenEXR
    URL https://codeload.github.com/AcademySoftwareFoundation/openexr/tar.gz/refs/tags/v3.5.2
    URL_HASH SHA256=85a291b9b8563fabef1aa3f6e912d744ce1d4b9fd5a8f978eda194cd51b15ae9
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
FetchContent_Declare(json
    URL https://codeload.github.com/nlohmann/json/tar.gz/refs/tags/v3.12.0
    URL_HASH SHA256=4b92eb0c06d10683f7447ce9406cb97cd4b453be18d7279320f7b2f025c10187
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(Imath OpenEXR json)
