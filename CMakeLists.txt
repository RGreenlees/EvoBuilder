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
FetchContent_MakeAvailable(raylib)

add_executable(evobuilder src/main.cpp src/map.cpp src/renderer.cpp)
set_target_properties(evobuilder PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
target_link_libraries(evobuilder PRIVATE raylib)
if(WIN32)
    set_target_properties(evobuilder PROPERTIES WIN32_EXECUTABLE YES)
    if(MSVC)
        target_link_options(evobuilder PRIVATE /ENTRY:mainCRTStartup)
    endif()
endif()
if(MINGW)
    target_link_options(evobuilder PRIVATE -static)
endif()
