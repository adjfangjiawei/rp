#pragma once

#include <memory>
#include <optional>
#include <string>

#include "Frontend/Diagnostic/Diagnostic.h"
#include "Frontend/Parser/AST/AST.h"
#include "Frontend/Parser/Lexer/MainLexer/Lexer.h"

namespace rp {
    namespace frontend {

        // rp 语言的递归下降语法分析器
        //
        //   程序     := 语句*
        //   语句     := print 表达式 | 变量 '=' 表达式 | ↑链 | while 表达式 '{' 语句* '}' | ';'
        //   ↑链      := 变量 ('↑' 变量)* '↑' | 变量 ('↑' 变量)* '↑' (变量 | 整数)
        //   表达式   := 比较 > 加减 > 乘除模 > 取负 > 整数、变量、括号
        class Parser {
          public:
            Parser(const std::string& source, const std::string& filename, std::shared_ptr<DiagnosticEngine> diag);

            // 解析整个程序；出错时通过诊断引擎报告并返回 nullopt
            std::optional<Program> parse();

          private:
            Lexer lexer;
            std::shared_ptr<DiagnosticEngine> diagnostics;

            // 语句
            Program parseStatements(bool insideBlock);
            void parseStatement(Program& out);
            void parseArrowChain(const Token& first, Program& out);
            Program parseBlock();

            // 表达式
            ExprPtr parseExpression();
            ExprPtr parseBinary(int minPrecedence);
            ExprPtr parseUnary();
            ExprPtr parsePrimary();
            ExprPtr parseNumber(const Token& token);

            // 辅助函数
            bool continuesArrowChain(const Token& arrow);
            Token expect(TokenKind kind, const std::string& what);
            SourceLocation locationOf(const Token& token) const;
            [[noreturn]] void fail(const Token& token, const std::string& message);
        };

    }  // namespace frontend
}  // namespace rp
