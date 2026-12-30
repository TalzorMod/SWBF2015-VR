cmake_minimum_required(VERSION 3.25)
project(SWBF2015VR VERSION 1.3.1 LANGUAGES C CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "SWBF2015-VR requires a 64-bit (x64) build.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Ensure older FetchContent dependencies work cleanly under CMake 4.x
if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "Minimum policy version for subprojects")
endif()

include(FetchContent)

# --- OpenXR SDK (Static Loader) ----------------------------------------------
set(DYNAMIC_LOADER OFF CACHE BOOL "" FORCE)
set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_CONFORMANCE_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_SDK_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_WITH_XLIB_HEADERS OFF CACHE BOOL "" FORCE)
set(BUILD_WITH_XCB_HEADERS OFF CACHE BOOL "" FORCE)
set(BUILD_WITH_WAYLAND_HEADERS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(openxr
    GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
    GIT_TAG release-1.1.63
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(openxr)

if(MSVC)
    set_target_properties(openxr_loader PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
elseif(MINGW)
    target_compile_options(openxr_loader PRIVATE -Wno-error=undef -Wno-undef)
endif()

# --- MinHook -----------------------------------------------------------------
FetchContent_Declare(minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG c3fcafdc10146beb5919319d0683e44e3c30d537
)
FetchContent_MakeAvailable(minhook)

if(MSVC)
    set_target_properties(minhook PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# --- Common library ----------------------------------------------------------
add_library(swbfvr_common STATIC
    src/common/log.cpp
    src/common/crash.cpp
    src/common/config.cpp
    src/common/mem.cpp
    src/common/math.cpp
)
target_include_directories(swbfvr_common PUBLIC src)
target_compile_definitions(swbfvr_common PUBLIC
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)
if(MSVC)
    target_compile_options(swbfvr_common PUBLIC /W4 /permissive-)
else()
    target_compile_options(swbfvr_common PUBLIC
        -Wall -Wextra -Wno-missing-field-initializers -Wno-unknown-pragmas)
endif()

# --- Runtime library ---------------------------------------------------------
add_library(swbfvr_runtime STATIC
    src/safety/offline_guard.cpp
    src/engine/frostbite.cpp
    src/engine/firing_data.cpp
    src/hooks/present_hook.cpp
    src/hooks/xinput_hook.cpp
    src/hooks/camera_hook.cpp
    src/hooks/muzzle.cpp
    src/hooks/aim_hook.cpp
    src/hooks/stereo_sbs_hook.cpp
    src/hooks/sky_hook.cpp
    src/xr/controller_actions.cpp
    src/xr/vr_menu.cpp
    src/xr/xr_session.cpp
    src/control/pipe_server.cpp
    src/core/core.cpp
)
target_link_libraries(swbfvr_runtime PUBLIC
    swbfvr_common
    openxr_loader
    minhook
    d3d11
    dxgi
    advapi32
    user32
    psapi
    ole32
    uuid
)

# --- dinput8.dll Proxy DLL ---------------------------------------------------
add_library(dinput8 SHARED
    src/loader/dinput8_proxy.cpp
    src/loader/dinput8.def
)
target_link_libraries(dinput8 PRIVATE swbfvr_runtime)
set_target_properties(dinput8 PROPERTIES
    PREFIX ""
    OUTPUT_NAME "dinput8"
)
if(MINGW)
    target_link_options(dinput8 PRIVATE -static -Wl,--enable-stdcall-fixup)
endif()

# --- Standalone KRVR OpenXR Smoke Test ---------------------------------------
add_executable(swbfvr_smoke_openxr
    tests/smoke_openxr.cpp
)
target_link_libraries(swbfvr_smoke_openxr PRIVATE swbfvr_runtime)
if(MINGW)
    target_link_options(swbfvr_smoke_openxr PRIVATE -static)
endif()

# --- Unit Tests --------------------------------------------------------------
enable_testing()
add_executable(swbfvr_unit_tests
    tests/unit_tests.cpp
)
target_link_libraries(swbfvr_unit_tests PRIVATE swbfvr_runtime)
if(MINGW)
    target_link_options(swbfvr_unit_tests PRIVATE -static)
endif()
add_test(NAME swbfvr_unit_tests COMMAND swbfvr_unit_tests)
