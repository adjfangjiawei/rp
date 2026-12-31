#pragma once
// 语句顺序扫描的状态机：原 kindsScanAndStamp 内的递归 std::function/lambda 群抽为成员函数，
// 状态（观察集/触碰集/当前函数标记）为成员；编排与格定型落实仍在 CodegenKindsScan.cpp。
#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {

        struct ScanSlot { bool mayNone = false; int state = 0; std::string singleType; int lenState = 0; long long lenVal = -1; };  // lenState：0 未知 1 定长 2 不定
        using ScanEnv = std::map<std::string, ScanSlot>;

        class ScanState {
        public:
            explicit ScanState(const System* system) : sys_(system) {}

            std::map<std::string, bool> noneObs;
            std::map<std::string, bool> lenUncertainRead;  // 某读点处长度不定时记下（变长 bytes 内联回退判据）
            std::map<std::string, std::string> collapsedType;
            std::map<std::string, std::set<long long>> touched;
            std::set<long long> taintedFuncs;
            long long curTouch = 0;

            void touch(const std::string& key);
            void read(ScanEnv& env, const std::string& key);
            void assignTypes(ScanEnv& env, const std::string& key, const std::vector<std::string>& types, bool conditional, long long assignLen = -1);
            void assignUnknown(ScanEnv& env, const std::string& key);
            ScanEnv join(const ScanEnv& a, const ScanEnv& b);
            long long lenOf(const ParsedFile& pf2, int idx, int depth);
            void walkExpr(const ParsedFile& pf2, int fid, int idx, ScanEnv& env, bool conditional, std::set<int>& seen);
            void varEvent(const ParsedFile& pf2, int fid, const VarStmt& vs, ScanEnv& env, bool conditional, std::set<int>& seen);
            int processStmt(const ParsedFile& pf2, int fid, int i, ScanEnv& env, bool conditional);
            void walkRange(const ParsedFile& pf2, int fid, int begin, int end, ScanEnv& env, bool conditional,
                           const std::vector<std::pair<int, int>>* skipRanges);

        private:
            const System* sys_;
        };

    }  // namespace detail
}  // namespace rp::cli
