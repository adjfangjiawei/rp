// 运行时辅助 IR 文本（rp.rt.* 私有函数与外部声明，随每个含表达式层的模块发射）。
// 文本本体按函数类别分藏于 CodegenRtBase/Print/Value/Conv.cpp（自原始单文件逐字切分），此处仅拼接。
#include "Codegen.h"
#include <string>

namespace rp::cli {

extern const char* kRtPartBase;
extern const char* kRtPartValue;
extern const char* kRtPartConv;

std::string runtimeDeclsText(const std::string& userText) {
    // 零开销准入（编译期可达性裁剪）：Print 片各部分仅在用户侧文本引用时发射——
    // 无任何调用点的慢路径（@__rt_write_slow 大段 writev 直通兼 iovec alloca、@__rt_flush_and_append
    // 溢出追加）不发射定义；有调用点（动态长度段/超长段/溢出短串等）一律带上。
    // 依赖：两慢路径与尾刷均调 @rp.rt.outflush，任一存活则 outflush 与输出缓冲（outbuf/outcur）存活；
    // @writev 声明仅 @__rt_write_slow 用；!9101 分支权重行仅 emitOutBytes 快路径引用。
    // Base 片系统常量为既定拼接（09 文档 P1 清点裁定留用），不在裁剪范围。
    const bool refSlow = userText.find("@__rt_write_slow(") != std::string::npos;
    const bool refFlushAppend = userText.find("@__rt_flush_and_append(") != std::string::npos;
    const bool refOutflush = userText.find("@rp.rt.outflush(") != std::string::npos;
    const bool refBuf = userText.find("@.rp.outbuf") != std::string::npos ||
                        userText.find("@.rp.outcur") != std::string::npos;
    const bool keepOutflush = refOutflush || refFlushAppend || refSlow;
    const bool keepBuf = refBuf || keepOutflush || refFlushAppend || refSlow;
    const bool keepRng = userText.find("@.rp.rng") != std::string::npos;
    const bool keepProf = userText.find("!9101") != std::string::npos;
    return std::string(kRtPartBase) +
           runtimePrintText(keepBuf, keepRng, keepOutflush, refFlushAppend, refSlow, keepProf) +
           kRtPartValue + kRtPartConv;
}

}  // namespace rp::cli
