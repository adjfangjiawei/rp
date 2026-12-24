cmake_minimum_required(VERSION 3.16)
project(rp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# 运行时库，编译出的 LLVM IR 也与它链接，因此可用于位置无关的程序
add_library(rpruntime STATIC
    Source/Bytes.cpp
    Source/Error.cpp
    Source/Library.cpp
    Source/Runtime.cpp
    Source/RuntimeApi.cpp
    Source/Value.cpp
)
set_target_properties(rpruntime PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(rpruntime PUBLIC Source)

# 用 rp 写成的标准库，嵌入解析器
file(GLOB RP_LIBRARY CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/Library/*.rp)
set(RP_LIBRARY_TEXT "")
foreach(file ${RP_LIBRARY})
    file(READ ${file} content)
    # 单个字符串字面量的长度有限，分文件书写
    string(APPEND RP_LIBRARY_TEXT "    std::string(R\"rplib(${content})rplib\") +\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${file})
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/LibrarySource.cpp CONTENT
"#include \"Library.h\"

const std::string rp::librarySource =
@RP_LIBRARY_TEXT@    \"\";
" @ONLY)

add_library(rp STATIC
    ${CMAKE_BINARY_DIR}/LibrarySource.cpp
    Source/CodeGenerator.cpp
    Source/Interpreter.cpp
    Source/Lexer.cpp
    Source/Parser.cpp
)
target_link_libraries(rp PUBLIC rpruntime)
if(NOT MSVC)
    target_compile_options(rpruntime PRIVATE -Wall -Wextra)
    target_compile_options(rp PRIVATE -Wall -Wextra)
endif()

add_executable(rpc Source/main.cpp)
target_link_libraries(rpc PRIVATE rp)

enable_testing()
find_package(Threads REQUIRED)
add_executable(RpTests Tests/RpTests.cpp)
target_link_libraries(RpTests PRIVATE rp Threads::Threads)
add_test(NAME RpTests COMMAND RpTests ${CMAKE_SOURCE_DIR}/docs/语言特性.md)

# 有 clang 时，再把所有用例编译为 LLVM IR 执行，与解释执行的结果比较
find_program(RP_CLANG clang++ DOC "用来编译和链接 LLVM IR 的 clang++")
if(RP_CLANG)
    add_test(NAME RpLlvmTests COMMAND RpTests ${CMAKE_SOURCE_DIR}/docs/语言特性.md
        "\"${RP_CLANG}\" ${CMAKE_CXX_FLAGS}" $<TARGET_FILE:rpruntime>)
endif()
