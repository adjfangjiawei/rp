// 运行时辅助 IR 文本（rp.rt.* 私有函数与外部声明，随每个含表达式层的模块发射）。
// 文本本体按函数类别分藏于 CodegenRtBase/Print/Value/Conv.cpp（自原始单文件逐字切分），此处仅拼接。
#include "Codegen.h"
#include <string>

namespace rp::cli {

extern const char* kRtPartBase;
extern const char* kRtPartPrint;
extern const char* kRtPartValue;
extern const char* kRtPartConv;

std::string runtimeDeclsText() {
    static const std::string text = std::string(kRtPartBase) + kRtPartPrint + kRtPartValue + kRtPartConv;
    return text;
}

}  // namespace rp::cli
