#pragma once
// 编译期已知内容求值状态：原 kindsKnownContent 内的递归 std::function 与记账 lambda 群
// 抽为成员；确切字符串长度事实（exactStrLen/exactStrLenBad）为成员状态。
#include "CodegenEmitter.h"

namespace rp::cli {
    namespace detail {

        class KnownState {
        public:
            explicit KnownState(const std::unordered_map<std::string, long long>* constIntByKey)
                : constIntByKey_(constIntByKey) {}

            std::map<std::string, long long> exactStrLen;
            std::set<std::string> exactStrLenBad;

            bool constStrPF(const ParsedFile& pf2, int fid, int idx, std::string& out);
            static std::string dstKeyOf(const std::pair<bool, std::string>& dk);
            void noteExactStrLen(const std::pair<bool, std::string>& dk, long long L);
            static void noteStrAssign(Emitter::Acc& a, bool haveConst, const std::string& text);
            static void noteBytesAssign(Emitter::Acc& a, bool haveConst, const std::string& text);
            static void noteBytesAssignLen(Emitter::Acc& a, bool haveConst, long long L);
            void noteRepAssign(Emitter::Acc& a, const std::pair<bool, std::string>& dk, const Expr& ve);
            static void noteRepAssignBytes(Emitter::Acc& a, const Expr& ve);
            long long lenOfPF(const ParsedFile& pf2, int fid, int idx, int depth);

        private:
            const std::unordered_map<std::string, long long>* constIntByKey_;
        };

    }  // namespace detail
}  // namespace rp::cli
