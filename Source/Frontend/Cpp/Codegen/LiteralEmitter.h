#pragma once

// 字面量与单元登记卫星类（自 Emitter 拆出）：字面量全局池符号（共享去重/私有副本/编码解析）、
// 格单元登记与符号、字面量来源资格预扫描、常量格记录转值与整数常量区。
// 状态经 Emitter& 访问；外部调用点以 LiteralEmitter(*this).method(...) 临时对象形式调用。
#include <string>

#include "CodegenTypes.h"
#include "ModuleInternal.h"

namespace rp::cli {
    namespace detail {

        class Emitter;

        struct LiteralEmitter {
            explicit LiteralEmitter(Emitter& em) : em_(em) {}

            std::string litSymFor(int file, char tagLetter, int idx, const std::string& text, bool isBytes);
            std::string litSymPrivateFor(int file, int idx, const std::string& text, bool isBytes);
            std::string litSymForEncoded(int file, const std::string& encName);
            void ensureCell(const std::string& sym, bool owned, bool guard = false);
            std::string cellSymOf(VarBinding kind, const std::string& scope, int cfile, int cblock,
                                  const std::string& name, int encFunc);
            std::string cellOf(VarBinding kind, const std::string& scope, int cfile, int cblock,
                               const std::string& name, int encFunc);
            bool litEligible(const std::string& ptr);  // 字面量来源资格格查询（LiteralSource.cpp，文件级扫描缓存 litEligByPf）
            void litComputeEligible();                 // 资格格预扫描（beginFunc 时按 pf 懒计算）
            TVal constCellTVal(const ConstCellVal& rec);  // 常量格记录 -> TVal（读点代入）
            std::string intConstAreaValue(const std::string& intText);  // 超有符号 i128 的整数按有符号位宽分 i64 块存入整数常量区, 返回载入合成的 i128 位模式 SSA

        private:
            Emitter& em_;
        };

    }  // namespace detail
}  // namespace rp::cli
