#include "Codegen.h"

namespace rp::cli {

// 原生签名运行时函数 @rp.rt.strtoi128 已删除（用户裁定，2026-12-29）：前端零引用；typed 转换重写时再行恢复。
// 原通用值函数族已整段删除。
const char* kRtPartValue = R"RPIR()RPIR";

}  // namespace rp::cli
