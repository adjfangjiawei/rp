#pragma once

#include <string>

#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {
        using namespace rp::modules;

        // 运行期下标读发射器（独立处理 string 下标读落点，与 StrCompareEmitter 同构）：
        // 定版不走堆分配、不物化单字符对象，全部按指针偏移视图： 非 * 开头变量永远不能持有堆存储。
        // A 内容已知: 池指针 + 寄存器下标 → ptr+len=1 视图；
        // B 重复视图: 下标先对基底长取模再偏基底指针，不展开物化；
        // C 运行期来源: 描述符/格指针 + 下标同法。越界按总则为未定行为，不做任何运行期检查。
        class IndexAccessEmitter {
          public:
            explicit IndexAccessEmitter(Emitter& em) : em_(em) {}

            // string 运行期下标读：base 为已发射基底值，iraw 为下标 SSA 文本；成功给出 ptr+1 视图 TVal。
            bool emitStringRead(const Emitter::TVal& base, int baseExprIdx, const std::string& iraw, Emitter::TVal& out);
            // 下标偏移调整：虚拟重复视图按基底长取模，非虚拟原样返回；iraw 不可得返回空串。
            std::string adjustIndex(const Emitter::TVal& base, int baseExprIdx, const std::string& iraw);

          private:
            Emitter& em_;
            long long repeatBaseLen(const Emitter::TVal& t, int exprIdx) const;
        };
    }  // namespace detail
}  // namespace rp::cli
