#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "StoreEmitter.h"
#include "FlatPieces.h"
#include "LiteralSource.h"

// StoreEmitter 方法定义：写入目标格（storeTo 家族、字符串引用计数与内联 bytes 写；类声明在 StoreEmitter.h）。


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