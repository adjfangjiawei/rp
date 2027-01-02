#pragma once

// Emitter 核心状态面：模块装配（pending/ir）、文件/函数帧、槽表、辅助索引与补丁缓存。
// 字段原在 Emitter 单体中（上帝结构体拆分第一步）；跨面方法仍在 Emitter，
// 本面只放仅用本面状态的方法（fresh/slotAt/auxIndex 等）。

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

#include "ModuleInternal.h"
#include "CodegenTypes.h"
#include "CodegenUtil.h"

namespace rp::cli {
    namespace detail {

        struct EmitterCore {
            const System* sys = nullptr;
            const ParsedFile* pf = nullptr;   // 当前表达式归属文件（默认值切换用）
            int fileId = -1;
            int curEnc = -1;   // 当前发射的函数下标（-1=顶层帧）；emitStmtRange 跳过异函数语句（嵌套函数体不内联执行）
            std::string ir;                   // 函数定义正文
            std::string pending;              // 字面量全局/单元/跨文件声明（模块级，发射中增补）
            int counter = 0;
            int labelCtr = 0;
            std::vector<std::string> slotPtr; // 槽号 -> 指针 SSA 名（%sN / 输出参数的入参 ptr）
            std::unordered_map<std::string, std::string> snapSlotByKey;  // 虚拟重复快照槽：变量格指针键 -> %sn*（假变长，beginFunc 清）
            std::unordered_map<int, std::string> repTotalRegByExpr;      // ArrowSeg 下标 -> 运行期总份数寄存器（同函数内）
            std::string repCtrSlot;                                     // 流式重复打印循环计数格（懒分配，入口提升）
            mutable bool scrUsed = false;     // %scr 临时槽被引用才在入口块补 alloca（未用则零占用）
            size_t scrPos = 0;                // 入口块起始插入点（finishScr 回填）
            std::unordered_map<long long, std::string> symCache;
            std::unordered_set<std::string> ownSyms;
            std::unordered_set<std::string> declaredSyms;
            std::string curBlock = "entry";  // 当前基本块名（phi 前驱用）  // pending 里已输出的名字（单元/字面量/函数声明共用命名空间无冲突规则：字面量 rpS$、单元 rpG$/rpB$/rpP$、函数同形）
            std::unordered_map<int, int> slotMaxByEnc;     // encFunc+1 -> 最大槽号+1（本文件）
            std::string retLabel;   // 当前函数统一出口标号（单独 ↑ 返回语句跳转至此）
            std::unordered_map<const ParsedFile*, AuxIndex> auxByPf;
            std::vector<char> stmtDone;

