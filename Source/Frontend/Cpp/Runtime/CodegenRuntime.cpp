// 运行时辅助 IR 文本（rp.rt.* 私有函数与外部声明，随每个含表达式层的模块发射）。
// 文本本体按函数类别分藏于 CodegenRtBase/Print/Value/Conv.cpp（自原始单文件逐字切分），此处仅拼接。
#include "Codegen.h"
#include <string>

namespace rp::cli {

extern const char* kRtPartBase;
extern const char* kRtPartValue;
extern const char* kRtPartConv;

std::string runtimeDeclsText(const std::string& userTextA, const std::string& userTextB) {
    // 双串入参：存在性判定分查两串（与拼接后查找等价——针全为无换行短串，而两串交界处
    // 前串以换行收尾，跨界匹配不存在），省一次全文拼接拷贝（大模块 IR 数十 MB 时显著，
    // 亦降 moduleIr 峰值内存）。
    const auto has = [&](const char* needle) {
        return userTextA.find(needle) != std::string::npos || userTextB.find(needle) != std::string::npos;
    };
    // 零开销准入（编译期可达性裁剪）：Print 片各部分仅在用户侧文本引用时发射——
    // 无任何调用点的慢路径（@__rt_write_slow 大段 writev 直通兼 iovec alloca、@__rt_flush_and_append
    // 溢出追加）不发射定义；有调用点（动态长度段/超长段/溢出短串等）一律带上。
    // 依赖：两慢路径与尾刷均调 @rp.rt.outflush，任一存活则 outflush 与输出缓冲（outbuf/outcur）存活；
    // @writev 声明仅 @__rt_write_slow 用；!9101 分支权重行仅 emitOutBytes 快路径引用。
    // Base 片系统常量为既定拼接（09 文档 P1 清点裁定留用），不在裁剪范围。
    const bool refSlow = has("@__rt_write_slow(");
    const bool refFlushAppend = has("@__rt_flush_and_append(");
    const bool refOutflush = has("@rp.rt.outflush(");
    const bool refBuf = has("@.rp.outbuf") ||
                        has("@.rp.outcur");
    const bool keepOutflush = refOutflush || refFlushAppend || refSlow;
    const bool keepBuf = refBuf || keepOutflush || refFlushAppend || refSlow;
    const bool keepCur = has("@.rp.outcur") || keepOutflush || refFlushAppend || refSlow;  // 游标全局独立裁剪（尾直写后可无引用）
    const bool keepRng = has("@.rp.rng");
    const bool keepProf = has("!9101");
    const bool refFmtF64 = has("@rp.rt.fmt_f64(");  // 通用动态 double 打印调用点存在才发射函数体（被调 snprintf/strtod 与格式串在 Base 片恒备）
    return std::string(kRtPartBase) +
           runtimePrintText(keepBuf, keepRng, keepOutflush, refFlushAppend, refSlow, keepProf, keepCur, refFmtF64) +
           kRtPartValue + kRtPartConv;
}

}  // namespace rp::cli
