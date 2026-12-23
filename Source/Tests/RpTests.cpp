#include <gtest/gtest.h>

#include <memory>
#include <optional>
#include <sstream>
#include <string>

#include "Backend/Interpreter/Interpreter.h"
#include "Frontend/Parser/Parser.h"

using namespace rp;

namespace {

    // 返回程序输出；解析或执行失败时返回 nullopt
    std::optional<std::string> run(const std::string& source) {
        auto diagnostics = std::make_shared<frontend::DiagnosticEngine>();
        auto program = frontend::Parser(source, "test.rp", diagnostics).parse();
        if (!program) {
            return std::nullopt;
        }
        std::ostringstream output;
        if (!backend::Interpreter(output, diagnostics).run(*program)) {
            return std::nullopt;
        }
        return output.str();
    }

    const std::string init = "a=10 b=20 c=30 d=40\n";
    const std::string dump = "\nprint a print b print c print d";

}  // namespace

TEST(Variable, UndeclaredIsZero) {
    EXPECT_EQ(run("print a"), "0\n");
    EXPECT_EQ(run("print(a)"), "0\n");
}

TEST(Variable, Assignment) {
    EXPECT_EQ(run("a=5 print a"), "5\n");
    EXPECT_EQ(run("a=5\nb=a*2+1\na=b-a\nprint a\nprint b"), "6\n11\n");
    EXPECT_EQ(run("a=1; a=a+1; print(a)"), "2\n");
}

TEST(While, LoopVariableEscapes) {
    EXPECT_EQ(run("while b<1{b↑a↑} print a"), "1\n");
    EXPECT_EQ(run("while i<3{ i↑ x=i*i } print x print i"), "9\n3\n");
}

TEST(While, NestedAndNeverEntered) {
    EXPECT_EQ(run("while i<3{ j=0 while j<4{ j↑ n↑ } i↑ } print n"), "12\n");
    EXPECT_EQ(run("while 0 { a↑ } print a"), "0\n");
}

TEST(ArrowUp, Increment) { EXPECT_EQ(run(init + "a↑" + dump), "11\n20\n30\n40\n"); }

TEST(ArrowUp, AddsLastTwo) {
    EXPECT_EQ(run(init + "b↑a" + dump), "10\n30\n30\n40\n");
    EXPECT_EQ(run(init + "b↑a↑c" + dump), "40\n21\n30\n40\n");
    EXPECT_EQ(run(init + "b↑a↑c↑d" + dump), "11\n21\n70\n40\n");
}

TEST(ArrowUp, TrailingArrowIncrementsAll) {
    EXPECT_EQ(run(init + "b↑a↑" + dump), "11\n21\n30\n40\n");
    EXPECT_EQ(run(init + "b↑a↑c↑d↑" + dump), "11\n21\n31\n41\n");
}

TEST(ArrowUp, SameVariable) {
    EXPECT_EQ(run("a=3 a↑a print a"), "6\n");
    EXPECT_EQ(run("a=3 a↑a↑ print a"), "5\n");
    EXPECT_EQ(run("a=3 a↑a↑a print a"), "8\n");
}

TEST(ArrowUp, AddsNumber) {
    EXPECT_EQ(run("a↑5 print a"), "5\n");
    EXPECT_FALSE(run("a↑5↑ print a"));
}

TEST(ArrowUp, ChainEndsAtNextStatementOrNewline) {
    EXPECT_EQ(run("b↑ a=7 print a print b"), "7\n1\n");
    EXPECT_EQ(run("b↑ print b"), "1\n");
    EXPECT_EQ(run("b↑\na=7\nprint b"), "1\n");
    EXPECT_EQ(run("a↑\nb↑\nprint a print b"), "1\n1\n");
}

TEST(Expression, PrecedenceAndComparison) {
    EXPECT_EQ(run("print 1+2*3"), "7\n");
    EXPECT_EQ(run("print (1+2)*3"), "9\n");
    EXPECT_EQ(run("print 10-3-2"), "5\n");
    EXPECT_EQ(run("print -7/2 print 7%3"), "-3\n1\n");
    EXPECT_EQ(run("print 1+1==2 print 3!=3 print 2>=3"), "1\n0\n0\n");
}

TEST(Comment, IsIgnored) { EXPECT_EQ(run("a↑ // 自增↑\n/* 注释 */ print a"), "1\n"); }

TEST(Error, SyntaxErrorsAreRejected) {
    for (const char* source : {"a", "print", "a=", "↑a", "while a<1 { a↑", "}", "print (a", "a b", "print=1", "a @ b"}) {
        EXPECT_FALSE(run(source)) << source;
    }
}

TEST(Error, UnsupportedNumbersAreRejected) {
    for (const char* source : {"print 1.5", "print 0x10", "print 010", "print 99999999999999999999"}) {
        EXPECT_FALSE(run(source)) << source;
    }
}

TEST(Error, RuntimeErrors) {
    EXPECT_FALSE(run("print 1/a"));
    EXPECT_FALSE(run("a=1 while 1 { a=a*2 }"));
}

TEST(Error, ReportsColumnAfterArrow) {
    auto diagnostics = std::make_shared<frontend::DiagnosticEngine>();
    EXPECT_FALSE(frontend::Parser("a↑b↑ )", "test.rp", diagnostics).parse());
    ASSERT_EQ(diagnostics->getDiagnostics().size(), 1u);
    EXPECT_EQ(diagnostics->getDiagnostics()[0]->getLocation().column, 6u);
}
