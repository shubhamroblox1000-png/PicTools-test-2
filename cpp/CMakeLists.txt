cmake_minimum_required(VERSION 3.16)
project(pictools LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(pictools
    main.cpp
    image_ops.cpp
    passport.cpp
    compressor.cpp
    pdf_writer.cpp
    bg_remover.cpp
)

target_include_directories(pictools PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

if(EMSCRIPTEN)
    set_target_properties(pictools PROPERTIES
        OUTPUT_NAME "pictools"
        SUFFIX ".js"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../public/wasm"
    )

    target_compile_options(pictools PRIVATE -O3)
    target_link_options(pictools PRIVATE
        -O3
        --bind
        -sMODULARIZE=1
        -sEXPORT_ES6=1
        -sALLOW_MEMORY_GROWTH=1
        -sEXPORTED_RUNTIME_METHODS=["HEAPU8"]
    )
endif()
