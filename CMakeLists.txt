cmake_minimum_required(VERSION 3.16)
project(albion_linux C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
find_package(Vulkan REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
pkg_check_modules(SDL2 REQUIRED sdl2)

set(SPV_HEADER "${CMAKE_BINARY_DIR}/spv_shaders.h")
file(GLOB SHADER_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.vert" "${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.frag")
add_custom_command(
    OUTPUT "${SPV_HEADER}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_spv.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders" "${SPV_HEADER}"
    DEPENDS ${SHADER_SOURCES} "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_spv.py"
    COMMENT "Compiling Vulkan GLSL shaders to embedded SPIR-V"
)

set(ALBION_DATA_DIR "" CACHE PATH "Default path to the user's legal Albion installation directory")

file(GLOB GEN_CHUNKS "${CMAKE_CURRENT_SOURCE_DIR}/gen/chunk_*.c")
if(NOT GEN_CHUNKS OR NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/gen/dispatch.c")
    message(FATAL_ERROR
        "\nGenerated lifted code not found in gen/.\n"
        "This repository does not ship copyrighted Albion game files.\n"
        "Please run ./install.sh and point it to your legal copy of Albion (containing MAIN.EXE).\n")
endif()

add_executable(albion-linux
    src/main.c
    src/cpu.c
    src/dos.c
    src/iso9660.c
    src/game_hooks.c
    src/map2d_view.c
    src/hover2d.c
    src/screen_layout.c
    src/game_state.c
    src/vga.c
    src/input_sdl.c
    src/video_sdl.c
    src/gamepad_sdl.c
    src/vk_renderer.c
    src/albion_3d_scene.c
    src/compare_3d.c
    src/view3d_pick.c
    src/window3d_view.c
    src/modern_ui.c
    src/audio_sdl.c
    src/tts_engine.c
    "${SPV_HEADER}"
    gen/dispatch.c
    gen/image_data.c
    ${GEN_CHUNKS}
)

if(ALBION_DATA_DIR)
    target_compile_definitions(albion-linux PRIVATE ALBION_DEFAULT_DATA_DIR="${ALBION_DATA_DIR}")
endif()

target_include_directories(albion-linux PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/gen"
    "${CMAKE_BINARY_DIR}"
    ${SDL2_INCLUDE_DIRS}
)

target_link_libraries(albion-linux PRIVATE ${SDL2_LIBRARIES} Vulkan::Vulkan m pthread)
target_compile_options(albion-linux PRIVATE -O2 -Wno-unused-label -Wno-unused-variable -Wno-parentheses)
