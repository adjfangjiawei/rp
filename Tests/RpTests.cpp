// 端到端测试：执行源码并比较输出
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "Interpreter.h"
#include "Parser.h"

namespace {

    int total = 0;
    int failures = 0;

    std::string run(const std::string& source) {
        std::ostringstream output;
        try {
            rp::Interpreter(output).run(rp::parse(source));
        } catch (const rp::Error& error) {
            return "错误 " + std::to_string(error.location.line) + ":" + std::to_string(error.location.column) + " " +
                   error.what();
        }
        return output.str();
    }

    void check(const std::string& source, const std::string& expected) {
        ++total;
        std::string actual = run(source);
        if (actual == expected) return;
        ++failures;
        std::cerr << "失败: " << source << "\n  期望: " << expected << "\n  实际: " << actual << '\n';
    }

    // 期望出错，且错误信息包含指定文本
    void checkError(const std::string& source, const std::string& message) {
        ++total;
        std::string actual = run(source);
        if (actual.starts_with("错误") && actual.find(message) != std::string::npos) return;
        ++failures;
        std::cerr << "失败: " << source.substr(0, 80) << "\n  期望错误: " << message << "\n  实际: " << actual << '\n';
    }

    void testBasics() {
        check("print a", "0\n");
        check("print(a)", "0\n");
        check("a=5\nb=a*2+1\na=b-a\nprint a print b", "6\n11\n");
        check("a=1;a=a+1;print(a)", "2\n");
        check("while b<1{b↑a↑} print a", "1\n");
        check("while i<3{i↑x=i*i}print x print i", "9\n3\n");
        check("while i<3{ j=0 while j<4{j↑n↑} i↑ } print n", "12\n");
        check("while 0{a↑} print a", "0\n");
        check("while(b<3){b↑}print b", "3\n");
        check("变量=3 变量↑ print 变量", "4\n");
        check("a↑ // 自增↑\n/* 注释 */ print a", "1\n");
        check("", "");
    }

    void testExpressions() {
        check("print 1+2*3 print (1+2)*3 print 10-3-2", "7\n9\n5\n");
        check("print -7/2 print 7%3", "-3\n1\n");
        check("print 1+1==2 print 3!=3 print 2>=3 print 1==1.0", "1\n0\n0\n1\n");
        check("print 1.5+1 print 3.0 print 1e3 print 7.0/2", "2.5\n3.0\n1000.0\n3.5\n");
        check("print 9223372036854775807 print -9223372036854775808", "9223372036854775807\n-9223372036854775808\n");
        checkError("print 1/a", "1:8 除数为0");
        checkError("print 1.0/0", "除数为0");
        checkError("a=1 while 1{a=a*2}", "整数溢出");
        checkError("print 9223372036854775808", "超出64位");
        checkError("print 1e999", "超出范围");
        checkError("print 010", "0 开头");
    }

    void testArrowStatement() {
        const std::string init = "a=10 b=20 c=30 d=40\n";
        const std::string dump = "\nprint a print b print c print d";
        check(init + "a↑" + dump, "11\n20\n30\n40\n");
        check(init + "b↑a" + dump, "10\n30\n30\n40\n");
        check(init + "b↑a↑" + dump, "11\n21\n30\n40\n");
        check(init + "b↑a↑c" + dump, "40\n21\n30\n40\n");
        check(init + "b↑a↑c↑d" + dump, "11\n21\n70\n40\n");
        check(init + "b↑a↑c↑d↑" + dump, "11\n21\n31\n41\n");
        check("a=3 a↑a print a", "6\n");
        check("a=3 a↑a↑a print a", "8\n");
        check("a↑5 a↑1.5 print a", "6.5\n");
        check("b↑ a=7 print a print b", "7\n1\n");
        check("b↑\na=7\nprint b", "1\n");
        check("a=5\nb↑\na↑\nprint b", "1\n");
        checkError("a↑5↑", "左侧必须是变量");
        checkError("a↑↑", "1:3");
    }

