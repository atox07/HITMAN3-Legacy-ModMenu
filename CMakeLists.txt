cmake_minimum_required(VERSION 3.20)
project(Hitman3LegacyModMenu LANGUAGES C CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Build with 64-bit MSVC for Windows.")
endif()

set(ZHM_SDK_ROOT "${CMAKE_SOURCE_DIR}/upstream" CACHE PATH "ZHMModSDK v1.0.0 checkout")
if(NOT EXISTS "${ZHM_SDK_ROOT}/ZHMModSDK/Include/IPluginInterface.h")
    message(FATAL_ERROR "Set ZHM_SDK_ROOT to a recursive checkout of ZHMModSDK v1.0.0.")
endif()

# HITMAN 3 can load a pre-17.10 MSVCP140.dll from Retail.
# Initialize mutexes through the runtime so its native lock state is valid.
add_compile_definitions($<$<COMPILE_LANGUAGE:CXX>:_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR>)

# Use the same libraries as the v1.0.0 sample mods.
add_subdirectory("${ZHM_SDK_ROOT}/External/spdlog" sdk/spdlog EXCLUDE_FROM_ALL)
add_subdirectory("${ZHM_SDK_ROOT}/External/minhook" sdk/minhook EXCLUDE_FROM_ALL)
add_subdirectory("${ZHM_SDK_ROOT}/ZHMGlacierSDK" sdk/glacier EXCLUDE_FROM_ALL)
add_subdirectory("${ZHM_SDK_ROOT}/ZHMModSDK" sdk/mod-sdk EXCLUDE_FROM_ALL)
add_subdirectory("${ZHM_SDK_ROOT}/DirectInputProxy" sdk/direct-input EXCLUDE_FROM_ALL)

target_include_directories(ZHMModSDK PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(DirectInputProxy PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
set_property(TARGET ZHMModSDK DirectInputProxy PROPERTY
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/package/Retail>"
)

set(IMGUI_ROOT "${CMAKE_SOURCE_DIR}/imgui" CACHE PATH "Dear ImGui v1.91.9b checkout")
if(NOT EXISTS "${IMGUI_ROOT}/backends/imgui_impl_dx12.cpp")
    message(FATAL_ERROR "Set IMGUI_ROOT to the Dear ImGui v1.91.9b checkout.")
endif()

include(FetchContent)
set(JSON_BuildTests OFF CACHE INTERNAL "")
FetchContent_Declare(nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG 55f93686c01528224f448c19128836e7df245f72
)
FetchContent_MakeAvailable(nlohmann_json)

set(IMGUIZMO_ROOT "${CMAKE_SOURCE_DIR}/imguizmo" CACHE PATH "ImGuizmo checkout")
if(NOT EXISTS "${IMGUIZMO_ROOT}/src/ImGuizmo.cpp")
    message(FATAL_ERROR "Set IMGUIZMO_ROOT to the ImGuizmo checkout.")
endif()

add_library(LegacyModMenu SHARED
    src/LegacyCombat.cpp
    src/LegacyMenu.cpp
    src/Overlay.cpp
    src/Player.cpp
    src/Spooner.cpp
    "${IMGUIZMO_ROOT}/src/ImGuizmo.cpp"
    "${IMGUI_ROOT}/imgui.cpp"
    "${IMGUI_ROOT}/imgui_draw.cpp"
    "${IMGUI_ROOT}/imgui_tables.cpp"
    "${IMGUI_ROOT}/imgui_widgets.cpp"
    "${IMGUI_ROOT}/backends/imgui_impl_win32.cpp"
    "${IMGUI_ROOT}/backends/imgui_impl_dx12.cpp"
)
target_include_directories(LegacyModMenu PRIVATE "${IMGUI_ROOT}" "${IMGUI_ROOT}/backends" "${IMGUIZMO_ROOT}/src")
set_target_properties(LegacyModMenu PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/package/Retail/mods>"
)
# Match the runtime used by the original loader across the entire link graph.
set_property(TARGET LegacyModMenu ZHMModSDK DirectInputProxy ZHMGlacierSDK spdlog minhook
    PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
)

target_compile_definitions(LegacyModMenu PRIVATE UNICODE _UNICODE NOMINMAX)
target_link_libraries(LegacyModMenu PRIVATE ZHMModSDK minhook nlohmann_json::nlohmann_json
    user32 gdi32 version d3d12 dxgi d3dcompiler dwmapi)

# The package needs both the plugin and the DirectInput proxy.
add_custom_target(LegacyPackage)
add_dependencies(LegacyPackage LegacyModMenu DirectInputProxy)
