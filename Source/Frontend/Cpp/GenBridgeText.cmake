# 生成 BridgeText.cpp：把 Bridge.h 全文编成原始字符串字面量（内容与 rpembed --bridge-text 的输出一致）。
# 用构建脚本直接生成：支持代码 IR 的生成就不必等 rpembed 先编出来了（嵌入 IR 本身仍由 rpembed 做）。
file(READ "${RP_BRIDGE_IN}" content)
string(FIND "${content}" ")rpSrc" at)
if(NOT at EQUAL -1)
    message(FATAL_ERROR "Bridge.h 中不能含有 )rpSrc\"")
endif()
string(LENGTH "${content}" size)
set(out "#include <string>\n\nnamespace rp {\n\nnamespace {\n\nstd::string rpBridgeText() {\nstd::string result; result.reserve(${size});\nresult += R\"rpSrc(${content})rpSrc\";\nreturn result;\n}\n\n}  // namespace\n\nconst std::string cppBridge = rpBridgeText();\n\n}  // namespace rp\n")
file(WRITE "${RP_BRIDGE_OUT}" "${out}")