        const std::string& symOf(int fid, int fi) {
            const long long key = ((long long)fid << 32) | (unsigned int)(fi + 1);
            const auto it = symCache.find(key);
            if (it != symCache.end()) return it->second;
            return symCache.emplace(key, functionSymbol(*sys, fid, fi)).first->second;
        }
        // 原生字符串格事实（流敏感，分支/循环汇合时合并不一致即失效）：
        // cellProv：格 ptr -> 当前所有权类（0 静态/借入 1 堆 2 自有存储 3 参数借入）；
        // cellLen：格 ptr -> 编译期已知长度。跨函数读全局格无事实（aux=-1，逃逸时按长度转堆副本）。 非 * 开头变量永远不能持有堆存储。
        // 临时元组 SSA -> 各元素 (aux, lenVal)：buildTupleT 与 Dyn 元组转换时登记
        // 数值打包值的载荷出处（packed SSA 名 -> (lo,hi) / double SSA 名）：落格窄存储用。
        // 只写 tag 与载荷字段，其余字段按 tag 分派永不读（既存字段残留无害），
        // 免整结构体存储在优化后变成逐轮 memset 常量尾部（fn_call_loop 实测瓶颈）。
        // 参数代入内联帧栈（CodegenCall tryEmitInlineCall）：窄口径内联时形参读直接取已求值实参值
        // 模板份专有格（02 篇）：异类型实参各一份，专有变量每份独立。
        // 份键 = 各输入参数在全部调用点的静态类型名组合（笛卡尔积枚举，末尾恒有全空缺省份）；
        // 函数入口按输入参数的实际 typename 选份，专有格读写走选中份的槽。
        // 本文件辅助索引（按 pf 指针缓存，默认值发射会临时切换 pf）：专有格名按 encFunc 分桶 +
        // introLocals 首命中表。原 setupPrivSlots/emitWhile 每（函数/循环）全表扫 pf->variables/exprs，
        // 单文件 O(F·(V+E))；索引建一次后每查 O(1)/O(log n)，内容与原扫描逐项等价（桶序=表序、去重口径不变）。
        const AuxIndex& auxIndex() {
            const auto found = auxByPf.find(pf);
            if (found != auxByPf.end()) return found->second;
            AuxIndex idx;
            if (pf) {
                std::unordered_map<int, std::unordered_set<std::string>> seenByEnc;
                const auto addName = [&](int enc, const std::string& nm) {
                    if (nm.empty()) return;
                    if (seenByEnc[enc].insert(nm).second) idx.privNamesByEnc[enc].push_back(nm);
                };
                for (int vi = 0; vi < (int)pf->variables.size(); ++vi) {
                    const VarStmt& vs = pf->variables[(size_t)vi];
                    if (vs.binding == VarBinding::PrivateGlobal) {
                        const int ow = vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc;
                        addName(ow, vs.name);
                        addName(ow, vs.cellName);
                    }
                    if (vs.slot >= 0 && isLocalish(vs.binding))
                        idx.introLocalByKey.emplace(std::make_pair(vs.enclosingFunc, vs.name), vi);
                }
                for (const Expr& e : pf->exprs)
                    if (e.bindKind == VarBinding::PrivateGlobal) {
                        addName(e.bindOwnerFunc >= 0 ? e.bindOwnerFunc : e.encFunc, e.bindCellName);
                        if (!e.parts.empty()) addName(e.encFunc, e.parts.back());
                    }
            }
            return auxByPf.emplace(pf, std::move(idx)).first->second;
        }
        // 表达式编译期已知字符串长度（ExprCheck 注解），-1 = 未知
        long long exprStrLen(int idx) const {
            if (!pf || idx < 0 || idx >= (int)pf->exprs.size()) return -1;
            const long long L = pf->exprs[(size_t)idx].strLen;
            if (L >= 0) return L;
            const Expr& e = pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Literal && e.basicKind == BasicKind::Bytes)
                return (long long)e.textValue.size();
            return -1;
        }

            std::string fresh();
            std::string freshLabel();
            bool irReplaceFrom(const std::string& from, const std::string& to, size_t pos);  // ir 子串替换（头 phi 回边占位符改写）
            std::string slotAt(int slot) const;

            bool boolExprPure(int idx, int depth) const;
            bool boolExprStructEq(int x, int y, int depth) const;
            bool boolLiteralOf(int idx, bool& out, int depth) const;
            std::string captureArgOf(const CaptureInfo& ci, int which);  // which 恒 0=格
            bool constIntOf(int ix, long long& out);
            void dceDeadStrInserts();  // 死字面量字符串聚合行消除（模块装配前按函数段计数删孤行）
            void dceDeadPureOps();     // 死纯运算行消除（无引用纯运算行整段删除，迭代至不动点）
            void ensureDecimalTabs();  // 十进制位数查表惰性发射一份（pending，declaredSyms 防重）  // 寄存器打包十进制直发：打包寄存器整字直存输出缓冲，一次边界判定（出口块 Lexit 由调用方开启）  // i64 值十进制直打输出缓冲：寄存器除数循环逐位取商直拷数字字节，出口块 Lexit 由调用方开启
            int filePathsSize() const;
            bool inlineArgPure(int root) const;
            bool isBoolTypeSet(int idx) const;
            bool isBytesTypeSet(int idx) const;
            bool isFloat64TypeSet(int idx) const;
            bool isInt64TypeSet(int idx) const;
            bool isStringTypeSet(int idx) const;
            bool literalInt64Of(int idx, long long& out) const;
            bool literalStringOf(int idx, std::string& out) const;
            bool mayStr(int idx) const;
            std::string ptrOfLocalish(int owner, int slot);  // 属主层走 slotAt、捕获层走 %c<owner>_<slot>
            int shiftBase(int exprIdx) const;
            std::string singleTypeOf(int ix) const;
            bool typeNeedsCopy(int idx) const;
        };

    }  // namespace detail
}  // namespace rp::cli
