cmake_minimum_required(VERSION 3.20)
project(Hitman3LegacyModMenu LANGUAGES C CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Build with 64-bit MSVC for Windows.")
endif()

set(ZHM_SDK_ROOT "${CMAKE_SOURCE_DIR}/upstream" CACHE PATH "ZHMModSDK v1.0.0 checkout")
if(NOT EXISTS "${ZHM_SDK_ROOT}/ZHMModSDK/Include/IPluginInterface.h")
    message(FATAL_ERROR "Set ZHM_SDK_ROOT to a recursive checkout of ZHMModSDK v1.0.0.")
endif()

# Use the same libraries as the v1.0.0 sample mods.
add_subdirectory("${ZHM_SDK_ROOT}/External/spdlog" sdk/spdlog EXCLUDE_FROM_ALL)
add_subdirectory("${ZHM_SDK_ROOT}/External/minhook" sdk/minhook EXCLUDE_FROM_ALL)
add_subdirectory("${ZHM_SDK_ROOT}/ZHMGlacierSDK" sdk/glacier EXCLUDE_FROM_ALL)
add_subdirectory("${ZHM_SDK_ROOT}/ZHMModSDK" sdk/mod-sdk EXCLUDE_FROM_ALL)

add_library(LegacyModMenu SHARED src/LegacyMenu.cpp)
set_target_properties(LegacyModMenu PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/package/Retail/mods>"
)
target_compile_definitions(LegacyModMenu PRIVATE UNICODE _UNICODE)
target_link_libraries(LegacyModMenu PRIVATE ZHMModSDK user32 gdi32 comctl32 version)
