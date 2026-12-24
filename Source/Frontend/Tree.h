#pragma once

#include "AST.h"

namespace rp {

    // 把用 rp 写的前端得到的结果（见 Rp/语法.rp 的 run）换成 AST.h 中的语法树，有错误时抛出 Error。用到的模块加在 sources 后面
    Program makeTree(const Value& result, Sources& sources);

}  // namespace rp
