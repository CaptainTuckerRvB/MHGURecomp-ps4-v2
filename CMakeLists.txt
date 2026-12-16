cmake_minimum_required(VERSION 3.24)

# Resolve ps4-kit root (defaults to ~/ps4-kit if PS4_KIT_DIR is unset)
if(DEFINED ENV{PS4_KIT_DIR} AND NOT "$ENV{PS4_KIT_DIR}" STREQUAL "")
    set(PS4_KIT_DIR "$ENV{PS4_KIT_DIR}" CACHE PATH "Path to ps4-kit installation")
else()
    set(PS4_KIT_DIR "$ENV{HOME}/ps4-kit" CACHE PATH "Path to ps4-kit installation")
endif()

set(PS4_KIT_TOOLCHAIN "${PS4_KIT_DIR}/toolchain/ps4-kit-toolchain.cmake")
set(PS4_KIT_HELPERS "${PS4_KIT_DIR}/ps4-kit.cmake")
if(EXISTS "${PS4_KIT_TOOLCHAIN}" AND EXISTS "${PS4_KIT_HELPERS}")
    # Must be set before project() so CMake loads Clang 21 + libc++ 21 for PS4.
    set(CMAKE_TOOLCHAIN_FILE "${PS4_KIT_TOOLCHAIN}" CACHE FILEPATH "")
    set(PS4_KIT_AVAILABLE TRUE)
else()
    set(PS4_KIT_AVAILABLE FALSE)
    message(STATUS "ps4-kit not found at ${PS4_KIT_DIR}; configuring source layout without its toolchain")
endif()

project(MHGURecompPS4 LANGUAGES C CXX ASM)

set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(DEFINED ENV{MHGU_RECOMP_DIR} AND NOT "$ENV{MHGU_RECOMP_DIR}" STREQUAL "")
    set(MHGU_RECOMP_DIR "$ENV{MHGU_RECOMP_DIR}" CACHE PATH "Pinned MHGURecomp upstream checkout")
else()
    set(MHGU_RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/MHGURecomp" CACHE PATH "Pinned MHGURecomp upstream checkout")
endif()

if(PS4_KIT_AVAILABLE)
    # Load ps4-kit helper macros (ps4_kit_link_mesa, ps4_kit_app, etc.)
    include("${PS4_KIT_HELPERS}")
endif()

# Target PS4 AMD Jaguar (Liverpool) architecture
add_compile_options(
    -march=btver2
    -mtune=btver2
    -O2
    -ffunction-sections
    -fdata-sections
)

add_compile_definitions(
    PLATFORM_PS4=1
    SUPPORT_HDR=0
    GAMELIB_ID=\"ps4-dev\"
    MHGU_DATA_DIR="/data/mhgu"
    MHGU_MODULE_PATH="/data/mhgu/mhgugame.so"
)

# PS4-compatible code already ported. PS5-derived video, input, audio, IME, and
# startup sources are intentionally excluded until their PS4 replacements exist.
set(PS4_PLATFORM_SOURCES
    ps4/filesystem.c
    ps4/module_loader.cpp
    ps4/shims.c
    ps4/watchdog_ps4.c
)

set(PS4_UNPORTED_SOURCES
    ps4/ime_ps5.c
    ps4/main_ps5.c
    ps4/native_platform.c
    ps4/platform_ps5.c
    ps4/vulkan_surface_ps5.c
)
message(STATUS "PS5-derived platform files still requiring PS4 ports: ${PS4_UNPORTED_SOURCES}")

foreach(runtime_source main.c gamelib.c)
    if(EXISTS "${MHGU_RECOMP_DIR}/runtime/${runtime_source}")
        list(APPEND PS4_PLATFORM_SOURCES "${MHGU_RECOMP_DIR}/runtime/${runtime_source}")
    else()
        message(STATUS "Upstream runtime/${runtime_source} not found; run scripts/fetch-upstream.sh")
    endif()
endforeach()

add_executable(MHGURecompPS4
    ${PS4_PLATFORM_SOURCES}
)

target_include_directories(MHGURecompPS4 PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/ps4
)

if(EXISTS "${MHGU_RECOMP_DIR}/runtime/platform.h")
    target_include_directories(MHGURecompPS4 PRIVATE
        "${MHGU_RECOMP_DIR}/runtime"
        "${CMAKE_CURRENT_SOURCE_DIR}/helper/recomp/include"
    )
else()
    message(STATUS "MHGURecomp runtime not found; run scripts/fetch-upstream.sh")
endif()

target_compile_options(MHGURecompPS4 PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
)

if(PS4_KIT_AVAILABLE)
    # Link ps4-kit Mesa RADV and package the PS4 title when those helpers exist.
    if(COMMAND ps4_kit_link_mesa)
        ps4_kit_link_mesa(MHGURecompPS4)
    else()
        message(WARNING "ps4-kit does not define ps4_kit_link_mesa")
    endif()

    target_link_libraries(MHGURecompPS4 PRIVATE
        SceLibcInternal
        SceKernel
        SceVideoOut
        SceAudioOut
        ScePad
        SceImeDialog
        SceNet
        SceSysmodule
        SceUserService
    )

    if(COMMAND ps4_kit_app)
        ps4_kit_app(MHGURecompPS4
            TITLE_ID "CUSA99888"
            TITLE "MHGURecomp PS4"
            VERSION "01.00"
            ICON "${CMAKE_CURRENT_SOURCE_DIR}/ps4/sce_sys/icon0.png"
        )
    else()
        message(WARNING "ps4-kit does not define ps4_kit_app")
    endif()
endif()
