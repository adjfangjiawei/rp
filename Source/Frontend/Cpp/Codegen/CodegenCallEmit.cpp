#include "CodegenEmitter.h"
#include "StrCompare.h"
#include "LiteralSource.h"

// Emitter 方法定义：调用与参数传递（类声明在 CodegenEmitter.h）。

namespace rp::cli {
    namespace detail {


        Emitter::TVal Emitter::emitCallT(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
            if (e.foldedBasic) {
                std::string sym;
                if (e.basicKind == BasicKind::String || e.basicKind == BasicKind::Bytes)
                    sym = litSymFor(fileId, 'e', eidx, e.textValue, e.basicKind == BasicKind::Bytes);
                for (const int ai : e.args) (void)emitValueT(ai);
                return makeLiteralT(e.basicKind, e.intText, e.floatValue, e.boolValue, e.textValue, sym, e.basicType);
            }
            const std::string last = e.parts.empty() ? std::string() : e.parts.back();
            const bool single = e.parts.size() == 1;
            std::string canon;
            if (single && isConversionCallName(last, canon))
                return emitConversionCallT(e, canon);
            if (single && isExprBuiltinName(last))
                return emitBuiltinCallT(e, last);
            // 尾位置自递归（TCO）：优先于参数代入内联——自内联一层只挡回边、无收益（纯标量帧槽，无堆存储参与）
            if (outPtrs == nullptr && eidx >= 0 && eidx == tailCallRootExpr && tryEmitTcoRestart(e, eidx))
                return makeNoneT();
            // 参数代入内联：结果为 none 的语句位调用走代入发射（其余回退普通调用）
            if (outPtrs == nullptr && singleTypeOf(eidx) == "none" && tryEmitInlineCall(e, eidx))
                return makeNoneT();
            dynGone<void>("slowpath-ordinary-call");  // 慢路径桩：普通调用发射（内联/TCO 未达，含值上下文调用），命中即崩溃
            return emitUserCallT(e, eidx, outPtrs);
        }

        bool Emitter::tryEmitTcoRestart(const Expr& e, int eidx) {
            (void)eidx;
            if (!stmtTailCtx || tcoLabel.empty() || !inlineStack.empty() || curEnc < 0) { dynGone<void>("slowpath-tco-context"); return false; }
            if (e.callSite < 0 || e.callSite >= (int)pf->calls.size()) { dynGone<void>("slowpath-tco-callsite"); return false; }
            const CallSite& cs9 = pf->calls[(size_t)e.callSite];
            if (cs9.viaFuncStored || cs9.targetFile != fileId || cs9.targetFunc != curEnc) { dynGone<void>("slowpath-tco-target"); return false; }
            for (const int ai9 : e.args)
                if (ai9 >= 0 && ai9 < (int)pf->exprs.size() && pf->exprs[(size_t)ai9].movedFrom) { dynGone<void>("slowpath-tco-movedarg"); return false; }  // moved 置 none 须经普通调用收尾（finishUserCall）
            const FunctionDecl& fn9 = functionAt(*sys, cs9.targetFile, cs9.targetFunc);
            const long long sigKey9 = ((long long)cs9.targetFile << 32) | (unsigned int)cs9.targetFunc;
            if (!sigNativeAbiFor(symOf(cs9.targetFile, cs9.targetFunc), fn9)) { dynGone<void>("slowpath-tco-abi"); return false; }
            const int np9 = (int)fn9.params.size();
            std::vector<TVal> paramArgT9((size_t)np9);
            std::vector<int> argExprOfParam9((size_t)np9, -1);
            std::vector<char> hasArgT9((size_t)np9, 0);
            std::vector<std::string> paramPtr9((size_t)np9);
            std::vector<char> argUsed9(e.args.size(), 0);
            bindUserCallArgs(e, fn9, &cs9, sigKey9, true, paramArgT9, argExprOfParam9, hasArgT9, paramPtr9, argUsed9);
            emitTcoRestart(fn9, sigKey9, paramArgT9);
            return true;
        }

        void Emitter::emitTcoRestart(const FunctionDecl& fn, long long sigKey, const std::vector<TVal>& paramArgT) {
            // 实参先全求值（bind 已发射、转换在回边前同块完成）再逐槽回填：回填序不影响求值结果
            const int np = (int)fn.params.size();
            std::vector<std::pair<std::string, std::string>> vals9;
            for (int i = 0; i < np; ++i) {
                const CellInfo ii9 = sigInfoOf(sigKey, false, i);
                TVal cv9 = convertNativeToInfo(paramArgT[(size_t)i], ii9);
                vals9.emplace_back(tyForInfo(ii9), cv9.v);
            }
            // 回边事实 = 函数头快照（新帧语义的编译期镜像）：长度/省/标签寄存器/元组事实复位；
            // 本地槽运行时清零、形参槽写入新值，帧槽前向失效（防入口 SSA 跨迭代冒充）
            restoreFacts(tcoEntryFacts);
            flatPiecesState = tcoEntryFp;
            regTagBySym = tcoEntryTag;
            regPayloadBySym = tcoEntryPayload;
            tupleElemFacts = tcoEntryTuple;
            lastCallOutPtrs.clear();
            lastCallOutInfos.clear();
            for (const int zi9 : tcoZeroSlots) {
                const CellInfo& ci9 = curSlotInfo[(size_t)zi9];
                line("store " + tyForInfo(ci9) + " " + zeroTextForInfo(ci9) + ", ptr " + slotPtr[(size_t)zi9]);
                ssaForwardBySym.erase(stripCopySuffix(slotPtr[(size_t)zi9].substr(1)));
            }
            for (int i = 0; i < np; ++i) {
                line("store " + vals9[(size_t)i].first + " " + vals9[(size_t)i].second + ", ptr " + slotPtr[(size_t)i]);
                ssaForwardBySym.erase(stripCopySuffix(slotPtr[(size_t)i].substr(1)));
            }
            line("br label %" + tcoLabel);
            block(freshLabel());
        }

