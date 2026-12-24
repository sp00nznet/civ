# Civilization (DOS, 1991), statically recompiled.
#
# Run `py tools/lift.py FOLDER` first (FOLDER: your own copy of the game). The lifted C goes to
# work/civ/gen and is never committed.
#
#   cmake -B build -G "Visual Studio 17 2022" -A x64
#   cmake --build build --config Release
cmake_minimum_required(VERSION 3.20)
project(civ C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
option(BSTONE_TRACE "record lifted calls and enable BSTONE_WATCH (slow)" OFF)

# pcrecomp supplies the CPU model (runtime/recomp16/cpu.h) and codeblob.h the lifted C uses.
set(PCRECOMP_HOME "$ENV{PCRECOMP_HOME}" CACHE PATH "pcrecomp checkout")
if(NOT PCRECOMP_HOME)
    foreach(cand ../pcrecomp ../pcrecomp-main ../../pcrecomp ../../pcrecomp-main)
        if(EXISTS "${CMAKE_SOURCE_DIR}/${cand}/runtime/recomp16/codeblob.h")
            get_filename_component(PCRECOMP_HOME "${CMAKE_SOURCE_DIR}/${cand}" ABSOLUTE)
            break()
        endif()
    endforeach()
endif()
if(NOT EXISTS "${PCRECOMP_HOME}/runtime/recomp16/codeblob.h")
    message(FATAL_ERROR "pcrecomp not found: set PCRECOMP_HOME to a checkout of https://github.com/sp00nznet/pcrecomp")
endif()

if(NINTENDO_3DS)                        # bash tools/build3ds.sh
    file(GLOB lifted CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/work/civ/gen/*.c")
    add_executable(civ src/main.c src/machine.c src/dos.c src/vga.c src/audio.c src/x87.c src/host.c src/port3ds.c
        src/opl.cpp third_party/ymfm/ymfm_opl.cpp third_party/ymfm/ymfm_adpcm.cpp third_party/ymfm/ymfm_pcm.cpp ${lifted})
    target_include_directories(civ PRIVATE src work/civ/gen third_party/ymfm "${PCRECOMP_HOME}/runtime")
    target_compile_options(civ PRIVATE -O2 -w -fwrapv -fno-strict-aliasing -fsigned-char)
    target_link_libraries(civ PRIVATE citro2d citro3d ctru m)
    ctr_generate_smdh(civ.smdh NAME "Civilization" DESCRIPTION "The 1991 DOS game, recompiled" AUTHOR "sp00nznet")
    ctr_create_3dsx(civ SMDH civ.smdh)
    return()
endif()

if(MSVC)
    add_compile_options(/MP /W1 /wd4996 /wd4244 /wd4146 /wd4102 /wd4101 /wd4267 /wd4018 /wd4305 /bigobj)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    add_link_options(/STACK:16777216)   # lifted call chains are deep
    set(HOST_LIBS user32 gdi32 winmm)
else()
    if(NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE Release)
    endif()
    # 16-bit arithmetic wraps, and the lifted C aliases freely
    add_compile_options(-w -fwrapv -fno-strict-aliasing)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
    set(HOST_LIBS PkgConfig::SDL2 m)
    if(APPLE)
        add_link_options(-Wl,-stack_size,0x1000000)   # lifted call chains are deep
    endif()
endif()

add_library(ymfm STATIC
    third_party/ymfm/ymfm_opl.cpp third_party/ymfm/ymfm_adpcm.cpp third_party/ymfm/ymfm_pcm.cpp)
target_include_directories(ymfm PUBLIC third_party/ymfm)

set(RUNTIME src/main.c src/machine.c src/dos.c src/vga.c src/audio.c src/x87.c
            src/host.c src/window.c src/opl.cpp)
include("${PCRECOMP_HOME}/cmake/pcrecomp_present.cmake")

foreach(game civ)
    set(exe civ)
    set(gen "${CMAKE_SOURCE_DIR}/work/${game}/gen")
    if(EXISTS "${gen}/recomp_dispatch.c")
        file(GLOB lifted CONFIGURE_DEPENDS "${gen}/*.c")
        add_executable(${exe} WIN32 ${RUNTIME} ${lifted})
        target_include_directories(${exe} PRIVATE src "${gen}" "${PCRECOMP_HOME}/runtime")
        target_link_libraries(${exe} PRIVATE ymfm ${HOST_LIBS})
        pcrecomp_present(${exe})
        if(BSTONE_TRACE)
            target_compile_definitions(${exe} PRIVATE RECOMP_TRACE BSTONE_DEBUG)
            if(MSVC)
                target_compile_options(${exe} PRIVATE /Zi /Oy-)
                target_link_options(${exe} PRIVATE /DEBUG)
            endif()
        endif()
        if(MSVC)
            # a console subsystem exe that still opens a window: stdout stays useful
            set_target_properties(${exe} PROPERTIES WIN32_EXECUTABLE OFF)
        endif()
    else()
        message(STATUS "${exe}: no lifted code in work/${game}/gen -- run tools/lift.py ${game}")
    endif()
endforeach()
