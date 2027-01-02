#pragma once

// 值发射卫星类（自 Emitter 拆出）：emitValueT 家族、二元/比较运算的强类型与
// Dyn 双路、真值与整数/浮点取值助手、值构造器（make*）与字段拆解。
// 状态经 Emitter& 访问；外部调用点以 PrintEmitter(*this).method(...) 临时对象形式调用。
#include <functional>
#include <optional>
#include <vector>
#include <string>

#include "CodegenTypes.h"
#include "ModuleInternal.h"

namespace rp::cli {
    namespace detail {

        class Emitter;

        struct ValueEmitter {
            explicit ValueEmitter(Emitter& em) : em_(em) {}

            TVal emitValueT(int idx);
            TVal emitValueTCore(int idx);
            TVal emitValueTLiteral(int idx, const Expr& e);
            TVal emitValueTName(int idx, const Expr& e);
            TVal emitValueTUnary(int idx, const Expr& e);
            TVal emitValueTAssign(int idx, const Expr& e);
            TVal emitValueTArrowChain(int idx, const Expr& e);
            TVal emitValueTArrowSeg(int idx, const Expr& e);
            TVal loadPoolViewT(const Expr& ex, const std::string& ptr);
            TVal emitValueTDotIndex(int idx, const Expr& e);
            TVal emitValueTIndex(int idx, const Expr& e);
            TVal emitValueTTuple(int idx, const Expr& e);
            std::string emitValue(int idx);
            TVal emitBinaryT(int idx, const Expr& e);
            TVal emitCompareT(int idx, const Expr& e);
            std::string emitBinary(const Expr& e);
            std::string emitCompare(const Expr& e);
            TVal asBoolT(const TVal& t, int exprIdx);
            TVal negateBoolT(const TVal& t, int exprIdx);
            bool trySimplifyBoolBinary(int idx, const Expr& e, TVal& out);
            bool trySimplifyBoolCompare(int idx, const Expr& e, TVal& out);
            std::string truthyT(const TVal& t, int exprIdx);
            std::string truthyExpr(int idx, const std::string& v);
            std::string truthy(const std::string& v);
            std::string boolTagOf(int idx, const std::string& v);
            std::string boolFromCond(const std::string& c);
            std::string int64OfT(const TVal& t, int exprIdx);
            std::string i128OfT(const TVal& t);
            std::string f64OfT(const TVal& t);
            std::string typedInt64Val(const TVal& t, int exprIdx);
            bool strFieldsOf(const TVal& t, int exprIdx, std::string& p, std::string& len, std::string& knd);
            bool bytesFieldsOf(const TVal& t, int exprIdx, std::string& p, std::string& off, std::string& len);
            std::optional<TVal> nativeView(const TVal& t, int exprIdx);
            TVal makeNativeT(const CellInfo& info, const std::string& v, int aux = -1);
            TVal makeNoneT();
            TVal makeBoolT(const std::string& v);
            TVal makeStrFromParts(const std::string& p, const std::string& lenVal, int aux);
            TVal makeBytesFromParts(const std::string& p, const std::string& off, const std::string& len, const std::string& ownText, int aux);
            TVal tupleElemTVal(const TVal& t, const TupleShape& sh, size_t i);
            TVal buildTupleT(const std::vector<TVal>& elems, const TupleShape& sh);
            TVal fromDynToInfo(const TVal& t, const CellInfo& info);
            TVal convertNativeToInfo(const TVal& t, const CellInfo& info);
            std::string extractField(const std::string& ty, const std::string& v, int idx);
            std::string castIntTo(const std::string& v, const std::string& fromTy, const std::string& toTy);
            std::string castFloatTo(const std::string& v, const std::string& fromTy, const std::string& toTy);
            std::string loadName(const Expr& e);
            void writebackT(const Expr& e, const TVal& v);
            void shiftWriteback(const Expr& e, const std::string& v);
            std::string addrOfName(const Expr& e);
            std::string snapSlotFor(const std::string& key);
            std::string snapPtrOf(int exprIdx);
            void storeSnapVal(const std::string& key, const std::string& val);
            std::string loadSnapVal(const std::string& key);
            bool constIntOfExpr(int idx, long long& out);
            bool constStringOfExpr(int idx, std::string& out);
            std::string foldedStringConst(const std::string& text);
            std::string idxRaw(const std::string& idxVal);
            bool storeNativeIndexWrite(const Expr& e, const TVal& val, int valExpr);
            bool exprReadsPtr(int idx, const std::string& ptr);
            TVal makeLiteralT(BasicKind bk, const std::string& intText, double fv, bool bv,
                              const std::string& text, const std::string& sym, const std::string& typeName);
            TVal concatStrT(const TVal& a, const TVal& b, int ea, int eb);
            TVal concatBytesT(const TVal& a, const TVal& b, int ea, int eb);
            void decrefFreshStrOperand(const TVal& t, const std::string& p, const std::string& /*knd*/);
            std::string fastStringConcat(const std::string& av, const std::string& bv);
            std::string cmpFromOrd(int code, const std::string& ord);


            std::string binopCall(int code, const std::string& a, const std::string& b, int mode = 0);
        private:
            Emitter& em_;
        };

    }  // namespace detail
}  // namespace rp::cli