    void testArrowExpression() {
        const std::string init = "a=10 b=20 c=30\n";
        const std::string dump = "\nprint a print b print c";
        check(init + "b=a↑" + dump, "11\n11\n30\n");
        check(init + "print a↑" + dump, "11\n11\n20\n30\n");
        check(init + "print a↑b" + dump, "30\n30\n20\n30\n");
        check(init + "print a↑b↑" + dump, "11,21\n11\n21\n30\n");
        check(init + "print a↑b↑c" + dump, "11,50\n11\n50\n30\n");
        check(init + "print a↑*2 print -b↑", "22\n-21\n");
        check("while i↑<3{} print i", "3\n");
        check("a=1 a↑(a↑) print a", "3\n");
    }

    void testMultiValue() {
        const std::string init = "a=10 b=20 c=30\n";
        const std::string dump = "\nprint a print b print c";
        check(init + "a↑(b↑c)" + dump, "60\n50\n30\n");
        check(init + "a↑(b↑c↑)" + dump, "31,41\n21\n31\n");
        check(init + "a+(b↑c↑)" + dump, "10\n21\n31\n");
        check(init + "a=a+b↑c↑" + dump, "31,41\n21\n31\n");
        check("a↑(b↑c↑) print a", "1,1\n");
        check(init + "print a+(b↑c↑)" + dump, "31,41\n10\n21\n31\n");
        check(init + "x=(b↑c↑) x↑ print x x↑5 print x print x*2", "22,32\n27,37\n54,74\n");
        check(init + "x=(b↑c↑) print x+x print x==x print -x", "42,62\n1\n-21,-31\n");
        check(init + "x=(b↑c↑) print a↑x↑", "11,22,32\n");
        check(init + "x=(b↑c↑) json j{\"x\":x} print j", "{\"x\":[21,31]}\n");
        check("a=1 a+1 a-1 a+b<3 print a", "1\n");
        checkError("x=(a↑b↑) y=(a↑b↑c↑) print x+y", "个数不同");
        checkError("x=(a↑b↑) while x{}", "循环条件不能是多值");
        checkError("a↑(b)↑", "左侧必须是变量");
    }

