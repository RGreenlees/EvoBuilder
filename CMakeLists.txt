cmake_minimum_required(VERSION 3.22)
project(EvoBuilder VERSION 0.1.0 LANGUAGES C CXX)

if(DEFINED EVO_TARGET_SYSTEM AND NOT CMAKE_SYSTEM_NAME STREQUAL EVO_TARGET_SYSTEM)
    message(FATAL_ERROR "This preset requires a compiler targeting ${EVO_TARGET_SYSTEM}.")
endif()

include(FetchContent)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(raylib
    URL https://codeload.github.com/raysan5/raylib/tar.gz/c1ab645ca298a2801097931d1079b10ff7eb9df8
    URL_HASH SHA256=be3443c3fb97f7cbd18ae3f0ea2a73e6c1486128df33b639dce7e44070fc285d
)
set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(NFD_PORTAL ON CACHE BOOL "" FORCE)
FetchContent_Declare(yaml-cpp
    URL https://codeload.github.com/jbeder/yaml-cpp/tar.gz/refs/tags/0.8.0
    URL_HASH SHA256=fbe74bbdcee21d656715688706da3c8becfd946d92cd44705cc6098bb23b3a16
)
FetchContent_Declare(nativefiledialog
    URL https://codeload.github.com/btzy/nativefiledialog-extended/tar.gz/refs/tags/v1.3.0
    URL_HASH SHA256=2fea19102cf4d5283a80fb87a784792166988e85bb92baa962d34f72b22dcc1a
)
# yaml-cpp 0.8.0 declares CMake 3.4. CMake 4 requires a 3.5 policy floor.
if(CMAKE_VERSION VERSION_GREATER_EQUAL "4.0")
    if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM OR CMAKE_POLICY_VERSION_MINIMUM VERSION_LESS "3.5")
        set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
    endif()
endif()
FetchContent_MakeAvailable(raylib yaml-cpp nativefiledialog)

set(recast_dir "${CMAKE_CURRENT_SOURCE_DIR}/third_party/recastnavigation")
file(GLOB recast_sources CONFIGURE_DEPENDS
    "${recast_dir}/Recast/Source/*.cpp" "${recast_dir}/Detour/Source/*.cpp"
    "${recast_dir}/DetourTileCache/Source/*.cpp")
add_library(goldsrc_recast STATIC ${recast_sources}
    "${recast_dir}/chunky/ChunkyTriMesh.cpp" "${recast_dir}/fastlz/fastlz.c")
target_include_directories(goldsrc_recast PUBLIC "${recast_dir}/Recast/Include"
    "${recast_dir}/Detour/Include" "${recast_dir}/DetourTileCache/Include"
    "${recast_dir}/chunky" "${recast_dir}/fastlz")

add_executable(evobuilder src/main.cpp src/map.cpp src/profiles.cpp src/profile_editor.cpp
    src/renderer.cpp src/navmesh.cpp src/navfile.cpp src/navtools.cpp)
set_target_properties(evobuilder PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
target_link_libraries(evobuilder PRIVATE raylib yaml-cpp::yaml-cpp nfd::nfd goldsrc_recast)
if(WIN32)
    set_target_properties(evobuilder PROPERTIES WIN32_EXECUTABLE YES)
    if(MSVC)
        target_link_options(evobuilder PRIVATE /ENTRY:mainCRTStartup)
    endif()
endif()
if(MINGW)
    target_link_options(evobuilder PRIVATE -static)
endif()
