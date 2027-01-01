cmake_minimum_required(VERSION 3.20)
project(Horizon LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

include(FetchContent)

# MinHook
FetchContent_Declare(
    minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG v1.3.3
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(minhook)

add_library(minhook STATIC
    ${minhook_SOURCE_DIR}/src/buffer.c
    ${minhook_SOURCE_DIR}/src/hook.c
    ${minhook_SOURCE_DIR}/src/trampoline.c
    ${minhook_SOURCE_DIR}/src/hde/hde64.c
)
target_include_directories(minhook PUBLIC
    ${minhook_SOURCE_DIR}/include
)

# Dear ImGui
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.90.9
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(imgui)

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp
)
target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)
target_link_libraries(imgui PUBLIC d3d11 d3d12 dxgi)

# Horizon DLL
add_library(Horizon SHARED
    src/dllmain.cpp
    src/core/config.cpp
    src/core/logger.cpp
    src/core/hook_manager.cpp
    src/input/input_manager.cpp
    src/modules/module_manager.cpp
    src/render/dx_hook.cpp
    src/render/item_icons.cpp
    src/sdk/memory.cpp
    src/sdk/game_sdk.cpp
    src/ui/click_gui.cpp
    src/ui/hud.cpp
    src/ui/ui_theme.cpp
)

target_include_directories(Horizon PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(Horizon PRIVATE
    minhook
    imgui
    d3d11
    d3d12
    dxgi
    user32
    gdi32
    windowscodecs
    ole32
    shell32
)

target_compile_definitions(Horizon PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

if(MSVC)
    target_compile_options(Horizon PRIVATE /W4 /utf-8 /EHsc)
endif()

# Optional local deploy into ../EducationDLL/mods (disabled by default for standalone/CI builds)
option(HORIZON_AUTO_DEPLOY "Automatically deploy Horizon.dll to ../EducationDLL/mods after build" OFF)
if(HORIZON_AUTO_DEPLOY)
    set(HORIZON_DEPLOY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../EducationDLL/mods")
    add_custom_command(TARGET Horizon POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            -DSRC=$<TARGET_FILE:Horizon>
            -DDST=${HORIZON_DEPLOY_DIR}/$<TARGET_FILE_NAME:Horizon>
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/deploy_mod.cmake"
        COMMENT "Stopping Minecraft.Windows.exe and deploying Horizon.dll to ${HORIZON_DEPLOY_DIR}"
    )
endif()