    void testJson() {
        check("json a{\"a\":1} print a", "{\"a\":1}\n");
        check("a=\"hello\";json a{a:1}print a", "{\"hello\":1}\n");
        check("a=\"hello\" print a json a{\"old\":a} print a", "hello\n{\"old\":\"hello\"}\n");
        check("json a{\"s\":\"x\",\"n\":-1.5e2,\"t\":true,\"f\":false,\"z\":null,\"l\":[1,[],{}],\"o\":{\"k\":\"v\"}} print a",
              "{\"s\":\"x\",\"n\":-150.0,\"t\":true,\"f\":false,\"z\":null,\"l\":[1,[],{}],\"o\":{\"k\":\"v\"}}\n");
        check("json a{} print a json a[] print a json a[1,2] print a", "{}\n[]\n[1,2]\n");
        check("json a{[1,2]} print a json a{\"x\"} print a json a{{\"b\":1}} print a", "[1,2]\nx\n{\"b\":1}\n");
        check("json a{null} print a json a{-1} print a", "null\n-1\n");
        check("json a{\"x\":1,\"y\":2,\"x\":3} print a", "{\"x\":3,\"y\":2}\n");
        checkError("json a{print:1}", "保留字");
        check("json a{\n  \"a\": [\n    1\n  ]\n}\nprint a", "{\"a\":[1]}\n");
        check("n=2 json a{\"x\":n↑,\"y\":n+1} print a print n", "{\"x\":3,\"y\":4}\n3\n");
        check("json a{\"x\":1} b=a a=1 print b print a", "{\"x\":1}\n1\n");
        check("json a{\"x\":1,\"y\":2} json b{\"y\":2.0,\"x\":1} print a==b print a=={\"x\":1}", "1\n0\n");
        check(R"(json a{"s":"\"\\\/\b\n\u0001\u4e2d\ud83d\ude00"} print a)",
              "{\"s\":\"\\\"\\\\/\\u0008\\n\\u0001中😀\"}\n");
        check("while i<2{i↑json a{i:i}} print a", "{\"2\":2}\n");

        checkError("json a", "应为 '{' 或 '['");
        checkError("json a{x:}", "应为表达式");
        checkError("json a{x:1,}", "应为键名");
        checkError("json a{x:1", "应为 '}'");
        checkError("json a[1 2]", "应为 ']'");
        checkError("a=\"abc", "字符串没有结束");
        checkError("a=\"\\x\"", "无效的转义");
        checkError("a=\"\\ud800\"", "代理对");
        checkError("json a{x:1} a↑", "无法对对象和整数进行算术运算");
        checkError("a=\"x\" print a<1", "无法对字符串和整数比较大小");
        checkError("json a" + std::string(100000, '['), "嵌套过深");
        checkError("while 1{json a{x:a}}", "嵌套过深");
    }

    void testKeys() {
        const std::string variable = "a={hello:5},";
        const std::string quoted = "a={\"hello\":5},";

        // 不加引号的键：取变量的值作键名，未定义则为匿名键；a.hello 指键名
        check(variable + "print a print a.hello", "{\"\":5}\n\n");
        check(variable + "a.hello=\"world\" print a print a.hello print a.world", "{\"world\":5}\nworld\n5\n");
        check(variable + "a.hello=\"world\": print a", "{\"\":\"world\"}\n");
        check(variable + "a.hello=\"world\":,a.hello=\"kkkk\" print a", "{\"kkkk\":\"world\"}\n");
        check("hello=\"k\" a={hello:5} hello=\"z\" print a print a.hello print a.k", "{\"k\":5}\nk\n5\n");
        check("a={x:1,y:2} a.x=\"p\" a.y=\"q\" print a", "{\"p\":1,\"q\":2}\n");
        check("a={x:1,\"x\":2} a.x=\"k\" print a", "{\"k\":1,\"x\":2}\n");
        check("print {x:1,y:2}=={y:2,x:1} print {x:1,y:2}=={x:1,y:1}", "1\n0\n");

        // 加引号的键：a.hello 指值，a."hello" 指键名
        check(quoted + "print a.hello print a.\"hello\"", "5\nhello\n");
        check(quoted + "a.hello=\"world\" print a", "{\"hello\":\"world\"}\n");
        check(quoted + "a.\"hello\"=\"dog\" print a", "{\"dog\":5}\n");
        check(quoted + "a.\"hello\"=\"dog\": print a", "{\"hello\":\"dog\"}\n");
        checkError(quoted + "a.\"no\"=\"dog\"", "没有键");
        checkError("a={\"x\":1,\"y\":2} a.\"x\"=\"y\"", "已存在");
        checkError(variable + "a.hello={}", "键名不能是对象");

        // 取值与修改
        check("print a.x a.n↑ a.n↑5 print a", "0\n{\"n\":6}\n");
        check("a.x.y=1 a.x.z=[1,2] a.x.z.1=9 print a print a.x.z.1", "{\"x\":{\"y\":1,\"z\":[1,9]}}\n9\n");
        check("a={\"l\":[[1,2],[3,4]]} print a.l.1.0", "3\n");
        check("l=[3,4,5] while i<3{s↑l.i i↑} print s", "12\n");
        check("a={\"x\":1} b=a a.x=2 print a print b", "{\"x\":2}\n{\"x\":1}\n");
        check("a={\"x\":1} a.x=a print a", "{\"x\":{\"x\":1}}\n");
        check("a={\"x\":1,\"y\":2} print a.x↑a.y↑ print a", "2,3\n{\"x\":2,\"y\":3}\n");
        check("a={k:{\"x\":1}} print a.k.x", "1\n");
        checkError("a=[1] print a.1", "越界");
        checkError("a=[1] print a.99999999999999999999", "越界");
        checkError("a=1 print a.x", "无法从整数中取");
        checkError("while 1{a.x=a}", "嵌套过深");
    }

    void testBind() {
        const std::string init = "a={\"hello\":5} a.\"hello\" bind b ";
        check(init + "print b b=\"dog\" print a print b", "hello\n{\"dog\":5}\ndog\n");
        check(init + "a.\"hello\"=\"cat\" print b", "cat\n");
        check(init + "a.\"hello\" bind c c=\"x\" print b print a", "x\n{\"x\":5}\n");
        // 增删其他键不影响绑定；副本不受绑定影响
        check(init + "c=a a.p=1 a.q=2 a.r=3 b=\"z\" print a print c",
              "{\"z\":5,\"p\":1,\"q\":2,\"r\":3}\n{\"hello\":5}\n");
        // a 整体换掉后 b 恢复为普通变量
        check(init + "a=1 print b b=2 print a print b", "hello\n1\n2\n");
        check(init + "a.\"hello\" bind a print a", "hello\n");
        check("a={hello:5} a.hello bind b b=\"k\" print a", "{\"k\":5}\n");
        check("a={\"x\":{\"y\":1}} a.x.\"y\" bind b b=\"z\" print a", "{\"x\":{\"z\":1}}\n");
        check(init + "print {b:1}", "{\"hello\":1}\n");
        checkError(init + "a.p=1 b=\"p\"", "已存在");
        checkError(init + "b={}", "键名不能是对象");
        checkError(init + "b.x=1", "无法修改字符串");

        // a.hello 匹配到普通键时绑定的是值
        const std::string value = "a={\"hello\":5} a.hello bind b ";
        check(value + "print b b↑ print a a.hello=9 print b", "5\n{\"hello\":6}\n9\n");
        check(value + "b={\"x\":1} b.x=2 b.y=3 print a", "{\"hello\":{\"x\":2,\"y\":3}}\n");
        check(value + "a.\"hello\"=\"dog\" b=7 print a", "{\"dog\":7}\n");
        check(value + "a.\"hello\" bind k k=\"z\" b=1 print a", "{\"z\":1}\n");
        check(value + "a=1 print b b=2 print a print b", "5\n1\n2\n");
        check(value + "c=a b=1 print c", "{\"hello\":5}\n");
        check(value + "a.hello bind a a↑ print a print b", "6\n5\n");
        check("a={\"x\":{\"y\":1}} a.x bind b b.y bind c c=2 print a a=0 c=3 print b",
              "{\"x\":{\"y\":2}}\n{\"y\":3}\n");
        checkError("a={\"x\":0} a.x bind b while 1{b=a}", "嵌套过深");
        checkError("a={\"x\":0} a.x bind b while 1{b={\"x\":0} b.x bind b}", "嵌套过深");
        checkError("a={} a.hello bind b", "已有的键");
        checkError("a=[1] a.0 bind b", "已有的键");
        checkError("a bind b", "已有的键");
    }

    // 执行语言文档中的每个 rp 代码块，与 "// =>" 标注的输出比较
    void testDocument(const std::string& filename) {
        std::ifstream file(filename);
        std::string line, source, expected;
        bool inside = false;
        int blocks = 0;
        while (std::getline(file, line)) {
            if (line == "```rp") {
                inside = true;
                source.clear();
                expected.clear();
            } else if (inside && line == "```") {
                inside = false;
                ++blocks;
                check(source, expected);
            } else if (inside) {
                source += line + "\n";
                size_t mark = line.find("// => ");
                if (mark != std::string::npos) expected += line.substr(mark + 6) + "\n";
            }
        }
        if (blocks == 0) {
            ++failures;
            std::cerr << "失败: 没有从 " << filename << " 读到示例\n";
        }
    }

    void testSyntaxErrors() {
        for (const char* source : {"a", "print", "a=", "↑a", "while a<1{a↑", "}", "print (a", "a b", "print=1", "a.", "a.x", "a.x bind", "a=1:",
                                   "json=1", "a @ b", "a=1；", "/* x", "print 0x10"}) {
            checkError(source, "");
        }
        checkError("a↑b↑ )", "1:6 ");
        checkError("a=1\n变量 )", "2:4 ");
        checkError("a=\"\xff\"", "UTF-8");
    }

}  // namespace

int main(int argc, char* argv[]) {
    testBasics();
    testExpressions();
    testArrowStatement();
    testArrowExpression();
    testMultiValue();
    testJson();
    testKeys();
    testBind();
    testSyntaxErrors();
    if (argc > 1) testDocument(argv[1]);
    std::cout << total - failures << "/" << total << " 通过\n";
    return failures == 0 ? 0 : 1;
}
