# Minimal Canvas mod build.  Output: libenergydemo.so (arm64-v8a).
#
# Configure (uses the same NDK the main project uses):
#   cmake -B build -S . \
#     -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
#     -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=26
#   cmake --build build
cmake_minimum_required(VERSION 3.22.1)
project(energydemo CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# main.cpp (the only first-party source) sits at the repo root.  Everything
# under src/ is vendored from Canvas: the SDK headers and the prebuilt lib.
set(SRC_DIR     ${CMAKE_SOURCE_DIR}/src)
set(CONFIG_JSON ${CMAKE_SOURCE_DIR}/config.json)
# Prebuilt Canvas SDK library — provides ImGui, CipherHook, CipherUtils, etc.
set(CIPHER_PATH ${SRC_DIR}/libciphered.so)

add_library(energydemo SHARED
        main.cpp
        src/Utils/artpatch/artpatch.c   # pulled in by Cipher.h's hook machinery
        src/Utils/artpatch/procutils.c
)

# ImGui and Canvas headers are header-only here; their symbols resolve at load
# time against libciphered.so (same as the full mod — no ImGui .cpp compiled).
# main.cpp's `includes/...` paths resolve against the -I${SRC_DIR} below, so the
# file builds the same wherever it lives.
target_include_directories(energydemo PRIVATE
        ${SRC_DIR}
        SYSTEM
        ${SRC_DIR}/Utils
        ${SRC_DIR}/includes
)

find_library(log-lib log)
target_link_libraries(energydemo ${CIPHER_PATH} ${log-lib})

# Strip debug info + unneeded symbols.  The NDK toolchain compiles with -g even
# in Release, so an unstripped .so is ~6 MB (mostly DWARF); stripping drops it
# to ~0.9 MB.  Runs BEFORE the objcopy below so the .config section we add next
# survives (strip would otherwise discard that non-allocated section).
add_custom_command(TARGET energydemo POST_BUILD
        COMMAND ${CMAKE_STRIP} --strip-unneeded $<TARGET_FILE:energydemo>
)

# Canvas reads mod metadata from a .config ELF section (config.json).  Staple
# it on after linking.  (An optional .icon section can carry a mod-list
# thumbnail; Canvas treats it as optional, so this template omits it.)
add_custom_command(TARGET energydemo POST_BUILD
        COMMAND ${CMAKE_OBJCOPY}
        ARGS
        --add-section .config=${CONFIG_JSON}
        --set-section-flags .config=readonly,contents,data
        $<TARGET_FILE:energydemo>
)
