cmake_minimum_required(VERSION 3.16)
# 本机构建默认用 clang++（若有）：它编译这些模板密集的大文件远快于 g++，且生成支持代码 IR
# 本来就需要 clang++。交叉编译、工具链文件、Windows（默认 MSVC）与已指定编译器时不改默认。
if(NOT CMAKE_CXX_COMPILER AND NOT CMAKE_CROSSCOMPILING AND NOT CMAKE_TOOLCHAIN_FILE AND NOT WIN32)
    find_program(RP_DEFAULT_CXX NAMES clang++)
    if(RP_DEFAULT_CXX)
        set(CMAKE_CXX_COMPILER ${RP_DEFAULT_CXX})
    endif()
endif()
project(rp LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# rpc 构建指纹：编译器自身源码（Source 下全部 .cpp/.h/.cmake 与本文件）的内容哈希（前 16 位十六进制），
# 生成 RpBuildFingerprint.h 供 Resolve/Util.cpp 把它混入模块缓存配置键（configHashHexImpl）：
# 键含源文件内容与配置（opt/target/接口版本）但不含编译器版本时，重建 rpc 未清 RP_MODULE_CACHE
# 会复用旧编译器编出的模块对象与接口（实测踩过：新旧 rpc 产物混用出错误运行结果）。
# CMAKE_CONFIGURE_DEPENDS 让任一编译器源文件变更时下次构建先自动重配置重算指纹；指纹未变不重写头文件，
# 故无源码变更的增量构建不会因重配置多付 Util.cpp 重编。编译器 ID/版本一并入哈希：同源码换编译器二进制亦异。
file(GLOB_RECURSE RP_COMPILER_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/Source/*.cpp ${CMAKE_SOURCE_DIR}/Source/*.h ${CMAKE_SOURCE_DIR}/Source/*.cmake)
list(APPEND RP_COMPILER_SOURCES ${CMAKE_SOURCE_DIR}/CMakeLists.txt)
list(SORT RP_COMPILER_SOURCES)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${RP_COMPILER_SOURCES})
set(_rp_fp_in "${CMAKE_CXX_COMPILER_ID}-${CMAKE_CXX_VERSION}\n")
foreach(_rp_src IN LISTS RP_COMPILER_SOURCES)
    file(SHA256 ${_rp_src} _rp_h)
    file(RELATIVE_PATH _rp_rel ${CMAKE_SOURCE_DIR} ${_rp_src})
    string(APPEND _rp_fp_in "${_rp_rel}=${_rp_h}\n")
endforeach()
string(SHA256 RP_BUILD_FINGERPRINT "${_rp_fp_in}")
string(SUBSTRING "${RP_BUILD_FINGERPRINT}" 0 16 RP_BUILD_FINGERPRINT)
set(_rp_fp_header "${CMAKE_BINARY_DIR}/RpBuildFingerprint.h")
set(_rp_fp_content "#pragma once\n// CMakeLists.txt 按编译器源码内容生成的构建指纹，进模块缓存配置键（Util.cpp configHashHexImpl）。\ninline constexpr const char* kRpBuildFingerprint = \"${RP_BUILD_FINGERPRINT}\";\n")
set(_rp_fp_existing "")
if(EXISTS ${_rp_fp_header})
    file(READ ${_rp_fp_header} _rp_fp_existing)
endif()
if(NOT _rp_fp_existing STREQUAL _rp_fp_content)
    file(WRITE ${_rp_fp_header} "${_rp_fp_content}")
endif()

# 重构骨架：旧前端（已删除）与 Library 的目标与测试，默认跳过
option(RP_REFACTOR_SKELETON "重构骨架：跳过已删除的旧前端目标与测试" ON)

# 合并编译（unity build）：把一组 .cpp 依次 #include 进一个翻译单元，项目头与标准头只解析一次，
# 每个 .cpp 里的匿名名字空间随之合并——现有的同名助手签名都不同（findOperator/splice/take），
# 靠参数区分重载，后包含的文件看不见先包含文件之后才声明的名字，没有歧义。RuntimeApi.cpp 有全局
# using 声明，放在最后包含。生成的合并文件只含 #include 行，改任一被包含的 .cpp 都会触发重编。
function(rp_unity output)
    set(content "")
    foreach(source IN LISTS ARGN)
        string(APPEND content "#include \"${source}\"\n")
    endforeach()
    # 内容没变就不写：无条件 file(WRITE) 每次配置都会更新时间戳，逼所有 unity 单元重编
    set(existing "")
    if(EXISTS ${output})
        file(READ ${output} existing)
    endif()
    if(NOT existing STREQUAL content)
        file(WRITE ${output} "${content}")
    endif()
endfunction()
if(NOT RP_REFACTOR_SKELETON)
rp_unity(${CMAKE_BINARY_DIR}/RpUnityEmbed.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/CppParser.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Error.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Embed.cpp)
# Lexer.cpp 不与 Parser.cpp 合并：实测合并后该翻译单元 -O0 编译约 10s，分开是 0.94s+3.93s
rp_unity(${CMAKE_BINARY_DIR}/RpUnityParser.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Parse/Parser.cpp Source/Frontend/Cpp/Parse/ParserScan.cpp Source/Frontend/Cpp/Parse/ParserFunc.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Parse/ParserStmt.cpp Source/Frontend/Cpp/Parse/ParserStmtForms.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Parse/ParserExpr.cpp Source/Frontend/Cpp/Parse/ParserPrimary.cpp Source/Frontend/Cpp/Parse/ParserConversion.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Parse/ParserValue.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Parse/ParserModule.cpp)
# 有 clang 生成支持 IR 时，CppParser/Error 由支持原生对象提供（见 lib 的条件），这里只编生成器与解释器；
# 没有支持对象时用 Full 版自带这两个文件，运行时两组也只在那种情况下才编
# CodeGenerator.cpp 与 Interpreter.cpp 不合并：各自一个翻译单元，并行编译互不等待（合并时串行约多花一秒）
rp_unity(${CMAKE_BINARY_DIR}/RpUnityCodegenFull.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/CodeGenerator.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Interpreter.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/CppParser.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Error.cpp)
rp_unity(${CMAKE_BINARY_DIR}/RpUnityRuntimeA.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bytes.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Value.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Runtime.cpp)
rp_unity(${CMAKE_BINARY_DIR}/RpUnityRuntimeB.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Host.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Cpp.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/RuntimeApi.cpp)
endif()
rp_unity(${CMAKE_BINARY_DIR}/RpUnityBackend.cpp
    ${CMAKE_SOURCE_DIR}/Source/Backend/Compile.cpp ${CMAKE_SOURCE_DIR}/Source/Backend/Link.cpp
    ${CMAKE_SOURCE_DIR}/Source/Backend/Process.cpp)
if(NOT RP_REFACTOR_SKELETON)
rp_unity(${CMAKE_BINARY_DIR}/RpSupportUnityA.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bytes.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Value.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Runtime.cpp ${CMAKE_SOURCE_DIR}/Source/Backend/Process.cpp)
rp_unity(${CMAKE_BINARY_DIR}/RpSupportUnityB.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Cpp.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/CppParser.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Error.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Host.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/RuntimeApi.cpp ${CMAKE_BINARY_DIR}/BridgeText.cpp)
endif()

if(NOT RP_REFACTOR_SKELETON)
# 标准库用 rp 和 extern "cpp" 写成，由 rpembed 嵌入。后面列出的较大，另成一部分，用到时才解析；
# 基结构体所在的文件在前，C++ 部分只能使用排在前面的
set(RP_EMBED_SOURCES ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Embed.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/CppParser.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Error.cpp)
if(CMAKE_CROSSCOMPILING)
    # rpembed 在构建的机器上执行，不能用目标机器的编译器
    find_program(RP_HOST_CXX NAMES c++ g++ clang++ DOC "本机的 C++ 编译器" NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    set(RP_EMBED ${CMAKE_BINARY_DIR}/rpembed)
    add_custom_command(OUTPUT ${RP_EMBED} COMMAND ${RP_HOST_CXX} -std=c++20 -O0 -DRP_BRIDGE_LIGHT=1 -I${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Common Source/Frontend/Cpp/Model Source/Frontend/Cpp/Parse Source/Frontend/Cpp/Resolve Source/Frontend/Cpp/Variables Source/Frontend/Cpp/ExprCheck Source/Frontend/Cpp/Codegen Source/Frontend/Cpp/Runtime Source/Frontend/Cpp/App Source/Frontend/Cpp -I${CMAKE_SOURCE_DIR}/Source/Backend ${CMAKE_BINARY_DIR}/RpUnityEmbed.cpp -o ${RP_EMBED}
        DEPENDS ${CMAKE_BINARY_DIR}/RpUnityEmbed.cpp ${RP_EMBED_SOURCES} Source/Frontend/Cpp/Cpp.h Source/Frontend/Cpp/Value.h Source/Frontend/Cpp/Bridge.h VERBATIM)
else()
    add_executable(rpembed ${CMAKE_BINARY_DIR}/RpUnityEmbed.cpp)
    target_include_directories(rpembed PRIVATE Source/Frontend/Cpp/Common Source/Frontend/Cpp/Model Source/Frontend/Cpp/Parse Source/Frontend/Cpp/Resolve Source/Frontend/Cpp/Variables Source/Frontend/Cpp/ExprCheck Source/Frontend/Cpp/Codegen Source/Frontend/Cpp/Runtime Source/Frontend/Cpp/App Source/Frontend/Cpp Source/Backend)
    target_compile_definitions(rpembed PRIVATE RP_BRIDGE_LIGHT=1)
    set(RP_EMBED rpembed)
endif()
# C++ 前端的支持代码（解释执行时用；编译用户程序时前端把它生成好的 IR 交给后端一起编译）：
# 没有单独的 Runtime 目录和运行时库。构建时用 clang++ 把这些源文件编成 LLVM IR，嵌入编译器二进制。
set(RP_CPP_SUPPORT_SOURCES
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bytes.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Cpp.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/CppParser.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Error.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Host.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Runtime.cpp
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/RuntimeApi.cpp ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Value.cpp
    ${CMAKE_SOURCE_DIR}/Source/Backend/Process.cpp ${CMAKE_BINARY_DIR}/BridgeText.cpp)
set(RP_CPP_SUPPORT_HEADERS
    ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/AST.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bridge.h ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bytes.h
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
    # 支持代码里 cppBridge 的定义（真实 Bridge.h 内容），由 GenBridgeText.cmake 生成，编进用户程序时保证自包含；
    # 不经 rpembed：支持 IR 的生成从配置完就能开始，不必等 rpembed 先编出来（嵌 IR 仍用 rpembed）
    add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/BridgeText.cpp
        COMMAND ${CMAKE_COMMAND} -DRP_BRIDGE_IN=${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bridge.h
            -DRP_BRIDGE_OUT=${CMAKE_BINARY_DIR}/BridgeText.cpp
            -P ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/GenBridgeText.cmake
        DEPENDS ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/GenBridgeText.cmake ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bridge.h VERBATIM)
    # 支持代码分成 A/B 两个合并翻译单元编 IR（分组同下面无单独支持对象时的 RuntimeA/RuntimeB，互不依赖）：
    # 两份 IR 并行生成、并行编成原生对象，后端按模块逐个编译链接（compileIrModules），语义与单个合并模块相同；
    # 代价是两模块各带一份 weak_odr 模板实例，IR 总量略大。种子库里的原生对象直接由同一份 IR 编译：
    # 前端只解析一次（实测 IR 到对象约 1.7s，而原生编译这组文件约 6.7s）。IR 带 -fPIC，编入用户程序时按位置无关代码生成，无语义差别。
    # 这两步用 -O2：种子对象同时被 rpc-rp0/rpc-rp 执行（解析与生成都在其中跑），-O0 时自举前端慢约 6 倍
    set(RP_SUPPORT_IRS ${CMAKE_BINARY_DIR}/support/RpSupportA.ll ${CMAKE_BINARY_DIR}/support/RpSupportB.ll)
    list(APPEND RP_SUPPORT_IR_FILES ${RP_SUPPORT_IRS})
    set(RP_SUPPORT_OBJECTS ${CMAKE_BINARY_DIR}/support/RpSupportA.o ${CMAKE_BINARY_DIR}/support/RpSupportB.o)
    foreach(rp_support_part A B)
        add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/support/RpSupport${rp_support_part}.ll
            COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/support
            COMMAND ${RP_EMIT_CLANG} -std=c++20 -O2 -w -fPIC -DRP_BRIDGE_LIGHT=1 -emit-llvm -S -I${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Common Source/Frontend/Cpp/Model Source/Frontend/Cpp/Parse Source/Frontend/Cpp/Resolve Source/Frontend/Cpp/Variables Source/Frontend/Cpp/ExprCheck Source/Frontend/Cpp/Codegen Source/Frontend/Cpp/Runtime Source/Frontend/Cpp/App Source/Frontend/Cpp -I${CMAKE_SOURCE_DIR}/Source/Backend ${CMAKE_BINARY_DIR}/RpSupportUnity${rp_support_part}.cpp -o ${CMAKE_BINARY_DIR}/support/RpSupport${rp_support_part}.ll
            DEPENDS ${CMAKE_BINARY_DIR}/RpSupportUnity${rp_support_part}.cpp ${RP_CPP_SUPPORT_SOURCES} ${RP_CPP_SUPPORT_HEADERS} VERBATIM)
        add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/support/RpSupport${rp_support_part}.o
            COMMAND ${RP_EMIT_CLANG} -O2 -fPIC -c ${CMAKE_BINARY_DIR}/support/RpSupport${rp_support_part}.ll -o ${CMAKE_BINARY_DIR}/support/RpSupport${rp_support_part}.o
            DEPENDS ${CMAKE_BINARY_DIR}/support/RpSupport${rp_support_part}.ll VERBATIM)
    endforeach()
    set_source_files_properties(${RP_SUPPORT_OBJECTS} PROPERTIES GENERATED TRUE)
endif()
# 宿主用支持代码原生对象（RP_SUPPORT_OBJECTS）时，cppBridge 由支持代码里的 BridgeText.cpp 定义，
# 这里不再传 Bridge.h，避免重复定义；其余情况仍由 SupportIR.cpp 定义
if(RP_SUPPORT_OBJECTS AND NOT CMAKE_CROSSCOMPILING)
    set(RP_SUPPORT_IR_BRIDGE)
else()
    set(RP_SUPPORT_IR_BRIDGE ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bridge.h)
endif()
add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/SupportIR.cpp
    COMMAND ${RP_EMBED} --support-ir ${CMAKE_BINARY_DIR}/SupportIR.cpp ${RP_SUPPORT_IR_BRIDGE} ${RP_SUPPORT_IR_FILES}
    DEPENDS ${RP_EMBED} ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Bridge.h ${RP_SUPPORT_IR_FILES} VERBATIM)

find_package(Threads REQUIRED)

# 用 C++ 写的前端：把 rp 的源码变成 LLVM IR，或者解释执行
if(RP_SUPPORT_OBJECTS AND NOT CMAKE_CROSSCOMPILING)
    add_library(rp STATIC
        Source/Frontend/Cpp/Parse/Lexer.cpp
        ${CMAKE_BINARY_DIR}/RpUnityParser.cpp
        Source/Frontend/Cpp/CodeGenerator.cpp
        Source/Frontend/Cpp/Interpreter.cpp
        ${RP_SUPPORT_OBJECTS}
        ${CMAKE_BINARY_DIR}/SupportIR.cpp
    )
else()
    add_library(rp STATIC
        Source/Frontend/Cpp/Parse/Lexer.cpp
        ${CMAKE_BINARY_DIR}/RpUnityParser.cpp
        ${CMAKE_BINARY_DIR}/RpUnityCodegenFull.cpp
        ${CMAKE_BINARY_DIR}/RpUnityRuntimeA.cpp
        ${CMAKE_BINARY_DIR}/RpUnityRuntimeB.cpp
        ${CMAKE_BINARY_DIR}/SupportIR.cpp
    )
endif()
set_target_properties(rp PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(rp PUBLIC Source/Frontend/Cpp/Common Source/Frontend/Cpp/Model Source/Frontend/Cpp/Parse Source/Frontend/Cpp/Resolve Source/Frontend/Cpp/Variables Source/Frontend/Cpp/ExprCheck Source/Frontend/Cpp/Codegen Source/Frontend/Cpp/Runtime Source/Frontend/Cpp/App Source/Frontend/Cpp)
target_include_directories(rp PRIVATE Source/Backend)
target_link_libraries(rp PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
# 编译器自身的源文件不用桥的1300行模板，只用核心结构体（见 Bridge.h）。
# 不用预编译头：unity 后每个翻译单元只解析一次头文件，PCH 的构建（约1.7s 串行）
# 还会挡住所有 lib 翻译单元的并行启动，抵消收益
target_compile_definitions(rp PRIVATE RP_BRIDGE_LIGHT=1)
# SupportIR.cpp 只是把支持代码 IR 原文以字符串字面量编进二进制，-O0 编译远比 -O3 快
set_source_files_properties(${CMAKE_BINARY_DIR}/SupportIR.cpp PROPERTIES COMPILE_OPTIONS -O0)

endif()

# 后端：用 LLVM 把 IR 编译为机器码
option(RP_LLVM "把 LLVM 链接进 rpc，使它能够编译；没有时只能解释执行" ON)
if(NOT RP_LLVM)
    message(FATAL_ERROR "后端必须把 LLVM 链接进来编译 IR（-DRP_LLVM 必须为 ON），不使用外部 clang++ 编译 IR")
endif()
add_library(rpbackend STATIC ${CMAKE_BINARY_DIR}/RpUnityBackend.cpp)
target_include_directories(rpbackend PUBLIC Source/Backend)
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
    foreach(target rpbackend)
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endforeach()
    if(TARGET rp)
        target_compile_options(rp PRIVATE -Wall -Wextra)
    endif()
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

# rpc：C++ 前端（解析命令行、词法 Lexer、语法分析 Parser、模块系统 Module，调用后端编译并链接，见 Source/Frontend/Cpp/App/Main.cpp）
add_executable(rpc Source/Frontend/Cpp/App/Main.cpp Source/Frontend/Cpp/App/Pipeline.cpp Source/Frontend/Cpp/App/ObjectBuild.cpp Source/Frontend/Cpp/Codegen/Codegen.cpp
        Source/Frontend/Cpp/Codegen/CodegenModuleFuncs.cpp Source/Frontend/Cpp/Codegen/CodegenModuleTop.cpp
        Source/Frontend/Cpp/Codegen/CodegenPrune.cpp Source/Frontend/Cpp/Runtime/CodegenRuntime.cpp Source/Frontend/Cpp/Runtime/CodegenRtBase.cpp Source/Frontend/Cpp/Runtime/CodegenRtPrint.cpp Source/Frontend/Cpp/Runtime/CodegenRtValue.cpp Source/Frontend/Cpp/Runtime/CodegenRtConv.cpp Source/Frontend/Cpp/Codegen/CodegenEmitter.cpp Source/Frontend/Cpp/Codegen/CodegenEmitterOut.cpp Source/Frontend/Cpp/Codegen/CodegenKindsConst.cpp Source/Frontend/Cpp/Codegen/CodegenConstEval.cpp Source/Frontend/Cpp/Codegen/CodegenConstScan.cpp Source/Frontend/Cpp/Codegen/CodegenKindsAdmit.cpp Source/Frontend/Cpp/Codegen/CodegenKindsRegTag.cpp Source/Frontend/Cpp/Codegen/CodegenKindsContent.cpp Source/Frontend/Cpp/Codegen/CodegenKindsExpr.cpp Source/Frontend/Cpp/Codegen/CodegenKindsType.cpp Source/Frontend/Cpp/Codegen/CodegenKindsScan.cpp Source/Frontend/Cpp/Codegen/CodegenKindsAdjust.cpp Source/Frontend/Cpp/Codegen/CodegenKindsScanSig.cpp Source/Frontend/Cpp/Codegen/CodegenKindsScanState.cpp Source/Frontend/Cpp/Codegen/CodegenKindsKnownState.cpp Source/Frontend/Cpp/Codegen/CodegenStore.cpp Source/Frontend/Cpp/Codegen/CodegenStoreTyped.cpp Source/Frontend/Cpp/Codegen/CodegenStoreUnion.cpp Source/Frontend/Cpp/Codegen/CodegenStoreWrite.cpp Source/Frontend/Cpp/Codegen/CodegenValueIndexWrite.cpp Source/Frontend/Cpp/Codegen/CodegenValue.cpp Source/Frontend/Cpp/Codegen/CodegenValueFast.cpp Source/Frontend/Cpp/Codegen/CodegenEmit.cpp Source/Frontend/Cpp/Codegen/StrCompare.cpp Source/Frontend/Cpp/Codegen/StrCompareResolve.cpp Source/Frontend/Cpp/Codegen/IndexAccess.cpp Source/Frontend/Cpp/Codegen/FlatPieces.cpp Source/Frontend/Cpp/Codegen/FlatPiecesMaterialize.cpp Source/Frontend/Cpp/Codegen/FlatPiecesPrint.cpp Source/Frontend/Cpp/Codegen/LiteralSource.cpp Source/Frontend/Cpp/Codegen/LiteralSourceTrack.cpp Source/Frontend/Cpp/Codegen/CodegenEmitValue.cpp Source/Frontend/Cpp/Codegen/CodegenEmitAccess.cpp Source/Frontend/Cpp/Codegen/CodegenCall.cpp Source/Frontend/Cpp/Codegen/CodegenInlineElig.cpp Source/Frontend/Cpp/Codegen/CodegenCallInline.cpp Source/Frontend/Cpp/Codegen/CodegenCallEmit.cpp Source/Frontend/Cpp/Codegen/CodegenCallUser.cpp Source/Frontend/Cpp/Codegen/CodegenBuiltin.cpp Source/Frontend/Cpp/Codegen/CodegenStmt.cpp Source/Frontend/Cpp/Codegen/CodegenStmtStore.cpp Source/Frontend/Cpp/Codegen/CodegenStmtEmit.cpp Source/Frontend/Cpp/Codegen/CodegenStmtPrint.cpp Source/Frontend/Cpp/Codegen/CodegenStmtPrintTyped.cpp Source/Frontend/Cpp/Codegen/CodegenPrintKnown.cpp Source/Frontend/Cpp/Codegen/CodegenPrintFusion.cpp Source/Frontend/Cpp/Codegen/CodegenFusionJudge.cpp Source/Frontend/Cpp/Codegen/CodegenStmtLoop.cpp Source/Frontend/Cpp/Codegen/CodegenSmallDecimal.cpp Source/Frontend/Cpp/Codegen/CodegenSmallDecimalCalc.cpp Source/Frontend/Cpp/Parse/Lexer.cpp Source/Frontend/Cpp/Parse/Parser.cpp Source/Frontend/Cpp/Parse/ParserScan.cpp Source/Frontend/Cpp/Parse/ParserFunc.cpp Source/Frontend/Cpp/Parse/ParserStmt.cpp Source/Frontend/Cpp/Parse/ParserStmtForms.cpp Source/Frontend/Cpp/Parse/ParserExpr.cpp Source/Frontend/Cpp/Parse/ParserPrimary.cpp Source/Frontend/Cpp/Parse/ParserConversion.cpp Source/Frontend/Cpp/Parse/ParserValue.cpp Source/Frontend/Cpp/Parse/ParserModule.cpp
    Source/Frontend/Cpp/Resolve/Util.cpp Source/Frontend/Cpp/Resolve/FsUtil.cpp Source/Frontend/Cpp/Resolve/Interface.cpp Source/Frontend/Cpp/Resolve/InterfaceIndex.cpp
    Source/Frontend/Cpp/Resolve/DirectoryStore.cpp Source/Frontend/Cpp/Resolve/Registry.cpp Source/Frontend/Cpp/Resolve/ModuleSystem.cpp
    Source/Frontend/Cpp/Resolve/Discovery.cpp Source/Frontend/Cpp/Resolve/Resolve.cpp Source/Frontend/Cpp/Resolve/ResolveImport.cpp Source/Frontend/Cpp/Variables/Functions.cpp Source/Frontend/Cpp/Variables/FunctionsResolver.cpp Source/Frontend/Cpp/Variables/FunctionsResolverFace.cpp Source/Frontend/Cpp/Variables/Variables.cpp Source/Frontend/Cpp/Variables/VariablesResolver.cpp Source/Frontend/Cpp/Variables/VariablesResolverImports.cpp Source/Frontend/Cpp/Variables/VariablesResolverFunc.cpp Source/Frontend/Cpp/Variables/VariablesResolverFuncBind.cpp Source/Frontend/Cpp/Variables/VariablesResolverBind.cpp Source/Frontend/Cpp/Variables/VariablesResolverResolve.cpp Source/Frontend/Cpp/Variables/VariablesResolverAddr.cpp Source/Frontend/Cpp/Variables/VariablesResolverAddrScan.cpp Source/Frontend/Cpp/Variables/VariablesResolverAddrLit.cpp Source/Frontend/Cpp/Variables/VariablesResolverFace.cpp Source/Frontend/Cpp/Variables/VariablesResolverTop.cpp Source/Frontend/Cpp/Variables/VariablesResolverTopBind.cpp Source/Frontend/Cpp/ExprCheck/ExprCheck.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckCtx.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckCtxCheck.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckCtxVar.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckCtxStmt.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckDrive.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckGuardClamp.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckEval.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckEvalCall.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckEvalLen.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckLiteralAlts.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckIndex.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckEvalParam.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckEvalDead.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckDeadScan.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckEvalTagged.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckTarget.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckExpr.cpp Source/Frontend/Cpp/ExprCheck/ExprCheckCall.cpp Source/Frontend/Cpp/ExprCheck/PerfEval.cpp Source/Frontend/Cpp/ExprCheck/FuncAddrAnalyzer.cpp Source/Frontend/Cpp/ExprCheck/FuncAddrCollect.cpp Source/Frontend/Cpp/Resolve/ModuleGraph.cpp
    Source/Frontend/Cpp/Resolve/CacheKey.cpp Source/Frontend/Cpp/Resolve/NameOnlyScan.cpp Source/Frontend/Cpp/Resolve/ModuleIndex.cpp)
target_include_directories(rpc PRIVATE ${CMAKE_BINARY_DIR} Source/Frontend/Cpp/Common Source/Frontend/Cpp/Model Source/Frontend/Cpp/Parse Source/Frontend/Cpp/Resolve Source/Frontend/Cpp/Variables Source/Frontend/Cpp/ExprCheck Source/Frontend/Cpp/Codegen Source/Frontend/Cpp/Runtime Source/Frontend/Cpp/App Source/Frontend/Cpp)
target_link_libraries(rpc PRIVATE rpbackend)

# 种子翻译单元共用一份 -O0 预编译头（项目头与常用标准头只解析一次，每个单元约省 0.3~0.6s，
# Main.cpp 亦然）；clang 按 __OPTIMIZE__ 校验，故只给统一用 -O0 的种子目标，Debug 与 MSVC 不用。
# PCH 带 -fPIC 构建：lib 的源文件本就是 PIC 的；Main/Run 与 rpembed 是可执行文件目标，
# 给它们的源文件补上 -fPIC 与 PCH 对齐。后端翻译单元不用（要引 LLVM 的 C 头，PCH 盖不住）
if(NOT RP_REFACTOR_SKELETON AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND NOT MSVC AND NOT CMAKE_CROSSCOMPILING AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(RP_SEED_PCH ${CMAKE_BINARY_DIR}/RpSeedPch.h.pch)
    add_custom_command(OUTPUT ${RP_SEED_PCH}
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -O0 -fPIC -DRP_BRIDGE_LIGHT=1 -x c++-header
            -I${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Common Source/Frontend/Cpp/Model Source/Frontend/Cpp/Parse Source/Frontend/Cpp/Resolve Source/Frontend/Cpp/Variables Source/Frontend/Cpp/ExprCheck Source/Frontend/Cpp/Codegen Source/Frontend/Cpp/Runtime Source/Frontend/Cpp/App Source/Frontend/Cpp -I${CMAKE_SOURCE_DIR}/Source/Backend
            ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Pch.h -o ${RP_SEED_PCH}
        DEPENDS ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Pch.h ${RP_CPP_SUPPORT_HEADERS} VERBATIM)
    add_custom_target(rp_seed_pch DEPENDS ${RP_SEED_PCH})
    foreach(rp_pch_source
        Source/Frontend/Cpp/Parse/Lexer.cpp
        ${CMAKE_BINARY_DIR}/RpUnityParser.cpp Source/Frontend/Cpp/CodeGenerator.cpp Source/Frontend/Cpp/Interpreter.cpp
        ${CMAKE_BINARY_DIR}/RpUnityCodegenFull.cpp)
        set_property(SOURCE ${rp_pch_source} PROPERTY COMPILE_OPTIONS -include-pch ${RP_SEED_PCH})
    endforeach()
    set_property(SOURCE ${CMAKE_BINARY_DIR}/SupportIR.cpp APPEND PROPERTY COMPILE_OPTIONS -include-pch ${RP_SEED_PCH})
    # 无单独支持对象时，运行时翻译单元（Value/Runtime/RuntimeApi）是种子前端实际执行的代码，与支持 IR 一样用 -O2，
    # 不用按 -O0 建的种子预编译头
    set_property(SOURCE ${CMAKE_BINARY_DIR}/RpUnityRuntimeA.cpp ${CMAKE_BINARY_DIR}/RpUnityRuntimeB.cpp PROPERTY COMPILE_OPTIONS -O2)
    foreach(rp_pch_source Source/Frontend/Cpp/App/Main.cpp Source/Frontend/Cpp/Run.cpp)
        set_property(SOURCE ${rp_pch_source} PROPERTY COMPILE_OPTIONS -fPIC -include-pch ${RP_SEED_PCH})
    endforeach()
    add_dependencies(rp rp_seed_pch)
    add_dependencies(rpc rp_seed_pch)
    add_dependencies(rprun rp_seed_pch)
endif()

# 原生桥的预编译头（全量 Bridge.h + 各块共用的标准头，见 NativePch.h）：随 rpc 一起建成，
# rpc-rp0/rpc-rp 的原生桥翻译单元直接加载。只给 -O0 的原生桥目标用（与种子 PCH 同样的限制：不要 Debug/MSVC/交叉）
if(NOT RP_REFACTOR_SKELETON AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND NOT MSVC AND NOT CMAKE_CROSSCOMPILING AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(RP_NATIVE_PCH ${CMAKE_BINARY_DIR}/RpNativePch.h.pch)
    add_custom_command(OUTPUT ${RP_NATIVE_PCH}
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++20 -O2 -fPIC -DNDEBUG -x c++-header
            -I${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/Common Source/Frontend/Cpp/Model Source/Frontend/Cpp/Parse Source/Frontend/Cpp/Resolve Source/Frontend/Cpp/Variables Source/Frontend/Cpp/ExprCheck Source/Frontend/Cpp/Codegen Source/Frontend/Cpp/Runtime Source/Frontend/Cpp/App Source/Frontend/Cpp -I${CMAKE_SOURCE_DIR}/Source/Backend
            ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/NativePch.h -o ${RP_NATIVE_PCH}
        DEPENDS ${CMAKE_SOURCE_DIR}/Source/Frontend/Cpp/NativePch.h ${RP_CPP_SUPPORT_HEADERS} VERBATIM)
    add_custom_target(rp_native_pch DEPENDS ${RP_NATIVE_PCH})
    add_dependencies(rpc rp_native_pch)
endif()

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
    # 对象直接由已生成的 IR 编译，不必让前端把源码再解析一遍（.o 只含程序本身的 IR，支持代码与桥在最终链接时由库和原生文件提供）
    if(RP_IR_COMPILER)
        add_custom_command(OUTPUT ${object} COMMAND ${RP_IR_COMPILER} -w -O0 -fPIC -c ${ir} -o ${object} DEPENDS ${ir} VERBATIM)
    else()
        add_custom_command(OUTPUT ${object} COMMAND ${compiler} ${main} -O0 -o ${object} DEPENDS ${ir} VERBATIM)
    endif()
    add_custom_command(OUTPUT ${native} COMMAND ${RP_EMBED} --program ${native} ${ARGN} DEPENDS ${RP_EMBED} ${ARGN} VERBATIM)
    # 原生桥单独编成对象库：若与可执行目标放在一起，它的编译边会被目标内另一个生成文件（程序对象）的先后依赖拖住串行等待，
    # 单独成库后生成完立即开始编，与前端生成程序 IR 并行。生成的 native.cpp 含全量 Bridge 模板，
    # Release 的 -O3 编它要几秒（实测 -O3 超过 9s、-O0 约 4.4s），故用 -O0（只影响运行速度、不影响生成的 IR）
    # 程序对象也单独成库（静态库）：否则生成它的自定义命令边会被本目标链接依赖的 order-only 依赖拖住（等原生对象库编完才开始生成 IR），与目标分开后互不等待
    add_library(${target}-prog STATIC ${object})
    set_target_properties(${target}-prog PROPERTIES LINKER_LANGUAGE CXX)
    add_library(${target}-native OBJECT ${native})
    target_include_directories(${target}-native PRIVATE Source/Frontend/Cpp/Common Source/Frontend/Cpp/Model Source/Frontend/Cpp/Parse Source/Frontend/Cpp/Resolve Source/Frontend/Cpp/Variables Source/Frontend/Cpp/ExprCheck Source/Frontend/Cpp/Codegen Source/Frontend/Cpp/Runtime Source/Frontend/Cpp/App Source/Frontend/Cpp Source/Backend)
    if(RP_NATIVE_PCH)
        target_compile_options(${target}-native PRIVATE -include-pch ${RP_NATIVE_PCH})
        add_dependencies(${target}-native rp_native_pch)
    endif()
    set_target_properties(${target}-native PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(NOT MSVC AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
        target_compile_options(${target}-native PRIVATE -O2)
    endif()
    add_executable(${target} $<TARGET_OBJECTS:${target}-native>)
    set_target_properties(${target} PROPERTIES LINKER_LANGUAGE CXX)
    if(target STREQUAL "rpc-rp")
        # 各平台默认的编译器就是用 rp 写的这个，程序名是 rp（构建目标仍叫 rpc-rp）
        set_target_properties(${target} PROPERTIES OUTPUT_NAME rp)
    endif()
    target_link_libraries(${target} PRIVATE ${target}-prog rp rpbackend Threads::Threads)
    rp_exports(${target})
endfunction()
if(RP_REFACTOR_SKELETON)
    message(STATUS "重构骨架：跳过用 rp 写的前端目标（Source/Frontend/Rp 已清空）")
elseif(RP_BOOT AND ((RP_LLVM AND NOT CMAKE_CROSSCOMPILING) OR RP_IR_COMPILER))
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
set(RP_COMPARE -)
if(TARGET rpc-rp0)
    # 用 rp 写的版本生成各个用例的 IR，供 RpTests 与 C++ 写的版本比较
    add_rp_program(RpCompare rpc-rp ${CMAKE_SOURCE_DIR}/Tests/对比.rp ${RP_COMPILER_NATIVE} ${CMAKE_SOURCE_DIR}/Tests/对比.rp)
    set(RP_COMPARE $<TARGET_FILE:RpCompare>)
    # 自己编译自己，结果不变
    add_test(NAME RpBootstrap COMMAND ${CMAKE_COMMAND} -E compare_files ${CMAKE_BINARY_DIR}/rpc-rp0.ll ${CMAKE_BINARY_DIR}/rpc-rp.ll)
endif()

# 编译器自身以构建速度优先：Release 的 -O3 编大文件（Parser/Runtime/CodeGenerator）又慢又吃内存；
# -O1 实测 Parser、CodeGenerator 翻译单元各要约 9s（模板密集代码的优化器开销超线性），是 -O0 的两倍多。
# 种子库用 -O0：编译用户程序时支持运行时来自嵌入的 IR 由后端编译，不走种子库的原生对象；
# 种子前端的检查速度靠算法（作用域查找与实例化扫描），不靠优化等级。Debug 与 MSVC 不加。
if(NOT MSVC AND NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    foreach(rp_fast_target RpTests)
        if(TARGET ${rp_fast_target})
            target_compile_options(${rp_fast_target} PRIVATE -O1)
        endif()
    endforeach()
    foreach(rp_slow_target rp rpbackend rpc rprun)
        if(TARGET ${rp_slow_target})
            target_compile_options(${rp_slow_target} PRIVATE -O0)
        endif()
    endforeach()
    if(TARGET rpembed)
        target_compile_options(rpembed PRIVATE -O0)
    endif()
endif()

# 安装时只装默认的 rp（用 rp 写的 rpc-rp）和执行编译后程序的 rprun；rpc 是自举的种子，不装
if(TARGET rpc-rp)
    install(TARGETS rpc-rp rprun RUNTIME DESTINATION bin)
endif()

