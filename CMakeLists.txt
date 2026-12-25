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
set(RP_EXTRA_LIBRARY 网络 图像 界面 插件 数据库)
list(TRANSFORM RP_BASIC_LIBRARY REPLACE "(.+)" "${CMAKE_SOURCE_DIR}/Library/\\1.rp")
list(TRANSFORM RP_EXTRA_LIBRARY REPLACE "(.+)" "${CMAKE_SOURCE_DIR}/Library/\\1.rp")
set(RP_EMBED_SOURCES ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Embed.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/CppParser.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Error.cpp)
if(CMAKE_CROSSCOMPILING)
    # rpembed 在构建的机器上执行，不能用目标机器的编译器
    find_program(RP_HOST_CXX NAMES c++ g++ clang++ DOC "本机的 C++ 编译器" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    set(RP_EMBED ${CMAKE_BINARY_DIR}/rpembed)
    add_custom_command(OUTPUT ${RP_EMBED} COMMAND ${RP_HOST_CXX} -std=c++20 -O1 -I${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime ${RP_EMBED_SOURCES} -o ${RP_EMBED}
        DEPENDS ${RP_EMBED_SOURCES} Source/Frontend/Runtime/Cpp.h Source/Frontend/Runtime/Value.h Source/Frontend/Runtime/Bridge.h VERBATIM)
else()
    add_executable(rpembed ${RP_EMBED_SOURCES})
    target_include_directories(rpembed PRIVATE Source/Frontend/Runtime)
    set(RP_EMBED rpembed)
endif()
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/LibrarySource.cpp ${CMAKE_BINARY_DIR}/LibraryNative.cpp
    COMMAND ${RP_EMBED} ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Bridge.h ${CMAKE_BINARY_DIR}/LibrarySource.cpp ${CMAKE_BINARY_DIR}/LibraryNative.cpp
        ${RP_BASIC_LIBRARY} -- ${RP_EXTRA_LIBRARY}
    DEPENDS ${RP_EMBED} Source/Frontend/Runtime/Bridge.h ${RP_BASIC_LIBRARY} ${RP_EXTRA_LIBRARY} VERBATIM)

# 编译程序时，运行时是随程序一起编译的源码（没有单独的运行时库）：生成时把它们嵌入，链接程序时写出并编译
set(RP_RUNTIME_SOURCES
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Bridge.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Bytes.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Compiled.h
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Cpp.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Error.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Library.h
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/LiveOutput.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Path.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Process.h
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Runtime.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Value.h
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Bytes.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Cpp.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/CppParser.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Error.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Host.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Process.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Runtime.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/RuntimeApi.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Runtime/Value.cpp
    ${CMAKE_BINARY_DIR}/LibraryNative.cpp)
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/RuntimeSource.cpp
    COMMAND ${RP_EMBED} --runtime ${CMAKE_BINARY_DIR}/RuntimeSource.cpp ${RP_RUNTIME_SOURCES}
    DEPENDS ${RP_EMBED} ${RP_RUNTIME_SOURCES} VERBATIM)

