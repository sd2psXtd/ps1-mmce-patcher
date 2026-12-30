# The MMCE Launcher: the game menu (mmce-launcher.exe) and its host tests. 'make menu' and 'make test' in the
# folder above call this.
cmake_minimum_required(VERSION 3.20)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" version LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION")
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" numbers "${version}")     # without -beta.4
project(mmce_launcher VERSION ${numbers} LANGUAGES C ASM)
set(SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../ps1-mmce" CACHE PATH "PS1 MMCE SDK")
set(LOADER_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../ps1-exe-loader" CACHE PATH "PS1 executable loader")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/require-version.cmake")
require_version("${SDK_ROOT}" ps1_mmce ps1-mmce 1.1.0)
require_version("${LOADER_ROOT}" ps1_exe_loader ps1-exe-loader 1.0.0)
set(PS1_MMCE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PS1_MMCE_LTO ${CMAKE_CROSSCOMPILING} CACHE BOOL "" FORCE)
add_subdirectory("${SDK_ROOT}" sdk)
add_subdirectory("${LOADER_ROOT}" exe-loader)
if(CMAKE_CROSSCOMPILING)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(PATCHER_BUILD "${CMAKE_CURRENT_SOURCE_DIR}/../launcher/build" CACHE PATH "Folder with the patcher's loader.bin and PV2PAYLD.BIN")
    foreach(file loader.bin loader-pc.json PV2PAYLD.BIN)
        if(NOT EXISTS "${PATCHER_BUILD}/${file}")
            message(FATAL_ERROR "${PATCHER_BUILD}/${file} is missing; build it with 'make patcher'")
        endif()
    endforeach()
    # Which build of the patcher it is: menu/src/prepare.c looks for its work in the images.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PATCHER_BUILD}/loader-pc.json")
    file(READ "${PATCHER_BUILD}/loader-pc.json" about_patcher)
    string(JSON patcher_id GET "${about_patcher}" build)
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/patcher-embed.S" CONTENT
        ".section .rodata.pv2_launcher,\"a\",@progbits\n.balign 4\n.globl pv2_launcher_begin\npv2_launcher_begin:\n.incbin \"${PATCHER_BUILD}/loader.bin\"\n.globl pv2_launcher_end\npv2_launcher_end:\n.section .rodata.pv2_payload,\"a\",@progbits\n.balign 4\n.globl pv2_payload_begin\npv2_payload_begin:\n.incbin \"${PATCHER_BUILD}/PV2PAYLD.BIN\"\n.globl pv2_payload_end\npv2_payload_end:\n.section .note.GNU-stack,\"\",@progbits\n")
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/patcher-embed.S" PROPERTIES
        OBJECT_DEPENDS "${PATCHER_BUILD}/loader.bin;${PATCHER_BUILD}/PV2PAYLD.BIN")
    add_executable(launcher_elf src/start.S src/main.c src/pads.c src/screen.c src/games_card.c src/work.c
        src/entries.c src/folder.c src/queue.c src/game_list.c src/game_menu.c src/start.c src/settings.c
        src/cards.c src/saves.c src/library.c src/state.c src/link.c src/details.c src/background.c src/ui.c
        src/video.c src/str.c src/boot.c src/runtime.c src/console.c src/prepare.c src/link_test.c
        "${CMAKE_CURRENT_SOURCE_DIR}/../launcher/burst_probe.c" "${CMAKE_CURRENT_SOURCE_DIR}/../payload/burst_rx.S"
        "${CMAKE_CURRENT_BINARY_DIR}/patcher-embed.S"
        "${LOADER_ROOT}/src/platform.c" "${LOADER_ROOT}/src/loader_bios.c" "${LOADER_ROOT}/src/loader_bios.S")
    target_include_directories(launcher_elf PRIVATE src "${LOADER_ROOT}/src" "${CMAKE_CURRENT_SOURCE_DIR}/../launcher"
        "${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_link_libraries(launcher_elf PRIVATE psx_card psx_mmce)
    target_compile_definitions(launcher_elf PRIVATE LAUNCHER_VERSION="${version}" PATCHER_BUILD=${patcher_id}u)
    target_compile_options(launcher_elf PRIVATE -O2 -flto -ffreestanding -fno-builtin
        -fno-stack-protector -fno-strict-aliasing -ffunction-sections -fdata-sections -Wall -Wextra -Werror)
    target_link_options(launcher_elf PRIVATE -O2 -flto -nostdlib -static -no-pie
        "-Wl,--build-id=none,--gc-sections,-Map=${CMAKE_CURRENT_BINARY_DIR}/mmce-launcher.map"
        "-T${CMAKE_CURRENT_SOURCE_DIR}/menu.ld")
    set_target_properties(launcher_elf PROPERTIES OUTPUT_NAME mmce-launcher SUFFIX .elf)
    set_property(TARGET launcher_elf APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/menu.ld")
    psx_embed_loader(launcher_elf)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/mmce-launcher.exe"
        COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:launcher_elf> "${CMAKE_CURRENT_BINARY_DIR}/mmce-launcher.bin"
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tools/mkexe.py"
            "${CMAKE_CURRENT_BINARY_DIR}/mmce-launcher.bin" "${CMAKE_CURRENT_BINARY_DIR}/mmce-launcher.exe" "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION"
        DEPENDS launcher_elf tools/mkexe.py ../VERSION VERBATIM)
    add_custom_target(launcher_exe ALL DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/mmce-launcher.exe")
else()
    enable_testing()
    foreach(name saves library link)
        add_executable(${name}_test tests/${name}_test.c src/str.c)
        target_include_directories(${name}_test PRIVATE src "${SDK_ROOT}/src")
        target_link_libraries(${name}_test PRIVATE psx_card)
        target_compile_options(${name}_test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${name}_test PRIVATE -fsanitize=address,undefined)
        add_test(NAME ${name}_test COMMAND ${name}_test)
    endforeach()
    target_sources(saves_test PRIVATE src/saves.c)
    target_sources(library_test PRIVATE src/library.c src/state.c src/link.c)
    target_sources(link_test PRIVATE src/link.c)
endif()
