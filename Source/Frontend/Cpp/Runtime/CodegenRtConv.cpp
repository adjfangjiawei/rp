#include "Codegen.h"

namespace rp::cli {

// 原生签名运行时函数 divmod128/sdivmod128/i128tof/ftoi128 与 @llvm.ctlz.i128 声明已删除（用户裁定，2026-12-29）：
// 前端零引用；typed 运算/转换重写时再行恢复。原通用值函数族已整段删除。
const char* kRtPartConv = R"RPIR()RPIR";

}  // namespace rp::cli
