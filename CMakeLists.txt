cmake_minimum_required(VERSION 3.16)
project(rp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

add_library(rp STATIC
    Source/Interpreter.cpp
    Source/Lexer.cpp
    Source/Parser.cpp
    Source/Value.cpp
)
target_include_directories(rp PUBLIC Source)
if(NOT MSVC)
    target_compile_options(rp PRIVATE -Wall -Wextra)
endif()

add_executable(rpc Source/main.cpp)
target_link_libraries(rpc PRIVATE rp)

enable_testing()
add_executable(RpTests Tests/RpTests.cpp)
target_link_libraries(RpTests PRIVATE rp)
add_test(NAME RpTests COMMAND RpTests ${CMAKE_SOURCE_DIR}/docs/语言特性.md)
