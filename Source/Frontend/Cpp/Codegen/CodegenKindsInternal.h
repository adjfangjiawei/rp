// CodegenKinds 共享：detail 助手声明（定义在 CodegenKindsType.cpp）与 ConstEvaluator
// 编译期常量求值器声明（kindsConstCells 用；定义拆为 CodegenConstEval.cpp 与 CodegenConstScan.cpp）。
#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {

        void addTypes(Emitter::Acc& a, const std::vector<std::string>& ts);
        void addShapeFrom(Emitter::Acc& a, const ParsedFile& pf2, int exprIdx);
        std::pair<bool, std::string> resolveName(const Expr& e, int fid);
        Emitter::Acc* accFor(std::map<std::string, Emitter::Acc>& cells, std::map<std::string, Emitter::Acc>& slots,
                             bool isCell, const std::string& key);
        std::pair<bool, std::string> dstOfVar(const VarStmt& vs, int fid);
        std::string basicTypeOfVar(const VarStmt& vs);
        std::string slotKeyOf(int fid, int enc, int slot);

        // kindsConstCells 编译期求值器（纯 C++，无发射副作用）：声明在此，定义在 CodegenConstEval.cpp/CodegenConstScan.cpp。
        struct ConstEvaluator {
            Emitter& em;
            Emitter::ConstCellScan& st;
            using Rec = Emitter::ConstCellVal;

            static bool bitsOfText(const std::string& txt, unsigned __int128& bits);
            static std::string strU128(unsigned __int128 v);
            static std::string strI128(__int128 v);
            static bool toI128(const Rec& r, __int128& out);
            static bool toDouble(const Rec& r, double& out);
            static int digitVal(char c);
            static bool frombaseRec(const Rec& sr, const Rec& br, Rec& out);
            static bool tobaseRec(const Rec& vr, const Rec& br, Rec& out);
            static bool convNumericRec(const Rec& r, const std::string& canon, Rec& out);
            static void encodeUtf8(uint32_t cp, std::string& out);
            static bool decodeFirst(const std::string& t, uint32_t& cp);
            void noteRead(const std::string& k, int fid2);
            void noteWrite(const std::string& k);
            void noteErase(const std::string& k);
            void noteWriteAny(const std::string& k, int fid2);
            void noteEraseF(const std::string& k);
            bool evalExpr(const ParsedFile& pf2, int fid, int idx, Rec& out);
            bool evalVar(const VarStmt& vs, int fid, Rec& out);
            void seqApplyExpr(const ParsedFile& pf2, int fid, int idx, bool definite);
            void seqScan();
            void topCallPollution();
        };

    }  // namespace detail
}  // namespace rp::cli
