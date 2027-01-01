#pragma once

#include <set>
#include <string>
#include <unordered_map>

// 字面量来源跟踪（LiteralSourceEmitter）的状态头：纯数据结构，不依赖 Emitter，
// 由 CodegenEmitter.h 挂为成员 litSourceState，发射逻辑全在 LiteralSource.cpp。
// 直转语义（streq_change 优化）：字符串格一次字面量赋值后，登记其内容的字面量池
// 首指针 SSA 与已知内容长度；比较读点（StrCompare）据此直读字面量池，免经格缓冲
// 的「写缓冲→读缓冲」往返与存储转发等待。任何非登记写入（普通 storeTo、非字面量
// storeTyped、FlatPieces 物化/补丁、用户调用收尾）一律失效该条目，宁可缺失不可冒充。
// 非 * 开头变量永远不能持有堆存储（本条全为帧格/字面量池指针，无堆）。
namespace rp::cli {
    namespace detail {

        struct LiteralSourceState {
            struct Entry {
                std::string ptr;         // 字面量池首指针 SSA（i8*，getelementptr 结果）
                long long len = -1;      // 已知内容字节数（与比较读点长度事实核对）
                std::set<std::string> syms;  // 来源池符号集（直接条目单符号；phi 条目为各分支池符号并集，供指针比较门禁）
                bool same(const Entry& o) const { return ptr == o.ptr && len == o.len; }
            };
            std::unordered_map<std::string, Entry> byPtr;  // 格（slotPtr/全局符号）-> 来源条目
        };

    }  // namespace detail
}  // namespace rp::cli
