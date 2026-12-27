// 模块 IR 生成：骨架阶段的空模块桩。

#include "Codegen.h"

namespace rp::cli {

    // 模块对象的 IR：本步只实现模块本身（解析/导入/预编译管线），模块代码生成待下一步接入，
    // 每个模块先编成一个只含注释的合法空模块对象。IR 文本不含模块名（注释不影响对象字节），
    // 故空模块 IR 彼此相同，compileCachedObject 按 IR 文本去重只编一次、其余复制对象字节；
    // 接入真实代码生成后 IR 按模块内容生成，去重自然按内容进行。

    std::string moduleIr() { return "; rp 预编译模块\n"; }

}  // namespace rp::cli
