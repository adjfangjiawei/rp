#pragma once

#include <memory>
#include <ostream>
#include <string>
#include <unordered_map>

#include "Frontend/Diagnostic/Diagnostic.h"
#include "Frontend/Parser/AST/AST.h"

namespace rp {
    namespace backend {

        // 直接遍历 AST 执行程序
        // 所有变量共用一个作用域，因此循环体内的变量在循环结束后仍然可用
        class Interpreter {
          public:
            Interpreter(std::ostream& output, std::shared_ptr<frontend::DiagnosticEngine> diag);

            // 执行程序；发生运行时错误时通过诊断引擎报告并返回 false
            bool run(const frontend::Program& program);

          private:
            std::ostream& output;
            std::shared_ptr<frontend::DiagnosticEngine> diagnostics;
            std::unordered_map<std::string, long long> variables;

            void execute(const frontend::Program& program);
            long long evaluate(const frontend::Expr& expr) const;
            long long evaluateBinary(const frontend::BinaryExpr& expr, const frontend::SourceLocation& location) const;
        };

    }  // namespace backend
}  // namespace rp
