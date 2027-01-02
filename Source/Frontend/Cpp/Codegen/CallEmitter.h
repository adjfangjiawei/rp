#pragma once

// 调用发射卫星类（自 Emitter 拆出）：emitCallT 分派、内置/转换/用户/经函数值四路调用、
// 窄口径内联与 TCO 重启、实参绑定与签名构建。状态经 Emitter& 访问。
// 状态经 Emitter& 访问；外部调用点以 PrintEmitter(*this).method(...) 临时对象形式调用。
#include <functional>
#include <vector>
#include <string>

#include "CodegenTypes.h"
#include "ModuleInternal.h"

namespace rp::cli {
    namespace detail {

        class Emitter;

        struct CallEmitter {
            explicit CallEmitter(Emitter& em) : em_(em) {}

            TVal emitCallT(const Expr& e, int eidx, std::vector<std::string>* outPtrs);
            bool tryEmitInlineCall(const Expr& e, int eidx);
            bool tryEmitInlineCallFor(const Expr& e, int eidx, const CallSite& cs);
            bool inlineEligible(int fi);
            bool callSitesAllInlineFoldable(int fi);
            TVal emitDirectUserCall(const Expr& e, int eidx, std::vector<std::string>* outPtrs, const CallSite& cs);
            bool tryEmitTcoRestart(const Expr& e, int eidx);
            void emitTcoRestart(const FunctionDecl& fn, long long sigKey, const std::vector<TVal>& paramArgT);
            TVal emitConversionCallT(const Expr& e, const std::string& canon);
            TVal emitBuiltinCallT(const Expr& e, const std::string& last);
            TVal emitBuiltinTypeT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinLenT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinOrdT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinFromBaseT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinToBaseT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinRandomT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitBuiltinGetAddressT(const Expr& e, const std::vector<TVal>& av, int ai0);
            TVal emitUserCallT(const Expr& e, int eidx, std::vector<std::string>* outPtrs);
            TVal emitViaFuncStoredCall(const Expr& e, const CallSite& cs, std::vector<std::string>* outPtrs);
            TVal funcArgValueT(const Expr& ae, const FuncParam& pm);
            TVal funcPtrConstT(int targetFile, int targetFunc);
            std::string resolveUserOutPtr(int aidx, const CellInfo& oi, bool nativeAbi);
            void bindUserCallArgs(const Expr& e, const FunctionDecl& fn, const CallSite* cs, long long sigKey, bool nativeAbi, std::vector<TVal>& paramArgT, std::vector<int>& argExprOfParam, std::vector<char>& hasArgT, std::vector<std::string>& paramPtr, std::vector<char>& argUsed);
            std::string buildUserCallSig(const Expr& e, const FunctionDecl& fn, long long sigKey, bool nativeAbi, const std::vector<TVal>& paramArgT, const std::vector<int>& argExprOfParam, const std::vector<std::string>& paramPtr);
            TVal finishUserCall(const Expr& e, const FunctionDecl& fn, long long sigKey, bool nativeAbi, const std::vector<std::string>& paramPtr, std::vector<std::string>* outPtrs);
            std::string emitCall(const Expr& e, int eidx, std::vector<std::string>* outPtrs);
            std::string addrOfArg(int idx);
            std::string emitForeignDefault(int targetFile, int exprIdx);
            TVal emitForeignDefaultT(int targetFile, int exprIdx);

            const std::vector<std::vector<std::string>>& keysFor(int fid, int fi);  // 本函数全部调用点的实参类型 -> 份键枚举（跨文件扫描，缓存；定义在 CodegenCall.cpp）

            void setupPrivSlots(int encFunc, const FunctionDecl* fn);
            void ensureFnDeclare(const std::string& sym, const FunctionDecl& fn);
            CellInfo sigInfoOf(const long long key, bool output, int pi);
        private:
            Emitter& em_;
        };

    }  // namespace detail
}  // namespace rp::cli
