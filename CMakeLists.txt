cmake_minimum_required(VERSION 3.20)

# ============================================================================
# YOUR_GAME_NAME - Static Recompilation
#
# Copy this template to your game project root and customize:
#   1. Change the project name below
#   2. Set XBOXRECOMP_DIR to where you cloned xboxrecomp
#   3. Adjust source file lists as you add game-specific code
#   4. Add any game-specific compile definitions or link libraries
# ============================================================================

project(nfl2k5 C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Common definitions
add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

# ── xboxrecomp toolkit ──────────────────────────────────────────
#
# Option A: xboxrecomp as a subdirectory (simplest)
#   Place xboxrecomp/ next to your game project and use a relative path.
#
# Option B: find_package (if you install xboxrecomp system-wide)
#   find_package(xboxrecomp REQUIRED)
#
# Adjust this path to point to your xboxrecomp clone:
set(XBOXRECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../xboxrecomp" CACHE PATH
    "Path to the xboxrecomp toolkit root directory")

# Add xboxrecomp as a subdirectory -- this builds all 6 runtime libraries
# and provides the 'xboxrecomp' umbrella target to link against.
add_subdirectory(${XBOXRECOMP_DIR} ${CMAKE_BINARY_DIR}/xboxrecomp)

# ── Recompiled game executable ──────────────────────────────────

# Collect generated recompiled code.
# The recomp pipeline outputs files into src/recomp/gen/.
# With --split 1000, you get gen_0000.c, gen_0001.c, etc.
# CONFIGURE_DEPENDS so re-running the recompiler picks up added/removed files
# without a manual re-configure. A plain GLOB is evaluated once at configure
# time, so a newly generated file (an extra chunk, recomp_stubs_unresolved.c)
# is silently left out of the build and shows up as unresolved externals.
file(GLOB RECOMP_GEN_SOURCES CONFIGURE_DEPENDS "src/recomp/gen/*.c")

# Core game sources
set(GAME_SOURCES
    src/main.c
    src/recomp_manual.c
    src/d3d_hle.c        # the game's 16 Direct3D entry points
    src/gfx_d3d11.c      # Direct3D 11 back end for the NV2A executor
    src/input_sdl.c      # SDL3 gamepads (replaces the toolkit's XInput backend)
    src/net_link.c       # the connection between two copies of the game
    src/live_discord.c   # the launcher's Discord sign-in
    src/live_link.c      # the connection to the server that takes Xbox Live's place
    src/live_proto.c     # what the two say to each other
    src/net_overlay.cpp  # its messages over the picture
    src/ticker.cpp       # the real NFL's scores under the picture
    src/prof.c           # NFL_PROF sampling profiler (debug aid)
    src/launcher.cpp     # the start-up launcher (Dear ImGui), nfl2k5.ini
)

# Dear ImGui for the launcher (SDL3 + Direct3D 11 backends), the copy the other
# ports here build with; point NFL_IMGUI_DIR at any imgui source tree.
set(NFL_IMGUI_DIR "Q:/Claude/SIMMY/decomp/build/_deps/imgui-src" CACHE PATH
    "Dear ImGui source tree (imgui.cpp, backends/)")
set(IMGUI_SOURCES
    ${NFL_IMGUI_DIR}/imgui.cpp ${NFL_IMGUI_DIR}/imgui_draw.cpp
    ${NFL_IMGUI_DIR}/imgui_tables.cpp ${NFL_IMGUI_DIR}/imgui_widgets.cpp
    ${NFL_IMGUI_DIR}/backends/imgui_impl_sdl3.cpp ${NFL_IMGUI_DIR}/backends/imgui_impl_dx11.cpp)

# SDL3: window and gamepads. Reuses the prebuilt package another project here
# already downloaded; point NFL_SDL3_DIR at any SDL3 cmake package.
set(NFL_SDL3_DIR "Q:/Claude/SIMMY/decomp/build/_deps/sdl3_prebuilt-src/cmake" CACHE PATH
    "Directory holding SDL3Config.cmake")
find_package(SDL3 CONFIG REQUIRED PATHS "${NFL_SDL3_DIR}" NO_DEFAULT_PATH)

# The recomp pipeline also generates a dispatch header and function declarations.
# These are included by the generated .c files:
#   src/recomp/gen/recomp_funcs.h    - extern declarations for all recompiled functions
#   src/recomp/recomp_dispatch.h     - binary search dispatch table
#   src/recomp/recomp_types.h        - register model, ICALL macros, MEM helpers

add_executable(${PROJECT_NAME} WIN32
    ${GAME_SOURCES}
    ${IMGUI_SOURCES}
    ${RECOMP_GEN_SOURCES}
)

# Link against the xboxrecomp umbrella target (all 6 runtime libraries)
target_link_libraries(${PROJECT_NAME} PRIVATE xboxrecomp)

# Include paths for generated recomp headers
target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/recomp
    ${XBOXRECOMP_DIR}/include
    ${XBOXRECOMP_DIR}/src/kernel      # nv2a_backend.h
    ${XBOXRECOMP_DIR}/src/input       # xinput_xbox.h, keyboard.h
    ${NFL_IMGUI_DIR} ${NFL_IMGUI_DIR}/backends
)
target_link_libraries(${PROJECT_NAME} PRIVATE SDL3::SDL3 d3dcompiler dbghelp winmm ws2_32 iphlpapi winhttp windowscodecs ole32)
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD COMMAND ${CMAKE_COMMAND} -E
    copy_if_different $<TARGET_FILE:SDL3::SDL3> $<TARGET_FILE_DIR:${PROJECT_NAME}>)

# Windows SDK libraries needed at link time
target_link_libraries(${PROJECT_NAME} PRIVATE
    d3d11
    dxgi
    dxguid
    $<IF:$<BOOL:${MINGW}>,xinput1_4,xinput>   # see src/input/CMakeLists.txt
    winmm
    # Lets the fault handler resolve the host RIP back to the generated
    # function's symbol, i.e. to the guest function that faulted.
    dbghelp
)

# MSVC-specific: large address aware, increase section limit for big generated files
if(MSVC)
    target_link_options(${PROJECT_NAME} PRIVATE
        /LARGEADDRESSAWARE
    )
    # The generated code files can be very large. Increase object file section limit.
    target_compile_options(${PROJECT_NAME} PRIVATE /bigobj)
endif()

# ── Game-specific additions ─────────────────────────────────────
#
# Add any game-specific libraries, loaders, or custom renderers below.
# Examples:
#
# # Custom texture loader for your game's format
# target_sources(${PROJECT_NAME} PRIVATE src/texture_loader.c)
#
# # If your game uses RenderWare, you may need a RW bridge layer
# target_sources(${PROJECT_NAME} PRIVATE src/rw_bridge.c)
#
# # Additional compile definitions for debugging
# target_compile_definitions(${PROJECT_NAME} PRIVATE
#     ENABLE_ICALL_TRACE=1
#     VERBOSE_KERNEL_LOG=1
# )

# The server that takes Xbox Live's place (server/README.md): a program of its own, next to the game.
include(server/server.cmake)
