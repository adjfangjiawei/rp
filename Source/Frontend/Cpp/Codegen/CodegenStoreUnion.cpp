#include "CodegenEmitter.h"
#include "KindsEmitter.h"
#include "LiteralEmitter.h"
#include "ValueEmitter.h"
#include "StoreEmitter.h"
#include "LiteralSource.h"

// StoreEmitter 方法定义：变体格落格（storeUnionCompact/Tagged；类声明在 StoreEmitter.h；自 CodegenStoreTyped.cpp 拆出）。

namespace rp::cli {
    namespace detail {

        // 紧凑并集格写（storeTyped 的 UnionCompact 分支）
        TVal StoreEmitter::storeUnionCompact(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr, bool borrow) {
            // 紧凑并集格写：payload 按成员形态写、尾随 tag 写成员码；字符串内容零填充至 payload（读端长度只取编译期 cellLen/cellStrLen 事实，禁扫描定长）
            const long long payload = target.inlineLen;
            const std::string payS = std::to_string(payload);
            if (val.kind == CellKind::None && em_.inTopInit && em_.unionFreshZero.count(ptr)) {
                em_.cellLen.erase(ptr);
                return val;  // 格仍零初始化（tag 0 = none）且顶层初始化期从未被写：none 写零指令（空命令）
            }
            em_.unionFreshZero.erase(ptr);  // 任何真实写入后该格不再新鲜
            const std::string tagp = em_.fresh();
            em_.line(tagp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + payS);
            em_.cellLen.erase(ptr);
            if (val.isDyn()) {
                const std::string kd = em_.dynGone<std::string>("dynField");
                const std::string isS = em_.fresh();
                em_.line(isS + " = icmp eq i64 " + kd + ", 5");
                const std::string tag8 = em_.fresh();
                em_.line(tag8 + " = trunc i64 " + kd + " to i8");
                const std::string Lstr = em_.freshLabel(), Lnum = em_.freshLabel(), Ljoin = em_.freshLabel();
                em_.brIf(isS, Lstr, Lnum);
                em_.block(Lstr);
                { const std::string sp = em_.dynGone<std::string>("dynField");
                  const std::string ln0 = em_.dynGone<std::string>("dynField");
                  const std::string over = em_.fresh();
                  em_.line(over + " = icmp ugt i64 " + ln0 + ", " + payS);
                  const std::string ln = em_.fresh();
                  em_.line(ln + " = select i1 " + over + ", i64 " + payS + ", i64 " + ln0);
                  const std::string dc = em_.fresh();
                  em_.line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + sp + ", i64 " + ln + ")");
                  const std::string rem = em_.fresh();
                  em_.line(rem + " = sub nsw i64 " + payS + ", " + ln);
                  const std::string zp = em_.fresh();
                  em_.line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + ln);
                  const std::string mc = em_.fresh();
                  em_.line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + rem + ")"); }
                em_.line("store i8 " + tag8 + ", ptr " + tagp);
                em_.br(Ljoin);
                em_.block(Lnum);
                { const std::string f1 = em_.dynGone<std::string>("dynField");
                  const std::string f3d = em_.dynGone<std::string>("dynField");
                  const std::string isF = em_.fresh();
                  em_.line(isF + " = icmp eq i64 " + kd + ", 4");
                  const std::string fbits = em_.fresh();
                  em_.line(fbits + " = bitcast double " + f3d + " to i64");
                  const std::string payv = em_.fresh();
                  em_.line(payv + " = select i1 " + isF + ", i64 " + fbits + ", i64 " + f1);
                  em_.line("store i64 " + payv + ", ptr " + ptr); }
                em_.line("store i8 " + tag8 + ", ptr " + tagp);
                em_.br(Ljoin);
                em_.block(Ljoin);
                em_.cellStrLen.erase(ptr);  // dyn value: string-member length fact invalid
                em_.cellProv.erase(ptr);
                return val;
            }
            if (val.kind == CellKind::Str) {
                std::string text;
                std::string alen;
                TVal rv; rv.kind = CellKind::Str; rv.typeName = "string"; rv.ty = "%rp.Str"; rv.aux = 2;
                if (valExpr >= 0 && ValueEmitter(em_).constStringOfExpr(valExpr, text) && (long long)text.size() <= payload) {
                    std::string padded = text;
                    if ((long long)padded.size() < payload) padded.append((size_t)(payload - (long long)padded.size()), '\0');
                    em_.line("store " + llvmBytesConstant(padded) + ", ptr " + ptr);
                    alen = std::to_string(text.size());
                    KindsEmitter(em_).setCellLen(ptr, alen, -1);
                    KindsEmitter(em_).setCellStrLen(ptr, alen, -1);
                } else {
                    std::string sp = ValueEmitter(em_).extractField("%rp.Str", val.v, 0);
                    alen = val.lenVal;
                    if (alen.empty() && valExpr >= 0) {
                        const long long L0 = em_.exprStrLen(valExpr);
                        if (L0 >= 0) alen = std::to_string(L0);
                    }
                    if (alen.empty()) alen = payS;
                    long long cl = -1;
                    if (em_.parseConstLen(alen, cl) && cl > payload) alen = payS;
                    const std::string alenFact = alen;  // compile-time length text before SSA clamp overwrites alen
                    { const std::string isNull = em_.fresh();
                      em_.line(isNull + " = icmp eq ptr " + sp + ", null");
                      const std::string spG = em_.fresh();
                      em_.line(spG + " = select i1 " + isNull + ", ptr " + ptr + ", ptr " + sp);
                      sp = spG;
                      const std::string lenG = em_.fresh();
                      em_.line(lenG + " = select i1 " + isNull + ", i64 0, i64 " + alen);
                      const std::string over = em_.fresh();
                      em_.line(over + " = icmp ugt i64 " + lenG + ", " + payS);
                      const std::string lenC = em_.fresh();
                      em_.line(lenC + " = select i1 " + over + ", i64 " + payS + ", i64 " + lenG);
                      alen = lenC; }
                    const std::string dc = em_.fresh();
                    em_.line(dc + " = call ptr @memcpy(ptr " + ptr + ", ptr " + sp + ", i64 " + alen + ")");
                    if (em_.parseConstLen(alen, cl)) {
                        if (cl < payload) {
                            const std::string zp = em_.fresh();
                            em_.line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + alen);
                            const std::string mc = em_.fresh();
                            em_.line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + std::to_string(payload - cl) + ")");
                        }
                        KindsEmitter(em_).setCellLen(ptr, alen, valExpr);
                        KindsEmitter(em_).setCellStrLen(ptr, alen, valExpr);
                    } else {
                        const std::string rem = em_.fresh();
                        em_.line(rem + " = sub nsw i64 " + payS + ", " + alen);
                        const std::string zp = em_.fresh();
                        em_.line(zp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 " + alen);
                        const std::string mc = em_.fresh();
                        em_.line(mc + " = call ptr @memset(ptr " + zp + ", i32 0, i64 " + rem + ")");
                        if (em_.parseConstLen(alenFact, cl)) { KindsEmitter(em_).setCellLen(ptr, alenFact, valExpr); KindsEmitter(em_).setCellStrLen(ptr, alenFact, valExpr); }
                    }
                }
                em_.line("store i8 5, ptr " + tagp);
                em_.cellProv[ptr] = 2;
                const std::string gp = em_.fresh();
                em_.line(gp + " = getelementptr inbounds i8, ptr " + ptr + ", i64 0");
                const std::string ins = em_.fresh();
                em_.line(ins + " = insertvalue %rp.Str zeroinitializer, ptr " + gp + ", 0");
                rv.v = ins; rv.lenVal = alen;
                return rv;
            }
            if (val.kind == CellKind::None) {
                const std::string mc = em_.fresh();
                em_.line(mc + " = call ptr @memset(ptr " + ptr + ", i32 0, i64 " + payS + ")");
                em_.line("store i8 0, ptr " + tagp);
                em_.cellProv.erase(ptr);
                return val;
            }
            if (val.kind == CellKind::F64 || val.kind == CellKind::F32) {
                std::string d = val.v;
                if (val.ty == "float") {
                    d = em_.fresh();
                    em_.line(d + " = fpext float " + val.v + " to double");
                }
                const std::string bits = em_.fresh();
                em_.line(bits + " = bitcast double " + d + " to i64");
                em_.line("store i64 " + bits + ", ptr " + ptr);
                em_.line("store i8 4, ptr " + tagp);
                em_.cellProv.erase(ptr);
                return val;
            }
            if (val.kind == CellKind::I64 || val.kind == CellKind::I32 || val.kind == CellKind::I128) {
                const std::string x = ValueEmitter(em_).castIntTo(val.v, val.ty, "i64");
                em_.line("store i64 " + x + ", ptr " + ptr);
                em_.line("store i8 3, ptr " + tagp);
                em_.cellProv.erase(ptr);
                return val;
            }
            // 其它成员形态兜底：装箱后走动态分派通道
            return storeTyped(ptr, em_.dynGone<TVal>("makeDynT"), target, valExpr, borrow);
        }

        // Tagged 格写：只存 1B 来源下标。值文本编译期已知时直写常量下标；
        // 运行期值按池格指针比对回推下标（再传链上 loadTyped 的 select 结果恒指池格）。
        TVal StoreEmitter::storeTagged(const std::string& ptr, const TVal& val, const CellInfo& target, int valExpr) {
            em_.cellLen.erase(ptr);
            std::string text;
            if (valExpr >= 0 && ValueEmitter(em_).constStringOfExpr(valExpr, text)) {
                for (size_t i = 0; i < target.tagAlts.size(); ++i) {
                    if (target.tagAlts[i] == text) {
                        em_.line("store i8 " + std::to_string(i) + ", ptr " + ptr);
                        em_.cellProv[ptr] = 0;
                        const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, text, false);
                        const std::string gp = em_.fresh();
                        em_.line(gp + " = getelementptr inbounds [" + std::to_string(text.size()) +
                             " x i8], ptr @" + sym + ", i64 0, i64 0");
                        return ValueEmitter(em_).makeStrFromParts(gp, std::to_string(text.size()), 0);
                    }
                }
            }
            if (val.kind == CellKind::Str) {
                const std::string sp = ValueEmitter(em_).extractField("%rp.Str", val.v, 0);
                std::string tag = "0";
                for (size_t i = 1; i < target.tagAlts.size(); ++i) {
                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, target.tagAlts[i], false);
                    const std::string gp = em_.fresh(), eq = em_.fresh(), tg = em_.fresh();
                    em_.line(gp + " = getelementptr inbounds [" + std::to_string(target.tagAlts[i].size()) +
                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                    em_.line(eq + " = icmp eq ptr " + sp + ", " + gp);
                    em_.line(tg + " = select i1 " + eq + ", i8 " + std::to_string(i) + ", i8 " + tag);
                    tag = tg;
                }
                em_.line("store i8 " + tag + ", ptr " + ptr);
                em_.cellProv[ptr] = 0;
                return val;
            }
            if (val.isDyn()) {
                const std::string sp = em_.dynGone<std::string>("dynField");
                const std::string ln = em_.dynGone<std::string>("dynField");
                std::string tag = "0";
                for (size_t i = 1; i < target.tagAlts.size(); ++i) {
                    const std::string sym = LiteralEmitter(em_).litSymFor(em_.fileId, 't', 0, target.tagAlts[i], false);
                    const std::string gp = em_.fresh(), eq = em_.fresh(), tg = em_.fresh();
                    em_.line(gp + " = getelementptr inbounds [" + std::to_string(target.tagAlts[i].size()) +
                         " x i8], ptr @" + sym + ", i64 0, i64 0");
                    em_.line(eq + " = icmp eq ptr " + sp + ", " + gp);
                    em_.line(tg + " = select i1 " + eq + ", i8 " + std::to_string(i) + ", i8 " + tag);
                    tag = tg;
                }
                em_.line("store i8 " + tag + ", ptr " + ptr);
                em_.cellProv[ptr] = 0;
                return ValueEmitter(em_).makeStrFromParts(sp, ln, 0);
            }
            // none 等兜底：tag 0（首来源），与前端“全部赋值已知字面量”事实不冲突的退化写零路径。
            em_.line("store i8 0, ptr " + ptr);
            em_.cellProv[ptr] = 0;
            return ValueEmitter(em_).makeStrFromParts("null", "0", 0);
        }

    }  // namespace detail
}  // namespace rp::cli