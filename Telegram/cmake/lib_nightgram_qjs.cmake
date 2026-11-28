# This file is part of NightGram Desktop (based on AyuGram / Telegram Desktop).

add_library(lib_nightgram_qjs STATIC)
init_target(lib_nightgram_qjs)

add_library(nightgram::lib_qjs ALIAS lib_nightgram_qjs)

set(nightgram_qjs_loc ${src_loc}/nightgram/libs/quickjs)

nice_target_sources(lib_nightgram_qjs ${nightgram_qjs_loc}
PRIVATE
    dtoa.c
    dtoa.h
    libregexp.c
    libregexp.h
    libregexp-opcode.h
    libunicode.c
    libunicode.h
    libunicode-table.h
    quickjs.c
    quickjs.h
    quickjs-atom.h
    quickjs-c-atomics.h
    quickjs-opcode.h
    cutils.h
    list.h
    builtin-array-fromasync.h
    builtin-iterator-zip.h
    builtin-iterator-zip-keyed.h
)

set_target_properties(lib_nightgram_qjs PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
)

target_compile_definitions(lib_nightgram_qjs
PRIVATE
    QUICKJS_NG_BUILD
    _GNU_SOURCE
)

if (WIN32)
    target_compile_definitions(lib_nightgram_qjs
    PRIVATE
        WIN32_LEAN_AND_MEAN
        _WIN32_WINNT=0x0601
    )
    if (MSVC)
        target_compile_options(lib_nightgram_qjs
        PRIVATE
            /experimental:c11atomics
            /wd4018
            /wd4061
            /wd4100
            /wd4200
            /wd4242
            /wd4244
            /wd4245
            /wd4267
            /wd4388
            /wd4389
            /wd4996
        )
    endif()
else()
    find_package(Threads REQUIRED)
    target_link_libraries(lib_nightgram_qjs
    PRIVATE
        m
        Threads::Threads
    )
endif()

target_include_directories(lib_nightgram_qjs
PUBLIC
    ${nightgram_qjs_loc}
)
