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
set(RP_EMBED_SOURCES ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Embed.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/CppParser.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Error.cpp)
if(CMAKE_CROSSCOMPILING)
    # rpembed 在构建的机器上执行，不能用目标机器的编译器
    find_program(RP_HOST_CXX NAMES c++ g++ clang++ DOC "本机的 C++ 编译器" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    set(RP_EMBED ${CMAKE_BINARY_DIR}/rpembed)
    add_custom_command(OUTPUT ${RP_EMBED} COMMAND ${RP_HOST_CXX} -std=c++20 -O1 -I${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp -I${CMAKE_SOURCE_DIR}/Source/Backend ${RP_EMBED_SOURCES} -o ${RP_EMBED}
        DEPENDS ${RP_EMBED_SOURCES} Source/Frontend/Cpp/Cpp.h Source/Frontend/Cpp/Value.h Source/Frontend/Cpp/Bridge.h VERBATIM)
else()
    add_executable(rpembed ${RP_EMBED_SOURCES})
    target_include_directories(rpembed PRIVATE Source/Frontend/Cpp Source/Backend)
    set(RP_EMBED rpembed)
endif()
# C++ 前端的支持代码（解释执行时用；编译用户程序时前端把它生成好的 IR 交给后端一起编译）：
# 没有单独的 Runtime 目录和运行时库。构建时用 clang++ 把这些源文件编成 LLVM IR，嵌入编译器二进制。
set(RP_CPP_SUPPORT_SOURCES
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bytes.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Cpp.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/CppParser.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Error.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Host.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Runtime.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/RuntimeApi.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Value.cpp)
set(RP_CPP_SUPPORT_HEADERS
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bridge.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bytes.h
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Compiled.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Cpp.h
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Error.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Library.h
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/LiveOutput.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Path.h
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Runtime.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/SupportIR.h
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Value.h ${CMAKE_SOURCE_DIR}/Source/Backend/Process.h)
find_program(RP_EMIT_CLANG NAMES clang++ clang DOC "用来把 C++ 支持代码编成 LLVM IR 的 clang++")
if(NOT RP_EMIT_CLANG AND RP_CLANG)
    set(RP_EMIT_CLANG ${RP_CLANG})
endif()
set(RP_SUPPORT_IR_FILES)
if(RP_EMIT_CLANG)
    foreach(source IN LISTS RP_CPP_SUPPORT_SOURCES)
        get_filename_component(name ${source} NAME_WE)
        set(ir ${CMAKE_BINARY_DIR}/support/${name}.ll)
        list(APPEND RP_SUPPORT_IR_FILES ${ir})
        add_custom_command(OUTPUT ${ir}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/support
            COMMAND ${RP_EMIT_CLANG} -std=c++20 -O0 -w -emit-llvm -S -I${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp -I${CMAKE_SOURCE_DIR}/Source/Backend ${source} -o ${ir}
            DEPENDS ${source} ${RP_CPP_SUPPORT_HEADERS} VERBATIM)
    endforeach()
endif()
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/SupportIR.cpp
    COMMAND ${RP_EMBED} --support-ir ${CMAKE_BINARY_DIR}/SupportIR.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bridge.h ${RP_SUPPORT_IR_FILES}
    DEPENDS ${RP_EMBED} ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bridge.h ${RP_SUPPORT_IR_FILES} VERBATIM)

find_package(Threads REQUIRED)

# 用 C++ 写的前端：把 rp 的源码变成 LLVM IR，或者解释执行
add_library(rp STATIC
    Source/Frontend/Cpp/CodeGenerator.cpp
    Source/Frontend/Cpp/Interpreter.cpp
    Source/Frontend/Cpp/Lexer.cpp
    Source/Frontend/Cpp/Parser.cpp
    Source/Frontend/Cpp/Bytes.cpp
    Source/Frontend/Cpp/Cpp.cpp
    Source/Frontend/Cpp/CppParser.cpp
    Source/Frontend/Cpp/Error.cpp
    Source/Frontend/Cpp/Host.cpp
    Source/Frontend/Cpp/Runtime.cpp
    Source/Frontend/Cpp/RuntimeApi.cpp
    Source/Frontend/Cpp/Value.cpp
    ${CMAKE_BINARY_DIR}/SupportIR.cpp
)
set_target_properties(rp PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(rp PUBLIC Source/Frontend/Cpp)
target_include_directories(rp PRIVATE Source/Backend)
target_link_libraries(rp PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
target_precompile_headers(rp PRIVATE Source/Frontend/Cpp/Pch.h)

# 后端：用 LLVM 把 IR 编译为机器码。两个版本的 rpc 共用
option(RP_LLVM "把 LLVM 链接进 rpc，使它能够编译；没有时只能解释执行" ON)
add_library(rpbackend STATIC Source/Backend/Compile.cpp Source/Backend/Link.cpp Source/Backend/Process.cpp)
target_include_directories(rpbackend PUBLIC Source/Backend)
target_precompile_headers(rpbackend PRIVATE Source/Backend/Pch.h)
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
    foreach(target rp rpbackend)
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endforeach()
endif()

# 编译出的程序是动态库，使用执行它的程序中的 rp_*
set(RP_EXPORTS ${CMAKE_BINARY_DIR}/exports.txt)
file(WRITE ${RP_EXPORTS} "{ rp_*; _ZN2rp*; _ZNK2rp*; _ZGV*; _ZTV*; _ZTI*; _ZTS*; _ZTT*; };\n")
set(RP_EXPORTS_VERSION ${CMAKE_BINARY_DIR}/exports-version.txt)
file(WRITE ${RP_EXPORTS_VERSION} "{ global: rp_*; _ZN2rp*; _ZNK2rp*; _ZGV*; _ZTV*; _ZTI*; _ZTS*; _ZTT*; local: *; };\n")
# 探测链接器是否支持 --dynamic-list（zig 的链接器不支持，改用版本脚本达到同样限制）
set(RP_DYNAMIC_LIST_OK ON)
if(NOT CMAKE_CROSSCOMPILING)
    file(WRITE ${CMAKE_BINARY_DIR}/rp-probe.cpp "int main() { return 0; }\n")
    execute_process(COMMAND ${CMAKE_CXX_COMPILER} ${CMAKE_CXX_COMPILER_ARG1} -std=c++20 ${CMAKE_BINARY_DIR}/rp-probe.cpp
                    -Wl,--dynamic-list=${RP_EXPORTS} -o ${CMAKE_BINARY_DIR}/rp-probe
                    OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE _rp_probe)
    if(NOT _rp_probe EQUAL 0)
        set(RP_DYNAMIC_LIST_OK OFF)
    endif()
endif()
function(rp_exports target)
    if(RP_DYNAMIC_LIST_OK)
        target_link_options(${target} PRIVATE -Wl,--dynamic-list=${RP_EXPORTS})
    else()
        target_link_options(${target} PRIVATE -Wl,--export-dynamic -Wl,--version-script=${RP_EXPORTS_VERSION})
    endif()
endfunction()

# rpc：用 C++ 写的版本
add_executable(rpc Source/Frontend/Cpp/Main.cpp)
target_precompile_headers(rpc PRIVATE Source/Frontend/Cpp/Pch.h)
target_link_libraries(rpc PRIVATE rp rpbackend)
rp_exports(rpc)
add_executable(rprun Source/Frontend/Cpp/Run.cpp)
target_precompile_headers(rprun PRIVATE Source/Frontend/Cpp/Pch.h)
target_link_libraries(rprun PRIVATE rp rpbackend Threads::Threads)
rp_exports(rprun)

# rpc-rp：用 rp 写的版本，不含 C++ 写的前端。先由 rpc 编译出 rpc-rp0，再由 rpc-rp0 编译出 rpc-rp，因此它是由自己编译的。
# 没有把 LLVM 链接进来时，IR 由 clang++ 编译。交叉编译时用 -DRP_BOOT= 指定在本机执行的、已由自己编译过的 rpc-rp，
# 它生成 IR，目标架构的 clang++ 把 IR 编译成目标文件（Android/build.sh 正是这样把 rpc-rp 编译到手机上）
file(GLOB RP_COMPILER CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/*.rp)
set(RP_COMPILER_MAIN ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/编译器.rp)
set(RP_COMPILER_NATIVE ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/接口.rp ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/解析.rp ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/库.rp ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/输出.rp ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/编译.rp ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/嵌入.rp ${CMAKE_SOURCE_DIR}/Source/Frontend/Rp/运行时接口.rp)
find_program(RP_CLANG NAMES clang clang++ DOC "用来编译 LLVM IR 的 clang，没有把 LLVM 链接进 rpc 时使用（IR 转对象不需要 C++ 驱动，用 clang 即可）")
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
        add_custom_command(OUTPUT ${object} COMMAND ${compiler} ${main} -O0 -o ${object} DEPENDS ${ir} VERBATIM)
    else()
        add_custom_command(OUTPUT ${object} COMMAND ${RP_IR_COMPILER} -w -O0 -fPIC -c ${ir} -o ${object} DEPENDS ${ir} VERBATIM)
    endif()
    add_custom_command(OUTPUT ${native} COMMAND ${RP_EMBED} --program ${native} ${ARGN} DEPENDS ${RP_EMBED} ${ARGN} VERBATIM)
    add_executable(${target} ${object} ${native})
    set_target_properties(${target} PROPERTIES LINKER_LANGUAGE CXX)
    if(target STREQUAL "rpc-rp")
        # 各平台默认的编译器就是用 rp 写的这个，程序名是 rp（构建目标仍叫 rpc-rp）
        set_target_properties(${target} PROPERTIES OUTPUT_NAME rp)
    endif()
    target_link_libraries(${target} PRIVATE rp rpbackend Threads::Threads)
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

# 安装时只装默认的 rp（用 rp 写的 rpc-rp）和执行编译后程序的 rprun；rpc 是自举的种子，不装
if(TARGET rpc-rp)
    install(TARGETS rpc-rp rprun RUNTIME DESTINATION bin)
endif()

# 再把所有用例编译执行，与解释执行的结果比较
if(RP_LLVM)
    add_test(NAME RpCompiledTests COMMAND RpTests ${CMAKE_SOURCE_DIR}/docs/语言特性.md - $<TARGET_FILE:rprun>)
endif()