# 运行时：编译出的程序运行时需要的代码。编译 rpc 时供 rpc 自己运行使用；
# 编译用户程序时，后端把上面的源码（RP_RUNTIME_SOURCES）当作普通代码编进程序，不再有单独的运行时库文件
add_library(rpruntime STATIC
    ${CMAKE_BINARY_DIR}/LibraryNative.cpp
    Source/Frontend/Runtime/Bytes.cpp
    Source/Frontend/Runtime/Cpp.cpp
    Source/Frontend/Runtime/CppParser.cpp
    Source/Frontend/Runtime/Error.cpp
    Source/Frontend/Runtime/Host.cpp
    Source/Frontend/Runtime/Process.cpp
    Source/Frontend/Runtime/Runtime.cpp
    Source/Frontend/Runtime/RuntimeApi.cpp
    Source/Frontend/Runtime/Value.cpp
)
set_target_properties(rpruntime PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(rpruntime PUBLIC Source/Frontend/Runtime)
target_link_libraries(rpruntime PUBLIC ${CMAKE_DL_LIBS})  # 使用 HTTPS 时才加载系统的 OpenSSL

find_package(Threads REQUIRED)

# 标准库中用 rp 写的部分，编译时才用到
add_library(rplibrary STATIC ${CMAKE_BINARY_DIR}/LibrarySource.cpp)
target_link_libraries(rplibrary PUBLIC rpruntime)

# 用 C++ 写的前端：把 rp 的源码变成 LLVM IR，或者解释执行
add_library(rp STATIC
    Source/Frontend/Cpp/CodeGenerator.cpp
    Source/Frontend/Cpp/Interpreter.cpp
    Source/Frontend/Cpp/Lexer.cpp
    Source/Frontend/Cpp/Parser.cpp
)
target_include_directories(rp PUBLIC Source/Frontend/Cpp)
target_link_libraries(rp PUBLIC rplibrary Threads::Threads)

# 后端：用 LLVM 把 IR 编译为机器码。两个版本的 rpc 共用
option(RP_LLVM "把 LLVM 链接进 rpc，使它能够编译；没有时只能解释执行" ON)
add_library(rpbackend STATIC Source/Backend/Compile.cpp Source/Backend/Link.cpp ${CMAKE_BINARY_DIR}/RuntimeSource.cpp)
target_include_directories(rpbackend PUBLIC Source/Backend)
target_link_libraries(rpbackend PUBLIC rpruntime)
if(RP_LLVM)
    if(CMAKE_CROSSCOMPILING AND NOT LLVM_DIR)
        message(FATAL_ERROR "交叉编译时把 LLVM 链接进来必须用 -DLLVM_DIR=目录 指定为目标架构编译的 LLVM（见 Android/llvm/build.sh），避免误用本机的 LLVM；"
            "用不到时可以加上 -DRP_LLVM=OFF")
    endif()
    find_package(LLVM CONFIG)
    if(NOT LLVM_FOUND)
        message(FATAL_ERROR "没有找到 LLVM 15 或更高版本的开发文件。在 Debian、Ubuntu 上安装 llvm-dev，或用 -DLLVM_DIR=目录 指定 LLVMConfig.cmake 所在的目录；"
            "不需要编译、只解释执行时可以加上 -DRP_LLVM=OFF")
    endif()
    message(STATUS "LLVM ${LLVM_PACKAGE_VERSION}：${LLVM_DIR}")
    target_include_directories(rpbackend SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
    target_compile_definitions(rpbackend PRIVATE RP_LLVM)
    if(LLVM_LINK_LLVM_DYLIB)
        set(RP_LLVM_LIBRARIES LLVM)  # 动态库，如安卓上的 libLLVM.so，安装时随可执行文件分发
    elseif(LLVM_NATIVE_ARCH IN_LIST LLVM_AVAILABLE_LIBS OR TARGET LLVM${LLVM_NATIVE_ARCH}CodeGen)
        llvm_map_components_to_libnames(RP_LLVM_LIBRARIES irreader ${LLVM_NATIVE_ARCH}CodeGen)
    else()
        set(RP_LLVM_LIBRARIES LLVM)  # 只有动态库
    endif()
    target_link_libraries(rpbackend PRIVATE ${RP_LLVM_LIBRARIES})
endif()

if(NOT MSVC)
    foreach(target rpruntime rplibrary rp rpbackend)
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endforeach()
endif()

# 编译出的程序是动态库，使用执行它的程序中的 rp_*
set(RP_EXPORTS ${CMAKE_BINARY_DIR}/exports.txt)
file(WRITE ${RP_EXPORTS} "{ rp_*; };\n")
function(rp_exports target)
    target_link_options(${target} PRIVATE -Wl,--dynamic-list=${RP_EXPORTS})
endfunction()

# rpc：用 C++ 写的版本
add_executable(rpc Source/Frontend/Cpp/Main.cpp)
target_link_libraries(rpc PRIVATE rp rpbackend)
rp_exports(rpc)
add_executable(rprun Source/Frontend/Runtime/Run.cpp)
target_link_libraries(rprun PRIVATE rpruntime Threads::Threads)
rp_exports(rprun)

# rpc-rp：用 rp 写的版本，不含 C++ 写的前端。先由 rpc 编译出 rpc-rp0，再由 rpc-rp0 编译出 rpc-rp，因此它是由自己编译的。
# 没有把 LLVM 链接进来时，IR 由 clang++ 编译。交叉编译时用 -DRP_BOOT= 指定在本机执行的、已由自己编译过的 rpc-rp，
# 它生成 IR，目标架构的 clang++ 把 IR 编译成目标文件（Android/build.sh 正是这样把 rpc-rp 编译到手机上）
file(GLOB RP_COMPILER CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/*.rp)
set(RP_COMPILER_MAIN ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/编译器.rp)
set(RP_COMPILER_NATIVE ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/接口.rp)
find_program(RP_CLANG clang++ DOC "用来编译 LLVM IR 的 clang++，没有把 LLVM 链接进 rpc 时使用")
if(CMAKE_CROSSCOMPILING)
    set(RP_BOOT "" CACHE FILEPATH "在本机执行的 rpc-rp（已由自己编译过的），用来生成 IR 并编译目标架构的 rpc-rp")
    if(NOT RP_IR_COMPILER)
        set(RP_IR_COMPILER ${CMAKE_CXX_COMPILER})
        if(CMAKE_CXX_COMPILER_TARGET)
            list(APPEND RP_IR_COMPILER --target=${CMAKE_CXX_COMPILER_TARGET})
        elseif(ANDROID_ABI)
            # NDK 的工具链没有设置 CMAKE_CXX_COMPILER_TARGET 时，按架构得到目标，如 aarch64-linux-android24
            set(RP_ANDROID_API 24)
            if(ANDROID_PLATFORM)
                string(REGEX REPLACE "android-" "" RP_ANDROID_API "${ANDROID_PLATFORM}")
            endif()
            if(ANDROID_ABI STREQUAL "arm64-v8a")
                list(APPEND RP_IR_COMPILER --target=aarch64-linux-android${RP_ANDROID_API})
            elseif(ANDROID_ABI STREQUAL "armeabi-v7a")
                list(APPEND RP_IR_COMPILER --target=armv7a-linux-androideabi${RP_ANDROID_API})
            elseif(ANDROID_ABI STREQUAL "x86_64")
                list(APPEND RP_IR_COMPILER --target=x86_64-linux-android${RP_ANDROID_API})
            endif()
        endif()
    endif()
else()
    set(RP_BOOT rpc)
    set(RP_IR_COMPILER ${RP_CLANG})
endif()
# 由 compiler 编译 rp 程序 main，其中 C++ 的函数在 natives 各个文件中
function(add_rp_program target compiler main)
    set(ir ${CMAKE_BINARY_DIR}/${target}.ll)
    set(object ${CMAKE_BINARY_DIR}/${target}.o)
    set(native ${CMAKE_BINARY_DIR}/${target}.cpp)
    add_custom_command(OUTPUT ${ir} COMMAND ${compiler} ${main} -o ${ir} DEPENDS ${compiler} ${main} ${RP_COMPILER} VERBATIM)
    if(RP_LLVM AND NOT CMAKE_CROSSCOMPILING)
        add_custom_command(OUTPUT ${object} COMMAND ${compiler} ${main} -O2 -o ${object} DEPENDS ${ir} VERBATIM)
    else()
        add_custom_command(OUTPUT ${object} COMMAND ${RP_IR_COMPILER} -w -O2 -fPIC -c ${ir} -o ${object} DEPENDS ${ir} VERBATIM)
    endif()
    add_custom_command(OUTPUT ${native} COMMAND ${RP_EMBED} --program ${native} ${ARGN} DEPENDS ${RP_EMBED} ${ARGN} VERBATIM)
    add_executable(${target} ${object} ${native})
    set_target_properties(${target} PROPERTIES LINKER_LANGUAGE CXX)
    target_link_libraries(${target} PRIVATE rplibrary rpbackend Threads::Threads)
    rp_exports(${target})
endfunction()
if(RP_BOOT AND ((RP_LLVM AND NOT CMAKE_CROSSCOMPILING) OR RP_IR_COMPILER))
    if(CMAKE_CROSSCOMPILING)
        add_rp_program(rpc-rp ${RP_BOOT} ${RP_COMPILER_MAIN} ${RP_COMPILER_NATIVE})
    else()
        add_rp_program(rpc-rp0 rpc ${RP_COMPILER_MAIN} ${RP_COMPILER_NATIVE})
        add_rp_program(rpc-rp rpc-rp0 ${RP_COMPILER_MAIN} ${RP_COMPILER_NATIVE})
    endif()
else()
    if(CMAKE_CROSSCOMPILING)
        message(STATUS "交叉编译时没有指定 -DRP_BOOT=本机执行过的 rpc-rp，不构建目标架构的 rpc-rp")
    else()
        message(STATUS "没有编译 IR 的工具，不构建用 rp 写的 rpc-rp")
    endif()
endif()

enable_testing()
add_executable(RpTests Tests/RpTests.cpp)
target_link_libraries(RpTests PRIVATE rp rpbackend)
target_compile_definitions(RpTests PRIVATE RP_SOURCE="${CMAKE_SOURCE_DIR}")
rp_exports(RpTests)
set(RP_COMPARE -)
if(TARGET rpc-rp0)
    # 用 rp 写的版本生成各个用例的 IR，供 RpTests 与 C++ 写的版本比较
    add_rp_program(RpCompare rpc-rp ${CMAKE_SOURCE_DIR}/Tests/对比.rp ${RP_COMPILER_NATIVE} ${CMAKE_SOURCE_DIR}/Tests/对比.rp)
    set(RP_COMPARE $<TARGET_FILE:RpCompare>)
    # 自己编译自己，结果不变
    add_test(NAME RpBootstrap COMMAND ${CMAKE_COMMAND} -E compare_files ${CMAKE_BINARY_DIR}/rpc-rp0.ll ${CMAKE_BINARY_DIR}/rpc-rp.ll)
endif()
add_test(NAME RpTests COMMAND RpTests ${CMAKE_SOURCE_DIR}/docs/语言特性.md ${RP_COMPARE})

# 再把所有用例编译执行，与解释执行的结果比较
if(RP_LLVM)
    add_test(NAME RpCompiledTests COMMAND RpTests ${CMAKE_SOURCE_DIR}/docs/语言特性.md - $<TARGET_FILE:rprun>)
endif()
