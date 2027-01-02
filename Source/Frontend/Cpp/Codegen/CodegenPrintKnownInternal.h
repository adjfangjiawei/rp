#pragma once

// 编译期可确定打印值（KnownPrintVal）与求值助手声明（原 CodegenStmtPrintTyped.cpp 匿名命名空间）；
// 定义在 CodegenPrintKnown.cpp。

#include <string>

namespace rp::cli {
    namespace detail {

        // 编译期可确定打印值：字面量/常量格/纯常量运算（无调用、无箭头副作用）。
        // kind: 1 int（intText 显示文本 + fits 时 iv 可运算）/ 2 float / 3 bool / 4 string
        struct KnownPrintVal {
            int kind = 0;
            long long iv = 0;
            bool intFits = false;
            std::string intText;
            double fv = 0.0;
            bool bv = false;
            std::string sv;
        };

        bool parseKnownI64(const std::string& txt, long long& out);
        bool knownSetInt(KnownPrintVal& out, __int128 v);
        bool knownToDouble(const KnownPrintVal& v, double& d);
        bool evalKnownPrint(Emitter& em, int ei, int depth, KnownPrintVal& out);

    }  // namespace detail
}  // namespace rp::cli
