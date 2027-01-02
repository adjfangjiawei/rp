#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "StoreEmitter.h"
#include "FlatPieces.h"
#include "LiteralSource.h"

// ValueEmitter 方法定义：原生下标写（storeNativeIndexWrite；类声明在 ValueEmitter.h；自 CodegenStoreWrite.cpp 拆出）。


namespace rp::cli {
    namespace detail {

        bool ValueEmitter::storeNativeIndexWrite(const Expr& e, const TVal& val, int valExpr) {
            if (e.kind != ExprKind::Index || e.a < 0 || e.b < 0) return false;
            const Expr& base = em_.pf->exprs[(size_t)e.a];
            if (base.kind != ExprKind::Name && base.kind != ExprKind::DotIndex) return false;
            const std::string ptr = addrOfName(base);
            if (StoreEmitter(em_).infoForPtr(ptr).kind == CellKind::Str) LiteralSourceEmitter(em_).erasePtr(ptr);  // 下标写改字节：字面量来源失效
            if (ptr.empty()) return false;
            CellInfo info = StoreEmitter(em_).infoForPtr(ptr);
            if (!info.native()) return false;
            TVal idxT = emitValueT(e.b);
            const std::string iraw = int64OfT(idxT, e.b);
            if (iraw.empty()) return false;
            const auto byteOf = [&](const TVal& v) -> std::string {
                if (valExpr >= 0 && em_.isStringTypeSet(valExpr) && !em_.isInt64TypeSet(valExpr)) {
                    // 字符串值写下标：取首字节（空串写 0）
                    std::string p, ln;
                    if (v.kind == CellKind::Str) {
                        p = extractField("%rp.Str", v.v, 0);
                        ln = v.lenVal;
                    } else {
                        p = em_.dynGone<std::string>("dynField");
                        ln = em_.dynGone<std::string>("dynField");
                    }
                    const std::string eb = em_.fresh();
                    em_.line(eb + " = getelementptr inbounds i8, ptr " + p + ", i64 0");
                    const std::string b0 = em_.fresh();
                    em_.line(b0 + " = load i8, ptr " + eb);
                    if (ln.empty()) return b0;
                    const std::string isz = em_.fresh();
                    em_.line(isz + " = icmp eq i64 " + ln + ", 0");
                    const std::string bz = em_.fresh();
                    em_.line(bz + " = select i1 " + isz + ", i8 0, i8 " + b0);
                    return bz;
                }
                std::string x = int64OfT(v, valExpr);
                if (x.empty()) x = em_.dynGone<std::string>("dynField");
                const std::string b8 = em_.fresh();
                em_.line(b8 + " = trunc i64 " + x + " to i8");
                return b8;
            };
            if (info.kind == CellKind::Bytes) {
                if (info.inlineLen >= 0) {
                    // 定长内联格直写（02 篇）：可判定越界已由检查器在编译期报错，判定不了时实际越界是未定义行为——
                    // 不生成界限检查、不写时拷贝、不补 0 扩展，字节直接落进格内 [L x i8] 存储
                    const std::string nn = std::to_string(info.inlineLen);
                    const std::string eb = em_.fresh();
                    em_.line(eb + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 " + iraw);
                    em_.line("store i8 " + byteOf(val) + ", ptr " + eb);
                    return true;
                }
                // 堆描述符形（unsafe *b 与未内联格）：借用（own!=1）时写时拷贝一份后直写堆缓冲，界内下标不查界限； 非 * 开头变量永远不能持有堆存储。
                // 越界是未定义行为，不再生成补 0 扩展分支（02 篇）
                TVal bt = StoreEmitter(em_).loadTyped(ptr, em_.infoForType("bytes"));
                const std::string p = extractField("%rp.Bytes", bt.v, 0);
                const std::string off = extractField("%rp.Bytes", bt.v, 1);
                const std::string own = extractField("%rp.Bytes", bt.v, 3);
                const std::string cOwn = em_.fresh(), Lown = em_.freshLabel(), Lcow = em_.freshLabel(), Lwrite = em_.freshLabel(), Ljoin = em_.freshLabel();
                em_.line(cOwn + " = icmp eq i64 " + own + ", 1");
                em_.brIf(cOwn, Lown, Lcow);
                em_.block(Lown);
                const std::string predOwn = em_.curBlock;
                em_.br(Lwrite);
                em_.block(Lcow);
                TVal copied = StoreEmitter(em_).copyBytesNative(bt);
                em_.line("store %rp.Bytes " + copied.v + ", ptr " + ptr);
                const std::string p2 = extractField("%rp.Bytes", copied.v, 0);
                const std::string off2 = extractField("%rp.Bytes", copied.v, 1);
                const std::string predCow = em_.curBlock;
                em_.br(Lwrite);
                em_.block(Lwrite);
                const std::string useP = em_.fresh(), useOff = em_.fresh();
                em_.line(useP + " = phi ptr [ " + p + ", %" + predOwn + " ], [ " + p2 + ", %" + predCow + " ]");
                em_.line(useOff + " = phi i64 [ " + off + ", %" + predOwn + " ], [ " + off2 + ", %" + predCow + " ]");
                const std::string eff = em_.fresh(), eb = em_.fresh();
                em_.line(eff + " = add nsw i64 " + iraw + ", " + useOff);
                em_.line(eb + " = getelementptr inbounds i8, ptr " + useP + ", i64 " + eff);
                em_.line("store i8 " + byteOf(val) + ", ptr " + eb);
                em_.br(Ljoin);
                em_.block(Ljoin);
                return true;
            }
            if (info.kind == CellKind::Str) {
                {   // F: 虚拟重复视图下标写分派（FlatPieces 类：短串栈物化/长串三片/定长栈物化）；非 * 开头变量永远不能持有堆存储。
                    FlatPiecesEmitter fpW(em_);
                    if (fpW.tryPatchWrite(e, val, valExpr, iraw)) return true;
                }
                if (info.inlineLen >= 0) {
                    // 内联格（含池格）直写：可判定越界由检查器报错，判定不了是未定义行为（同 bytes 内联口径）
                    const std::string nn = std::to_string(info.inlineLen);
                    const std::string eb = em_.fresh();
                    em_.line(eb + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 " + iraw);
                    em_.line("store i8 " + byteOf(val) + ", ptr " + eb);
                    return true;
                }
                TVal bt = StoreEmitter(em_).loadTyped(ptr, em_.infoForType("string"));
                std::string p, len, k2;
                if (!strFieldsOf(bt, e.a, p, len, k2)) return false;
                if (len.empty()) return false;
                const std::string cLo = em_.fresh(), cHi = em_.fresh(), cIn = em_.fresh();
                em_.line(cLo + " = icmp sge i64 " + iraw + ", 0");
                em_.line(cHi + " = icmp slt i64 " + iraw + ", " + len);
                em_.line(cIn + " = and i1 " + cLo + ", " + cHi);
                const std::string Lin = em_.freshLabel(), Ljoin = em_.freshLabel();
                em_.brIf(cIn, Lin, Ljoin);
                em_.block(Lin);
                if (info.inlineLen >= 0 || em_.provOf(ptr) == 2) {  // 内联格/池格原地写字节，不回填描述符
                    const std::string eb = em_.fresh();
                    em_.line(eb + " = getelementptr inbounds i8, ptr " + p + ", i64 " + iraw);
                    em_.line("store i8 " + byteOf(val) + ", ptr " + eb);
                    em_.br(Ljoin);
                } else {
                    bt.lenVal = len;
                    TVal copied = StoreEmitter(em_).heapCopyStringNative(bt);
                    StoreEmitter(em_).nativeStrDecrefOld(ptr);
                    em_.line("store %rp.Str " + copied.v + ", ptr " + ptr);
                    em_.cellProv[ptr] = 1;
                    KindsEmitter(em_).setCellLen(ptr, len, e.a);

                    const std::string p2 = extractField("%rp.Str", copied.v, 0);
                    const std::string eb = em_.fresh();
                    em_.line(eb + " = getelementptr inbounds i8, ptr " + p2 + ", i64 " + iraw);
                    em_.line("store i8 " + byteOf(val) + ", ptr " + eb);
                    em_.br(Ljoin);
                }
                em_.block(Ljoin);
                return true;
            }
            if (info.kind == CellKind::Tuple) {
                long long k = 0;
                const int n = (int)info.shape.elemTypes.size();
                std::string elemPtr;
                if (em_.constIntOf(e.b, k)) {
                    const long long adj = k < 0 ? k + n : k;
                    if (adj < 0 || adj >= n) return false;
                    elemPtr = em_.fresh();
                    em_.line(elemPtr + " = getelementptr inbounds " + info.shape.llvmTy + ", ptr " + ptr + ", i64 0, i32 " + std::to_string(adj));
                    StoreEmitter(em_).storeTyped(elemPtr, val, em_.infoForType(info.shape.elemTypes[(size_t)adj]), valExpr);
                    return true;
                }
                const std::string adj = em_.fresh(), neg = em_.fresh();
                em_.line(neg + " = icmp slt i64 " + iraw + ", 0");
                const std::string nn = em_.fresh();
                em_.line(nn + " = add nsw i64 " + iraw + ", " + std::to_string(n));
                em_.line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                elemPtr = "";
                for (int i = 0; i < n; ++i) {
                    const std::string ep = em_.fresh();
                    em_.line(ep + " = getelementptr inbounds " + info.shape.llvmTy + ", ptr " + ptr + ", i64 0, i32 " + std::to_string(i));
                    if (elemPtr.empty()) { elemPtr = ep; continue; }
                    const std::string c = em_.fresh(), sel = em_.fresh();
                    em_.line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                    em_.line(sel + " = select i1 " + c + ", ptr " + ep + ", ptr " + elemPtr);
                    elemPtr = sel;
                }
                if (elemPtr.empty()) return false;
                // 动态下标写异型元组：按元素实际类型分派不可行，退回旧路径（已发射下标表达式，改走旧写路径会重复副作用，故此处按首元素类型存）
                em_.dynGone<void>("slowpath-tuple-write-hetero");  // 慢路径桩：动态下标写异型元组退回旧路径按首元素类型存，命中即崩溃
                StoreEmitter(em_).storeTyped(elemPtr, val, em_.infoForType(info.shape.elemTypes[0]), valExpr);
                return true;
            }
            return false;
        }

    }  // namespace detail
}  // namespace rp::cli