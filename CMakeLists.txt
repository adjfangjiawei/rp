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
    Source/Cpp.cpp
    Source/CppBridge.cpp
    Source/Error.cpp
    Source/Library.cpp
    Source/Network.cpp
    Source/Pixels.cpp
    Source/Runtime.cpp
    Source/RuntimeApi.cpp
    Source/Value.cpp
)
set_target_properties(rpruntime PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(rpruntime PUBLIC Source)
target_link_libraries(rpruntime PUBLIC ${CMAKE_DL_LIBS})  # 使用 HTTPS 时才加载系统的 OpenSSL

# 用 rp 写成的标准库，嵌入解析器。后面列出的较大，另成一部分，用到时才解析；基结构体所在的文件在前
file(GLOB RP_BASIC_LIBRARY CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/Library/*.rp)
set(RP_EXTRA_LIBRARY)
foreach(name 网络 图像 界面 语法 插件)
    list(APPEND RP_EXTRA_LIBRARY ${CMAKE_SOURCE_DIR}/Library/${name}.rp)
endforeach()
list(REMOVE_ITEM RP_BASIC_LIBRARY ${RP_EXTRA_LIBRARY})
foreach(part BASIC EXTRA)
    set(RP_${part}_TEXT "")
    foreach(file ${RP_${part}_LIBRARY})
        file(READ ${file} content)
        # 单个字符串字面量的长度有限，分文件书写
        string(APPEND RP_${part}_TEXT "    std::string(R\"rplib(${content})rplib\") +\n")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${file})
    endforeach()
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/LibrarySource.cpp CONTENT
"#include \"Library.h\"

const std::string rp::librarySource =
@RP_BASIC_TEXT@    \"\";

const std::string rp::extraLibrarySource =
@RP_EXTRA_TEXT@    \"\";
" @ONLY)

add_library(rp STATIC
    ${CMAKE_BINARY_DIR}/LibrarySource.cpp
    Source/CodeGenerator.cpp
    Source/Frontend.cpp
    Source/Interpreter.cpp
    Source/Lexer.cpp
    Source/Parser.cpp
)
target_link_libraries(rp PUBLIC rpruntime)
if(NOT MSVC)
    target_compile_options(rpruntime PRIVATE -Wall -Wextra)
    target_compile_options(rp PRIVATE -Wall -Wextra)
endif()

find_package(Threads REQUIRED)
add_executable(rpc Source/main.cpp)
target_link_libraries(rpc PRIVATE rp Threads::Threads)

enable_testing()
add_executable(RpTests Tests/RpTests.cpp)
target_link_libraries(RpTests PRIVATE rp Threads::Threads)
add_test(NAME RpTests COMMAND RpTests ${CMAKE_SOURCE_DIR}/docs/语言特性.md)

# 有 clang 时，再把所有用例编译为 LLVM IR 执行，与解释执行的结果比较
find_program(RP_CLANG clang++ DOC "用来编译和链接 LLVM IR 的 clang++")
if(RP_CLANG)
    add_test(NAME RpLlvmTests COMMAND RpTests ${CMAKE_SOURCE_DIR}/docs/语言特性.md
        "\"${RP_CLANG}\" ${CMAKE_CXX_FLAGS}" $<TARGET_FILE:rpruntime>)
endif()
