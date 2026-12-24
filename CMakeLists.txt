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
set(RP_EXTRA_LIBRARY 网络 图像 界面 插件)
list(TRANSFORM RP_BASIC_LIBRARY REPLACE "(.+)" "${CMAKE_SOURCE_DIR}/Library/\\1.rp")
list(TRANSFORM RP_EXTRA_LIBRARY REPLACE "(.+)" "${CMAKE_SOURCE_DIR}/Library/\\1.rp")
# 用 rp 写的前端，同样嵌入程序，由 --rp-frontend 启用
set(RP_FRONTEND 切分 词法 树 语法)
list(TRANSFORM RP_FRONTEND REPLACE "(.+)" "${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/\\1.rp")
set(RP_EMBED_SOURCES ${CMAKE_SOURCE_DIR}/Source/Tool/Embed.cpp ${CMAKE_SOURCE_DIR}/Source/Runtime/CppParser.cpp ${CMAKE_SOURCE_DIR}/Source/Runtime/Error.cpp)
if(CMAKE_CROSSCOMPILING)
    # rpembed 在构建的机器上执行，不能用目标机器的编译器
    find_program(RP_HOST_CXX NAMES c++ g++ clang++ DOC "本机的 C++ 编译器" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    set(RP_EMBED ${CMAKE_BINARY_DIR}/rpembed)
    add_custom_command(OUTPUT ${RP_EMBED} COMMAND ${RP_HOST_CXX} -std=c++20 -O1 -I${CMAKE_SOURCE_DIR}/Source/Runtime ${RP_EMBED_SOURCES} -o ${RP_EMBED}
        DEPENDS ${RP_EMBED_SOURCES} Source/Runtime/Cpp.h Source/Runtime/Value.h Source/Runtime/Bridge.h VERBATIM)
else()
    add_executable(rpembed ${RP_EMBED_SOURCES})
    target_include_directories(rpembed PRIVATE Source/Runtime)
    set(RP_EMBED rpembed)
endif()
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/LibrarySource.cpp ${CMAKE_BINARY_DIR}/LibraryNative.cpp
    COMMAND ${RP_EMBED} ${CMAKE_SOURCE_DIR}/Source/Runtime/Bridge.h ${CMAKE_BINARY_DIR}/LibrarySource.cpp ${CMAKE_BINARY_DIR}/LibraryNative.cpp
        ${RP_BASIC_LIBRARY} -- ${RP_EXTRA_LIBRARY} -- ${RP_FRONTEND}
    DEPENDS ${RP_EMBED} Source/Runtime/Bridge.h ${RP_BASIC_LIBRARY} ${RP_EXTRA_LIBRARY} ${RP_FRONTEND} VERBATIM)

# 运行时库，编译出的 LLVM IR 也与它链接，因此可用于位置无关的程序
add_library(rpruntime STATIC
    ${CMAKE_BINARY_DIR}/LibraryNative.cpp
    Source/Runtime/Bytes.cpp
    Source/Runtime/Cpp.cpp
    Source/Runtime/CppParser.cpp
    Source/Runtime/Error.cpp
    Source/Runtime/Host.cpp
    Source/Runtime/Runtime.cpp
    Source/Runtime/RuntimeApi.cpp
    Source/Runtime/Value.cpp
)
set_target_properties(rpruntime PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(rpruntime PUBLIC Source/Runtime Source/Frontend)
target_link_libraries(rpruntime PUBLIC ${CMAKE_DL_LIBS})  # 使用 HTTPS 时才加载系统的 OpenSSL

find_package(Threads REQUIRED)
add_library(rp STATIC
    ${CMAKE_BINARY_DIR}/LibrarySource.cpp
    Source/Backend/CodeGenerator.cpp
    Source/Backend/Interpreter.cpp
    Source/Frontend/Cpp/Lexer.cpp
    Source/Frontend/Cpp/Parser.cpp
    Source/Frontend/Frontend.cpp
    Source/Frontend/Tree.cpp
)
target_include_directories(rp PUBLIC Source/Frontend/Cpp Source/Backend)
target_link_libraries(rp PUBLIC rpruntime Threads::Threads)
if(NOT MSVC)
    target_compile_options(rpruntime PRIVATE -Wall -Wextra)
    target_compile_options(rp PRIVATE -Wall -Wextra)
endif()

add_executable(rpc Source/Tool/main.cpp)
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
