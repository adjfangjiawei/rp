#pragma once

// 语句发射卫星类（自 Emitter 拆出）：语句分派与各语句形态（if/while/switch/解构）、
// 变量语句初值存储链、拷贝入影子与循环写集扫描。
// 状态经 Emitter& 访问；外部调用点以 StmtEmitter(*this).method(...) 临时对象形式调用。
#include <string>
#include <unordered_set>

#include "CodegenTypes.h"
#include "ModuleInternal.h"

namespace rp::cli {
    namespace detail {

        class Emitter;

        struct StmtEmitter {
            explicit StmtEmitter(Emitter& em) : em_(em) {}

            void emitVarStmtByIndex(int vi);
            std::string varStmtValue(const VarStmt& st);
            void storeVarInit(const VarStmt& st, int vi, const std::string& ptr);
            bool storeVarInitRefRep(const VarStmt& st, int vi, const std::string& ptr);
            bool storeVarInitSsaForward(const VarStmt& st, int vi, const std::string& skey);
            bool storeVarInitRegTag(const VarStmt& st, int vi, const std::string& skey);
            bool storeVarInitAddrBind(const VarStmt& st, const std::string& ptr);
            void emitVarStmtImportBind(const VarStmt& st, int vi);
            void emitVarStmtPrivate(const VarStmt& st, int vi);
            void copyInShadows(const Stmt& s);
            void emitStmtRange(int b, int e, bool tail = false);
            void emitStmt(const Stmt& s);
            void emitDestructure(const Stmt& s);
            void emitIf(const Stmt& s);
            void emitWhile(const Stmt& s);
            void emitSwitch(const Stmt& s);
            void clearLoopCarriedFacts(int begin, int end);
            std::unordered_set<std::string> loopWrittenPtrs(int begin, int end, int& mode);  // mode: 0 精确写集 / 1 含调用（调用只可写全局格与实参格）/ 2 硬整批（目标不可分辨）

        private:
            Emitter& em_;
        };

    }  // namespace detail
}  // namespace rp::cli