        // 转换调用（int/float/str/hex-*/binary-*/base-*）：原生快路径或带类型戳的运行时转换
        Emitter::TVal Emitter::emitConversionCallT(const Expr& e, const std::string& canon) {
            std::vector<TVal> av2;
            for (const int ai : e.args) av2.push_back(emitValueT(ai));
            TVal v = av2.empty() ? makeNoneT() : av2[0];
            const CellInfo tinfo = infoForType(canon);
            if (tinfo.native() && isPlainNativeType(normalizeTypeName(canon)) && !v.isDyn()) {
                const TKind vc = parseTypeName(v.typeName).kind;
                if (vc == TKind::Int || vc == TKind::Float || vc == TKind::Bool || vc == TKind::None)
                    return convertNativeToInfo(v, tinfo);
            }
            const long long ccode = typeCodeOf(canon);
            const auto stampCode = [&](const std::string& r) -> std::string {
                if (ccode == 0) return r;
                const std::string r2 = fresh();
                dynGone<void>("dyn-line-emit");
                return r2;
            };
            const std::string dv = dynGone<std::string>("packToDyn");
            if (canon.rfind("hex-", 0) == 0) return dynGone<TVal>("makeDynT");
            if (canon.rfind("binary-", 0) == 0) return dynGone<TVal>("makeDynT");
            if (canon.rfind("base-", 0) == 0) {
                const size_t d = canon.find('-', 5);
                long long base = 10;
                if (d != std::string::npos && d > 5) base = std::atoll(canon.substr(5, d - 5).c_str());
                return dynGone<TVal>("makeDynT");
            }
            if (canon.find("float") != std::string::npos) return dynGone<TVal>("makeDynT");
            return dynGone<TVal>("makeDynT");
        }

