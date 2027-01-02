#pragma once

// 格读写卫星类（自 Emitter 拆出）：强类型 load/store 全族、Dyn 路径 storeTo 家族、
// 原生字符串/字节所有权助手（nativeStr*）与 emitStr* 引用计数发射。状态经 Emitter&
// 访问；Emitter 侧调用点以 StoreEmitter(*this).method(...) 临时对象形式调用。
#include <string>

#include "CodegenTypes.h"

namespace rp::cli {
    namespace detail {

        class Emitter;

        struct StoreEmitter {
            explicit StoreEmitter(Emitter& em) : em_(em) {}

            void nativeStrIncrefPtr(const std::string& p);
            void nativeStrDecrefPtrVal(const std::string& p);
            void nativeStrIncrefPtrChecked(const std::string& p);
            void nativeStrDecrefPtrValChecked(const std::string& p);
            void nativeStrDecrefOld(const std::string& ptr);
            void freeOldBytes(const std::string& ptr);
            TVal copyBytesNative(const TVal& t);
            TVal heapCopyStringNative(const TVal& t);
            TVal escapeCopyNative(TVal t);
            TVal loadTyped(const std::string& ptr, const CellInfo& info);
            CellInfo infoForPtr(const std::string& ptr);
            TVal copyForStoreNative(const TVal& t, const CellInfo& info);
            TVal storeInlineText(const std::string& ptr, const CellInfo& info, const std::string& text);
            TVal storeTyped(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr = -1, bool borrow = false);
            TVal storeUnionCompact(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr, bool borrow);
            TVal storeStrTyped(const std::string& ptr, TVal sv, const TVal& val, const CellInfo& target, int valExpr);
            TVal storeTagged(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr);
            TVal storeBytesInline(const std::string& ptr, const TVal& sv, const TVal& val, const CellInfo& target, int valExpr);
            void storeTo(const std::string& ptr, const std::string& val, bool needCopy = true, int valExpr = -1, bool noStrRef = false);
            void storeInputParam(const std::string& ptr, const std::string& val);
            void storeToExpr(int idx, const std::string& val, int valExpr = -1);
            TVal loadNameTyped(const std::string& ptr);
            void emitStrIncref(const std::string& v);
            void emitStrDecrefVal(const std::string& v);
            void emitStrDecrefSlot(const std::string& ptr);
            std::string emitStrEscapeCopy(const std::string& v);

        private:
            Emitter& em_;
        };

    }  // namespace detail
}  // namespace rp::cli
