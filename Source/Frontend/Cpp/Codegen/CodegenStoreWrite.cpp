#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "StoreEmitter.h"
#include "FlatPieces.h"
#include "LiteralSource.h"

// Emitter 方法定义：写入目标格（storeTo 家族与下标写）（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {

        // 内联 bytes 格写：源描述符的 ptr/off/len 按格宽截断后 memcpy 进格、余量补零（分类器保证同长）。
        // 格内只有内容字节，无描述符、无堆缓冲；深拷贝语义由 memcpy 保证（源缓冲此后与格脱钩）。 非 * 开头变量永远不能持有堆存储。
        TVal StoreEmitter::storeBytesInline(const std::string& ptr, const TVal& sv, const TVal& val, const CellInfo& target, int valExpr) {
            const std::string nn = std::to_string(target.inlineLen);
            const std::string gp = em_.fresh();
            em_.line(gp + " = getelementptr inbounds [" + nn + " x i8], ptr " + ptr + ", i64 0, i64 0");
            if (val.kind == CellKind::None || (val.isDyn() && val.v == "zeroinitializer")) {
                const std::string mc = em_.fresh();
                em_.line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + nn + ")");
                em_.cellProv[ptr] = 2;
                KindsEmitter(em_).setCellLen(ptr, "0", -1);
                return ValueEmitter(em_).makeBytesFromParts(gp, "0", "0", "0", 2);
            }
            const std::string sp = ValueEmitter(em_).extractField("%rp.Bytes", sv.v, 0);
            const std::string soff = ValueEmitter(em_).extractField("%rp.Bytes", sv.v, 1);
            std::string slen = sv.lenVal;
            if (slen.empty()) slen = ValueEmitter(em_).extractField("%rp.Bytes", sv.v, 2);
            const std::string src = em_.fresh(), isNull = em_.fresh(), lenG = em_.fresh(), over = em_.fresh(), lenC = em_.fresh(), srcG = em_.fresh();
            em_.line(src + " = getelementptr inbounds i8, ptr " + sp + ", i64 " + soff);
            em_.line(isNull + " = icmp eq ptr " + sp + ", null");
            em_.line(lenG + " = select i1 " + isNull + ", i64 0, i64 " + slen);
            em_.line(over + " = icmp ugt i64 " + lenG + ", " + nn);
            em_.line(lenC + " = select i1 " + over + ", i64 " + nn + ", i64 " + lenG);
            em_.line(srcG + " = select i1 " + isNull + ", ptr " + ptr + ", ptr " + src);
            const std::string dc = em_.fresh();
            em_.line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + srcG + ", i64 " + lenC + ")");
            { const std::string rem = em_.fresh(), zp = em_.fresh(), mc = em_.fresh();
              em_.line(rem + " = sub nsw i64 " + nn + ", " + lenC);
              em_.line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + lenC);
              em_.line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + rem + ")"); }
            em_.cellProv[ptr] = 2;
            KindsEmitter(em_).setCellLen(ptr, slen, valExpr);
            return ValueEmitter(em_).makeBytesFromParts(gp, "0", lenC, "0", 2);
        }

        TVal StoreEmitter::loadNameTyped(const std::string& ptr) {
            if (!ptr.empty() && ptr[0] == '@') {
                KindsEmitter(em_).computeKinds();
                const auto cit = em_.constCellBySym.find(em_.stripCopySuffix(ptr.substr(1)));
                if (cit != em_.constCellBySym.end()) return LiteralEmitter(em_).constCellTVal(cit->second);
                const auto fit = em_.ssaForwardBySym.find(em_.stripCopySuffix(ptr.substr(1)));
                if (fit != em_.ssaForwardBySym.end()) return fit->second;  // SSA 直传：读点取写点寄存器值
                const auto rit = em_.regTagBySym.find(em_.stripCopySuffix(ptr.substr(1)));
                if (rit != em_.regTagBySym.end()) { TVal r; r.kind = CellKind::I64; r.typeName = "int-64"; r.ty = "i64"; r.v = rit->second; return r; }  // 寄存器 tag 变量读：取 tag 寄存器（print 按 tag 分派直打）
            }
            CellInfo info = infoForPtr(ptr);
            if (info.kind == CellKind::Str && info.inlineLen >= 0) {
                const auto lit2 = em_.litSourceState.byPtr.find(ptr);
                if (lit2 != em_.litSourceState.byPtr.end()) {
                    // 字面量来源在册：描述符直指字面量池（池字节与登记长即格逻辑内容；
                    // 缓冲在条目存续期可陈旧——资格格写点不物化，非资格格写点已全物化，二者经本口皆正确）
                    const std::string ins = em_.fresh();
                    em_.line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + lit2->second.ptr + ", 0");
                    TVal r; r.kind = CellKind::Str; r.typeName = "string"; r.ty = "%rp.Str";
                    r.v = ins; r.aux = 2;
                    r.lenVal = std::to_string(lit2->second.len);
                    return r;
                }
            }
            if (info.native()) return loadTyped(ptr, info);
            const std::string t = em_.fresh();
            em_.dynGone<void>("dyn-line-emit");
            return em_.dynGone<TVal>("makeDynT");
        }

        bool EmitterCore::mayStr(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return true;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            if (ts.empty()) return true;
            for (const std::string& m : ts) if (m == "string") return true;
            return false;
        }

        void StoreEmitter::emitStrIncref(const std::string& v) {
            const std::string tg = em_.fresh(), f2 = em_.fresh(), pp = em_.fresh(), c5 = em_.fresh(), c1 = em_.fresh(), cor = em_.fresh();
            const std::string Ldo = em_.freshLabel(), Ldone = em_.freshLabel();
            em_.dynGone<void>("dyn-line-emit");
            em_.dynGone<void>("dyn-line-emit");
            em_.dynGone<void>("dyn-line-emit");
            em_.line(c5 + " = icmp eq i64 " + tg + ", 5");
            em_.line(c1 + " = icmp eq i64 " + f2 + ", 1");
            em_.line(cor + " = and i1 " + c5 + ", " + c1);
            em_.brIf(cor, Ldo, Ldone);
            em_.block(Ldo);
            const std::string hp = em_.fresh(), cnt = em_.fresh(), nn = em_.fresh();
            em_.line(hp + " = getelementptr inbounds i8, ptr " + pp + ", i64 -8");
            em_.line(cnt + " = load i64, ptr " + hp);
            em_.line(nn + " = add nsw i64 " + cnt + ", 1");
            em_.line("store i64 " + nn + ", ptr " + hp);
            em_.br(Ldone);
            em_.block(Ldone);
        }

        void StoreEmitter::emitStrDecrefVal(const std::string& v) {
            const std::string tg = em_.fresh(), f2 = em_.fresh(), pp = em_.fresh(), c5 = em_.fresh(), c1 = em_.fresh(), cor = em_.fresh();
            const std::string Ldo = em_.freshLabel(), Lfree = em_.freshLabel(), Ldone = em_.freshLabel();
            em_.dynGone<void>("dyn-line-emit");
            em_.dynGone<void>("dyn-line-emit");
            em_.dynGone<void>("dyn-line-emit");
            em_.line(c5 + " = icmp eq i64 " + tg + ", 5");
            em_.line(c1 + " = icmp eq i64 " + f2 + ", 1");
            em_.line(cor + " = and i1 " + c5 + ", " + c1);
            em_.brIf(cor, Ldo, Ldone);
            em_.block(Ldo);
            const std::string hp = em_.fresh(), cnt = em_.fresh(), nn = em_.fresh(), is0 = em_.fresh();
            em_.line(hp + " = getelementptr inbounds i8, ptr " + pp + ", i64 -8");
            em_.line(cnt + " = load i64, ptr " + hp);
            em_.line(nn + " = sub nsw i64 " + cnt + ", 1");
            em_.line("store i64 " + nn + ", ptr " + hp);
            em_.line(is0 + " = icmp eq i64 " + nn + ", 0");
            em_.brIf(is0, Lfree, Ldone);
            em_.block(Lfree);
            em_.line("call void @free(ptr " + hp + ")");
            em_.br(Ldone);
            em_.block(Ldone);
        }

        void StoreEmitter::emitStrDecrefSlot(const std::string& ptr) { emitStrDecrefVal(em_.dynGone<std::string>("loadFrom")); }

        std::string StoreEmitter::emitStrEscapeCopy(const std::string& v) {
            const std::string tg = em_.fresh(), f2 = em_.fresh(), c5 = em_.fresh(), c2 = em_.fresh(), cor = em_.fresh();
            const std::string Ldo = em_.freshLabel(), Ldone = em_.freshLabel();
            const std::string prev = em_.curBlock;
            em_.dynGone<void>("dyn-line-emit");
            em_.dynGone<void>("dyn-line-emit");
            em_.line(c5 + " = icmp eq i64 " + tg + ", 5");
            em_.line(c2 + " = icmp eq i64 " + f2 + ", 2");
            em_.line(cor + " = and i1 " + c5 + ", " + c2);
            em_.brIf(cor, Ldo, Ldone);
            em_.block(Ldo);
            const std::string r = em_.dynGone<std::string>("callRt");
            em_.br(Ldone);
            em_.block(Ldone);
            const std::string res = em_.fresh();
            em_.dynGone<void>("dyn-line-emit");
            em_.freshStr.insert(res);
            return res;
        }

        void StoreEmitter::storeTo(const std::string& ptr, const std::string& val, bool needCopy, int valExpr, bool noStrRef) {
            // 性能纪律：无类型写入无法按形态登记来源——只失效被写的那一格条目（erasePtr 指名 ptr），禁整批污染。
            // 这是构成性正确下界（来源=类型未知的写入点本身），不是可收窄的回避行为；有类型写路径（storeTyped 等）按格登记不走此路
            // 原生格（静态单类型）：动态值转换后按原生类型存储（值语义副本规则同动态格）
            {
                CellInfo tinfo = infoForPtr(ptr);
                if (tinfo.native()) {
                    TVal in = ValueEmitter(em_).convertNativeToInfo(em_.dynGone<TVal>("makeDynT"), tinfo);
                    if (em_.freshStr.count(val)) {
                        // 新产临时值归属权转移（同旧路径 freshTmp 移动语义）：aux=1 时 storeTyped 不增引用
                        if (tinfo.kind == CellKind::Str) { in.aux = 1; em_.freshTypedStr.insert(in.v); }
                        if (tinfo.kind == CellKind::Bytes) {
                            // 通用值盒 无自有标志：重建 own=1 视图走移动支，覆写时基址才会被释放
                            const std::string bp = ValueEmitter(em_).extractField("%rp.Bytes", in.v, 0);
                            const std::string bo = ValueEmitter(em_).extractField("%rp.Bytes", in.v, 1);
                            const std::string bl = ValueEmitter(em_).extractField("%rp.Bytes", in.v, 2);
                            in = ValueEmitter(em_).makeBytesFromParts(bp, bo, bl, "1", 1);
                            em_.freshTypedBytes.insert(in.v);
                        }
                    }
                    storeTyped(ptr, in, tinfo, valExpr, false);
                    return;
                }
            }
            // 数值打包值窄存储：int 只写 tag/lo/hi、float 只写 tag/double（其余字段不经 tag 分派不读），
            // 避免整结构体存储被后端拆成"逐轮 memset 常量尾部"。数值无深拷贝对象，直通等价。
            if (const auto iit = em_.intPairOf.find(val); iit != em_.intPairOf.end()) {
                const std::string g0 = em_.fresh(), g1 = em_.fresh(), g2 = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                em_.dynGone<void>("dyn-line-emit");
                em_.dynGone<void>("dyn-line-emit");
                em_.line("store i64 3, ptr " + g0);
                em_.line("store i64 " + iit->second.first + ", ptr " + g1);
                em_.line("store i64 " + iit->second.second + ", ptr " + g2);
                return;
            }
            if (const auto fit = em_.floatDblOf.find(val); fit != em_.floatDblOf.end()) {
                const std::string g0 = em_.fresh(), g3 = em_.fresh();
                em_.dynGone<void>("dyn-line-emit");
                em_.dynGone<void>("dyn-line-emit");
                em_.line("store i64 4, ptr " + g0);
                em_.line("store double " + fit->second + ", ptr " + g3);
                return;
            }
            // 数值字面量同走窄存储：整结构体存储会在优化后变成逐轮 memset 常量尾部
            // （var_div_loop 里 d=3 的重置支实测如此）；类型码字段一并写入。
            {
                long long llo = 0, lhi = 0, lcode = 0;
                if (em_.dynGone<bool>("literalIntParts")) {
                    const std::string g0 = em_.fresh(), g1 = em_.fresh(), g2 = em_.fresh(), g5 = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    em_.line("store i64 3, ptr " + g0);
                    em_.line("store i64 " + std::to_string(llo) + ", ptr " + g1);
                    em_.line("store i64 " + std::to_string(lhi) + ", ptr " + g2);
                    em_.line("store i64 " + std::to_string(lcode) + ", ptr " + g5);
                    return;
                }
                std::string ldbl;
                long long lcode2 = 0;
                if (em_.dynGone<bool>("literalFloatParts")) {
                    const std::string g0 = em_.fresh(), g3 = em_.fresh(), g5 = em_.fresh();
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    em_.dynGone<void>("dyn-line-emit");
                    em_.line("store i64 4, ptr " + g0);
                    em_.line("store double " + ldbl + ", ptr " + g3);
                    em_.line("store i64 " + std::to_string(lcode2) + ", ptr " + g5);
                    return;
                }
            }
            // 值语义：落格即副本（字节串/元组深拷贝，其余直通）；旧路径无运行时不挂钩。
            // needCopy=false：值静态类型不可能为 bytes/tuple（deepcopy 恒直通），或值为 none 零值。
            // 自有字符串落格增引用、覆写递减旧值（归零释放）；新产临时值为移动不增。
            {
                const bool freshTmp = em_.freshStr.count(val) != 0;
                const bool strRef = !noStrRef && (freshTmp || em_.mayStr(valExpr));
                // 常量结构体文本（字面量/布尔/tagConst）字段 2 恒 0、恒非自有：增减皆跳过；
                // 带 free 的递减分支留在循环里会毒化全局格提升与常量折叠。覆写含自有串的格
                // 至多漏释放、绝不误释放（字面量覆写路径漏释放属安全侧）。
                const bool neverOwn = val.rfind("{ i64 ", 0) == 0;
                std::string v = val;
                bool copied = false;
                if (em_.pf->hasExprLayer() && needCopy && val != "zeroinitializer") {
                    v = em_.dynGone<std::string>("callRt");
                    copied = true;
                }
                // 增引用先于减旧值，别名自赋值安全。
                if (strRef) {
                    if (!copied && !freshTmp && !neverOwn) emitStrIncref(val);
                    if (!neverOwn) emitStrDecrefSlot(ptr);
                }
                em_.dynGone<void>("dyn-line-emit");
            }
        }

        bool EmitterCore::typeNeedsCopy(int idx) const {
            if (idx < 0 || idx >= (int)pf->exprs.size()) return true;
            const std::vector<std::string>& ts = pf->exprs[(size_t)idx].typeSet;
            if (ts.empty()) return true;
            for (const std::string& m : ts)
                if (m == "bytes" || m == "tuple") return true;
            return false;
        }

        // 已删路径（不得恢复）：writeInlineOnly/writeStrInto/tryDestStringInline 拼接目标直写链
        // 已整链删除（叶子运行期量长 measureStrLen 同批删除）；拼接初值走 typed 直存。

        void StoreEmitter::storeToExpr(int idx, const std::string& val, int valExpr) {
            if (idx < 0 || idx >= (int)em_.pf->exprs.size()) return;
            const Expr& e = em_.pf->exprs[(size_t)idx];
            if (e.kind == ExprKind::Name || e.kind == ExprKind::DotIndex) {
                const std::string ptr = ValueEmitter(em_).addrOfName(e);
                if (!ptr.empty()) storeTo(ptr, val, em_.typeNeedsCopy(valExpr), valExpr);
                return;
            }
            if (e.kind == ExprKind::Index && e.a >= 0 && e.b >= 0) {
                if (ValueEmitter(em_).storeNativeIndexWrite(e, em_.dynGone<TVal>("makeDynT"), valExpr)) return;
                // 旧路径下标写余部已整段删除：原界限判断 + malloc 扩容草图不发射（定版：可判定
                // 越界编译期报错，判定不了未定义行为，运行期不做自动越界检查、不走 malloc；
                // 见优化文档越界总则）。原 heapGone 纯探针兜底已于 2026-12-29 删除（极度危险，
                // 禁复活）；非 * 开头变量永远不能持有堆存储。
            }
        }

        void ValueEmitter::decrefFreshStrOperand(const TVal& t, const std::string& p, const std::string& /*knd*/) {
            if (t.isDyn()) {
                if (!em_.freshStr.count(t.v)) return;
                const std::string k = em_.dynGone<std::string>("dynField");
                const std::string c1 = em_.fresh();
                em_.line(c1 + " = icmp eq i64 " + k + ", 1");
                const std::string Ldo = em_.freshLabel(), Ldone = em_.freshLabel();
                em_.brIf(c1, Ldo, Ldone);
                em_.block(Ldo);
                StoreEmitter(em_).nativeStrDecrefPtrVal(p);
                em_.br(Ldone);
                em_.block(Ldone);
                return;
            }
            // 原生新鲜值恒堆所有权（aux=1 或登记在册的 phi 结果 aux=-1）；空结果 ptr 为 null， 非 * 开头变量永远不能持有堆存储。
            // 以 ptr 非空为准（kind=0 空串禁止恒减）
            if (t.aux == 1 || (t.aux < 0 && em_.freshTypedStr.count(t.v)))
                StoreEmitter(em_).nativeStrDecrefPtrValChecked(p);
        }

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

        void EmitterKinds::detachFreshForCellLoad(const std::string& v) {
            // 影子拷入原生格：源值仅被读引用，摘除新鲜登记免后续误判为可移动/可释放临时值
            freshStr.erase(v); freshTypedStr.erase(v); freshTypedBytes.erase(v);
        }



        void StoreEmitter::storeInputParam(const std::string& ptr, const std::string& val) {
            {
                CellInfo tinfo = infoForPtr(ptr);
                if (tinfo.native()) {
                    TVal in = ValueEmitter(em_).convertNativeToInfo(em_.dynGone<TVal>("makeDynT"), tinfo);
                    if (em_.freshStr.count(val)) {
                        if (tinfo.kind == CellKind::Str) { in.aux = 1; em_.freshTypedStr.insert(in.v); }
                        if (tinfo.kind == CellKind::Bytes) {
                            const std::string bp = ValueEmitter(em_).extractField("%rp.Bytes", in.v, 0);
                            const std::string bo = ValueEmitter(em_).extractField("%rp.Bytes", in.v, 1);
                            const std::string bl = ValueEmitter(em_).extractField("%rp.Bytes", in.v, 2);
                            in = ValueEmitter(em_).makeBytesFromParts(bp, bo, bl, "1", 1);
                            em_.freshTypedBytes.insert(in.v);
                        }
                    }
                    storeTyped(ptr, in, tinfo, -1, false);
                    return;
                }
            }
            if (!em_.pf || !em_.pf->hasExprLayer() || val == "zeroinitializer") { storeTo(ptr, val, false, -1, false); return; }
            const std::string tg = em_.fresh(), c6 = em_.fresh(), c7 = em_.fresh(), cor = em_.fresh();
            const std::string Lcopy = em_.freshLabel(), Lstore = em_.freshLabel(), Ljoin = em_.freshLabel();
            em_.dynGone<void>("dyn-line-emit");
            em_.line(c6 + " = icmp eq i64 " + tg + ", 6");
            em_.line(c7 + " = icmp eq i64 " + tg + ", 7");
            em_.line(cor + " = or i1 " + c6 + ", " + c7);
            em_.brIf(cor, Lcopy, Lstore);
            em_.block(Lcopy);
            const std::string v = em_.dynGone<std::string>("callRt");
            em_.dynGone<void>("dyn-line-emit");
            em_.br(Ljoin);
            em_.block(Lstore);
            storeTo(ptr, val, false, -1, false);
            em_.br(Ljoin);
            em_.block(Ljoin);
        }
    }  // namespace detail
}  // namespace rp::cli