        // 表达式层内建（str/type/len/number/bytes/bool/chr/ord/hex/bin/frombase/tobase/random/getaddress/address）
        Emitter::TVal Emitter::emitBuiltinCallT(const Expr& e, const std::string& last) {
            if (last == "ord" && !e.args.empty() && e.args[0] >= 0 && e.args[0] < (int)pf->exprs.size()) {
                {   // ord 静态折叠：实参内容已知且为单字节 ASCII → 码点字面量（其余形态走下方路径）
                    StrCompareEmitter strCmp(*this);
                    std::string ot;
                    if (strCmp.knownTextOf(e.args[0], ot) && ot.size() == 1 && (unsigned char)ot[0] < 128)
                        return makeLiteralT(BasicKind::Int, std::to_string((unsigned char)ot[0]), 0.0, false, "", "", "int-64");
                }
                const Expr& ae = pf->exprs[(size_t)e.args[0]];
                if (ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0 && isStringTypeSet(ae.a) && isInt64TypeSet(ae.b)) {
                    TVal bv = emitValueT(ae.a);
                    TVal iv = emitValueT(ae.b);
                    std::string pa, la2, ka;
                    const std::string iraw = int64OfT(iv, ae.b);
                    if (!iraw.empty() && strFieldsOf(bv, ae.a, pa, la2, ka)) {
                        const std::string ep = fresh(), byte = fresh(), bz = fresh(), lt = fresh();
                        line(ep + " = getelementptr inbounds i8, ptr " + pa + ", i64 " + iraw);
                        line(byte + " = load i8, ptr " + ep);
                        line(bz + " = zext i8 " + byte + " to i64");
                        line(lt + " = icmp ult i64 " + bz + ", 128");
                        const std::string Lfast = freshLabel(), Lslow = freshLabel(), Ljoin = freshLabel();
                        brIf(lt, Lfast, Lslow);
                        block(Lfast);
                        const std::string predF = curBlock;
                        br(Ljoin);
                        block(Lslow);
                        const std::string t0 = fresh(), t1 = fresh(), t2 = fresh();
                        dynGone<void>("dyn-line-emit");
                        dynGone<void>("dyn-line-emit");
                        dynGone<void>("dyn-line-emit");
                        const std::string rs = dynGone<std::string>("callRt");
                        const std::string rlo = dynGone<std::string>("dynField");
                        const std::string predS = curBlock;
                        br(Ljoin);
                        block(Ljoin);
                        const std::string res = fresh();
                        line(res + " = phi i64 [ " + bz + ", %" + predF + " ], [ " + rlo + ", %" + predS + " ]");
                        return makeNativeT(infoForType("int-64"), res);
                    }
                    return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("int-64"));
                }
            }
            std::vector<TVal> av;
            for (const int ai : e.args) av.push_back(emitValueT(ai));
            const auto A = [&](size_t i) -> TVal {
                return i < av.size() ? av[i] : makeNoneT();
            };
            const auto Adyn = [&](size_t i) -> std::string { return dynGone<std::string>("packToDyn"); };
            const int ai0 = e.args.empty() ? -1 : e.args[0];
            if (last == "str") {
                if (!A(0).isDyn() && A(0).kind == CellKind::Str) return A(0);
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            }
            if (last == "type") {
                if (ai0 >= 0 && ai0 < (int)pf->exprs.size()) {
                    const Expr& ae = pf->exprs[(size_t)ai0];
                    if (ae.kind == ExprKind::Name && ae.bindModule) {
                        const std::string sym = litSymFor(fileId, 't', litGlobalCtr++, "module", false);
                        return makeLiteralT(BasicKind::String, "", 0.0, false, "module", sym, "string");
                    }
                    if (ae.typeSet.size() == 1) {
                        const std::string& tn = ae.typeSet[0];
                        // 系统常量区已有整串类型名时直用系统符号（零新增池字节，禁止再池一份同名重复字面量）；
                        // 其余类型名（int-32/bigint-N 等）仍按既有口径入用户池
                        std::string sym;
                        if (tn == "none") sym = ".rp.s.none";
                        else if (tn == "bool") sym = ".rp.s.tn.bool";
                        else if (tn == "int-64") sym = ".rp.s.tn.int";
                        else if (tn == "float-64") sym = ".rp.s.tn.float";
                        else if (tn == "string") sym = ".rp.s.tn.string";
                        else if (tn == "bytes") sym = ".rp.s.tn.bytes";
                        else if (tn == "tuple") sym = ".rp.s.tn.tuple";
                        else if (tn == "bigint") sym = ".rp.s.tn.bigint";
                        else if (tn == "bigfloat") sym = ".rp.s.tn.bigfloat";
                        else sym = litSymFor(fileId, 't', litGlobalCtr++, tn, false);
                        return makeLiteralT(BasicKind::String, "", 0.0, false, tn, sym, "string");
                    }
                }
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            }
            if (last == "len") {
                std::string p, len, k, off;
                if (strFieldsOf(A(0), ai0, p, len, k) && !len.empty())
                    return makeNativeT(infoForType("int-64"), len);
                if (bytesFieldsOf(A(0), ai0, p, off, len) && !len.empty())
                    return makeNativeT(infoForType("int-64"), len);
                if (isInt64TypeSet(ai0) || isFloat64TypeSet(ai0)) return makeNativeT(infoForType("int-64"), "0");
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("int-64"));
            }
            if (last == "number") return dynGone<TVal>("makeDynT");
            if (last == "bytes") {
                if (!A(0).isDyn() && A(0).kind == CellKind::Bytes) return A(0);
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("bytes"));
            }
            if (last == "bool") {
                const std::string c = truthyT(A(0), ai0);
                if (!c.empty()) return makeBoolT(c);
                return dynGone<TVal>("makeDynT");
            }
            if (last == "chr") return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            if (last == "ord") {
                std::string p, len, k;
                if (strFieldsOf(A(0), ai0, p, len, k)) {
                    const CellInfo rinfo = infoForType("int-64");
                    const std::string emp = fresh(), Lzero = freshLabel(), Lgo = freshLabel();
                    const std::string Lfast = freshLabel(), Lslow = freshLabel(), Ljoin = freshLabel();
                    line(emp + " = icmp eq i64 " + len + ", 0");
                    brIf(emp, Lzero, Lgo);
                    block(Lzero);
                    br(Ljoin);
                    block(Lgo);
                    const std::string byte = fresh(), bz = fresh(), lt = fresh();
                    line(byte + " = load i8, ptr " + p);
                    line(bz + " = zext i8 " + byte + " to i64");
                    line(lt + " = icmp ult i64 " + bz + ", 128");
                    brIf(lt, Lfast, Lslow);
                    block(Lfast);
                    const std::string predF = curBlock;
                    br(Ljoin);
                    block(Lslow);
                    const std::string rs = dynGone<std::string>("callRt");
                    const std::string rlo = dynGone<std::string>("dynField");
                    const std::string predS = curBlock;
                    br(Ljoin);
                    block(Ljoin);
                    const std::string res = fresh();
                    line(res + " = phi i64 [ 0, %" + Lzero + " ], [ " + bz + ", %" + predF + " ], [ " + rlo + ", %" + predS + " ]");
                    return makeNativeT(rinfo, res);
                }
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("int-64"));
            }
            if (last == "hex") return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            if (last == "bin") return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            if (last == "frombase") {
                std::string b64 = "10";
                std::string codeDyn;
                if (av.size() > 1) {
                    const std::string b1 = int64OfT(A(1), e.args.size() > 1 ? e.args[1] : -1);
                    if (!b1.empty()) {
                        b64 = b1;
                        codeDyn = fresh();
                        line(codeDyn + " = or i64 " + b64 + ", 16384");
                    } else {
                        b64 = dynGone<std::string>("dynField");
                        codeDyn = fresh();
                        line(codeDyn + " = or i64 " + b64 + ", 16384");
                    }
                }
                const std::string r = dynGone<std::string>("callRt");
                if (codeDyn.empty()) {
                    const std::string r2 = fresh();
                    dynGone<void>("dyn-line-emit");
                    return dynGone<TVal>("makeDynT");
                }
                const std::string r2 = fresh();
                dynGone<void>("dyn-line-emit");
                return dynGone<TVal>("makeDynT");
            }
            if (last == "tobase") {
                std::string b64 = "10";
                if (av.size() > 1) {
                    const std::string b1 = int64OfT(A(1), e.args.size() > 1 ? e.args[1] : -1);
                    b64 = b1.empty() ? dynGone<std::string>("dynField") : b1;
                }
                return fromDynToInfo(dynGone<TVal>("makeDynT"), infoForType("string"));
            }
            if (last == "random") {
                if (av.empty()) return dynGone<TVal>("makeDynT");
                // wyhash 步：状态 + splitmix 步常数 → 128 位乘法（mul）→ 高低折叠异或 → 界归约（Lemire 高位映射）。
                // 状态存 .rp.rng 并逐调用推进，首次调用以 readcyclecounter 播种（旧实现逐调用以 time(秒) 为种子，
                // 同秒内多次调用恒等、循环内 random 失效）；单个 i64 运行期全局，无栈无堆。 非 * 开头变量永远不能持有堆存储。
                long long bound = 0;
                long long rangeLo = 0;
                const auto litArg = [&](int ai, long long& out) -> bool {
                    if (ai < 0 || ai >= (int)e.args.size() || e.args[(size_t)ai] < 0 || e.args[(size_t)ai] >= (int)pf->exprs.size()) return false;
                    const Expr& be = pf->exprs[(size_t)e.args[(size_t)ai]];
                    if (be.kind != ExprKind::Literal || be.basicKind != BasicKind::Int) return false;
                    try { size_t used = 0; out = std::stoll(be.intText, &used); return used == be.intText.size(); } catch (...) { return false; }
                };
                if (e.args.size() == 1) {
                    long long b1v = 0;
                    if (litArg(0, b1v) && b1v > 0) bound = b1v;
                } else if (e.args.size() == 2) {
                    // random(a,b) 返回 a..b-1 (25 篇): 界宽 b-a 界归约后加 a; 结果类型编译期定死 int-64, 不记录运行期类型。
                    long long ra = 0, rb = 0;
                    if (litArg(0, ra) && litArg(1, rb)) {
                        const __int128 w = (__int128)rb - (__int128)ra;
                        if (w <= 0) throw std::runtime_error("random(a,b) 要求 a 小于 b");
                        if (w <= 0x7fffffffffffffffLL) { bound = (long long)w; rangeLo = ra; }
                    }
                }
                if (bound <= 0) return dynGone<TVal>("makeDynT");  // 非字面量界: 待后续逐例重写
                std::string sd;
                std::string hashBase;  // 哈希步加数：与状态步同源前态——两常数在哈希侧编译期合并为一步（kMix）
                const long long kMix = (long long)((unsigned long long)(-7046029288634856825LL) + (unsigned long long)(-6884282663029611473LL));
                if (rngOnce) {
                    // 无状态播种：全文件唯一 random 调用点且顶层直线恰执行一次（Codegen.cpp scanRngOnce），
                    // .rp.rng 本模块无后续读者——种子直取寄存器，load/icmp/select/store 全省、全局随修剪消失；
                    // 状态值本无人读，只发合并哈希步（下方统一发射），轨迹定义与两步串加恒等
                    const std::string baseS = fresh();
                    line(baseS + " = call i64 @llvm.readcyclecounter()");
                    hashBase = baseS;
                    sd = baseS;
                } else if (rngThread) {
                    // 线程化（scanRngThread：全部位点顶层直线恰各一次）：状态 SSA 接力——首位点 rdtsc 播种，
                    // 其后位点复用上一位点的状态寄存器（同一步常数、同状态语义），无 load/store、无重复 rdtsc，
                    // @.rp.rng 无发射点引用（随按需裁剪消失）。哈希步自前态直加合并常数、与状态步并行，
                    // 状态加法仅在仍有后续位点时发出（最后位点状态无人读取，省一条加法）
                    if (rngThreadState.empty()) {
                        const std::string baseS = fresh();
                        line(baseS + " = call i64 @llvm.readcyclecounter()");
                        hashBase = baseS;
                    } else {
                        hashBase = rngThreadState;
                    }
                    if (rngThreadRemain > 1) {
                        sd = fresh();
                        line(sd + " = add i64 " + hashBase + ", -7046029288634856825");  // splitmix 步常数（同状态语义）
                        rngThreadState = sd;
                    } else {
                        sd = hashBase;
                    }
                    if (rngThreadRemain > 0) --rngThreadRemain;
                } else {
                    const std::string oldS = fresh();
                    line(oldS + " = load i64, ptr @.rp.rng, align 8");
                    const std::string isNew = fresh();
                    line(isNew + " = icmp eq i64 " + oldS + ", 0");
                    const std::string tmS = fresh();
                    line(tmS + " = call i64 @llvm.readcyclecounter()");
                    const std::string baseS = fresh();
                    line(baseS + " = select i1 " + isNew + ", i64 " + tmS + ", i64 " + oldS);
                    hashBase = baseS;
                    sd = fresh();
                    line(sd + " = add i64 " + hashBase + ", -7046029288634856825");  // 0x9E3779B97F4A7C15（splitmix 步常数；无 nsw：全域加法防毒化）
                    line("store i64 " + sd + ", ptr @.rp.rng, align 8");
                }
                const std::string s1 = fresh();
                line(s1 + " = add i64 " + hashBase + ", " + std::to_string(kMix));  // 0x9E3779B97F4A7C15+0xA0761D6478BD642F（编译期合并；无 nsw：全域加法防毒化）
                const std::string e1 = fresh();
                line(e1 + " = zext i64 " + s1 + " to i128");
                const std::string pr = fresh();
                line(pr + " = mul i128 " + e1 + ", 16646288086500911323");  // 0xE7037ED1A0B428DB（乘法常数；无 nsw：zext 全域输入防毒化）
                const std::string hp = fresh();
                line(hp + " = lshr i128 " + pr + ", 64");
                const std::string hi64 = fresh();
                line(hi64 + " = trunc i128 " + hp + " to i64");
                const std::string lo64 = fresh();
                line(lo64 + " = trunc i128 " + pr + " to i64");
                const std::string xr = fresh();
                line(xr + " = xor i64 " + hi64 + ", " + lo64);
                // 界归约：Lemire 高位映射 hi64(x*bound)（128 位乘法取高半部分）——值域 [0,bound) 严格成立
                //（x<=2^64-1 → x*bound < bound*2^64 → hi<=bound-1），无硬件除法；偏差与 urem 同量级
                //（各值前像差 ≤1），同一种子流输出值与旧 urem 映射不同、分布类别不变
                const std::string ext = fresh(), prod = fresh(), hihi = fresh(), m = fresh();
                line(ext + " = zext i64 " + xr + " to i128");
                line(prod + " = mul i128 " + ext + ", " + std::to_string(bound));
                line(hihi + " = lshr i128 " + prod + ", 64");
                line(m + " = trunc i128 " + hihi + " to i64");
                const std::string res = (e.args.size() == 2 && rangeLo != 0) ? fresh() : m;
                if (res != m) line(res + " = add nsw i64 " + m + ", " + std::to_string(rangeLo));
                TVal tv = makeNativeT(infoForType("int-64"), res);
                tv.modBound = e.args.size() == 2 ? 0 : bound;  // 范围值不在 [0,bound) 内, 不记界事实
                return tv;
            }
            if (last == "getaddress") {
                // 取单元地址：只是普通地址值（i64 记号），不穿透；穿透只经 address(...) 绑定（第 8 篇）。
                // 操作数为临时表达式（转换结果等）时无单元可指，取其已求值的值——
                // address(getaddress(临时)) 按普通变量格处理（临时值逃逸到绑定变量自身存储）
                std::string ptr;
                if (ai0 >= 0 && ai0 < (int)pf->exprs.size()) {
                    const Expr& ae = pf->exprs[(size_t)ai0];
                    if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) ptr = addrOfName(ae);
                    else if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::String)
                        ptr = "@" + litSymFor(fileId, 'a', litGlobalCtr++, ae.textValue, false);
                    else if (ae.kind == ExprKind::Literal && ae.basicKind == BasicKind::Bytes)
                        ptr = "@" + litSymFor(fileId, 'a', litGlobalCtr++, ae.textValue, true);
                }
                if (!ptr.empty()) {
                    const std::string tok = fresh();
                    line(tok + " = ptrtoint ptr " + ptr + " to i64");
                    return makeNativeT(infoForType("int-64"), tok);
                }
                if (!av.empty()) return A(0);
                return makeNoneT();
            }
            if (last == "address") {
                // 地址值原样返回；绑定穿透在变量绑定层完成（address(getaddress(目标)) 与目标同格）
                if (!av.empty()) return A(0);
                return makeNoneT();
            }
            return makeNoneT();
        }

        // 用户函数调用：出参指针解析、实参绑定、原生 ABI/别名传参、返回值物化
        Emitter::TVal Emitter::funcPtrConstT(int targetFile, int targetFunc) {
            const FunctionDecl& fn = functionAt(*sys, targetFile, targetFunc);
            ensureFnDeclare(symOf(targetFile, targetFunc), fn);
            const std::string t0 = fresh(), t1 = fresh();
            dynGone<void>("dyn-line-emit");
            dynGone<void>("dyn-line-emit");
            return dynGone<TVal>("makeDynT");
        }

        Emitter::TVal Emitter::funcArgValueT(const Expr& ae, const FuncParam& pm) {
            if (pm.paramFuncConstFile >= 0) return makeNoneT();  // 常量化参数：不进签名、不传操作数（被调体内调用已直达常量目标）
            if (ae.funcRefFile >= 0) return funcPtrConstT(ae.funcRefFile, ae.funcRefFunc);
            if (ae.funcSlotStored) return dynGone<TVal>("makeDynT");  // 来源槽存储形态：地址已在格内
            return funcPtrConstT(ae.funcSlotConstFile, ae.funcSlotConstFunc);
        }

        Emitter::TVal Emitter::emitViaFuncStoredCall(const Expr& e, const CallSite& cs, std::vector<std::string>* outPtrs) {
            // 逐点常量折叠（规范 3.12/3.13）：被调者来源在当前站点解析为唯一已知候选时直发——
            // 函数值形参经内联帧绑定（apply(inc,...) 站点 cb->inc，apply(inc,a↑5) 折叠链）；
            // 或候选集全程序唯一。解析不了的站点落下方存储形态旧路径（已删路径桩）。
            {
                std::pair<int, int> fc9{-1, -1};
                bool have9 = false;
                if (cs.viaFuncParamIdx >= 0) {
                    for (const InlineFrame& fr : inlineStack) {
                        if (fr.enc != cs.viaFuncParamFunc) continue;
                        const auto fit = fr.funcConst.find(cs.viaFuncParamIdx);
                        if (fit != fr.funcConst.end()) { fc9 = fit->second; have9 = true; break; }
                    }
                }
                if (!have9 && cs.viaFuncCands.size() == 1) { fc9 = cs.viaFuncCands[0]; have9 = true; }
                if (have9 && fc9.first >= 0 && fc9.second >= 0) {
                    CallSite cs2 = cs;
                    cs2.viaFuncStored = false;
                    cs2.viaFuncCands.clear();
                    cs2.targetFile = fc9.first;
                    cs2.targetFunc = fc9.second;
                    int eidx9 = -1;
                    if (pf) {
                        for (int xi = 0; xi < (int)pf->exprs.size(); ++xi)
                            if (&pf->exprs[(size_t)xi] == &e) { eidx9 = xi; break; }
                    }
                    return emitDirectUserCall(e, eidx9, outPtrs, cs2);
                }
            }
            dynGone<void>("slowpath-call-indirect-stored");  // 慢路径桩：存储形态间接调用（折叠解析失败），命中即崩溃
            const auto& cand0 = cs.viaFuncCands[0];
            const FunctionDecl& fn = functionAt(*sys, cand0.first, cand0.second);
            const std::string sym = symOf(cand0.first, cand0.second);
            ensureFnDeclare(sym, fn);
            const long long sigKey = ((long long)cand0.first << 32) | (unsigned int)cand0.second;
            const int np = (int)fn.params.size();
            std::vector<TVal> paramArgT((size_t)np);
            std::vector<int> argExprOfParam((size_t)np, -1);
            std::vector<char> hasArgT((size_t)np, 0);
            std::vector<std::string> paramPtr((size_t)np);
            std::vector<char> argUsed(e.args.size(), 0);
            bindUserCallArgs(e, fn, &cs, sigKey, false, paramArgT, argExprOfParam, hasArgT, paramPtr, argUsed);
            const std::string sig = buildUserCallSig(e, fn, sigKey, false, paramArgT, argExprOfParam, paramPtr);
            // 间接调用：从槽位格读出跳转地址，类型串为候选统一签名（分析器已验形态一致、无缺省、无捕获）
            std::string cellPtr;
            if (cs.viaFuncParamIdx >= 0) {
                cellPtr = ptrOfLocalish(cs.viaFuncParamFunc, cs.viaFuncParamIdx);
            } else {
                const ParsedFile& vpf = sys->file(sys->filePaths()[(size_t)cs.viaFuncVarFile]).parsed;
                const VarStmt& vs = vpf.variables[(size_t)cs.viaFuncVarIdx];
                if (isLocalish(vs.binding)) {
                    cellPtr = ptrOfLocalish(vs.ownerFunc >= 0 ? vs.ownerFunc : vs.enclosingFunc, vs.slot);
                } else {
                    const std::string& nm = !vs.cellName.empty() ? vs.cellName : vs.name;
                    const int cf = vs.binding == VarBinding::PrivateGlobal ? cs.viaFuncVarFile : vs.cellFile;
                    cellPtr = cellOf(vs.binding, vs.cellScope, cf, vs.cellBlock, nm,
                                     vs.binding == VarBinding::PrivateGlobal && vs.ownerFunc >= 0 ? vs.ownerFunc
                                                                                                   : vs.enclosingFunc);
                }
            }
            const std::string val = dynGone<std::string>("loadFrom");
            const std::string fp = extractField(dynGone<std::string>("extractField-dyn"), val, 4);
            std::string tys;
            for (int i = 0; i < np; ++i) {
                if (i) tys += ", ";
                tys += fn.params[(size_t)i].output ? "ptr" : dynGone<std::string>("sig-types-dyn");
            }
            LiteralSourceEmitter(*this).materializeEligibleGlobals();  // 调用前物化资格全局格（被调方可能读到缓冲）
            line("call void (" + tys + ") " + fp + "(" + sig + ")");
            return finishUserCall(e, fn, sigKey, false, paramPtr, outPtrs);
        }

        Emitter::TVal Emitter::emitUserCallT(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
            const CallSite* cs = (e.callSite >= 0 && e.callSite < (int)pf->calls.size())
                ? &pf->calls[(size_t)e.callSite] : nullptr;
            if (cs && cs->viaFuncStored) return emitViaFuncStoredCall(e, *cs, outPtrs);
            if (!cs || cs->targetFunc < 0 || cs->targetFile < 0) {
                dynGone<void>("slowpath-call-unresolved");  // 慢路径桩：调用目标未解析静默求值实参后丢弃，命中即崩溃
                for (const int ai : e.args) (void)emitValueT(ai);
                return makeNoneT();
            }
            return emitDirectUserCall(e, eidx, outPtrs, *cs);
        }

        // 已解析目标的用户调用直发（普通调用与逐点折叠的间接调用共用）
        Emitter::TVal Emitter::emitDirectUserCall(const Expr& e, int eidx, std::vector<std::string>* outPtrs, const CallSite& csRef) {
            const CallSite* cs = &csRef;
            // 逐点折叠解析后的直调（规范 3.12/3.13，如 cb(v) 经帧绑定解析为 inc）：语句位结果
            // none 时先试参数代入内联直达被调体（实参假变长随帧穿透至 sink、被调体直接打印），
            // 不可折叠再回退普通调用。诸门判定均在发射任何实参之前，试败无副作用
            if (outPtrs == nullptr && eidx >= 0 && cs->targetFile == fileId && singleTypeOf(eidx) == "none" &&
                tryEmitInlineCallFor(e, eidx, csRef))
                return makeNoneT();
            const FunctionDecl& fn = functionAt(*sys, cs->targetFile, cs->targetFunc);
            const std::string sym = symOf(cs->targetFile, cs->targetFunc);
            ensureFnDeclare(sym, fn);
            const long long sigKey = ((long long)cs->targetFile << 32) | (unsigned int)cs->targetFunc;
            const bool nativeAbi = sigNativeAbiFor(sym, fn);
            const int np = (int)fn.params.size();
            std::vector<TVal> paramArgT((size_t)np);
            std::vector<int> argExprOfParam((size_t)np, -1);
            std::vector<char> hasArgT((size_t)np, 0);
            std::vector<std::string> paramPtr((size_t)np);
            std::vector<char> argUsed(e.args.size(), 0);
            bindUserCallArgs(e, fn, cs, sigKey, nativeAbi, paramArgT, argExprOfParam, hasArgT, paramPtr, argUsed);
            // 返回虚重复（运行期次数）：计次快照自对应形参的实参寄存器派生并按调用表达式登记，
            // 调用方打印读点据此流式（规范 3.15：快照随返回值在寄存器中传播）
            if (e.repRuntime && e.repCountParam >= 0 && e.repCountParam < np && argExprOfParam[(size_t)e.repCountParam] >= 0) {
                const int cp9 = e.repCountParam;
                const std::string cv9 = int64OfT(paramArgT[(size_t)cp9], argExprOfParam[(size_t)cp9]);
                if (!cv9.empty()) {
                    const std::string t1 = fresh();
                    line(t1 + " = add nsw i64 " + cv9 + ", 1");
                    const std::string t2 = fresh();
                    line(t2 + " = icmp slt i64 " + t1 + ", 0");
                    const std::string t3 = fresh();
                    line(t3 + " = select i1 " + t2 + ", i64 0, i64 " + t1);
                    repTotalRegByExpr[eidx] = t3;
                }
            }
            const std::string sig = buildUserCallSig(e, fn, sigKey, nativeAbi, paramArgT, argExprOfParam, paramPtr);
            LiteralSourceEmitter(*this).materializeEligibleGlobals();  // 调用前物化资格全局格（被调方可能读到缓冲）
            line("call void @" + sym + "(" + sig + ")");
            return finishUserCall(e, fn, sigKey, nativeAbi, paramPtr, outPtrs);
        }

        std::string Emitter::resolveUserOutPtr(int aidx, const CellInfo& oi, bool nativeAbi) {
            const Expr& ae = pf->exprs[(size_t)aidx];
            if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                const std::string pp = addrOfName(ae);
                if (!pp.empty()) return pp;
            }
            if (nativeAbi && ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0) {
                const Expr& base = pf->exprs[(size_t)ae.a];
                if (base.kind == ExprKind::Name || base.kind == ExprKind::DotIndex) {
                    const std::string bp = addrOfName(base);
                    if (!bp.empty()) {
                        CellInfo binfo = infoForPtr(bp);
                        if (binfo.kind == CellKind::Tuple) {
                            TVal it = emitValueT(ae.b);
                            const std::string iraw = int64OfT(it, ae.b);
                            if (!iraw.empty()) {
                                const int n = (int)binfo.shape.elemTypes.size();
                                const std::string adj = fresh(), neg = fresh(), nn = fresh();
                                line(neg + " = icmp slt i64 " + iraw + ", 0");
                                line(nn + " = add nsw i64 " + iraw + ", " + std::to_string(n));
                                line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                                std::string sel;
                                for (int i = 0; i < n; ++i) {
                                    const std::string ep = fresh();
                                    line(ep + " = getelementptr inbounds " + binfo.shape.llvmTy + ", ptr " + bp + ", i64 0, i32 " + std::to_string(i));
                                    if (sel.empty()) { sel = ep; continue; }
                                    const std::string c = fresh(), s2 = fresh();
                                    line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                                    line(s2 + " = select i1 " + c + ", ptr " + ep + ", ptr " + sel);
                                    sel = s2;
                                }
                                if (!sel.empty()) return sel;
                            }
                        }
                    }
                }
            }
            if (nativeAbi || oi.native()) {
                TVal v = emitValueT(aidx);
                const std::string tmp = fresh();
                const std::string ty = tyForInfo(oi);
                line(tmp + " = alloca " + ty);
                line("store " + ty + " " + zeroTextForInfo(oi) + ", ptr " + tmp);
                storeTyped(tmp, v, oi, aidx);
                return tmp;
            }
            return addrOfArg(aidx);
        }

        void Emitter::bindUserCallArgs(const Expr& e, const FunctionDecl& fn, const CallSite* cs, long long sigKey, bool nativeAbi,
                                       std::vector<TVal>& paramArgT, std::vector<int>& argExprOfParam, std::vector<char>& hasArgT,
                                       std::vector<std::string>& paramPtr, std::vector<char>& argUsed) {
            const int np = (int)fn.params.size();
            const auto resolveOut = [&](int aidx, const CellInfo& oi) -> std::string {
                const Expr& ae = pf->exprs[(size_t)aidx];
                if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) {
                    const std::string pp = addrOfName(ae);
                    if (!pp.empty()) return pp;
                }
                if (nativeAbi && ae.kind == ExprKind::Index && ae.a >= 0 && ae.b >= 0) {
                    const Expr& base = pf->exprs[(size_t)ae.a];
                    if (base.kind == ExprKind::Name || base.kind == ExprKind::DotIndex) {
                        const std::string bp = addrOfName(base);
                        if (!bp.empty()) {
                            CellInfo binfo = infoForPtr(bp);
                            if (binfo.kind == CellKind::Tuple) {
                                TVal it = emitValueT(ae.b);
                                const std::string iraw = int64OfT(it, ae.b);
                                if (!iraw.empty()) {
                                    const int n = (int)binfo.shape.elemTypes.size();
                                    const std::string adj = fresh(), neg = fresh(), nn = fresh();
                                    line(neg + " = icmp slt i64 " + iraw + ", 0");
                                    line(nn + " = add nsw i64 " + iraw + ", " + std::to_string(n));
                                    line(adj + " = select i1 " + neg + ", i64 " + nn + ", i64 " + iraw);
                                    std::string sel;
                                    for (int i = 0; i < n; ++i) {
                                        const std::string ep = fresh();
                                        line(ep + " = getelementptr inbounds " + binfo.shape.llvmTy + ", ptr " + bp + ", i64 0, i32 " + std::to_string(i));
                                        if (sel.empty()) { sel = ep; continue; }
                                        const std::string c = fresh(), s2 = fresh();
                                        line(c + " = icmp eq i64 " + adj + ", " + std::to_string(i));
                                        line(s2 + " = select i1 " + c + ", ptr " + ep + ", ptr " + sel);
                                        sel = s2;
                                    }
                                    if (!sel.empty()) return sel;
                                }
                            }
                        }
                    }
                }
                if (nativeAbi || oi.native()) {
                    TVal v = emitValueT(aidx);
                    const std::string tmp = fresh();
                    const std::string ty = tyForInfo(oi);
                    line(tmp + " = alloca " + ty);
                    line("store " + ty + " " + zeroTextForInfo(oi) + ", ptr " + tmp);
                    storeTyped(tmp, v, oi, aidx);
                    return tmp;
                }
                return addrOfArg(aidx);
            };
            for (size_t j = 0; j < e.args.size(); ++j) {
                const int pi = j < e.callArgParams.size() ? e.callArgParams[j] : -1;
                if (pi >= 0 && pi < np) {
                    argUsed[j] = 1;
                    if (fn.params[(size_t)pi].output)
                        paramPtr[(size_t)pi] = resolveUserOutPtr(e.args[j], sigInfoOf(sigKey, true, pi), nativeAbi);
                    else {
                        const Expr& ae2 = pf->exprs[(size_t)e.args[j]];
                        // 函数值实参：按目标参数形态传值（常量化参数传零值不存地址；存储形态传 tag+地址）
                        paramArgT[(size_t)pi] = ae2.funcValue ? funcArgValueT(ae2, fn.params[(size_t)pi])
                                                             : emitValueT(e.args[j]);
                        hasArgT[(size_t)pi] = 1;
                        argExprOfParam[(size_t)pi] = e.args[j];
                    }
                }
            }
            for (size_t j = 0; j < e.args.size(); ++j)
                if (!argUsed[j]) (void)emitValueT(e.args[j]);
            for (int i = 0; i < np; ++i) {
                const FuncParam& pm = fn.params[(size_t)i];
                if (pm.output) {
                    if (paramPtr[(size_t)i].empty()) {
                        const CellInfo oi = sigInfoOf(sigKey, true, i);
                        if (nativeAbi || oi.native()) {
                            const std::string tmp = fresh();
                            const std::string ty = tyForInfo(oi);
                            line(tmp + " = alloca " + ty);
                            line("store " + ty + " " + zeroTextForInfo(oi) + ", ptr " + tmp);
                            if (pm.hasDefault && pm.defaultExpr >= 0)
                                storeTyped(tmp, emitForeignDefaultT(cs->targetFile, pm.defaultExpr), oi);
                            paramPtr[(size_t)i] = tmp;
                        } else {
                            const std::string tmp = fresh();
                            dynGone<void>("dyn-line-emit");
                            if (pm.hasDefault && pm.defaultExpr >= 0)
                                storeTo(tmp, emitForeignDefault(cs->targetFile, pm.defaultExpr));
                            else
                                storeTo(tmp, noneVal());
                            paramPtr[(size_t)i] = tmp;
                        }
                    }
                } else if (!hasArgT[(size_t)i]) {
                    if (pm.hasDefault && pm.defaultExpr >= 0)
                        paramArgT[(size_t)i] = nativeAbi ? emitForeignDefaultT(cs->targetFile, pm.defaultExpr)
                                                         : dynGone<TVal>("makeDynT");
                    else
                        paramArgT[(size_t)i] = makeNoneT();
                    hasArgT[(size_t)i] = 1;
                }
            }
        }

        std::string Emitter::buildUserCallSig(const Expr& e, const FunctionDecl& fn, long long sigKey, bool nativeAbi,
                                              const std::vector<TVal>& paramArgT, const std::vector<int>& argExprOfParam,
                                              const std::vector<std::string>& paramPtr) {
            const int np = (int)fn.params.size();
            const auto fsigItC = fnSigByKey.find(sigKey);
            // 运行期虚重复形参：取实参快照总份数（实参 TVal.repTotal / 寄存器表 / 快照槽三路取源）
            const auto paramRepFactor = [&](int pi2) -> std::string {
                const TVal& at9 = paramArgT[(size_t)pi2];
                if (!at9.repTotal.empty()) return at9.repTotal;
                const int aei2 = (pi2 >= 0 && pi2 < (int)argExprOfParam.size()) ? argExprOfParam[(size_t)pi2] : -1;
                const auto itr2 = repTotalRegByExpr.find(aei2);
                if (itr2 != repTotalRegByExpr.end()) return itr2->second;
                if (aei2 >= 0 && !snapPtrOf(aei2).empty())
                    return loadSnapVal(addrOfName(pf->exprs[(size_t)aei2]));
                if (at9.repBase < 0) return std::string("0");  // 本调用点实参非虚重复：快照载体无人消费（汇合读点已另行判定）
                dynGone<void>("rep-param-snap");
                return std::string();
            };
            std::string sig;
            for (int i = 0; i < np; ++i) {
                // 常量化函数值参数不传操作数（被调体内经该参数的调用已直达常量目标，规范 3.11）
                if (!fn.params[(size_t)i].output && fn.params[(size_t)i].paramFuncValue && fn.params[(size_t)i].paramFuncConstFile >= 0) continue;
                if (!sig.empty()) sig += ", ";
                if (fn.params[(size_t)i].output) sig += "ptr " + paramPtr[(size_t)i];
                else if (fsigItC != fnSigByKey.end() && i < (int)fsigItC->second.inAlias.size() && fsigItC->second.inAlias[(size_t)i]) {
                    // 只读参数别名：名字实参直传原格指针（同种类同内联长才可）；其余落临时格
                    const CellInfo ii = sigInfoOf(sigKey, false, i);
                    std::string pp;
                    const int aei = argExprOfParam[(size_t)i];
                    if (aei >= 0 && aei < (int)pf->exprs.size()) {
                        const Expr& ae = pf->exprs[(size_t)aei];
                        if (ae.kind == ExprKind::Name || ae.kind == ExprKind::DotIndex) pp = addrOfName(ae);
                    }
                    // 物化参数（写参类）：别名指针只指向本调用的临时格（下方强制构造），
                    // 绝不直传实参格——被调帧写 t 只落临时格，副本语义与无条件写同理。
                    const bool forceTemp = fn.params[(size_t)i].paramOwnMaxLen >= 0;
                    if (forceTemp) pp.clear();
                    if (!pp.empty()) {
                        const CellInfo pi2 = infoForPtr(pp);
                        bool aliasOk = pi2.kind == ii.kind;
                        if (aliasOk && ii.kind == CellKind::Str && ii.inlineTerm) {
                            // 终止符借用：实参格须同宽，或自带 \0 槽且内容宽不超统一宽
                            // （\0 槽保证借用不越实参格宽；rp 长度仍只取编译期事实）；其余落下方临时格补零。
                            aliasOk = pi2.inlineLen == ii.inlineLen ||
                                      (pi2.inlineTerm && pi2.inlineLen >= 0 && pi2.inlineLen <= ii.inlineLen);
                        } else if (aliasOk && ii.kind == CellKind::Str && ii.inlineLen > 0) {
                            aliasOk = pi2.inlineLen == ii.inlineLen;
                        }
                        if (!aliasOk) pp.clear();
                    }
                    if (pp.empty()) {
                        pp = fresh();
                        const std::string ty = tyForInfo(ii);
                        line(pp + " = alloca " + ty);
                        line("store " + ty + " " + zeroTextForInfo(ii) + ", ptr " + pp);
                        storeTyped(pp, paramArgT[(size_t)i], ii, aei);
                    }
                    sig += "ptr " + pp;
                }
                else if (nativeAbi) {
                    const CellInfo ii = sigInfoOf(sigKey, false, i);
                    TVal cv = convertNativeToInfo(paramArgT[(size_t)i], ii);
                    sig += tyForInfo(ii) + " " + cv.v;
                } else sig += dynGone<std::string>("sig-arg-dyn") + dynGone<std::string>("packToDyn");
            }
            // 运行期虚重复形参：快照总份数作隐藏 i64 参数随调用传递（规范 3.2 寄存器穿透）
            for (int i = 0; i < np; ++i) {
                if (fn.params[(size_t)i].paramRepSnap) {
                    if (!sig.empty()) sig += ", ";
                    sig += "i64 " + paramRepFactor(i);
                }
            }
            {
                const auto cit = capturesByKey.find(sigKey);
                if (cit != capturesByKey.end())
                    for (const auto& ci : cit->second) {
                        if (!sig.empty()) sig += ", ";
                        sig += "ptr " + captureArgOf(ci, 0);
                    }
            }
            return sig;
        }

        Emitter::TVal Emitter::finishUserCall(const Expr& e, const FunctionDecl& fn, long long sigKey, bool nativeAbi,
                                              const std::vector<std::string>& paramPtr, std::vector<std::string>* outPtrs) {
            {   // 调用后失效：全局格被调方可能读写（资格格已在调用前物化、缓冲新鲜）；非资格条目整清；
                // 资格局部格被调方不可达（扫描规则排除形参/取址/实参形态），条目保留，读点仍直取池。
                auto& lmp = litSourceState.byPtr;
                for (auto it = lmp.begin(); it != lmp.end();) {
                    const bool keepLocal = !it->first.empty() && it->first[0] != '@' && litEligible(it->first);
                    if (keepLocal) ++it; else it = lmp.erase(it);
                }
            }
            const int np = (int)fn.params.size();
            for (size_t j = 0; j < e.args.size(); ++j) {
                const Expr& ae = pf->exprs[(size_t)e.args[j]];
                if (ae.movedFrom) {
                    const std::string pp = addrOfName(ae);
                    if (!pp.empty()) storeTo(pp, noneVal());
                }
            }
            std::vector<int> outs;
            for (int i = 0; i < np; ++i) if (fn.params[(size_t)i].output) outs.push_back(i);
            lastCallOutPtrs.clear();
            lastCallOutInfos.clear();
            for (const int oi2 : outs) {
                lastCallOutPtrs.push_back(paramPtr[(size_t)oi2]);
                lastCallOutInfos.push_back(sigInfoOf(sigKey, true, oi2));
            }
            if (outPtrs) *outPtrs = paramPtr;
            if (outs.empty()) return makeNoneT();
            if (outs.size() == 1) {
                const CellInfo oi = sigInfoOf(sigKey, true, outs[0]);
                if (oi.native()) return loadTyped(paramPtr[(size_t)outs[0]], oi);
                return dynGone<TVal>("makeDynT");
            }
            if (nativeAbi) {
                bool allNat = true;
                for (const int oi2 : outs) {
                    const CellInfo oi = sigInfoOf(sigKey, true, oi2);
                    if (!oi.native() || oi.kind == CellKind::Tuple) allNat = false;
                }
                if (allNat) {
                    TupleShape sh;
                    std::vector<TVal> elems;
                    for (const int oi2 : outs) {
                        const CellInfo oi = sigInfoOf(sigKey, true, oi2);
                        sh.elemTypes.push_back(oi.typeName);
                        sh.elemTys.push_back(tyForInfo(oi));
                        elems.push_back(loadTyped(paramPtr[(size_t)oi2], oi));
                    }
                    sh.llvmTy = "{ ";
                    for (size_t i = 0; i < sh.elemTys.size(); ++i) {
                        if (i) sh.llvmTy += ", ";
                        sh.llvmTy += sh.elemTys[i];
                    }
                    sh.llvmTy += " }";
                    return buildTupleT(elems, sh);
                }
            }
            {
                const std::string arr = fresh();
                dynGone<void>("dyn-line-emit");
                for (size_t k = 0; k < outs.size(); ++k) {
                    const int pi = outs[k];
                    const CellInfo oi = sigInfoOf(sigKey, true, pi);
                    std::string dv;
                    if (oi.native()) dv = dynGone<std::string>("packToDyn");
                    else dv = emitStrEscapeCopy(dynGone<std::string>("loadFrom"));
                    const std::string ep = fresh();
                    dynGone<void>("dyn-line-emit");
                    dynGone<void>("dyn-line-emit");
                }
                return dynGone<TVal>("makeDynT");
            }
        }

        std::string Emitter::emitCall(const Expr& e, int eidx, std::vector<std::string>* outPtrs) {
            TVal t = emitCallT(e, eidx, outPtrs);
            if (t.kind == CellKind::Tuple) return dynGone<std::string>("packToDyn");
            return dynGone<std::string>("packToDyn");
        }

        void Emitter::copyInShadows(const Stmt& s) {
            for (const InitShadowInfo& info : s.initShadows) {
                if (info.shadowRec < 0 || info.shadowRec >= (int)pf->variables.size()) continue;
                const std::string dst = slotAt(pf->variables[(size_t)info.shadowRec].slot);
                std::string v = noneVal();
                if (isLocalish(info.outerKind)) v = dynGone<std::string>("loadFrom");
                else if (info.outerKind == VarBinding::BlockGlobal || info.outerKind == VarBinding::TrueGlobal)
                    v = dynGone<std::string>("loadFrom");
                storeTo(dst, v);
                if (infoForPtr(dst).native()) detachFreshForCellLoad(v);
            }
        }

    }  // namespace detail
}  // namespace rp::cli
