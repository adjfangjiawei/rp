#include "Frontend.h"

#include "Interpreter.h"
#include "Library.h"
#include "Parser.h"

#include <iostream>
#include <utility>

namespace rp {

    bool useRpFrontend = false;

    std::vector<Token> tokenizeWithRp(const std::string& source, int file) {
        if (!isUtf8(source)) return tokenize(source, file);  // rp 的字符串总是 UTF-8，由它报告出错的位置

        Runtime* const outer = Runtime::current;
        const bool enabled = std::exchange(useRpFrontend, false);
        static Program program = parse("source=\"\" result=tokens(source)");
        static Interpreter interpreter(std::cout);
        Runtime::current = &interpreter.machine();
        std::get<LiteralExpr>(std::get<AssignStmt>(program[0].node).value->node).value = Value{source};
        interpreter.run(program);
        const Value result = interpreter.valueOf("result");
        Runtime::current = outer;
        useRpFrontend = enabled;

        std::vector<Token> tokens;
        for (const Ref& item : result.array()->items) {
            const auto& parts = item->value.array()->items;
            const auto text = [&](size_t i) -> const std::string& { return std::get<std::string>(parts[i]->value.data); };
            const auto number = [&](size_t i) { return static_cast<int>(std::get<long long>(parts[i]->value.data)); };
            const std::string& kind = text(0);
            const Location location{number(2), number(3), file};
            if (kind == "错") throw Error(location, text(1));
            const TokenKind type = kind == "词" ? TokenKind::Word : kind == "数" ? TokenKind::Number : kind == "串" ? TokenKind::String : kind == "符" ? TokenKind::Symbol : TokenKind::End;
            tokens.push_back({type, text(1), location, number(4) != 0, number(5)});
        }
        return tokens;
    }

}  // namespace rp
