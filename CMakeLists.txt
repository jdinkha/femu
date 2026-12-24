cmake_minimum_required(VERSION 3.16)

# The single source of truth for femu's version. It flows into the exe's
# Windows version resource (res/femu.rc.in), the FEMU_VERSION macro shown in
# the UI, and the release workflow, which refuses to publish a tag that
# doesn't match it. Bump it here before tagging a release.
project(femu VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---- Self-contained builds ---------------------------------------------------
# A release build should run on a fresh PC from a single femu.exe: no SDL3.dll
# beside it and no Visual C++ Redistributable to install. FEMU_STATIC links
# SDL3 into the exe and, under MSVC, the C/C++ runtime too. It defaults ON for
# Windows (where we ship a downloadable exe) and OFF elsewhere, where linking
# against the system's shared SDL3 is the norm.
if (WIN32)
    set(FEMU_STATIC_DEFAULT ON)
else()
    set(FEMU_STATIC_DEFAULT OFF)
endif()
option(FEMU_STATIC "Link SDL3 (and the MSVC runtime) statically into femu" ${FEMU_STATIC_DEFAULT})

if (FEMU_STATIC)
    # Must be set before add_subdirectory(SDL): SDL reads these as its own
    # build options. With only the static library built, the SDL3::SDL3 alias
    # we link against resolves to SDL3-static.
    set(SDL_SHARED OFF)
    set(SDL_STATIC ON)

    # Applies to every target created after this point (SDL, imgui, femu), so
    # they all agree on the static runtime; mixing runtimes causes link errors.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_subdirectory(./SDL EXCLUDE_FROM_ALL)

# ---- Dear ImGui ----------------------------------------------------------------
set(IMGUI_DIR ./imgui)
add_library(imgui STATIC
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/imgui_demo.cpp
    ${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
    ${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp
)
target_include_directories(imgui PUBLIC
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
)
target_link_libraries(imgui PUBLIC SDL3::SDL3)

# ---- femu ----------------------------------------------------------------------
# Every mapper source (mem/mapperNNN.cpp, plus mapper_factory.cpp); mappers
# small enough to live entirely in their header have no .cpp.
file(GLOB MAPPER_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/mem/mapper*.cpp)

# WIN32 builds a GUI-subsystem exe, so double-clicking it doesn't open an
# empty console window alongside the game. (SDL3/SDL_main.h, included by
# main.cpp, supplies the WinMain entry point this requires; ui/console.cpp
# reattaches a terminal for --fps-test output.) It is ignored on other
# platforms.
add_executable(femu WIN32
    main.cpp
    ui/config.cpp
    ui/console.cpp
    ui/fps_test.cpp
    ui/paths.cpp
    cpu/cpu.cpp
    mem/bus.cpp
    mem/savestate.cpp
    mem/cartridge.cpp
    mem/banked_mapper.cpp
    mem/vrc7_audio.cpp
    ${MAPPER_SOURCES}
    ppu/ppu.cpp
    apu/apu.cpp
)

target_link_libraries(femu PRIVATE SDL3::SDL3 imgui)
target_compile_definitions(femu PRIVATE FEMU_VERSION="${PROJECT_VERSION}")

if (WIN32)
    # Exe icon + the version info shown in Explorer's Properties > Details.
    # The .rc is generated so it picks up PROJECT_VERSION and an absolute
    # path to the icon.
    configure_file(res/femu.rc.in ${CMAKE_CURRENT_BINARY_DIR}/femu.rc @ONLY)
    target_sources(femu PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/femu.rc)

    # Only a shared-SDL build needs SDL3.dll copied next to femu.exe; the
    # static build has nothing to copy.
    if (NOT FEMU_STATIC)
        add_custom_command(TARGET femu POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:SDL3::SDL3>
                $<TARGET_FILE_DIR:femu>
            COMMENT "Copying SDL3.dll next to femu.exe"
        )
    endif()
endif()
