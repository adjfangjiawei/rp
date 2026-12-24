cmake_minimum_required(VERSION 3.16)
project(rp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# 标准库用 rp 和 extern "cpp" 写成，由 rpembed 嵌入。后面列出的较大，另成一部分，用到时才解析；
# 基结构体所在的文件在前，C++ 部分只能使用排在前面的
set(RP_BASIC_LIBRARY 基础 压缩 数学 字符串 容器 JSON 时间 文件 工作簿)
set(RP_EXTRA_LIBRARY 网络 图像 界面 语法 插件)
list(TRANSFORM RP_BASIC_LIBRARY REPLACE "(.+)" "${CMAKE_SOURCE_DIR}/Library/\\1.rp")
list(TRANSFORM RP_EXTRA_LIBRARY REPLACE "(.+)" "${CMAKE_SOURCE_DIR}/Library/\\1.rp")
set(RP_EMBED_SOURCES ${CMAKE_SOURCE_DIR}/Source/Embed.cpp ${CMAKE_SOURCE_DIR}/Source/CppParser.cpp ${CMAKE_SOURCE_DIR}/Source/Error.cpp)
if(CMAKE_CROSSCOMPILING)
    # rpembed 在构建的机器上执行，不能用目标机器的编译器
    find_program(RP_HOST_CXX NAMES c++ g++ clang++ DOC "本机的 C++ 编译器" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    set(RP_EMBED ${CMAKE_BINARY_DIR}/rpembed)
    add_custom_command(OUTPUT ${RP_EMBED} COMMAND ${RP_HOST_CXX} -std=c++20 -O1 ${RP_EMBED_SOURCES} -o ${RP_EMBED}
        DEPENDS ${RP_EMBED_SOURCES} Source/Cpp.h Source/Value.h Source/Bridge.h VERBATIM)
else()
    add_executable(rpembed ${RP_EMBED_SOURCES})
    set(RP_EMBED rpembed)
endif()
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/LibrarySource.cpp ${CMAKE_BINARY_DIR}/LibraryNative.cpp
    COMMAND ${RP_EMBED} ${CMAKE_SOURCE_DIR}/Source/Bridge.h ${CMAKE_BINARY_DIR}/LibrarySource.cpp ${CMAKE_BINARY_DIR}/LibraryNative.cpp
        ${RP_BASIC_LIBRARY} -- ${RP_EXTRA_LIBRARY}
    DEPENDS ${RP_EMBED} Source/Bridge.h ${RP_BASIC_LIBRARY} ${RP_EXTRA_LIBRARY} VERBATIM)

# 运行时库，编译出的 LLVM IR 也与它链接，因此可用于位置无关的程序
add_library(rpruntime STATIC
    ${CMAKE_BINARY_DIR}/LibraryNative.cpp
    Source/Bytes.cpp
    Source/Cpp.cpp
    Source/CppParser.cpp
    Source/Error.cpp
    Source/Host.cpp
    Source/Runtime.cpp
    Source/RuntimeApi.cpp
    Source/Value.cpp
)
set_target_properties(rpruntime PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(rpruntime PUBLIC Source)
target_link_libraries(rpruntime PUBLIC ${CMAKE_DL_LIBS})  # 使用 HTTPS 时才加载系统的 OpenSSL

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
