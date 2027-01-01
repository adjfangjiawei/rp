#pragma once

#include <string>
#include <unordered_map>
#include <vector>

// F（下标写虚拟重复视图）的前端跟踪状态：独立新类 FlatPieces 的状态头。
// 本头只含纯数据结构（不依赖 Emitter），由 CodegenEmitter.h 挂为成员，
// 发射逻辑全在 FlatPieces.cpp，不往现有文件堆实现。
namespace rp::cli {
    namespace detail {

        // FlatPieces 的单一片段（≤3 片定长槽位的逻辑形态，超限走物化）：
        // RawSlice: text 即字节内容（字面量/补丁字节）；
        // SlicedRepeat: 对基底 text 的裁剪重复视图（总长 len、基底内偏移 offset）；
        // PatchByte: 运行期单字节补丁（patchByteOp 为已发射的 i8 SSA，len 恒 1）。
        struct FlatPiece {
            enum class Kind { Raw, SlicedRepeat, PatchByte } kind = Kind::Raw;
            std::string text;          // Raw: 字节内容；SlicedRepeat: 基底文本
            long long len = 0;         // 本片总字节数
            long long offset = 0;      // SlicedRepeat: 在基底中的起始偏移（0<=offset<基底长）
            std::string patchByteOp;   // PatchByte: i8 SSA 文本
        };

        // 被跟踪字符串变量的当前值描述（二选一，恒栈禁堆）：
        // StackSlice: 当前函数栈帧私有缓冲物化（编译期常量尺寸定长 alloca；总长<=64 方案 A，
        //   长串二次写/控制流预物化同为定长、超上限拒绝；非 * 开头变量永远不能持有堆存储），后续写直写缓冲；
        // Pieces: 长串单点补丁三片视图（零分配，前端符号表描述，消费时流式发射）。
        struct FlatEntry {
            enum class Kind { StackSlice, Pieces } kind = Kind::Pieces;
            std::string bufPtr;       // StackSlice: 栈缓冲首指针 SSA
            std::string totalOp;      // StackSlice: 总长操作数（常量数字串或 SSA 名）
            long long totalConst = -1;
            bool hasKnownText = false;  // 编译期已知全字节内容（≤1MB 折叠上限内）
            std::string knownText;
            std::vector<FlatPiece> pieces;  // Pieces 模式（1..3 片）
            long long rev = 0;              // 内容修订计数（分支/循环汇合时全文本失效判定）
        };

        struct FlatPiecesState {
            std::unordered_map<std::string, FlatEntry> byCell;  // 格键（addrOfName 规范化）-> 条目
            // 循环入口快照栈（prepareLoop 压入、汇合时合并弹出）：循环体内新建条目不得跨循环沿用
            std::vector<std::unordered_map<std::string, FlatEntry>> loopSnaps;
        };

    }  // namespace detail
}  // namespace rp::cli
