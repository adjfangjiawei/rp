// 端到端测试：执行源码并比较输出。用法：RpTests 文档 [RpCompare 或 -] [rprun]。给出 RpCompare 时，再与用 rp 写的版本
// 比较所有用例的 IR，见 对比.rp；给出 rprun 时，再把所有用例编译为机器码执行，与解释执行的结果比较
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "Backend.h"
#include "CodeGenerator.h"
#include "Interpreter.h"
#include "Lexer.h"
#include "Library.h"
#include "Parser.h"
#include "Process.h"

namespace {

    int total = 0;
    int failures = 0;
    std::set<std::string> sources;  // 执行过的所有源码

    std::string run(const std::string& source) {
        sources.insert(source);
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
        checkError("print true*2", "布尔值不能参与算术运算");
        checkError("print (1<2)*(3<4)", "布尔值不能参与算术运算");
        checkError("print true==1", "不能比较布尔值和整数");
        check("while b<1{b↑a↑} print a", "0\n");
        check("x=0 while i<3{i↑ x=i*i}print x print i", "9\n3\n");
        check("n=0 while i<3{ j=0 while j<4{j↑n↑} i↑ } print n", "12\n");
        check("while false{a↑} print a", "0\n");
        check("while(b<3){b↑}print b", "3\n");
        check("变量=3 变量↑ print 变量", "4\n");
        check("a↑ // 自增↑\n/* 注释 */ print a", "1\n");
        check("", "");
    }

    void testExpressions() {
        check("print 1+2*3 print (1+2)*3 print 10-3-2", "7\n9\n5\n");
        check("print -7//2 print 7%3", "-3\n1\n");
        check("print 1+1==2 print 3!=3 print 2>=3", "true\nfalse\nfalse\n");
        checkError("print 1==1.0", "整数与浮点数不能直接比较");
        check("print 1.5+1 print 3.0 print 1e3 print 7.0/2", "2.5\n3.0\n1000.0\n3.5\n");
        check("print 9223372036854775807 print -9223372036854775808", "9223372036854775807\n-9223372036854775808\n");
        checkError("print 1/a", "1:8 除数为0");
        checkError("print 1.0/0", "除数为0");
        checkError("a=1 while true{a=a*2}", "整数溢出");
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
        checkError("a↑5↑", "必须是变量");
        check("a=3 a↑↑ print a", "3\n");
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

    void testDivision() {
        check("a=7 b=2 print a/b print a/↑b print a//b print 6/2", "3.5\n3\n3\n3.0\n");
        check("a=-7 print a//2 print 7.5//2 print (a+1)//(2) print a//-2 print 8//2//2", "-3\n3.0\n-3\n3\n2\n");
        // 前后留有空白，或后面不是操作数时是注释
        check("a=7 print a // 2\nprint a //2\nprint a// 2\nprint a//\nprint \"s\"//2\nb↑//2\nprint b//", "7\n7\n7\n7\ns\n1\n");
        check("a=[9] print a[0]//2 print a.0//2", "4\n4\n");
        checkError("print 1//0", "除数为0");
        checkError("print 1/↑0", "除数为0");
        checkError("print -9223372036854775808//-1", "整数溢出");
        check("print 2*↑10 print 2**10 print 2**3**2 print -2**2 print 2**-1 print 2*3**2 print 1.5**2", "1024\n1024\n512\n-4\n0.5\n18\n2.25\n");
        check("a=2 print a*↑(1→←2) print -a*↑2 print a*↑b↑ print b print a", "2,4\n-4\n2\n1\n2\n");
        checkError("print 1+↑2", "");
    }

    void testReset() {
        const std::string all = "a=5 b=1.5 c=\"x\" d=true e=[1] f={\"x\":1} g=null h=e i=x↑y↑ ";
        check(all + "a=;b=,c= print c d=\ne=;f=;g=;h=;i=;j= print [a,b,c,d,e,f,g,h,j] print i",
              "\n[0,0.0,\"\",false,[],{},null,[],none]\n0,0\n");
        check("a=none while i<1{i↑ a=}print a", "none\n");
        check("a=;b↑a print b b=5 b↑a print b a↑ print a", "0\n5\n1\n");
        check("a=\"x\" a=;b↑a print b b=\"y\" b↑a print b print \"p\"+\"q\"", "0\ny\npq\n");
        check("a= print a==none print 3-a print a-3 print a+a", "true\n3\n-3\nnone\n");
        check("a=;a.x=1 print a b= print b[2] b[1]=1 print b", "{\"x\":1}\n0\n[0,1]\n");
        check("a={\"x\":5} a.x=;a.y=;print a a.\"x\"=;print a", "{\"x\":0,\"y\":none}\n{\"\":0,\"y\":none}\n");
        check("a={x:5} a.x=\"k\" a.x=:,print a a.x=;print a", "{\"k\":0}\n{\"\":0}\n");
        check("a={\"x\":[1]} a.x bind b b= print a", "{\"x\":[]}\n");
        checkError("a=[1] a=;b↑a", "无法对整数和数组");
        checkError("a={} b= print a+b", "无法对对象和none");
        checkError("none=1", "");
    }

    void testDownArrow() {
        const std::string init = "a=10 b=3 c=4 ";
        check(init + "a↓ print a a↓b print a a↓5 print a print b↓c↓", "9\n6\n1\n2,3\n");
        check(init + "a↓↑b print a a↓↑↓b print a a↓↑↑b print a", "10\n7\n12\n");
        check(init + "a↓↑b↑c print a print b print c", "10\n7\n4\n");
        check(init + "a↓↑a print a", "0\n");
        check(init + "a↓↑↓(b↑c) print a print b", "3\n7\n");
        check(init + "print a↓(b↓c) print b a↑↓ print a a↓ c=1 print a print c", "11\n-1\n11\n10\n1\n");
        check("a=[5,6] a[i↑]↓↑↑2 print a print i", "[5,8]\n1\n");
        checkError("a↓↑5↓", "必须是变量");
        check("a=9 b=2 a↓↓ print a a↓↓b print a a↑↓↓b print a", "9\n4.5\n3.25\n");
        checkError("a↓c=1", "只能有 '↑'");
    }

    void testPowers() {
        const std::string init = "a=3 b=4 ";
        // 1 加、2 乘、3 乘方、4 以上逐层迭代；没有右侧时就是 a
        check(init + "print a↑↑ print a↑↑↑ print a", "3\n3\n3\n");
        check(init + "print a↑↑2 a=3 print a↑↑3 a=3 print a↑↑a a=3 print a↑↑b print a", "6\n9\n9\n12\n12\n");
        check(init + "print a↑↑↑2 a=3 print a↑↑↑a a=3 print a↑↑↑0 a=2 print a↑↑↑(-1)", "9\n27\n1\n0.5\n");
        check("a=2 print a↑↑↑↑3 a=2 print a↑↑↑↑4 a=2 print a↑↑↑↑↑3 a=2 print a↑↑↑↑↑2", "16\n65536\n65536\n4\n");
        check("a=1 print a↑↑↑↑9000000000000000000 a=0 print a↑↑↑↑9000000000000000001 a=5 print a↑↑↑↑0", "1\n0\n1\n");
        check("a=1.5 print a↑↑2 print a↑↑↑2 b=2 c=-1 print b↑↑↑c", "3.0\n9.0\n0.5\n");
        check(init + "print a↑↑b↑2 print a print b", "3,6\n3\n6\n");
        check(init + "a↑↑(a↑b↑) print a", "12,15\n");
        check("a=[1] b=a↑↑ b[0]=2 print a", "[1]\n");
        checkError("a=10 a↑↑↑19", "整数溢出");
        checkError("a=10 a↑↑↑↑3", "整数溢出");
        checkError("a=-2 a↑↑↑↑3", "非负整数");
        check("a=[1] c=(a↑↑b↑) c[0][0]=2 print c print a", "[2],1\n[1]\n");

        // 字符串
        check("b=\"hello \" b↑\"world\" print b print b↑\"!\"", "hello world\nhello world!\n");
        check("print \"a\"↑ print \"\"↑+\"|\" print \"a\"↑\"b\" a=\"ab\" a↑ print a a=;a↑ print a==\" \"", "aa\n |\nab\nabab\ntrue\n");
        check("a=\"x\" b=1 print a↑b↑ print @\"a\",1@↑ print \"a\"↑↓\"\"", "\"xx\",2\n\"aa\",2\na\n");
        check("a=\"x\";→a↑;print a==\" \" a=\"x\" a↑→b print b", "true\nxx\n");
        for (const char* source : {"print \"a\"↑↑", "print \"a\"↑↑2", "a=\"a\" a↑↑", "print @1,\"a\"@↑↑2"}) checkError(source, "不支持连续的");
        checkError("a=\"x\" while true{a↑}", "过长");
        checkError("b=\"x\" b↑↑\"world\"", "不支持连续的");
        checkError("b=\"x\" b↑↑↑2", "不支持连续的");

        // 右侧的 ↑ 优先于点号
        check("a=1 l=[3,4] a↑(l.1) print a a↑(l[0]) print a", "5\n8\n");
        check("a=1 b=2 print a↑b↑[1] print a↑b↑.0 print a", "3\n3\n3\n");
        checkError("a=1 l=[3,4] a↑l.1", "无法对整数和数组");
        checkError("a=1 b=2 print a↑b.x", "请写成 a↑(b.x)");
        check("a={\"x\":1} c=1 c↑a.x↑ print c print a", "2\n{\"x\":2}\n");
    }

    void testVariable() {
        const std::string init = "a=2 a↑a=5 ";
        check(init + "print variable(a↑a) print variable(a↑↑2) print variable(a) print variable(b↑b)", "5\n5\n2\n0\n");
        check(init + "print variable(a↑a)+1 b=variable(a↑a)*2 print b print a", "6\n10\n2\n");
        check(init + "a↑variable(a↑a) print a variable(a↑a)↑ print variable(a↑a)↑a", "7\n13\n");
        check("a↑b.x=1 a↑b.l=[1,2] print variable(a↑b.x) print variable(a↑b).l[1] print variable(a↑b)", "1\n2\n{\"x\":1,\"l\":[1,2]}\n");
        check("a↑↑b=7 c bind variable(a↑↑b) c↑ print variable(a↑↑b) print [bind variable(a↑↑b)]", "8\n[8]\n");
        check(init + "variable(a↑a)→b print b", "5\n");
        check("variable=3 print variable print variable+1", "3\n4\n");
        checkError("variable(a↑a)=1", "只能用在右侧");
        checkError("variable(a↑a) bind b", "只能用在右侧");
        checkError("print variable(1)", "应为变量名");
        checkError("print variable(a", "应为 ')'");
        checkError("print variable(", "应为变量名");
        checkError("variable(a)", "");
    }

    void testFlow() {
        const std::string init = "a=1 b=2 c=3 ";
        const std::string dump = " print @a,b,c@";
        check(init + "a→" + dump, "1,2,3\n");
        check(init + "a→b" + dump, "1,1,3\n");
        check(init + "a→b→c" + dump, "1,1,1\n");
        check(init + ";→a" + dump, "0,2,3\n");
        check(init + ";→a→b" + dump, "0,0,3\n");
        check("a=\"x\";→a;print a==\"\";→z;print z", "true\nnone\n");
        check(init + "a←→b" + dump, "2,1,3\n");
        check(init + "a←→b←→c" + dump, "2,3,1\n");
        check(init + "a→←b" + dump, "1,2,3\n");
        // 优先级最低；结果是右侧的变量
        check(init + "a+b→c" + dump + " x=a→b print x print a→ print (→a)", "1,2,3\n1\n1\n0\n");
        check(init + "5→a \"s\"→b [1]→c" + dump, "5,\"s\",[1]\n");
        check(init + "a↑b→c" + dump + " (a↑)→b" + dump + " a↑ →c" + dump, "3,2,3\n4,4,3\n5,4,5\n");
        // 不跨行；有空格的赋值是下一条语句
        check(init + "a→ b=9" + dump, "1,9,3\n");
        check("b=1\n→b\nprint b\na=5 a→\nb→a\nprint a", "0\n0\n");
        check("b=0 while a<2{a↑;a→b} print b", "2\n");

        // 元素、绑定与复制
        check("a=[1,2,3] a[0]←→a[2] print a a[0]→a[1]→b print a print b", "[3,2,1]\n[3,3,1]\n3\n");
        check("a=[1] a→b b[0]=2 print a print b", "[1]\n[2]\n");
        check("a={\"x\":1} a→a.y print a", "{\"x\":1,\"y\":{\"x\":1}}\n");
        check("a={\"x\":1} b=5 a.x bind c c←→b print a print b", "{\"x\":5}\n1\n");
        check("a={\"x\":1} a←→a.x print a", "1\n");
        check("a={\"n\":1} a.s bind [a] a←→b print a print b", "0\n{\"n\":1,\"s\":[0]}\n");
        check("a={\"x\":1,\"y\":2} \"z\"→a.\"x\" print a", "{\"z\":1,\"y\":2}\n");
        check("i=0 a=[1,2] a[i↑]→b print b print i a[i]←→a[i-1] print a", "2\n1\n[2,1]\n");
        check("a←→a print a a←→b print b", "0\n0\n");

        // a←b 与 a→b 对称；交换的结果是元组
        check(init + "a←b print @a,b@ a←b+5 print a a←b←c" + dump, "2,2\n7\n2,3,3\n");
        check("a=[1] a←a[0] print a b←[2] c←b c[0]=3 print b", "1\n[2]\n");
        check(init + "print a←→b print a==2 x=a←→b print x a←→b→c print c print (a←→b)*2", "2,1\ntrue\n1,2\n2,1\n2,4\n");
        check("a=1 b=2 c=3 print a←→b←→c", "2,3,1\n");

        for (const char* source : {"→→a", "←←a", "→↑a", "←→a"}) checkError(source, "变量前面只能有一个");
        checkError("↑a", "不能写在变量前面");
        checkError("print ↓a", "不能写在变量前面");
        checkError("a↑←→", "缺少右侧");
        checkError("a→←↑", "缺少右侧");
        // a← 清空，←a 没有效果
        check(init + "a←;print a a=\"x\" a←\nprint a==\"\" b← c=9" + dump + " print b←", "0\ntrue\n\"\",0,9\n0\n");
        check("z←;print z a=5 a↑← print a a←↑ print a", "none\n0\n1\n");
        check(init + ";←a" + dump + " print ←a x=←a→b print x", "1,2,3\n1\n1\n");
        // b 已有自己的箭头，所以 a→ 单独成项
        check(init + "a→b↑" + dump, "1,3,3\n");
        check(init + "a→b↑c" + dump, "1,5,3\n");
        check(init + "a→b→c↑" + dump, "1,2,4\n");
        check(init + "a←b↑" + dump, "0,3,3\n");
        check(init + "print a→b↑", "1,3\n");
        checkError("5←a", "左侧必须是变量");
        for (const char* source : {"a→b=1", "a→b bind c", "a↓b=1", "a↓=1", "a↑→b.x=1", "a←2=1"}) checkError(source, "只能有 '↑'");
        checkError("a→5", "右侧必须是变量");
        checkError("5←→a", "必须是变量");
        checkError("a←→5", "右侧必须是变量");
        checkError("5", "应为语句");
        checkError("(a)", "应为语句");
    }

    void testCombinedArrows() {
        const std::string init = "a=2 b=5 ";
        const std::string dump = " print @a,b@";
        // 依次执行：右侧只作用于末尾一段，中间的 ↑ ↓ 加减1
        check(init + "a→↑↓←↑b" + dump, "4,2\n");
        check(init + "print a→↑b" + dump, "4\n4,2\n");
        check(init + "a↑→b" + dump, "3,3\n");
        check(init + "a↑↑↑→↓b" + dump, "0,2\n");
        check(init + "a←↑b" + dump, "10,5\n");
        check(init + "a↓←b" + dump, "5,5\n");
        check(init + "a→↓↑b" + dump, "2,2\n");
        check(init + "a↑→↑↑b" + dump, "9,3\n");
        // 从左到右能合并的都合并，括号断开
        check(init + "print a←→↑b" + dump, "7\n7,2\n");
        check(init + "print a↑←→b" + dump, "5,3\n5,3\n");
        check(init + "a←→←b" + dump, "2,2\n");
        check(init + "print a→←↑b" + dump, "7,10\n7,10\n");
        check(init + "a→←→b" + dump, "2,2,5\n");
        check(init + "print a↑→←b" + dump, "3,5\n3,5\n");
        check(init + "a←(→↑)b" + dump, "10,5\n");
        check(init + "a→(←↑)b" + dump, "4,2\n");
        check(init + "a↑(↑)b" + dump, "12,5\n");
        check(init + "a←→→b" + dump, "5,5\n");
        check(init + "a(←→)b" + dump + " a→(→)b" + dump, "5,2\n5,5\n");
        check(init + "a((←)(→)↑)↓b" + dump, "5,5\n");
        check(init + "a↑(→b) print a a↑(b) print a", "2\n2\n");
        checkError("a←(→↑", "");
        checkError("a↑()b", "");
        check(init + "a→↑ print a a↑→;print a" + dump, "3\n4\n4,5\n");
        check(init + "a↑→b↑" + dump, "3,6\n");
        check(init + "a←↑(b) print a a→b" + dump, "10\n10,10\n");
        check("a=[1,2] i=0 a[0]↑→a[1] print a", "[2,2]\n");
        checkError("a=2 a→↑5", "右侧必须是变量");
        checkError("a→→→→b", "没有意义");
        checkError("a←←←←", "没有意义");

        // 移位
        check("print 20←← print 20→→ print 25→→ print 20←←2 print 1234→→2 print 7→→9", "200\n2\n2\n2000\n12\n0\n");
        check("print 1.5←← print 15.0→→2 print -25→→ print 0←←99", "15.0\n0.15\n-2\n0\n");
        check("a=20 a←← print a a→→2 print a n=3 print a←←n", "200\n2\n2000\n");
        check("a=\"hello\"←←1 print a+\"|\" print (\"hello\"→→2)+\"|\" print (\"ab\"←←9)+\"|\"", "ello |\n  hel|\n  |\n");
        check("print (\"你好吗\"←←)+\"|\" print (\"你好吗\"→→)+\"|\"", "好吗 |\n 你好|\n");
        check("a=2 b=3 a↑→→b print a a=2 a←←↑b print a print (1→←2)←←", "0\n23\n10,20\n");
        checkError("print \"hello\"←←\"h\"", "位数必须是非负整数");
        check("print [1,2]→→ print [1,2]←← print [1,2,3]←←2 print [1]→→5", "[1]\n[2]\n[3]\n[]\n");
        check("a=[1,2,3] a[-1]=0 a[1] bind b a←← b=9 print a print a[-1] a→→ print a", "[1,9,3]\n1\n[1,9]\n");
        check("a=[1,2] b=a←← a[0]=7 print b a←←5 a[0]=1 print a", "[2]\n[1]\n");
        checkError("a={} a←←", "无法移动对象");
        checkError("a=1 a←←99", "整数溢出");

        // 左侧可以是值，结果不影响任何变量
        check("print 2↑↑↑4 print 5↑ print 2↑3 print (1+2)↑↑2 print -2↑↑↑2 a=\"x\"↑\"y\" print a", "16\n6\n5\n6\n-4\nxy\n");
        check("b=1 print 2↑b↑ print b print 5↑→b print b print 2↑(3↑(4↑))", "3,2\n2\n6\n6\n10\n");
        checkError("2↑3", "应为语句");
        checkError("print 6/↓2", "");
        checkError("print 6/→2", "");
        checkError("a.", "");
        checkError("a↑b.", "");
    }

    void testTuple() {
        check("c=1→←3 print c print c==@1,3@ d=@1,3@ print d+1 print c*d", "1,3\ntrue\n2,4\n1,9\n");
        check("c=1→←2→←3 print c print @c,(4→←5)@", "1,2,3\n1,2,3,4,5\n");
        check("c=1→←3 print c[0] print c[1] print c[9] c[0]=7 print c c.1↑ print c", "1\n3\n0\n7,3\n7,4\n");
        check("c=1→←3 d=c c→e d[0]=8 e[1]=9 print c print d print e", "1,3\n8,3\n1,9\n");
        check("a=[1] c=a→←{\"x\":a} a[0]=2 c[1].x[0]=5 print c print a", "[1],{\"x\":[5]}\n[2]\n");
        check("c=1→←2 a=[c] c→a[1] c[0]=9 print a print c c←→a print a", "[[1,2],[1,2]]\n9,2\n9,2\n");
        check("c=1→←2 d=c c↑d e=c↑d e[0]=0 print c print e", "3,6\n0,6\n");
        check("c=1→←2 c[0] bind x x=5 print c a.k bind c print a", "5,2\n{\"k\":[5,2]}\n");
        // 指针与堆
        check("*p=10 print *p", "10\n");
        check("*p=10 p=20 print *p", "20\n");
        check("p=10 *p=5 print p print *p print **p", "5\n5\n5\n");  // * 个数不影响含义
        check("p=new 10 print *p p=30 print *p", "10\n30\n");
        check("*p=[1,2] print *p", "[1,2]\n");
        check("*p={{,},{1}} print *p", "{{,},{1}}\n");
        check("unsafe **p print p print *p print **p", "none\nnone\nnone\n");
        check("**p=7 print *p print **p print p", "7\n7\n7\n");
        check("*p=new 10 print **p print p", "10\n10\n");
        check("num=getaddress(10) *p=num print *p==num r=address(p) print r", "true\n10\n");  // 地址存进堆单元，读 p 与 *p 都是那个地址；address(p) 取它存的地址绑到所指单元
        checkError("x=5 p=address(x) *p=9 print x", "非法地址 '5'");  // address(5) 是原始地址 5，不能写入
        check("**p=10 print getaddress(*p)==getaddress(*p) print getaddress(p)==getaddress(*p)", "true\ntrue\n");
        check("q=5 p=getaddress(q) p=99 print q print p==99", "5\ntrue\n");  // 地址只是普通值，改它不动 q
        check("q=5 p=getaddress(q) r=address(p) print r r=7 print q", "5\n7\n");  // address() 把地址绑到 r 上
        check("*q=5 p=address(q) print p p=8 print q", "5\n8\n");  // address(堆变量) 绑到它存的地址
        check("a=[10,20,30] x=address(a[0]) print x x↑ print a", "10\n[11,20,30]\n");  // 绑到元素位置
        check("a=[10,20,30] x=address(getaddress(a[0])↑) print x x↑ print a", "20\n[10,21,30]\n");
        check("*p=10 delete p print p print *p", "none\nnone\n");
        check("delete q print 1", "1\n");
        check("*p=1 delete p p=2 print *p", "2\n");
        check("p=new [1,2,3] print *p", "[1,2,3]\n");
        check("*p=array(10) print *p", "[0,0,0,0,0,0,0,0,0,0]\n");
        check("*p=10 print p+1 print p==10", "11\ntrue\n");
        check("*p=10 r=getaddress(p) *r=3 print *p print *r", "10\n3\n");  // getaddress(p) 是 p 单元的地址；*r 先把 r 声明为堆变量，3 写进 r 自己的堆单元，p 不动
        check("*p=10 r=p *r=3 print *p print r", "10\n3\n");              // 直接赋值读的是终点值，拷的是值
        check("*q=10 **p=getaddress(q) *w=getaddress(p) print w==getaddress(p) print *w==getaddress(p) print p==getaddress(q) print q", "true\ntrue\ntrue\n10\n");  // 双重指针：w 存 p 的地址，读 w 与 *w 都是 p 的地址（* 只是声明装饰）
        check("*q=10 **p=getaddress(q) *w=getaddress(p) p=new 20 print w==getaddress(p) print q", "true\n10\n");  // p 重新绑定后，w 里存的仍是 p 单元的地址
        check("*p={\"x\":5} print p print p.x print *p.x", "{\"x\":5}\n5\n5\n");
        check("p=new bytes(3) print len(*p)", "3\n");
        check("unsafe **p p=5 print **p print *p", "5\n5\n");
        check("*p=10 if p{print 1}", "1\n");
        check("unsafe *p if p{print 1} else{print 2}", "2\n");
        check("p=new 1 q=new 2 print p+q print p==1", "3\ntrue\n");  // 读堆变量得到终点值
        checkError("p=new 1 print getaddress(p)+getaddress(p)", "指针不能进行算术运算");
        // unique：独占指针变量，声明与赋值
        check("unique *p=10 print *p print p", "10\n10\n");
        check("unique *ptr=\"hello\" print *ptr print ptr", "hello\nhello\n");
        check("unique *p; *p=7 print *p", "7\n");
        check("unique *p=10 *p=20 print *p", "20\n");
        // h=p 是移动：所有权转给 h，p 变为 none
        check("unique *p=10 h=p print *h print p", "10\nnone\n");
        check("unique *p=10 h=p *h=30 print *h print p", "30\nnone\n");
        check("unique *p=10 unique *h h=p print *h print p", "10\nnone\n");
        check("unique *p=10 h=p p=20 print *p print *h", "20\n10\n");  // p 移动后可重新赋值，得到新堆单元
        check("unique *p=10 p=p print *p", "10\n");                    // 自己移动给自己无事发生
        check("*p=10 h=p *h=30 print *p print *h", "10\n30\n");       // 非 unique 仍是拷值
        checkError("unique unsafe *p=10", "unique 不能与 unsafe 同时声明");
        checkError("unsafe unique *p=10", "unique 不能与 unsafe 同时声明");
        checkError("unique *p=10 unsafe *p=20", "unique 不能与 unsafe 同时声明");
        checkError("unique weak *p=10", "unique 不能与 weak 同时声明");
        // weak：弱引用，不延长所指单元的寿命
        check("weak *p=10 print *p", "10\n");  // 自己分配时是强链接，能读回
        check("*q=10 weak *p=q print *p print p", "10\n10\n");
        check("*q=10 weak **p=q print **p", "10\n");  // 写几个 * 都一样
        check("*q=10 weak *p=q *q=20 print *p", "20\n");  // 观察同一个单元
        check("*q=10 weak *p=q q=20 print *p", "20\n");
        check("*q=10 weak *p=q delete q print *p print p", "none\nnone\n");  // 过期后读到 none
        check("*q=10 weak *p=q delete q; *p=5 print *p", "5\n");              // 过期后写入重新分配
        checkError("x=*f()", "只能放在变量前面");
        check("c=\"x\"→←1.5 c=;print c", "\"\",0.0\n");
        checkError("c=1→←2 c[2]=1", "项数固定");
        checkError("c=1→←2 a={c:1}", "键名不能是元组");
        checkError("c=@1@", "至少要有两项");
        checkError("c=@1,2", "应为 '@'");
        checkError("c=(1→←2)+@1,2,3@", "个数不同");
    }

    void testNames() {
        check("a↑5=5 print aaaaaa print a", "5\n0\n");
        check("a↑=1 ab↑1=3 a↑0=4 print aa print abab print a", "1\n3\n4\n");
        check("a↑↑=1 b↑↑1=2 c↑↑↑=3 print a print b print c", "1\n2\n3\n");
        // 左侧是形式名字，右侧总是运算；用 bind 取出形式变量
        const std::string init = "a=2 a↑a=5 ";
        check(init + "print a print a↑a print a", "2\n4\n4\n");
        check(init + "a↑a bind c print c c=6 a↑a bind d print d print a", "5\n6\n2\n");
        check(init + "a↑↑2 bind c print c", "5\n");
        check("a↑↑3=7 a↑a↑a bind c print c", "7\n");
        check("a↑↑↑3=7 a↑↑a↑↑a bind c print c", "7\n");
        check("a↑↑b=7 a↑↑b bind c a↑↑↑a=8 a↑↑↑a bind d a↑b bind e print [a,b,c,d,e]", "[0,0,7,8,0]\n");
        check("a↑b↑2=7 a↑bbb bind c print c", "7\n");
        check("a↑b=;a↑b bind c print c", "none\n");
        check("a=2 b=3 a↑b=a↑b a↑b bind c print c print a", "5\n5\n");
        // 点号作用于整个名字
        check("a↑b.x=1 a↑b.y.z=2 a↑b bind c print c a↑b.x bind d d=9 print c", "{\"x\":1,\"y\":{\"z\":2}}\n{\"x\":9,\"y\":{\"z\":2}}\n");
        check("a↑b[1]=2 json a↑c{\"k\":1} a↑b bind d a↑c bind e print d print e", "[0,2]\n{\"k\":1}\n");
        // 有空格时是两条语句
        check("b↑ a=7 print a print b c↑ a↑b=3 a↑b bind d print c print d", "7\n1\n1\n3\n");
        check("b↑ a.x=7 print a print b", "{\"x\":7}\n1\n");
        checkError("a↑99999999999999999999999=1", "名字不能过长");
        checkError("a↑9999999=1", "名字不能过长");
        checkError("a↑↑9999999=1", "名字不能过长");
        checkError("a↑1.5=1", "必须是整数");
        checkError("a↑↑0=1", "至少要叠1层");
        checkError("a↑\"x\"=1", "");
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
        check(init + "x=(b↑c↑) print x+x print x==x print -x", "42,62\ntrue\n-21,-31\n");
        check(init + "x=(b↑c↑) print a↑x↑", "11,22,32\n");
        check(init + "x=(b↑c↑) json j{\"x\":x} print j", "{\"x\":[21,31]}\n");
        check("a=1 a+1 a-1 a+b<3 print a", "1\n");
        checkError("x=(a↑b↑) y=(a↑b↑c↑) print x+y", "个数不同");
        checkError("x=(a↑b↑) while x{}", "条件不能是元组");
        checkError("a↑(b)↑", "必须是变量");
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
        check("json a{\"x\":1,\"y\":2} json b{\"y\":2.0,\"x\":1} print a==b print a=={\"x\":1}", "true\nfalse\n");
        check(R"(json a{"s":"\"\\\/\b\n\u0001\u4e2d\ud83d\ude00"} print a)",
              "{\"s\":\"\\\"\\\\/\\u0008\\n\\u0001中😀\"}\n");
        check("while i<2{i↑json a{i:i}} print a", "{\"2\":2}\n");

        checkError("json a", "应为 '='、'{' 或 '['");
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
        checkError("a=0 while true{json a{x:a}}", "嵌套过深");
    }

    void testKeys() {
        const std::string variable = "a={hello:5},";
        const std::string quoted = "a={\"hello\":5},";

        // 不加引号的键：取变量的值作键名，未定义则为匿名键；a.hello 指键名
        check(variable + "print a print a.hello", "{\"\":5}\n\n");
        check(variable + "a.hello=\"world\" print a print a.hello print a.world", "{\"world\":5}\nworld\n5\n");
        check(variable + "a.hello=\"world\": print a", "{\"\":\"world\"}\n");
        check(variable + "a.hello=\"world\":,a.hello=\"kkkk\" print a", "{\"kkkk\":\"world\"}\n");
        check("hello=\"k\" a={hello:5} hello=\"z\" print a print a.hello print a.k", "{\"k\":5}\n5\n5\n");
        check("a={x:1,y:2} a.x=\"p\" a.y=\"q\" print a", "{\"p\":1,\"q\":2}\n");
        check("a={x:1,\"x\":2} a.x=\"k\" print a", "{\"k\":1,\"x\":2}\n");
        check("print {x:1,y:2}=={y:2,x:1} print {x:1,y:2}=={x:1,y:1}", "true\nfalse\n");

        // 第一次出现的变量由键声明并绑定；早已存在的没有绑定，a.hello 指值，写 bind 才指键名
        check(variable + "a.hello=\"world\" print hello hello=\"x\" print a", "world\n{\"x\":5}\n");
        check("hello=\"k\" a={hello:5} a.hello=\"world\" print a print hello", "{\"k\":\"world\"}\nk\n");
        check("hello=\"k\" a={bind hello:5} a.hello=\"world\" print a print hello", "{\"world\":5}\nworld\n");
        check("hello=\"k\" a={hello:5} a.hello bind b b=6 print a", "{\"k\":6}\n");
        check("a={x:1} b={x:2} a.x=\"p\" b.x=\"q\" print a print b", "{\"p\":1}\n{\"\":\"q\"}\n");
        check("a={a:1} print a a.a=\"k\" print a", "{\"\":1}\n{\"k\":1}\n");
        check("a={x:1} c=a c.x=\"q\" print a print c", "{\"\":1}\n{\"q\":1}\n");

        // 加引号的键：a.hello 指值，a."hello" 指键名
        check(quoted + "print a.hello print a.\"hello\"", "5\nhello\n");
        check(quoted + "a.hello=\"world\" print a", "{\"hello\":\"world\"}\n");
        check(quoted + "a.\"hello\"=\"dog\" print a", "{\"dog\":5}\n");
        check(quoted + "a.\"hello\"=\"dog\": print a", "{\"hello\":\"dog\"}\n");
        // 不存在的键取缺省值，改名则新建
        check(quoted + "print a.\"no\" print a print z.\"no\"", "\n{\"hello\":5}\n\n");
        check(quoted + "a.\"no\"=\"dog\" print a z.\"no\"=\"q\" print z", "{\"hello\":5,\"dog\":0}\n{\"q\":0}\n");
        check("a={} a.\"x\" bind b print b b=\"y\" print a", "x\n{\"y\":0}\n");
        checkError("a={\"x\":1,\"y\":2} a.\"x\"=\"y\"", "已存在");
        checkError(variable + "a.hello={}", "键名不能是对象");

        // 取值与修改
        check("print a.x a.n↑ a.n↑5 print a", "0\n{\"n\":6}\n");
        check("a.x.y=1 a.x.z=[1,2] a.x.z.1=9 print a print a.x.z.1", "{\"x\":{\"y\":1,\"z\":[1,9]}}\n9\n");
        check("a={\"l\":[[1,2],[3,4]]} print a.l.1.0", "3\n");
        check("s=0 l=[3,4,5] while i<3{s↑(l.i) i↑} print s", "12\n");
        check("a={\"x\":1} b=a a.x=2 print a print b", "{\"x\":2}\n{\"x\":1}\n");
        check("a={\"x\":1} a.x=a print a", "{\"x\":{\"x\":1}}\n");
        check("a={\"x\":1,\"y\":2} print a.x↑a.y↑ print a", "2,3\n{\"x\":2,\"y\":3}\n");
        check("a={k:{\"x\":1}} print a.k.x", "1\n");
        // 数组同样：越界读到0，写入则补齐
        check("a=[1] print a.1 print a.99999999999999999999 print a", "0\n0\n[1]\n");
        check("a=[1] a.1=2 a.4=5 a.5.x=6 print a", "[1,2,0,0,5,{\"x\":6}]\n");
        check("a=[] while i<3{a.i=i i↑} print a", "[0,1,2]\n");
        checkError("a=[1] a.99999999999999999999=1", "太远");
        // 负数下标向前补齐，已有元素的下标不变
        check("a=[1,2] print a[0] print a[1] a[-8]=10 print a print a[0] print a[-8]",
              "1\n2\n[10,0,0,0,0,0,0,0,1,2]\n1\n10\n");
        check("a=[1] i=-1 print a.i print a[-1] a.-2=7 print a print a.-2 a.i=8 print a a[1]=9 print a",
              "0\n0\n[7,0,1]\n7\n[7,8,1]\n[7,8,1,9]\n");
        check("a=[1] a[-1]=0 b=a b[-1]=5 print b print a b[1]=2 print b[1]", "[5,1]\n[0,1]\n2\n");
        check("a=[1] a[-1] bind b b=3 print a", "[3,1]\n");
        check("a=[1] while i<3{i↑ a[0-i]=i} print a print a[-3]", "[3,2,1,1]\n3\n");
        check("a[-2]=1 print a b.0=1 print b c.x[1]=2 print c", "[1,0]\n[1]\n{\"x\":[0,2]}\n");
        checkError("a=[1] a[-9223372036854775808]=1", "太远");
        // 下标可以是表达式，只求值一次
        check("a=[[1,2],[3,4]] i=1 print a[i][i-1] print a[a[0][0]].0 print a.1[0]", "3\n3\n3\n");
        check("a=[1,1,1] a[i↑]↑ print a print i a[i↑]=5 print a b=a[i↑] print i", "[1,2,1]\n1\n[1,2,5]\n3\n");
        check("a=[1,1,1] b=[a[i↑],a[i↑]] a[i↑]=[a] print i print b", "3\n[1,1]\n");
        check("a=[1,1] a[0]↑a[1]↑ print a print a[0]==a[1]", "[2,2]\ntrue\n");
        checkError("a=[1] print a[1.5]", "不能是浮点数");
        checkError("a=[1] print a[\"x\"]", "下标 'x' 不是整数");
        checkError("a=[1] print a[0", "应为 ']'");
        checkError("a=1 print a.x", "无法从整数中取");
        checkError("a={} while true{a.x=a}", "嵌套过深");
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
        // 字符串直接按字符下标：读出一个字符，写回一个字符（空串或 none 删去这个字符）
        check("s=\"hello\" print s[0] print s[4] s[1]=\"X\" print s s[0]=\"\" print s", "h\no\nhXllo\nXllo\n");
        check("s=\"你好世界\" print s[2] s[0]=\"您\" print s", "世\n您好世界\n");
        checkError("s=\"ab\" s[0]=1", "字符串的字符应为字符串");
        checkError("s=\"ab\" s[2]=\"x\"", "超出范围");

        // a.hello 匹配到普通键时绑定的是值
        const std::string value = "a={\"hello\":5} a.hello bind b ";
        check(value + "print b b↑ print a a.hello=9 print b", "5\n{\"hello\":6}\n9\n");
        check(value + "b={\"x\":1} b.x=2 b.y=3 print a", "{\"hello\":{\"x\":2,\"y\":3}}\n");
        check(value + "a.\"hello\"=\"dog\" b=7 print a", "{\"dog\":7}\n");
        check(value + "a.\"hello\" bind k k=\"z\" b=1 print a", "{\"z\":1}\n");
        check(value + "a=1 print b b=2 print a print b", "5\n1\n2\n");
        check(value + "c=a b=1 print c", "{\"hello\":5}\n");
        check(value + "a.hello bind a a↑ print a print b", "6\n6\n");
        check("a={\"x\":{\"y\":1}} a.x bind b b.y bind c c=2 print a a=0 c=3 print b",
              "{\"x\":{\"y\":2}}\n{\"y\":3}\n");
        checkError("a={\"x\":0} a.x bind b while true{b=a}", "嵌套过深");
        // 绑定可以构造任意长的嵌套：打印时报错，释放时不能耗尽栈
        const std::string chain = "a={\"x\":0} a.x bind b while i<200000{b={\"x\":0} b.x bind b i↑}";
        check(chain + "print b", "0\n");
        checkError(chain + "print a", "嵌套过深");

        // 左侧不存在时取右侧的值；变量之间、路径之间
        check("a={} b=5 a.hello bind b print a b↑ print a", "{\"hello\":5}\n{\"hello\":6}\n");
        check("a.x bind b b=2 print a", "{\"x\":2}\n");
        check("a=1 a bind b b↑ print a a=5 print b", "2\n5\n");
        check("a={\"x\":1} b={\"y\":2} a.x bind b.y a.x↑ print b", "{\"y\":2}\n");
        checkError("a={\"x\":1} b={\"y\":2} a.x bind b.\"y\"", "右侧不能是键名");
    }

    void testBindInside() {
        // 数组元素
        check("a=[1,2] a.0 bind b b=9 print a a.0↑ print b", "[9,2]\n10\n");
        check("b=5 a.hello bind [b,1] b↑ print a a.hello.0↑ print b", "{\"hello\":[6,1]}\n7\n");
        check("b=5 a.hello bind [b,1] a.hello.5 bind c c=3 print a", "{\"hello\":[5,1,0,0,0,3]}\n");
        check("b=5 a.hello bind {\"x\":b,\"y\":[b,b+1]} b=7 print a", "{\"hello\":{\"x\":7,\"y\":[7,6]}}\n");
        check("b=5 json a[b,bind b] b=7 print a", "[5,7]\n");
        check("b=5 json a{\"x\":bind b,\"y\":b,\"z\":bind [b]} b=7 print a", "{\"x\":7,\"y\":5,\"z\":[7]}\n");
        check("c={\"d\":1} json a{\"x\":bind c.d} c.d=2 print a", "{\"x\":2}\n");

        // 逐层进入：没有 bind 的键取当时的值，之后不再变化
        const std::string nested = "json a{bind b:{b:bind b}} ";
        check("b=\"x\" " + nested + "print a b=\"y\" print a", "{\"x\":{\"x\":\"x\"}}\n{\"y\":{\"x\":\"y\"}}\n");
        check(nested + "print a b=\"y\" print a", "{\"\":{\"\":\"\"}}\n{\"y\":{\"\":\"y\"}}\n");
        check("b=\"x\" " + nested + "a.b=\"z\" print b print a", "z\n{\"z\":{\"x\":\"z\"}}\n");
        check("b=\"x\" " + nested + "c=a b=\"y\" print c", "{\"x\":{\"x\":\"x\"}}\n");
        check("b=5 json a{bind b:1} b↑ print a a=0 b={} print b", "{\"6\":1}\n{}\n");
        checkError("b=\"x\" " + nested + "b=[1]", "键名不能是数组");
        checkError("b=\"x\" json a{bind b:1,\"y\":2} b=\"y\"", "已存在");
        checkError("json a{bind b:1,bind b:2} b=\"y\"", "已存在");
        checkError("b=[] json a{bind b:1}", "键名不能是数组");
        check("b=\"x\" json a{bind b:1,\"x\":2} b=\"y\" print a", "{\"x\":2}\n");
        check("b=1 json a{bind b:b↑,\"1\":3,\"2\":4} print a", "{\"2\":4,\"1\":3}\n");

        // 循环引用
        const std::string loop = "a={\"n\":1} a.hello bind [a,a] ";
        check(loop + "print a", "{\"n\":1,\"hello\":[{...},{...}]}\n");
        check(loop + "a.hello.0.hello.1.n=7 print a.n print a.hello.1.hello.0.hello.0.n", "7\n7\n");
        check(loop + "b=a b.hello.0.n=7 print a.n print b.n print a==b b.n=1 print a==b", "1\n7\nfalse\ntrue\n");
        check(loop + "print a==(a) a=1 print a", "true\n1\n");
        check(loop + "a=a a.n=2 print a.hello.0.n c=[a,a.hello] print c.1.0.n", "2\n2\n");
        check("a.hello bind [a,a] print a", "{\"hello\":[{...},{...}]}\n");
        check("json a[bind a] print a print a.0.0.0", "[[...]]\n[[...]]\n");
        check("b=0 while i<3000{a={\"i\":i} a.x bind {\"y\":a} b=a i↑} print b.x.y.i", "2999\n");
        check("a={\"x\":1} a.y=a print a", "{\"x\":1,\"y\":{\"x\":1}}\n");
        // 共用的单元不会使复制成倍增长
        check("a=[1] while i<60{c bind [a,a] a=c i↑} print i", "60\n");
        check("m=1 n=2 json a{\"x\":bind m} m=m↑n↑ print a", "{\"x\":[2,3]}\n");
        for (const char* source : {"a.x bind 5", "a=bind b", "json a{bind b}", "json a{bind \"x\":1}", "json a[bind 1]"}) {
            checkError(source, "");
        }
    }

    // 执行语言文档中的每个 rp 代码块，与 "// =>" 标注的输出比较
    void writeFile(const std::filesystem::path& path, const std::string& text) {
        if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary) << text;
    }

    void testDocument(const std::string& filename) {
        std::ifstream file(filename);
        std::string line, source, expected, module;
        bool inside = false;
        int blocks = 0;
        while (std::getline(file, line)) {
            if (line.starts_with("```rp")) {
                inside = true;
                module = line.size() > 6 ? line.substr(6) : "";  // ```rp 几何.rp 是供后面的示例 import 的文件
                source.clear();
                expected.clear();
            } else if (inside && line == "```") {
                inside = false;
                ++blocks;
                module.empty() ? check(source, expected) : writeFile(module, source);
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

    void testSwitch() {
        // 值相等：第一个匹配的 case 执行完结束，不会落入下一个
        check("switch \"hello\"{case \"hello\": print 1 case \"bye\": print 2}", "1\n");
        check("x=2 switch x{case 1: print 1 case 2: print 2 case 3: print 3}", "2\n");
        // 没有一个匹配时什么都不做
        check("switch 9{case 1: print 1 case 2: print 2} print 3", "3\n");
        // 布尔表达式当条件：值为真时匹配，与操作数无关
        check("x=5 switch x{case x>3: print 1 case x>10: print 2}", "1\n");
        check("x=1 switch x{case x>3: print 1 case x>10: print 2} print 3", "3\n");
        // case true/false 是布尔值，与操作数相等才匹配
        check("switch true{case false: print 0 case true: print 1}", "1\n");
        check("switch false{case true: print 1 case false: print 0}", "0\n");
        check("switch 1{case true: print 1 case false: print 0} print 2", "2\n");
        // ↓ 单独一行落入下一个 case，不再判断它的条件
        check("switch 9{case 1: print 1 case 9: print 2\n↓\ncase 10: print 3}", "2\n3\n");
        check("switch 9{case 9: print 1\n↓\ncase 2: print 2\n↓\ncase 3: print 3}", "1\n2\n3\n");
        // 最后一个 case 的 ↓ 后面没有了，就结束
        check("switch 1{case 1: print 1\n↓\n} print 2", "1\n2\n");
        // case 的值是变量且为布尔时仍当条件（假时不匹配）
        check("b=false switch 5{case b: print 1 case 5: print 2}", "2\n");
        // 嵌套的 switch 里 ↓ 只影响内层
        check("switch 1{case 1: switch 2{case 2: print 1\n↓\ncase 3: print 2} print 3}", "1\n2\n3\n");
        // || 多匹配：候选逐个与操作数相等比较，任意一个相等即匹配（不是真值或）
        check("h=\"world\" switch h{case \"hello\" || \"world\": print 1 case \"hello\": print 2}", "1\n");
        check("h=\"hello\" switch h{case \"hello\" || \"world\": print 1}", "1\n");
        check("h=\"x\" switch h{case \"hello\" || \"world\": print 1} print 2", "2\n");
        check("n=2 switch n{case 1 || 2 || 3: print 1 case 2: print 2}", "1\n");
        check("switch 5{case 5 | 6: print 1}", "1\n");  // 单 | 也可写
        // 多匹配时布尔式按相等比较：5 与 true 不相等，不匹配，落到下一个 case
        check("switch 5{case 5>1 || 6: print 1 case 5: print 2}", "2\n");
        checkError("switch 1{print 1}", "应为 'case");
        checkError("switch 1{case 1: print 1; ↓ print 2}", "单独写在一行");
    }

    void testLoops() {
        // 循环条件中的 '=' 是比较
        check("a=1 while(a=1){a=2} print a", "2\n");
        check("while a=0{a=5} print a", "5\n");
        check("while(a=0)==true{a↑} print a", "1\n");
        check("while i↑=1{} print i", "2\n");
        check("n=0 b=3 while a↑b=3{n↑} print @a,n@", "6,1\n");
        check("b=0 a=1 while a==1{a=2 b=3} print @a,b@", "2,3\n");
        check("j=0 k=0 m=0 while i=0{i↑ while j=0{j=1 k=1} m=7} print @i,j,k,m@", "1,1,1,7\n");

        // 范围不含终点，自动判断方向
        check("n=0 b=13 while 10→b{n↑} print @n,b@", "3,13\n");
        check("b=13 while a:10→b{print a} print @a,b@", "10\n11\n12\n12,13\n");
        check("while a:3→0{print a}", "3\n2\n1\n");
        check("while a:3←0{print a}", "0\n1\n2\n");
        check("while(a:-1→-3){print a}", "-1\n-2\n");
        check("while((a : 0 → 2)){print a}", "0\n1\n");
        check("a=7 while a:3→3{n↑} print @a,n@", "7,0\n");
        check("n=0 while (1+1)→(2*3){n↑} print n", "4\n");
        check("n=0 while (1)→3{n↑} print n", "2\n");
        check("while i:0→2{while j:0→2{print @i,j@}}", "0,0\n0,1\n1,0\n1,1\n");
        check("while i:9223372036854775806→9223372036854775807{print i}", "9223372036854775806\n");
        check("while i:-9223372036854775807→-9223372036854775808{print i}", "-9223372036854775807\n");
        // 循环体改变循环变量或边界，不影响次数
        check("n=0 b=2 while i:0→b{b↑ i=100 n↑} print @i,b,n@", "100,4,2\n");
        // 循环变量可以是形式名字、元素
        check("while a↑b:0→2{} print variable(a↑b)", "1\n");
        check("a=[] while a[1]:5→7{} print a", "[0,6]\n");

        // 多段：同向合并，反向分成两段
        const std::string init = "a=1 b=2 c=6 d=4 ";
        check(init + "while i:a↑b→c→d{print i} print a", "3\n3\n");
        check(init + "while i:a↑b←c→d{print i} print @a,b,c,d@", "6\n5\n4\n6\n5\n3,2,6,4\n");
        check(init + "while i:a→b←d{print i}", "1\n4\n3\n");
        check(init + "while i:a←b←d{print i}", "4\n3\n2\n");
        // 其他箭头照旧
        check("a=1 while i:a↑→4{print i} print a", "2\n3\n2\n");
        check("n=0 a=1 b=2 while i:a←←→b↓{n↑} print @a,b,n@", "10,1,9\n");
        check("a=1 while i:a←←1→12{print i}", "10\n11\n");
        check("n=0 a=0 b=1 while (a←→b)=@1,0@{n↑} print @a,b,n@", "0,1,1\n");

        checkError("while a→{}", "缺少右侧");
        checkError("while (a→){}", "缺少右侧");
        checkError("while →a{}", "缺少左侧");
        checkError("while a:5{}", "后应为范围");
        checkError("while 0→1.5{}", "循环范围必须是整数");
        checkError("while 0→4/2{}", "循环范围必须是整数");
        checkError("while a←←←{}", "后应为要加入");
        checkError("while a←(→↑)b{}", "");
        checkError("while a(→)b{}", "不能放在");
        checkError("while (0→2)+1{}", "");
    }

    // 只在循环体中出现的变量，每次循环都是新的
    void testFresh() {
        check("while i:0→3{x↓ print x} print x", "-1\n-1\n-1\n0\n");
        check("while i<2{i↑ x↓ print x} print i", "-1\n-1\n2\n");
        check("x=5 while i:0→3{x↓} print x", "2\n");
        check("while i:0→2{while j:0→2{x↑ print x}}", "1\n1\n1\n1\n");
        check("while i:0→2{x=10 while j:0→2{x↑ print x}}", "11\n12\n11\n12\n");
        check("while i:0→2{print x if i=0{x=3} print x}", "0\n3\n0\n0\n");
        check("while i:0→2{x=1} while i:0→2{print x x=2}", "0\n0\n");
        check("f{while i:0→2{x↑ print x} print x} f() f()", "1\n1\n0\n1\n1\n0\n");
        check("f r ↑{while i:0→3{r↑i}} print f()", "3\n");
        check("f a ↓{while i:0→3{a↑} print a} f(1)", "4\n");
        check("f{global n=0 while i:0→2{n↑} print n} f() f()", "2\n4\n");
        check("global x f{x↑} while i:0→3{f() print x} print x", "1\n2\n3\n3\n");
        check("while i:0→2{global y=5 y↑} print y", "6\n");
        check("struct p{x ↑=0;↑ f{while i:0→3{x↑}}} a=p() a.f() print a.x", "3\n");
        check("a=[] while i:0→3{x={} x.n=i a←←←x} print a", "[{\"n\":0},{\"n\":1},{\"n\":2}]\n");
        check("a=[] while i:0→3{x=i a[i] bind x} a[0]=9 print a", "[9,1,2]\n");
        check("while i:0→2{if x=7;x{print x} print x x=1}", "7\n0\n7\n0\n");
        check("while i:0→2{if global n=0;true{n↑ print n} print n}", "1\n0\n2\n0\n");
        check("f r ↑{r=0 while i:0→3{x↑ r↑x}} a=9 while a=f();a<5{a↑ y↑ print y} print a", "1\n1\n9\n");
        check("f n ↓{while i:0→2{x↑n if n{f(n-1)} print x}} f(1)", "0\n0\n1\n0\n0\n1\n");
        check("f a ↑{a↑} while i:0→2{f(x) print x}", "1\n1\n");
        check("while i:0→2{x↑9223372036854775807 x↓1 print x}", "9223372036854775806\n9223372036854775806\n");
        check("while i:0→2{print x+0.5 x=\"a\" unbind x print x}", "0.5\na\n0.5\na\n");
        checkError("while i:0→2{print 1/x x=1}", "除");
    }

    void testHeaders() {
        // 初始化只在循环内有效
        check("a=9 while a=0;a<3{print a a↑} print a", "0\n1\n2\n9\n");
        check("n=0 while a=0;a<3{a↑ n↑} print @a,n@ a=;print a", "0,3\nnone\n");
        check("n=0 a=9 while(a=0;a<2){a↑ n↑} print @a,n@", "9,2\n");
        check("a=9 while a=0,b=5 c=1;a<b{a↑c} print @a,b,c@", "9,0,0\n");
        check("while ;a<3{a↑} print a", "3\n");
        check("n=0 a=5 while a=a+1;a<8{a↑ n↑} print @a,n@", "5,2\n");
        check("n=0 a=5 while a=;a<2{a↑ n↑} print @a,n@", "5,2\n");
        check("n=0 a=5 b=2 while a→b;b<7{b↑ n↑} print @a,b,n@", "5,2,2\n");
        check("a=5 b=2 while a←→b;b=5{b=1 print @a,b@} print @a,b@", "2,1\n5,2\n");
        check("a=5 b=2 while a→;a=5{a=1} print a", "1\n");
        check("n=0 a=5 b=2 while a↑b;a<9{a↑ n↑} print @a,n@", "5,2\n");
        check("n=0 a=5 while b=3;a:0→b{n↑} print @a,b,n@", "2,0,3\n");
        check("n=0 a=5 while a=1;(a:a→3){n↑} print @a,n@", "5,2\n");
        check("i=7 while i=0;i<2{while i=5;i<7{print i i↑} i↑} print i", "5\n6\n5\n6\n7\n");
        // 容器、绑定都不影响外部
        check("a=[1,2] while a[0]=5;a[0]<7{a[0]↑} print a", "[1,2]\n");
        check("a=[1,2,3] while a→→;n<1{n↑ a[0]=9 print a} print a", "[9,2]\n[1,2,3]\n");
        check("c=[1] a=2 while a=c;n<1{n↑ a[0]=9} print @a,c@", "2,[1]\n");
        check("a=[0] c=[1] while a=c;n<1{n↑ a[0]=9} print @a,c@", "[0],[1]\n");
        check("a={\"x\":1} a.x bind b while b=5;n<1{n↑ b↑ print a} print a print b", "{\"x\":1}\n{\"x\":1}\n1\n");
        check("a=1 b=2 while a bind b;n<1{n↑ a=9 print b} print @a,b@ a=5 print b", "9\n1,2\n2\n");
        check("while a={k:1};n<1{n↑ k=\"z\" print a} print @a,k@", "{\"z\":1}\n0,0\n");
        check("while json a{\"x\":1};a.x<3{a.x↑} print a", "0\n");
        check("n=0 a=5 while 7→a;a<9{a↑ n↑} print @a,n@", "5,2\n");
        check("a=1 b=[2] while @a,b@→c;n<1{n↑ c[1]=3} print @b,c@", "[2],0\n");

        // if
        check("if true{print 5} if false{print 6}", "5\n");
        check("a=1 if a=1{a=2} if(a=1){a=3} print a", "2\n");
        check("if 1←2{print 1} if 1→2{print 2} if 2→1{print 3} if 2←2{print 4}", "1\n3\n");
        check("a=5 if a←1;a<3{print a} print a", "1\n5\n");
        check("if a←1;a←3{print a a=2 print a} print a", "1\n2\n0\n");
        check("a=2 b=5 if a↑b→6{print a}", "7\n");
        check("a=2 if a+1←-1{print 1} if(-1←a+1){print 2} if (a→1)==true{print 3}", "2\n3\n");
        check("a=2 if a←←→19{print a} if a→→1←3{print a}", "20\n2\n");
        check("if ;true{print 1} if (a=3;a=3){print a}", "1\n3\n");
        check("while i:0→4{if i%2=1{print i}}", "1\n3\n");
        check("a=if true{print a}", "none\n");

        checkError("if a→{}", "缺少右侧");
        checkError("if ←a{}", "缺少左侧");
        checkError("if{}", "缺少条件");
        checkError("while a=1;{}", "缺少条件");
        checkError("while a=1;a→{}", "缺少右侧");
        checkError("while 1<2;a<3{}", "1:7 此处应为语句");
        checkError("while a=1;a<3;a↑{}", "此处应为 '{'");
        checkError("if @1,2@{}", "条件不能是元组");
        checkError("if a:0→3{}", "");
        checkError("if=1", "");
        checkError("while if true{};a{}", "");
    }

    void testPriority() {
        const std::string init = "a=2 b=5 ";
        const std::string dump = " print @a,b@";
        // ←→ →← 优先级最高
        check(init + "print a←→b↑" + dump, "6,3\n6,3\n");
        check(init + "print (a←→b)↑" + dump, "6,3\n6,3\n");
        check(init + "a←→b↑" + dump + " (a←→b)↑" + dump, "6,3\n4,7\n");
        check(init + "print a→←b↑" + dump, "3,6\n3,6\n");
        // 元组与变量绑定
        check(init + "a→←b↑3" + dump + " a→←b↑↑2" + dump + " a→←b←←" + dump + " a→←b↓↑a" + dump, "5,8\n10,16\n100,160\n0,60\n");
        check(init + "print a→←3↑" + dump + " print 3→←a↑", "3,4\n3,5\n4,4\n");
        check(init + "a→←b↑→c" + dump + " print c c↑" + dump, "3,6\n3,6\n3,6\n");
        check(init + "c=a→←b↑c c[0]=9" + dump + " print c", "2,5\n9,5\n");
        check(init + "c=@7,8@ a→←c↑" + dump + " print c", "3,5\n8,9\n");
        check("a=[1,2,3] b=[4,5] x=0 a[1] bind x a→←b←← x=9 print a print b", "[9,3]\n[5]\n");
        check("a=[1,2] b=5 while a→←b←;n<1{n↑ a[0]=9} print @a,b@", "[1,2],5\n");
        check("a=[1,2,3] b=[4,5] while a→←b→→;n<1{n↑ a[0]=9 b[0]=8 print a} print @a,b@", "[9,2]\n[1,2,3],[4,5]\n");
        check("a=\"x\" b=1 a→←b↑" + dump, "\"xx\",2\n");
        // 分组与 a→b↑ 一样
        check(init + "c=7 c→a←→b↑" + dump + " print c c↑a→←b↑" + dump + " print c", "6,3\n7\n7,4\n8\n");
        check(init + "a←→b→c↑" + dump + " print c", "5,2\n1\n");
        check(init + "print a→←b↑↑3 print a→←b→←1↑a", "6,15\n12,21,7\n");
        check(init + "print 1+a→←b*2 print 10-a←→b" + dump, "5,11\n5,8\n5,2\n");
        check(init + "print -1→←3 print 1→←-3 print 1→←-a print 2**a→←b", "-1,-3\n1,-3\n1,-2\n4,32\n");
        check(init + "c=1 c↑a→←b print c", "3,6\n");
        check("a={\"x\":3} b=5 c=1 c↑a.x→←b print c", "4,6\n");
        check(init + "c←a→←b print c a→←b→c print c", "2,5\n2,5\n");
        check(init + "if a→←b=@2,5@{print 1}", "1\n");
        check(init + "print a↑ →←b" + dump, "3,5\n3,5\n");
        // 赋给多个变量：单个值广播，元组逐项
        check(init + "a→b←→c" + dump + " print c", "2,2\n2\n");
        check(init + "7→a←→b" + dump + " 8→a→←b" + dump + " 9→(a→←b)" + dump + " 1→@a,b@" + dump, "7,7\n8,8\n9,9\n1,1\n");
        check(init + "@8,9@→a→←b" + dump + " @a,b@←3" + dump + " a→←b←@4,5@" + dump + " a←→b←6" + dump, "8,9\n3,3\n4,5\n6,6\n");
        check(init + "c=@8,9@ c→a→←b" + dump + " print 1→a→←b print 1→a→←b→c print c", "8,9\n1,1\n1,1\n1,1\n");
        check("[1]→@a,b@ a[0]=2" + dump, "[2],[1]\n");
        check(init + "a↑→b→←c print @a,b,c@ a↓→@b,c@ print @a,b,c@", "3,3,3\n2,2,2\n");
        check(init + "a→←b←" + dump + " a=2 b=5;→a←→b" + dump + " a=2;→a→←b↑" + dump, "0,0\n0,0\n1,1\n");
        check(init + "@a,b@←" + dump, "0,0\n");
        check(init + "2→(a)" + dump, "2,5\n");
        checkError("@1,2,3@→a→←b", "个数不同");
        checkError("1→a→←3", "必须是变量");
        checkError("a→←b←→c", "左侧必须是变量");
        checkError("a↑ ←→b", "左侧必须是变量");
        checkError("a→←", "缺少右侧");

        // 前置的 → ← 后面接着执行
        check(init + ";→a↑" + dump, "1,5\n");
        check(init + ";→a↑b" + dump + " ;→a↑b↑" + dump, "5,5\n1,6\n");
        check(init + ";←a↑" + dump + " ;→a↓→b" + dump + " ;→a→b↑" + dump, "3,5\n-1,-1\n0,0\n");
        check(init + "print (→a↑)+1" + dump, "2\n1,5\n");
        check("a=[1,7] i=0;→a[i↑]↑;print a print i", "[1,1]\n1\n");
        check("n=0 a=9 while →a↑;a<3{n↑ a↑} print @a,n@", "9,2\n");
        checkError("→a→←3", "后应为变量");

        // 逐项赋值
        check("@1,2@→@a,b@" + dump, "1,2\n");
        check("@a,b@←@1,2@" + dump, "1,2\n");
        check(init + "@a,b@→@b,a@" + dump + " @a,b@←@b,a@" + dump, "5,2\n2,5\n");
        check(init + "@a,b@↑ →@a,b@" + dump, "3,6\n");
        check("c=@1,2@ c→@a,b@" + dump + " @a,b@←c↑3" + dump + " print c", "1,2\n4,5\n4,5\n");
        check("a=[] @1,[2]@→@a[1],c.x@ print a print c", "[0,1]\n{\"x\":[2]}\n");
        check("print @1,2@→@a,b@→c print c print @1,(@3,4@→@a,b@)@", "1,2\n1,2\n1,3,4\n");
        check("i=0 a=[] @7,8@→@a[i↑],a[i↑]@ @a[i↑],i@←@9,0@ print a print i", "[0,7,8,9]\n0\n");
        check(init + "print @b,a→@ print @1,a←@ print @1,2→a@" + dump, "5,2\n1,0\n1,2\n2,5\n");
        check("n=0 a=9 while @0,2@→@a,b@;a<b{a↑ n↑} print @a,b,n@", "9,0,2\n");
        check("c=[1] @c,c@→@a,b@ a[0]=2 print @a,b,c@", "[2],[1],[1]\n");
        checkError("@1,2,3@→@a,b@", "个数不同");
        checkError("@1,2@→@a,3@", "各项都是变量");
        checkError("@1,a@←@a,b@", "左侧必须是变量");
        checkError("a+↑b", "");
        checkError("a++b", "");
        checkError("a++", "");

        // 连续比较
        check("print 3>2>1 print 3>2>2 print 1<2<=2<3 print 1<5>2 print 1<2==2<3", "true\nfalse\ntrue\ntrue\ntrue\n");
        check("if 3→2→1{print 1} if 3→1→2{print 2} if 1←3→2{print 3}", "1\n3\n");
        checkError("print (3→2)→1", "右侧必须是变量");
        check("print 5<1<b↑ print b", "false\n1\n");
        check("i=0 if 0←i↑←2{print i}", "1\n");
        checkError("if a→b→{}", "缺少右侧");
        checkError("print 1<2<\"x\"", "");
    }

    void testElse() {
        const std::string grade = "if a→2{print 3} else a→1{print 2} else a=1{print 1} else{print 0}";
        check("a=3 " + grade, "3\n");
        check("a=2 " + grade, "2\n");
        check("a=1 " + grade, "1\n");
        check("a=0 " + grade, "0\n");
        check("if false{print 1}else if true{print 2}else{print 3}", "2\n");
        check("if false{print 1}\nelse(a=0){print 2}\nprint 3", "2\n3\n");
        check("if false{} else false{print 1} print 2", "2\n");
        // 后面的分支能用前面的初始化，条件成立后不再求值
        check("a=9 b=8 if a=1;a→2{} else b=a+1;b→5{} else{print @a,b@ c=b} print @a,b,c@", "1,2\n9,8,2\n");
        check("if true{} else a↑{} print a if false{} else a↑{} print a", "0\n1\n");
        check("if true{if false{print 1} else{print 2}} else{print 3}", "2\n");
        checkError("else{}", "没有对应的 if");
        checkError("if true{} else{} else{}", "没有条件");
        checkError("if true{} else if{}", "缺少条件");
        checkError("else=1", "");
    }

    void testSets() {
        check("print {1,2,1,1.0,\"a\",\"a\"} print {,} print {} print {5} a=3 print {a,a+1}", "{1,2,\"a\"}\n{,}\n{}\n{5}\n{3,4}\n");
        check("print {1,2}=={2,1.0} print {1}=={1,2} print {{1,2}}=={{2,1}} print {[1],{\"x\":1,\"y\":2},[1],{\"y\":2,\"x\":1}}", "true\nfalse\ntrue\n{[1],{\"x\":1,\"y\":2}}\n");
        check("print {@1,2@,2} print {true,1,\"1\",null}", "{1,2}\n{true,1,\"1\",null}\n");
        check("json a{1,2} print a json a{,} print a json a{[1]} print a json a{5} print a", "{1,2}\n{,}\n[1]\n5\n");
        check("a={1} b=a b←←←2 print @a,b@ c={a} a←←←3 print c print [a] a=;print a", "{1},{1,2}\n{{1}}\n[{1,3}]\n{,}\n");
        check("a={1,2} if a={2,1}{print 1} b bind a b←←←3 print a", "1\n{1,2,3}\n");
        // 幂集
        check("a={1,2} print a↑↑ print a print {,}↑↑", "{{,},{1},{2},{1,2}}\n{{,},{1},{2},{1,2}}\n{{,}}\n");
        check("a={1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16} a↑↑ a←←←{1} a←←←{99} a→→→{99} b=a print a==b", "true\n");
        check("a={1} b={2} a→←b↑↑ print @a,b@ a=[1] print a↑↑", "{{,},{1}},{{,},{2}}\n[1]\n");
        // 并、差、交
        const std::string sets = "a={1,2,3} b={3,4,1.0} ";
        check(sets + "print a+b print a-b print a*b print b-a print a", "{1,2,3,4}\n{2}\n{1,3}\n{4}\n{1,2,3}\n");
        check(sets + "c=a d=a a↑b c↓b d↑↑b print a print c print d print b", "{1,2,3,4}\n{2}\n{1,3}\n{3,4,1.0}\n");
        check(sets + "print a↑↑b a↓a print a a↑a print a+{,} print {,}*b", "{1,3}\n{,}\n{,}\n{,}\n");
        check(sets + "a↑{5,[1]} print a a ↓{5} a↓b print a print {1,2}↑↑{2} print ({1}+{2})*{2,3}-{3}", "{1,2,3,5,[1]}\n{2,[1]}\n{2}\n{2}\n");
        check(sets + "if a*b=b*a{print 1} if a↑b={4,3,2,1}{print a} if (a↓{4})={1,2,3}{print 2}", "1\n{1,2,3,4}\n2\n");
        check(sets + "a→←b↓{1} print @a,b@ c.x=a c.x bind d d ↑{9} print c print @a,b@*{2,4}", "{2,3},{3,4}\n{\"x\":{2,3,9}}\n{2},{4}\n");
        check("a={1} b={2} a↑↑b↑↑ print a print b", "{{,},{1}}\n{{,},{2}}\n");
        check("a={1} while(a↑{2}=={1,2,3}){} if (a←←←{4})={1,2,{4}}{print a}", "{1,2,{4}}\n");
        checkError("a={1} a↑{2}↑b", "必须是变量");
        checkError("a={1} a↑2", "无法对集合和整数");
        checkError("a={1} print a+[1]", "无法对集合和数组");
        checkError("a={1} print a/a", "无法对集合和集合");
        checkError("a={1} a↑↑↑a", "无法对集合和集合");
        checkError("a={1} a↓", "无法对集合和整数");
        checkError("print {1}↑↑↑", "只支持");
        checkError("i=0 a={,} while a→→→1=a{i↑ a←←←i if i>16{a↑↑}}", "过大");
        checkError("a={1} print a[0]", "无法从集合中取");
        checkError("a={1} a[0]=1", "无法从集合中取");
        checkError("a={1} a→→", "无法移动集合");
        checkError("a={\"x\":0} a.x bind [a] print {a}", "循环引用");
        check("a={\"x\":0} a.x bind [a] b=[1] b←←←a print b print (a→)→←1", "[1,{\"x\":[{\"x\":[...]}]}]\n{\"x\":[{\"x\":[{...}]}]},1\n");
        checkError("print {1", "此处应为 '}'");
        checkError("a={bind b}", "");
    }

    void testElements() {
        check("a=[1,2] a←←←3 print a print a←←←[4] a→→→2 print a a→→→ print a", "[1,2,3]\n[1,2,3,[4]]\n[1,3,[4]]\n[1,3]\n");
        check("a={1,2} a←←←2 a←←←3 print a a→→→1 a→→→9 print a a→→→ print a", "{1,2,3}\n{2,3}\n{2}\n");
        check("a={\"x\":1} a←←←{\"y\":2,\"x\":3} print a a→→→\"x\" a→→→\"z\" print a a←←←{\"k\":1} a→→→ print a a→→→{\"y\":0} print a", "{\"x\":3,\"y\":2}\n{\"y\":2}\n{\"y\":2}\n{}\n");
        check("a=@1,2@ a←←←3 print a a→→→1 print a a→→→ print a+1", "1,2,3\n2,3\n3\n");
        // 元组就是多个元素
        check("a=[1] a←←←@2,3@ print a a→→→@1,3@ print a a←←←(4→←5) print a", "[1,2,3]\n[2]\n[2,4,5]\n");
        check("a=[1] b={2} a→←b←←←3 print @a,b@ a→←←←←b print a", "[1,3],{2,3}\n[1,3,{2,3}]\n");
        // 任意的值，以及从未赋值的变量
        check("a←←←-1 a←←←true a←←←\"s\" a←←←(1+1) b.x=7 a←←←b.x print a c.y←←←1 print c z→→→ print z", "[-1,true,\"s\",2,7]\n{\"y\":[1]}\nnone\n");
        check("a=[] a←←←a a←←←a print a a→→→[] print a [1]←←←2→b print b", "[[],[[]]]\n[[[]]]\n[1,2]\n");
        check("a=[1,2,1] a→→→1 print a a[-2]=9 a→→→ print a[-2] a→→→@9,0,2@ print a", "[2,1]\n9\n[]\n");
        check("b=5 a=[0] a[1] bind b a←←←7 a→→→0 b=6 print a print b", "[6,7]\n6\n");
        check("a={\"x\":1} k=\"q\" a.x bind v a←←←{k:v} v=4 a←←←{\"x\":8} print v k=\"r\" print a", "8\n{\"x\":8,\"q\":1}\n");
        check("a={bind k:1} k=\"t\" a→→→\"t\" k=\"u\" print @a,k@", "{},\"u\"\n");
        check("a=[1] while a←←←2;n<1{n↑ print a} print a while i:0→3{a←←←i} print a", "[1,2]\n[1]\n[1,0,1,2]\n");
        check("a=[1] if a←←←2=[1,2]{print a} if a→→→=[1]{print a}", "[1,2]\n[1]\n");
        check("a=[] while i:0→100000{a←←←i} a→→→99999 a→→→ print a[99997] print a[99998]", "99997\n0\n");
        // 箭头指向的一方得到元素：←←← 加入，→→→ 移除
        check("a=[1,2] b=3 a←←←b print a a→→→1 print a a→→→ print a print b", "[1,2,3]\n[2,3]\n[2]\n3\n");
        checkError("a=[1] a←←←", "后应为要加入");
        checkError("a=[1] a←←←↑b", "后应为要加入");
        checkError("a=1 a←←←2", "无法向整数中加入");
        checkError("a=\"x\" a→→→\"x\"", "无法从字符串中移除");
        checkError("a={\"x\":1} a←←←2", "必须是对象");

        // →← 之后的各步也修改变量
        const std::string init = "a=2 b=5 ";
        const std::string dump = " print @a,b@";
        check(init + "a→←↑↑b" + dump + " a→←↑" + "3" + dump, "10,25\n13,25\n");
        check(init + "a↑→←↓b" + dump + " print 1→←↑b" + dump, "-2,0\n1,0\n-2,0\n");
        check(init + "while a→←↑b;n<1{n↑ print @a,b@} print @a,b@", "7,10\n2,5\n");
    }

    // 编译时整数运算直接内联，变量不是整数、溢出或除数为0时改由运行时计算
    void testIntegers() {
        check("a=1.5 b=2 c=a*b+1 a=a+1 if a>b{print c} if a<b{} else{print a}", "4.0\n2.5\n");
        check("a=\"x\" a↑\"y\" b=3 b↑b b↓1 print a print b c↓b print c print c%3 print c//-2", "xy\n5\n-5\n-2\n2\n");
        check("a=9223372036854775806 a↑ print a print a>5>=5>-1 print a!=a print -1*a", "9223372036854775807\ntrue\nfalse\n-9223372036854775807\n");
        check("k=1 a={bind k:2} k↑ k=k+1 print a k=\"n\" print a if k=\"n\"{print 1}", "{\"3\":2}\n{\"n\":2}\n1\n");
        check("a=1 b=[0] b[0] bind a a↑ a=a*5 print b while a=a+1;a<13{a↑ print a} print a", "[5]\n7\n8\n9\n10\n11\n12\n13\n5\n");
        check("a=1 if a=7,b=a↑2,c=a+b;c>20{} else if a<5{} else{print @a,b,c@} print a print b a↑ print a", "9,9,18\n1\n0\n2\n");
        check("while i:0→3←1→3{while j:i→2{print i*10+j} if i%2=0{print i}}", "0\n1\n0\n11\n2\n11\n2\n11\n2\n");
        check("s=0 a=1 while a→3←0→2{s=s*10+1} print s", "1111111\n");
        check("a=5 b=a>3 c=0 if a>3{c=c+1} if a<=5{c=c+2} if a==5{c=c-1} print @b,c@ a↑ print a a↓3 print a", "true,2\n6\n3\n");
        check("a=0 t=0 n=1 while n<200000{n↑ a={n} t=\"s\"} print a print t", "{200000}\ns\n");
        checkError("a=9223372036854775807\na↑", "2:2 整数溢出");
        checkError("a=9223372036854775807 if a+1>0{}", "整数溢出");
        checkError("a=-9223372036854775808 b=a//-1", "整数溢出");
        checkError("print 1 a=5%b", "除数为0");
        checkError("a=[1] if a>0{}", "比较大小");
    }

    void testFunctions() {
        check(R"(global a dog{a↑↑} a={1,2} dog() print a dog print a==a↑↑)", R"({{,},{1},{2},{1,2}}
false
)");
        check(R"(dog a ↑,b ↓,c ↑{c↑↑;print c} c={1} dog(x,5,c) print c dog x,5,y print y)", R"({{,},{1}}
{{,},{1}}
0
0
)");
        check(R"(add a ↓,b ↓,r ↑{r=a+b} add(3,4,x) print x add 5,6,z print z print add(add(1,2),x)*2 y=add("a","b") print y)", R"(7
11
20
ab
)");
        check(R"(fib n ↓,r ↑{if n<2{r=n} else{r=fib(n-1)+fib(n-2)}} print fib(15))", R"(610
)");
        check(R"(f a ↓,b ↑,c ↑{a↑ b=a c=a*2} print f(3) a=10 f(a,x,y) print @a,x,y@ f(1)→@p,q@ print @p,q@)", R"(4,8
10,11,22
2,4
)");
        check(R"(sw a ↑,b ↑{a←→b} x=1 y=@2,3@ sw(x,y) print x print y m.k=5 sw(m.k,x) print m print x)", R"(2,3
1
{"k":[2,3]}
5
)");
        check(R"(f r ↑{r=@1,2@} f(x) print x f(m.a) print m print f() print f()[1])", R"(1,2
{"a":[1,2]}
1,2
2
)");
        check(R"(global x g{x↑} f x ↑{g() g() print x x=50} x=1 y=7 f(y) print x print y)", R"(7
3
50
)");
        check(R"(f x ↑{if x=5;x>3{print x x↑} print x} y=1 f(y) print y)", R"(5
1
1
)");
        check(R"(global g f x ↑{x↑ g↑} y=1 if f(y);y>1{print @y,g@ f(y) print @y,g@} print @y,g@ f(y) print @y,g@)", R"(2,1
3,2
1,0
2,1
)");
        check(R"(global n hi{n↑} f x ↓{if hi;n>1{print n hi} print n} n=1 f(0) if f(0);true{print n})", R"(2
1
2
1
1
)");
        check(R"(push a ↑,v ↓{a←←←v} l=[] while i<3{push(l,i) i↑} print l push(m.k,7) push(m.k,8) print m f a ↑{} f(q) print q==none q= print q==none)", R"([0,1,2]
{"k":[7,8]}
false
true
)");
        check(R"(f a ↑{a={"s":1} a.self bind a} f(x) x.s=2 print x print x.self.self.s)", R"({"s":2,"self":{...}}
2
)");
        check(R"(global b f a ↑{a bind b b=9} f(x) b=8 print x global c g a ↑{c bind a c=9} c=1 y=2 g(y) print y c↑ print y)", R"(8
9
9
)");
        check(R"(f x ↑{x↑} b={"k":[1]} f(b.k[0]) f(b.k[3]) if f(b.new);true{print b} print b)", R"({"k":[2,0,0,1],"new":1}
{"k":[2,0,0,1]}
)");
        check(R"(f k ↓,r ↑{r={k:1,z:2} r.k↑} print f("key") i=1 global a=[5,6] g i ↓{print a.i} g(0) print a.i)", R"({"key":2,"":2}
5
6
)");
        check(R"(f(a ↓,b ↑){b=a*2} f(2,b) print b print [f(1),{"x":f(2)}] print {f(1),2} print later(3) later n ↓,r ↑{r=n*n})", R"(4
[2,{"x":4}]
{2}
9
)");
        check(R"(f a ↓{print a} f 1 f 2;f(3) f -1 f [1,2] f (1+2)*2 b=5 f b f "x")", R"(1
2
3
-1
[1,2]
6
5
x
)");
        check(R"(global n hi{n↑} while i<3{i↑ hi} b↑ hi print b print n f a ↓,r ↑{r=a+1} b↑f(1) print b b↑ f(1,b) print b c←f(4) print c print 1→←f(1))", R"(1
4
3
2
5
1,2
)");
        check(R"(f a ↓,r ↑{r=a+1} while f(i)<4{i↑} print i if f(i)=4{print "y"} while j:0→f(1){print j} f=3 f↑ print f+f(f))", R"(3
y
0
1
9
)");
        check(R"(f a ↓,s ↓,r ↑{if a>0{f(a-1,s+a,r)} else{r=s}} f(300,0,t) print t)", R"(45150
)");
        check(R"(print f(2)[1].k f a ↓,r ↑{r=[0,{"k":a}]})", R"(2
)");
        // global
        check(R"(dog{a↑↑ print a} a={1} dog() print a)", R"(0
{1}
)");
        check(R"(a={1} global a dog{a↑↑} dog() print a)", R"({{,},{1}}
)");
        check(R"(global a↑ print a f{a↑} f f print a)", R"(1
3
)");
        check(R"(f{a↑ print a} f f global a f print a g{a↑} g print a)", R"(1
1
1
0
1
)");
        check(R"(f{global n↑ print n} g{global n↑ n↑ print n} n=100 global n f f g g print n)", R"(1
1
2
2
100
)");
        check(R"(global a=5 f a ↓{a↑ print a} f(1) print a)", R"(2
5
)");
        check(R"(fact n ↓,r ↑{m=n if n<2{r=1} else{r=fact(n-1)*m}} print fact(10) print m)", R"(3628800
0
)");
        check(R"(next r ↑{global s global t=5 s↑t r=s} print next() print next() print s)", R"(5
10
0
)");
        check(R"(g r ↑{global n=0 n↑ r=n} if g(x);x=1{print x g(x) print x} print g())", R"(1
2
3
)");
        check(R"(global a.k=1 global b bind a f{a.k↑ b.z=2} f print a print b)", R"({"k":2,"z":2}
{"k":2,"z":2}
)");
        check(R"(sum n ↓,r ↑{while i<n{i↑ r=r+i}} print sum(10) print sum(10) print i h{sum(4,q) print q} h print q)", R"(55
55
0
10
0
)");
        check(R"(f k ↓{c↑ if k{global c↑k} print c} f(1) f(0) f(2) a=5 a= global b=2 print a f=1 print f)", R"(1
2
3
0
1
)");
        check(R"(f{x=1 {x:2,y:3}→o print o print o.x a=[7,8] i=1 print a.i} x="q" i=0 f)", R"({"1":2,"":3}
2
8
)");
        checkError(R"(f a ↑{global a↑})", R"(已是参数)");
        checkError(R"(global)", R"(应为变量)");
        checkError(R"(global print)", R"(应为变量)");
        checkError(R"(global f(1))", R"(应为变量)");
        check(R"(h{global a=0 a↑ print a} h h h print a)", R"(1
2
3
0
)");
        check(R"(f{global n↑ print n} g{global n↑ n↑ print n} n=100 f f g g print n)", R"(1
1
2
2
100
)");
        check(R"(h() h{global a=5 a↑ print a} h())", R"(6
7
)");
        check(R"(while k<4{k↑ if global n=10;n<13{n↑ print n} else{print "x"}} print n)", R"(11
12
13
x
0
)");
        check(R"(n=7 while k<3{k↑ if global n;n<2{n↑ print n} else if global m=n;m<9{m↑ print @m,n@}} print @n,m@)", R"(1
2
3,2
7,0
)");
        check(R"(while k<2{k↑ while global i=0;i<3{i↑ print i}} print i)", R"(1
2
3
0
)");
        check(R"(f k ↓{if x=k, global n=x;n<7{n↑ print @n,x@}} f(5) f(1) f(1) print n)", R"(6,5
7,1
0
)");
        check(R"(g{print a a↑} global a h{print a a↑} if global a=5;a{a↑ g() h() print a} print a)", R"(0
0
6
1
)");
        check(R"(f k ↓{if global n=0;true{n↑ if k>0{f(k-1)} print n}} f(3) f(0))", R"(4
4
4
4
5
)");
        check(R"(if global a=1, global b=2, c=a+b, a↑;c=3{print @a,b,c@} print @a,b,c@)", R"(2,2,3
0,0,0
)");
        check(R"(while j<2{j↑ while global t=2;0→t{print t t↑}})", R"(2
3
4
5
6
7
)");
        check(R"(c r ↑{global n=0 n↑ r=n} while k<3{k↑ if c(x);x{print x}} print c())", R"(1
2
3
4
)");
        check(R"(c r ↑{if global n=5;true{n↑ r=n}} if c(x);x{print x} print c())", R"(6
7
)");
        check(R"(f k ↓{if k{global a=3} print a a↑} f(0) f(0))", R"(3
4
)");
        check(R"(f{global a={k:1} global b bind a a.k↑ print b} f f)", R"({" ":1}
{"  ":1}
)");
        check(R"(global a=1 while i<3{i↑ if global a={"z":5};true{a.z↑ print a.z}} print a)", R"(6
7
8
1
)");

        check(R"(f{global a=g() print a a↑} g r ↑{global z=4 r=z z↑} f f print g())", R"(4
5
5
)");
        check(R"(if (global a=1;a){print a})", R"(1
)");
        check(R"(x=3 f{global a=x print a} f global x g{global a=x x=9 print a} g g)", R"(0
3
3
)");
        checkError(R"(f a ↓{if global a=1;a{}})", R"(已是参数)");
        checkError(R"(if global a{})", R"(须在 ';' 之前)");
        checkError(R"(while global 1;a{})", R"(应为变量)");
        checkError(R"(if b>0;global b{})", R"(语句的开头)");
        checkError(R"(print global)", R"(语句的开头)");
        checkError(R"(global=1)", R"(应为变量)");
        checkError(R"(f n ↓{f(n+1)} f(0))", R"(1:7 函数调用嵌套过深)");
        checkError(R"(print f(1))", R"(1:7 没有定义函数 'f')");
        checkError(R"(f a ↓{} print f(1))", R"(没有输出参数)");
        checkError(R"(f a ↑{} f(1))", R"(必须是变量)");
        checkError(R"(f a ↓{} f(1,2))", R"(需要 1 个参数)");
        checkError(R"(f a ↓,b ↑{} f(1,2,3))", R"(省略输出参数时为 1 个)");
        checkError(R"(if true{f{}})", R"(函数不能定义在 while、if)");
        checkError(R"(g{f{}} f())", R"(没有定义函数 'f')");
        checkError(R"(f a{})", R"('↓')");
        checkError(R"(f a ↓{} f b ↓{})", R"(已定义)");
        checkError(R"(f a ↓,a ↑{})", R"(重复)");
        checkError(R"(f a ↓{
print 1/a}
f(0))", R"(2:8 除数为0)");
        checkError(R"(f a ↓{} f)", R"(此处应为)");
        checkError(R"(f{a↑)", R"('}')");
    }

    void testStructs() {
        check(R"(struct j{a ↑;b ↓;} x=j() x.a=5 print x print x.a)", R"(j{a:5}
5
)");
        check(R"(struct j{a ↑;b ↓;} struct p↑j{a↑{print "p"}} x=p() x.a() x.a=3 print x)", R"(p
p{a:3}
)");
        checkError(R"(struct j{a ↑;b ↓;} x=j() print x.b)", R"('b' 是结构体 j 的私有变量)");
        checkError(R"(struct j{a ↑;b;} x=j() x.b=1)", R"('b' 是结构体 j 的私有变量)");
        check(R"(struct j{
    a ↑=1
    b=5
    ↑ inc{b↑ a↑b}
    ↑ get r ↑{r=b}
    ↑ add x ↓,y ↓,r ↑{b=b+x+y r=b}
}
x=j() x.inc() x.inc() print x print x.get() print x.add(1,2)*2 x.add(1,2,z) print z y=x y.inc() print @x.get(),y.get()@ print x==y y=x print x==y)", R"(j{a:14}
7
20
13
13,14
false
true
)");
        check(R"(struct animal{name ↑="?" ↑ sound r ↑{r="..."} ↑ speak{print name+": "+sound()}}
struct dog↑animal{sound↑ r ↑{r="wang"}}
struct puppy↑dog{sound↑ r ↑{r=dog.sound()+"!"} age ↑=1}
for={,} a=[animal(),dog(),puppy()] a[1].name="d" a.2.name="p" while i:0→3{a[i].speak()} print a[2] print a)", R"(?: ...
d: wang
p: wang!
puppy{name:"p",age:1}
[animal{name:"?"},dog{name:"d"},puppy{name:"p",age:1}]
)");
        checkError(R"(struct j{b=5 m{print "m"} ↑ run{m()} ↑ n{m b↑ print b}} struct p↑j{m↑{print "pm"} ↑ go{run()}} x=p() x.go() x.run() x.n() x.m())", R"('m' 是结构体 j 的私有函数)");
        checkError(R"(struct j{b=5} struct p↑j{↑ get r ↑{r=b}})", R"('b' 是基结构体 j 的私有变量)");
        checkError(R"(struct j{m{}} struct p↑j{↑ go{m()}})", R"('m' 是基结构体 j 的私有函数)");
        checkError(R"(struct j{↑ m{}} struct p↑j{↑ m{}})", R"(基结构体中已有函数 'm'，重写时写作 'm↑{...}')");
        checkError(R"(struct j{↑ m{}} struct p↑j{k↑{}})", R"(没有可以重写的函数 'k'；公有函数写作 '↑ k{...}')");
        checkError(R"(struct j{a↑;})", R"(名字与 '↑' 之间要有空格，如 a ↑；'a↑{...}' 是重写基结构体的函数 a)");
        check(R"(struct j{a↓;↑ b} print j())", "j{b:0}\n");
        checkError(R"(struct j{a ↑,b ↓,c} x=j() print x x.z=1)", R"(结构体 j 没有变量 'z')");
        check(R"(struct j{a ↑=1 ↑ set a ↓{print a} ↑ same o ↓,r ↑{r=b==o.b} b=3 ↑ bump{b↑}} x=j() y=j() x.set(9) print x.a print x.same(y) y.bump() print x.same(y))", R"(9
1
true
false
)");
        check(R"(struct n{v ↑;next ↑=none} a=n() b=n() b.v=2 a.next=b a.next.next=n() a.next.v↑ print a print b json q{a} print q)", R"(n{v:0,next:n{v:3,next:n{v:0,next:none}}}
n{v:2,next:none}
n{v:0,next:n{v:3,next:n{v:0,next:none}}}
)");
        check(R"(struct c{n ↑ ↑ inc{n↑}} x=c() if x.inc(), y=x.n;y=1{print x.n x.inc() print x.n} print x.n)", R"(1
2
0
)");
        check(R"(struct c{n ↑ ↑ inc{n↑} ↑ t{if inc();n=1{print n} print n while n=5;n<7{n↑ print n} print n}} x=c() x.t())", R"(1
0
6
7
0
)");
        checkError(R"(struct c{↑ id r ↑{global k=0 k↑ r=k} ↑ bad{global z=id()}} x=c() y=c() print x.id() print y.id())", R"(global 语句在声明时执行，还没有实例，不能调用结构体的函数 'id')");
        check(R"(struct c{↑ id r ↑{global k=10 k↑ r=k}} x=c() y=c() print x.id() print y.id() print k)", R"(11
12
0
)");
        check(R"(struct p{x ↑ y ↑} a=p() b=p() b.x=9 a←→b print a print b a= print a c=[a,b] c←←←b print c s={a,b,b} print s)", R"(p{x:9,y:0}
p{x:0,y:0}
p{x:0,y:0}
[p{x:0,y:0},p{x:0,y:0},p{x:0,y:0}]
{p{x:0,y:0}}
)");
        check(R"(struct p{x ↑ ↑ v r ↑{r=x}} a=p() a.x=4 b=1 b↑a.v() print b b↑ a.v() )", R"(5
)");
        checkError(R"(struct p{x ↑ ↑ v r ↑{r=x}} a=p() a.x=4 b=1 b↑a.v()↑)", R"(箭头链中间的各项必须是变量)");
        check(R"(struct p{x ↑=2 ↑ v r ↑{r=x} ↑ me o ↑{o=j2()}} struct j2{q ↑=[1,2]} a=p() b=a.v()+a.v()**2 print b print a.me().q.1 if a.v()=2{print "ok"} while a.v()<4{a.x↑} print a.x print p().v())", R"(6
2
ok
4
2
)");
        check(R"(struct p{x ↑ y ↑} a=p() a.x bind k k=7 print a b=a k=8 print a print b a.y bind a.x a.x↑ print @a.y,k@)", R"(p{x:7,y:0}
p{x:8,y:0}
p{x:7,y:0}
1,8
)");
        check(R"(struct p{k ↑=[1,2,3] i ↑=1 ↑ g r ↑{r=k.i} ↑ h{k.i=9 k←←←4 {i:5}→o print o}} a=p() print a.g() a.h() print a)", R"(2
{"1":5}
p{k:[1,9,3,4],i:1}
)");
        checkError(R"(struct p{a ↑ ↑ m r ↑,q ↓{r=q}} x=p() x.m(1,2))", R"(输出参数 'r' 处必须是变量)");
        checkError(R"(struct p{a ↑ ↑ m r ↑,q ↓{r=q}} x=p() x.m(w,2) print w print x.m(3) x.m(1,2,3))", R"(函数 'm' 需要 2 个参数，省略输出参数时为 1 个)");
        checkError(R"(x=5 x.m())", R"(只有结构体才能调用 '.m()'，这里是整数)");
        checkError(R"(struct p{a ↑ ↑ m{}} x=p() print x.m())", R"(函数 'm' 没有输出参数，不能作为值)");
        checkError(R"(struct p{a ↑} x=p() x.a())", R"(结构体 p 的 'a' 是变量，不是函数)");
        checkError(R"(struct p{a ↑} x=p() x.q())", R"(结构体 p 没有函数 'q')");
        checkError(R"(struct p{a ↑} x=p() x[0]=1)", R"(结构体 p 的变量应写作 '.名字')");
        checkError(R"(struct p{a ↑} x=p() x."a"=1)", R"(结构体 p 的变量应写作 '.名字')");
        checkError(R"(struct p{a ↑} x=p() x↑)", R"(无法对结构体和整数进行算术运算)");
        checkError(R"(struct p{a ↑} x=p() if x{})", R"(条件不能是结构体)");
        checkError(R"(struct p{a ↑} p(1))", R"(建立结构体写作 p()，不带参数)");
        checkError(R"(struct p{a=p()} p())", R"(函数调用嵌套过深)");
        check(R"(struct p{a ↑ ↑ r{if a<200{a↑ r()} }} x=p() x.r() print x.a)", R"(200
)");
        checkError(R"(if true{struct p{}})", R"(结构体不能定义在 while、if)");
        checkError(R"(struct p↑q{})", R"('↑' 后应为已定义的结构体)");
        checkError(R"(struct p{a ↑ a ↓})", R"(变量 'a' 重复)");
        checkError(R"(struct p{} struct p{})", R"(结构体 'p' 已定义)");
        checkError(R"(p{} struct p{})", R"('p' 已是函数的名字)");
        checkError(R"(struct=1)", R"(struct 后应为结构体的名字)");
        check(R"(struct p{x ↑ ↑ s{x bind y y=3 y↑}} a=p() a.s() a.s() print a print y)", R"(p{x:4}
0
)");
        check(R"(struct p{x ↑ k ↑} a=p() a.k bind a print a b=a a= print b)", R"(0
0
)");
        check(R"(global t t=1 struct p{t ↑ ↑ u{t↑ g↑} } global g a=p() a.u() a.u() print @t,g,a.t@ )", R"(1,0,2
)");
        check(R"(struct p{x ↑ ↑ k{x=o.x o=0 x↑ print x}} global o o=p() struct q{↑ r{o=0 print n n↑ print n} n=5} o=q() o.r() print o)", R"(5
6
0
)");
        check(R"(struct 点{横 ↑ 纵 ↑ ↑ 移 甲 ↓,乙 ↓{横=横+甲 纵=纵+乙}} a=点() a.移(3,4) print a)", R"(点{横:3,纵:4}
)");
        check(R"(struct p{a ↑=5;b ↑ =6;c =7
 d
 ↑ e x ↓ {print x}
 ↓ f{print c}
 ↑ g(x ↓,r ↑){r=x*c f()}}
x=p() print x x.e(1) print x.g(2))", R"(p{a:5,b:6}
1
7
14
)");
        check(R"(struct c{n ↑ ↑ inc{n↑}} x=c() if x.inc(), y=x.n;y=1{print x.n x.inc() print x.n} print x.n)", R"(1
2
0
)");
        check(R"(struct c{n ↑ ↑ inc{n↑} ↑ t{if inc();n=1{print n} print n while n=5;n<7{n↑ print n} print n}} x=c() x.t())", R"(1
0
6
7
0
)");
        check(R"(struct c{k ↑=d() ↑ t{if k.inc();k.n=1{print k.n k.inc() print k.n} print k.n}} struct d{n ↑ ↑ inc{n↑}} x=c() x.t())", R"(1
2
0
)");
        checkError(R"(struct p{a ↑ ↑ m{}} x=p() print x.m())", R"(函数 'm' 没有输出参数，不能作为值)");
        check(R"(struct p{a ↑ ↑ r{if a<200{a↑ r()} }} x=p() x.r() print x.a)", R"(200
)");
        check(R"(struct p{x ↑ ↑ s{x bind y y=3 y↑}} a=p() a.s() a.s() print a print y)", R"(p{x:4}
0
)");
        check(R"(global t t=1 struct p{t ↑ ↑ u{t↑ g↑} } global g a=p() a.u() a.u() print @t,g,a.t@ )", R"(1,0,2
)");
        check(R"(struct p{x ↑ ↑ k{x=o.x o=0 x↑ print x}} global o o=p() o.k() print o)", R"(1
p{x:1}
)");
        check(R"(global o struct p{x ↑ ↑ k{x=o.x o=0 x↑ print x}} o=p() o.k() print o)", R"(1
0
)");
        check(R"(struct p{a b ↑ c;↑ d{print a b=3 a↑} e x ↓{print x} ↑ f x ↓{e x}} x=p() x.d() x.d() x.f(8) print x)", R"(0
1
8
p{b:3}
)");
        check(R"(struct p{x ↑ y ↑} f o ↑,s ↓{o.x=o.x+s o.y↑} a=p() f(a,3) f a,4 print a b=a b.x↑ print a.x print b.x x=9 f(b,b.x) print b print b.x→←b.y)", R"(p{x:7,y:2}
7
8
p{x:16,y:3}
16,3
)");
        check(R"(struct p{v ↑} a=p() json k{"p":a} k.p.v=4 print k print a k.p.v bind z z=6 print k print {,}=={a})", R"({"p":p{v:4}}
p{v:0}
{"p":p{v:6}}
false
)");
        check(R"(struct p{v ↑=@1,2@ ↑ w{v=@3,4@ print v}} a=p() print a a.w() print a a.v=@5,6@ print a.v)", R"(p{v:@1,2@}
3,4
p{v:@3,4@}
5,6
)");
        check(R"(struct s{items=[] ↑ push x ↓{items←←←x} ↑ pop r ↑{r=items.0 items→→→r} ↑ size n ↑{while i<3{i↑} n=i}} q=s() q.push(5) q.push("a") print q.pop() print q.pop() print q print q.size())", R"(5
a
s{}
3
)");
        check(R"(struct a{↑ run{print "a"} ↑ call{run}} struct b↑a{run↑{a.run() print "b"}} struct c↑b{run↑{b.run() print "c"}} x=c() x.call() y=x y=a() y.run())", R"(a
b
c
a
)");
        check(R"(struct a{↑ f n ↓,r ↑{if n<2{r=1} else{r=f(n-1)*n}}} print a().f(10) x=a() print x.f(5)+x.f(3) print [x.f(3),x.f(4)] if x.f(3)>5{print "y"})", R"(3628800
126
[6,24]
y
)");
        check(R"(struct p{x ↑ ↑ m y ↓{while x<y{x↑} print x}} a=p() while x=a;i<2{i↑ x.m(i*2)} print x print a)", R"(2
4
0
p{x:0}
)");
        check(R"(struct p{x ↑ ↑ m{global c=[] c←←←x print c x↑}} a=p() b=p() a.m() b.m() a.m())", R"([0]
[0,0]
[0,0,1]
)");
        check(R"(struct p{a={k:1} b ↑=a} print p())", R"(p{b:{"":1}}
)");
        check(R"(struct p{a ↑ ↑ m{a.k=5 z=a print z}} x=p() x.a={"k":1} x.m() x= print x)", R"({"k":5}
p{a:{}}
)");
        check(R"(struct p{a ↑ ↑ m{b=1}} struct q↑p{b ↑=2 m↑{p.m() print b}} x=q() x.m())", R"(2
)");
        checkError(R"(struct p{m{}} struct q↑p{↑ go{p.m()}})", R"('m' 是基结构体 p 的私有函数)");
        checkError(R"(struct p{↑ go{p.zz()}})", R"(结构体 p 没有函数 'zz')");
        checkError(R"(struct p{global a=1})", R"(global 不能用于结构体的变量)");
        checkError(R"(struct p{print 1})", R"(此处应为结构体的成员)");
        checkError(R"(struct p{a ↑ 5})", R"(此处应为结构体的成员)");
        check(R"(struct p{struct q{a ↑=1}} print p.q())", "q{a:1}\n");
        check(R"(struct p{↑ f r ↑{struct q{a ↑=1} r=q()}} x=p() print x.f())", "q{a:1}\n");
        check(R"(struct p{a ↑ ↑ run{x=5 y=a}} x=p() x.run() print @x,y@)", R"(p{a:0},0
)");
        check(R"(struct p{a ↑=1 b ↑=a+1 c ↑=b*2} print p() )", R"(p{a:1,b:2,c:4}
)");
        checkError(R"(struct p{↑ r{r()}} x=p() x.r())", R"(函数调用嵌套过深)");
        check(R"(struct p{v ↑=@1,2@ ↑ w{v=@3,4@ @5,6@→@v,z@ print v v=@7,8@}} f o ↑{o=@1,2@} a=p() print a a.w() print a f(a.v) print a)", R"(p{v:@1,2@}
5
p{v:@7,8@}
p{v:@1,2@}
)");
        check(R"(struct p{x ↑ ↑ swap{@1,2@→q q←→x print x f(x) print x}} f o ↑{o=@3,4@} a=p() a.swap() print a)", R"(1,2
3,4
p{x:@3,4@}
)");
        check(R"(struct p{x ↑ ↑ m x ↓{y=x print y}} a=p() a.m(5) print a)", R"(5
p{x:0}
)");
        check(R"(struct p{x ↑} print p() == p() a=p() a.x=1.0 b=p() b.x=1 print a==b s={a,b} print s)", R"(true
true
{p{x:1.0}}
)");
        check(R"(print q() struct q{x ↑=3})", R"(q{x:3}
)");
    }

    void testSteps() {
        // 枚举的下一项和上一项，首尾相接
        check("enum h{Dog,Cat=5,Pig} a=h.Dog a↑ print a a↑ print a a↑ print a a↓ print a print a↓ print int(a)", "h.Cat\nh.Pig\nh.Dog\nh.Pig\nh.Cat\n5\n");
        check("enum{A,B,C} print A↑ print A↓ a=C b=A print @a↑,b↓@ print a↓b↓ x=[A] x[0]↑ print x", "B\nC\nA,C\nC,B\n[B]\n");
        check("enum{A,B} a=A while i:0→3{a↑} print a enum{Z} print Z↑ if B↓=A{print 1}", "B\nZ\n1\n");
        checkError("enum h{A,B} a=h.A↑1", "");
        // 集合再套一层
        check("a={1,2} a↑ print a a↑ print a b={3} print b↑{4} print b↑ print {,}↑ print len(b)", "{{1,2}}\n{{{1,2}}}\n{3,4}\n{{3,4}}\n{{,}}\n1\n");
        check("a={1} b=a↑; a←←←2 print @a,b@ c={1} d=c↑ print d=={{1}} print c↑↑", "{{1},2},{{1}}\ntrue\n{{,},{{1}}}\n");
        check("a={1} b={2} a↑b↑ print @a,b@", "{{1}},{{2}}\n");
    }

    void testLowerings() {
        check(R"~(a=12 print a↓ print a↓↓3 print a↓↓2 print 5↓↓↓125 print 2↓↓↓↓65536 print 2↓↓↓↓17 print 3↓↓ print 2↓↓↓↓↓5 a↓↓4 print a print 7↓2
print 10↓↓↓1000 print 2↓↓↓10 print a↓↓↑)~", R"~(11
3.6666666666666665
1.8333333333333333
3.0
4
3
3
2
0.4583333333333333
5
3.0
3.3219280948873626
1.4583333333333333
)~");
        check(R"~(a=7 a↓b print a)~", R"~(7
)~");
        checkError(R"~(a=0 b=5 b↓↓a)~", R"~(1:10 除数为0)~");
        checkError(R"~(print 1↓↓↓5)~", R"~(1:8 对数的底必须是不为1的正数，真数必须是正数)~");
        checkError(R"~(print 2↓↓↓0)~", R"~(1:8 对数的底必须是不为1的正数，真数必须是正数)~");
        checkError(R"~(print 1↓↓↓↓5)~", R"~(1:8 四个以上的 '↓' 要求左侧是大于1的整数，右侧是正整数)~");
        checkError(R"~(print 2↓↓↓↓1.5)~", R"~(1:8 四个以上的 '↓' 要求左侧是大于1的整数，右侧是正整数)~");
        checkError(R"~(a="x" a↓↓2)~", R"~(1:8 字符串不支持连续的 '↓')~");
        check(R"~(print @8,27@↓↓2)~", R"~(4.0,13.5
)~");
        check(R"~(print 0.5↓↓↓8)~", R"~(-3.0
)~");
        check(R"~(a=2 b=8 a↓↓↓b print a)~", R"~(3.0
)~");
        check(R"~(print log(8,2) print log(100,10) print log(27,3) print log(1,10) print round(cbrt(27),9) print cbrt(-8) print cbrt(0) print round(cbrt(2),9) print round(cbrt(-27),9))~", R"~(3.0
2.0
3.0
0.0
3.0
-2.0
0.0
1.25992105
-3.0
)~");
        checkError(R"~(print log(0,2))~", R"~(1:7 对数的底必须是不为1的正数，真数必须是正数)~");
        checkError(R"~(print log(8,1))~", R"~(1:7 对数的底必须是不为1的正数，真数必须是正数)~");
        checkError(R"~(print log("a",2))~", R"~(1:7 参数应为数字，不能是字符串)~");
        checkError(R"~(a={1,2} a↓↓{1})~", R"~(1:10 无法对集合和集合进行算术运算)~");
        check(R"~(a↑↑2=5 a↑a↑=1 print variable(a↑a) print variable(a↑a↑a) b↑↑3=2 print variable(b↑b↑↑2) print variable(b↑↑2↑b) print variable(b↑b↑b) c↑↑1=9 print c d↑↑↑2=4 print variable(d↑↑d) print variable(d↑↑d↑↑1))~", R"~(5
0
2
2
2
9
4
4
)~");
    }

    void testEnums() {
        check(R"~(enum h{Dog,Cat} h j=h.Dog print j print j==h.Dog print j==h.Cat h k print k print int(h.Cat) print h.Dog<h.Cat print type(j)
if j=h.Dog{print "dog"} x=[h.Dog,{"a":h.Cat}] print x b={h.Dog,h.Cat,h.Dog} print b)~", R"~(h.Dog
true
false
h.Dog
1
true
h
dog
[h.Dog,{"a":h.Cat}]
{h.Dog,h.Cat}
)~");
        check(R"~(enum {Dog,Cat=5,Pig} a=Pig print a print int(Pig) o={"6":3} print o[Pig] c←Cat print c 5→d print d
f{x=Cat print x} f)~", R"~(Pig
6
3
Cat
5
Cat
)~");
        checkError(R"~(enum h{A,B} h j=3)~", R"~(1:15 应为枚举 h 的一项，不能是整数)~");
        checkError(R"~(enum h{A,B} j=h.C)~", R"~(1:17 枚举 h 中没有 'C')~");
        checkError(R"~(enum h{A,B} h=3)~", R"~(1:13 'h' 是枚举，应写作 h.A)~");
        checkError(R"~(enum{A,B} A=3)~", R"~(1:11 'A' 是枚举中的一项，不能作变量)~");
        checkError(R"~(enum{A,B} print A+1)~", R"~(枚举不能参与算术运算)~");
        checkError(R"~(enum{A,B} if A{print 1})~", R"~(1:14 条件不能是枚举)~");
        checkError(R"~(enum{A,B} A)~", R"~(1:12 此处应为 '='、'↑'、'↓' 或其他运算符)~");
        check(R"~(if h=1{} enum h{A}
if h j=h.A;j=h.A{print j} while global h k=h.A,i=0;i<2{i↑ print k})~", R"~(h.A
h.A
h.A
)~");
        check(R"~(enum h{A,B} json z{"q":h.B} print z y=z.q print y==h.B z.q=h.A print z a←h.B print a b=1 b←→a print b @h.A,2@→@m,n@ print m print n)~", R"~({"q":h.B}
true
{"q":h.A}
h.B
h.B
h.A
2
)~");
        check(R"~(enum h{A,B} f x ↓,r ↑{r=x==h.B} print f(h.B) a=[] a←←←h.B print a print a[h.A])~", R"~(true
[h.B]
h.B
)~");
        checkError(R"~(enum{})~", R"~(1:5 枚举至少要有一项)~");
        checkError(R"~(enum h{A,A})~", R"~(1:10 枚举中的 'A' 重复)~");
        checkError(R"~(enum h{A=1.5})~", R"~(1:10 枚举的值必须是整数)~");
        checkError(R"~(enum h{A} enum h{B})~", R"~(1:16 'h' 已是枚举的名字)~");
        checkError(R"~(enum{A} f A ↓{})~", R"~(1:11 'A' 是枚举中的一项，不能作变量)~");
        checkError(R"~(enum h{A} struct h{})~", R"~(1:18 'h' 已是枚举的名字)~");
        check(R"~(enum h{A,B=0} print h.A==h.B)~", R"~(true
)~");
        check(R"~(enum h{A} enum g{A} print h.A==g.A print h.A==0)~", R"~(false
false
)~");
        checkError(R"~(f a ↓{enum{a}})~", R"~(1:12 'a' 已是参数)~");
        checkError(R"~(enum h{A} print h)~", R"~(1:17 'h' 是枚举，应写作 h.A)~");
        checkError(R"~(enum h{A=h})~", R"~(1:10 枚举 'h' 还没有定义完)~");
        checkError(R"~(enum h{A=9223372036854775807,B})~", R"~(1:30 枚举的值超出64位范围)~");
        checkError(R"~(enum h{A} h())~", R"~(1:11 'h' 是枚举，不能调用)~");
        checkError(R"~(enum h{A} json h{1})~", R"~(1:16 'h' 是枚举，应写作 h.A)~");
        checkError(R"~(struct p{x ↑} struct q↑p{} p a=q() print a p b=5)~", R"~(1:46 应为结构体 p，不能是整数)~");
        check(R"~(enum h{A} global h x=h.A f{print x} f)~", R"~(h.A
)~");
        check(R"~(f{enum{A,B} print B} f print B)~", R"~(B
0
)~");
        checkError(R"~(enum h{A} h x.y=h.A)~", R"~(1:16 带类型的声明中应为变量名)~");
        checkError(R"~(enum h{A} h x bind y)~", R"~(1:15 带类型的声明只能用 '=' 赋值)~");
        check(R"~(enum h{A,B} x=[5,6] print x[h.B])~", R"~(6
)~");
    }

    // 可见性写在左侧、无名结构体、结构体中的元组
    void testMembers() {
        check("struct l{\n↑\na\nb\nc{}\n↑\nh↓\n}\nx=l() x.a=1 x.c() print x", "l{a:1,b:0}\n");
        checkError("struct l{\n↑\na\n↑\nh↓\n}\nx=l() x.h=1", "'h' 是结构体 l 的私有变量");
        checkError("struct l{\n↑\na\n↑\nh{}\n}\nx=l() x.h()", "'h' 是结构体 l 的私有函数");
        checkError(R"(struct j{↑ a h↑{}})", "没有");
        checkError(R"(struct j{a ↑{}})", "函数的可见性写在左侧，如 ↑ a{...}");
        checkError(R"(f x↓{})", "参数与 '↓' 之间要有空格，如 x ↓");
        checkError(R"(f x↑{})", "参数 'xx' 后应为 '↓'（输入）或 '↑'（输出）");
        check(R"(f x↑ ↓{print xx} f(3))", "3\n");
        check(R"(g=struct{↑ a=1 ↑ get r ↑{r=a+b} b=2} x=g() print x print x.get() h=struct↑g{↑ c=3} print h())",
              "g{a:1}\n3\nh{a:1,c:3}\n");
        checkError(R"(print struct{a})", "没有名字的结构体只能写作 名字=struct{...}");
        check(R"(struct p{t ↑} a=p() a.t=@1,2@ a.t↑ print a s={"k":a} print s b=[a.t] print b)",
              "p{t:@2,3@}\n{\"k\":p{t:@2,3@}}\n[[2,3]]\n");
    }

    void testMeta() {
        const std::string g = "g=struct{\n↑\na\nb\nc j ↓{a=j print \"c\"}\n↑\nh ↓\n}\nk=meta{g} ";
        check(g + R"(z bind k.member("a") z↑↑ print z f bind k.member("c") f.call(5) print z f.call("j"=6) print k.member("a"))",
              "0\nc\n5\nc\n6\n");
        check(g + R"(f bind k.member("c") print(f.name()) json j=f.form() print(j) print k print f print k.name() print type(k))",
              "c\n{\"name\":\"c\",\"public\":true,\"params\":{\"j\":\"↓\"}}\nmeta{g}\nmeta{g.c}\ng\nmeta\n");
        check(R"(struct p{↑ a} struct q↑p{b} print meta{q}.form())",
              "{\"name\":\"q\",\"base\":\"p\",\"members\":{\"a\":{\"public\":true},\"b\":{\"public\":false}}}\n");
        check(R"(struct p{↑ v=1;↑ sub a ↓,b ↓,s ↑{s=a-b}} x=p() k=meta{x} v bind k.member("v") v=7 print x f=k.member("sub")
print f.call(5,2) print f.call("b"=5,"a"=1) f.call(9,"s"=w,"b"=1) print w print x.sub("b"=1,"a"=3))",
              "p{v:7}\n3\n-4\n8\n2\n");
        check(R"(struct p{a=1 ↑ see{print meta{p}.member("a")}} p().see())", "1\n");
        checkError(g + R"(k.member("h"))", "'h' 是结构体 g 的私有成员");
        checkError(g + R"(k.member("zz"))", "结构体 g 没有成员 'zz'");
        checkError(g + R"(k.member("c").call("x"=1))", "函数 'c' 没有参数 'x'");
        checkError(g + R"(k.member("c").call("j"=1,"j"=2))", "参数 'j' 重复");
        checkError(g + R"(k.member("c").call())", "'c'");
        checkError(R"(print meta{5})", "meta{} 中应为结构体，不能是整数");
        checkError(R"(f a ↓{} f("a"=1))", "按名字传入参数只能用于");
    }

    void testNested() {
        check(R"~(dog a ↓,r ↑{sq x ↓,y ↑{y=x*x} sq(a,r) r↑} print dog(5))~", R"~(26
)~");
        check(R"~(dog{global n=10 inc{n↑} inc inc print n} dog dog)~", R"~(12
14
)~");
        check(R"~(global g=1 dog{inner{g↑ } inner print g} dog dog print g)~", R"~(2
3
3
)~");
        check(R"~(dog{t=5 inner{print t} inner print t} dog)~", R"~(0
5
)~");
        check(R"~(dog{fact n ↓,r ↑{if n<2{r=1}else{r=n*fact(n-1)}} print fact(5)} dog)~", R"~(120
)~");
        checkError(R"~(dog{inner{}} inner())~", R"~(1:14 没有定义函数 'inner')~");
        check(R"~(dog r ↑{struct p{x ↑=1 enum c{R,G} col ↑=c.G} r=p()} q=dog() print q print q.x)~", R"~(p{x:1,col:c.G}
1
)~");
        check(R"~(struct p{struct q{z ↑=4 ↑ get r ↑{r=z}} enum c{R,G} in ↑ c k ↑=c.G q v ↑ ↑ show{helper{print in print k} in=3 helper print v.get()}}
a=p() a.show() print a b=p.q() print b.get() p.q d print d p.c e=p.c.G print e print p.c.R struct w↑p{t ↑=c.R} print w() struct u↑p.q{y ↑=1} print u() p.q m=u() print m)~", R"~(3
c.G
4
p{in:3,k:c.G,v:q{z:4}}
4
q{z:4}
c.G
c.R
w{in:0,k:c.G,v:q{z:4},t:c.R}
u{z:4,y:1}
u{z:4,y:1}
)~");
        checkError(R"~(struct p{p n ↑})~", R"~(1:12 'n' 会使结构体无限地包含自身；去掉类型即可，它最初是 0)~");
        checkError(R"~(struct p{struct q↑p{}})~", R"~(1:19 结构体 'p' 还没有定义完，不能继承它)~");
        check(R"~(struct p{enum{Red,Blue} c ↑=Red} print p.Blue a=p() print a.c==p.Red)~", R"~(Blue
true
)~");
        checkError(R"~(struct p{x ↑ ↑ m{f{x↑} struct i{↑ g{f}} t=i() t.g()}} a=p() a.m())~", R"~(1:37 函数 'f' 属于结构体 p 的实例，不能在另一个结构体中调用)~");
        checkError(R"~(if true{enum a{B}})~", R"~(1:9 枚举不能定义在 while、if 中)~");
        checkError(R"~(if true{f{print 1}})~", R"~(1:9 函数不能定义在 while、if 的 '{}' 中)~");
        checkError(R"~(f{g{print 1} g{}})~", R"~(1:14 函数 'g' 已定义；若是调用，请写成 g(...))~");
        check(R"~(f{g{print 1} g} g{print 2} f g)~", R"~(1
2
)~");
        check(R"~(f{global a=1 g{global a=5 print a} g print a} f)~", R"~(5
1
)~");
        check(R"~(f a ↓{global b=a g{print b} g} f(3))~", R"~(0
)~");
        check(R"~(global a=7 f a ↓{g{print a} g} f(3))~", R"~(0
)~");
        check(R"~(f{g{h{print "deep"} h} g} f)~", R"~(deep
)~");
        checkError(R"~(struct p{x ↑ q{} struct q{}})~", R"~(1:25 'q' 已是结构体的成员)~");
        checkError(R"~(struct p{struct q{} q ↑})~", R"~(1:21 'q' 已是结构体的名字)~");
        checkError(R"~(struct p{enum c{A} c() })~", R"~(1:20 'c' 是枚举，应写作 c.A)~");
        check(R"~(struct p{x ↑=1 ↑ m r ↑{x=9 m r ↑{r=x+1} r=m()}} a=p() print a.m())~", R"~(10
)~");
        check(R"~(struct a{struct b{struct c{v ↑=3}}} print a.b.c() a.b.c z z.v↑ print z)~", R"~(c{v:3}
c{v:4}
)~");
        check(R"~(struct p{a ↑ m{} })~", R"~()~");
        checkError(R"~(struct s{x=1} struct t{s y ↑=5} t())~", R"~(1:26 应为结构体 s，不能是整数)~");
        check(R"~(f{struct p{x ↑=1 ↑ up{global k=3 x↑k}} a=p() a.up() a.up() print a} f)~", R"~(p{x:7}
)~");
    }

    // 用 rp 写成的标准库，在 Library 目录中
    void testRpLibrary() {
        check(R"~(print lcm(4,6) print fact(10) print perm(5,2) print comb(5,2) print comb(3,5) print comb(60,30) print powmod(2,100,1000000007) print isprime(97) print isprime(1) print isprime(2) print isprime(91) print primes(30) print factors(360) print factors(97) print fib(0) print fib(1) print fib(10) print fib(92) print pi() print sign(-3) print floor(-2.5) print ceil(2.1) print round(0.49999999999999994) print round(2.675,2) print clamp(5,1,3) print deg(pi()) print hypot(3,4) print divmod(17,5)
print tobase(255,2) print tobase(-255,16) print hex(0) print bin(5) print frombase("ff",16) print frombase("-1010",2) print tobase(-9223372036854775807-1,2))~", R"~(12
3628800
20
10
0
118264581564861424
976371285
true
false
true
false
[2,3,5,7,11,13,17,19,23,29]
[2,2,2,3,3,5]
[97]
0
1
55
7540113804746346429
3.141592653589793
-1
-3
3
0
2.68
3
180.0
5.0
3,2
11111111
-ff
0
101
255
-10
-1000000000000000000000000000000000000000000000000000000000000000
)~");
        check(R"~(print title("hello big world") print ltrim("  a ")+"|" print rtrim(" a  ")+"|" print trim(" \t\n")+"|" print split("a,,b",",") print split("",",") print split("  ") print split("aXXbXX","XX") print lines("a\nb\r\nc\n") print starts("hello","he") print ends("hello","lo") print ends("a","aaa") print padl(7,3,"0") print padr("a",3)+"|" print center("ab",7,"*") print isdigit("123") print isdigit("") print isalpha("aZ") print isspace(" \t") print format("{} + {} = {}",[1,"x",3.5])
print join(["a",1,[2,"b"]],",") print join([]) print join([1,2,3,4,5]) print replace("aaa","aa","b") print replace("你好你","你","我") print repeat("ab",5) print repeat("",5))~", R"~(Hello Big World
a |
 a|
|
["a","","b"]
[""]
[]
["a","b",""]
["a","b","c"]
true
true
false
007
a  |
**ab***
true
false
true
true
1 + x = 3.5
a,1,[2,"b"]

12345
ba
我好我
ababababab

)~");
        check(R"~(print capitalize("hello WORLD") print capitalize("你好ABC") print capitalize("") print capitalize("12ab") print swapcase("Hello World 123") print swapcase("你好aB") print swapcase(""))~", R"~(Hello world
你好abc

12ab
hELLO wORLD 123
你好Ab

)~");
        check(R"~(print range(5) print range(3,-1) print range(2,2) print fill(0,3) print fill([1,2],2) print slice([1,2,3,4],1,3) print slice([1,2,3],1) print slice("你好吗",1) print slice("abc",-2,2) print slice([1],5) print first([4,5]) print last([4,5]) print first([]) print concat([1],{2,3}) print reverse([1,[2],3]) print reverse("abc")
print find([1,2,3],2) print find("hello","l") print find("hello","z") print find("abc","") print find("aab","ab") print has([1,"a"],"a") print has({1,2},3) print has("abc","bc") print has({"a":1},"b") print count("banana","an") print count([1,2,1],1)
a=[5] a[-2]=1 print find(a,5) print slice(a,0) print find(a,1) print get(a,-2)
print max(3,8,5) print max([1,2.5]) print min("b","a") print max({3,9}) print max(7) print min([]) print sum([1,2,3.5]) print sum(@1,2@) print prod([2,3]) print mean([1,2]) print median([3,1,2]) print median([4,1,2,3]) print stdev([2,4,4,4,5,5,7,9]) print accumulate([1,2,3]))~", R"~([0,1,2,3,4]
[3,2,1,0]
[]
[0,0,0]
[[1,2],[1,2]]
[2,3]
[2,3]
好吗
ab
[]
4
5
none
[1,2,3]
[3,[2],1]
cba
1
2
none
0
1
true
false
true
false
2
2
0
[5]
-2
1
8
2.5
a
9
7
none
6.5
3
6
1.5
2.0
2.5
2.0
[1,3,6]
)~");
        check(R"~(print sort([3,1,2]) print sort(["b","a","ab"]) print sort({5,4}) print sort([]) p=[{"n":"x","a":3},{"n":"y","a":1},{"n":"z","a":3}] print sort(p,"a") print pluck(p,"n") print sort([[2,"b"],[1,"c"]],0) print unique([1,2,1,"a","a"]) print flatten([1,[2,[3]],{4}]) print chunk([1,2,3,4,5],2) print chunk("abcde",2) print zip([1,2,3],"ab") print transpose([[1,2,3],[4,5,6]]) print dot([1,2],[3,4]) print matmul([[1,2],[3,4]],[[5,6],[7,8]])
seed(1) s=shuffle(range(10)) print len(unique(s)) print sort(s) c=choice([1,2]) print c>0 r=random(5,7) print r>=5 print r<7
print get({"a":1},"a") print get({"a":1},"b") print get({"a":1},"b",9) print get([1,2],1) print get([1],5,0) print merge({"a":1,"b":2},{"b":3}) print pairs({"a":1,"b":[2]}) print object([["x",1],["y",[2]]]) print tally(["b","a","b"]) print tally("hello") print group(p,"a"))~", R"~([1,2,3]
["a","ab","b"]
[4,5]
[]
[{"n":"y","a":1},{"n":"x","a":3},{"n":"z","a":3}]
["x","y","z"]
[[1,"c"],[2,"b"]]
[1,2,"a"]
[1,2,[3],4]
[[1,2],[3,4],[5]]
["ab","cd","e"]
[[1,"a"],[2,"b"]]
[[1,4],[2,5],[3,6]]
11
[[19,22],[43,50]]
10
[0,1,2,3,4,5,6,7,8,9]
true
true
true
1
none
9
2
0
{"a":1,"b":3}
[["a",1],["b",[2]]]
{"x":1,"y":[2]}
{"a":1,"b":2}
{"e":1,"h":1,"l":2,"o":1}
{"3":[{"n":"x","a":3},{"n":"z","a":3}],"1":[{"n":"y","a":1}]}
)~");
        check(R"~(print tally("hello") p=[{"n":"x","a":3},{"n":"y","a":1},{"n":"z","a":3}] print group(p,"a")
struct m{↑ double x ↓,r ↑{r=x*2} ↑ odd x ↓,r ↑{r=x%2==1} ↑ add a ↓,b ↓,r ↑{r=a+b}} k=meta{m} f bind k.member("double") g bind k.member("odd") print map([1,2,3],f) print filter(range(6),g) print reduce([1,2,3],k.member("add"),0))~", R"~({"e":1,"h":1,"l":2,"o":1}
{"3":[{"n":"x","a":3},{"n":"z","a":3}],"1":[{"n":"y","a":1}]}
[2,4,6]
[1,3,5]
6
)~");
        check(R"~(print windows([1,2,3,4,5],2) print windows([1,2,3],3) print windows([1,2],5) print windows([1,2,3,4],4) print windows("abcd",2) print windows([],3)
struct e{↑ yes x ↓,r ↑{r=x%2==0}}
print partition([1,2,3,4,5],meta{e}.member("yes")) print partition([],meta{e}.member("yes")))~", R"~([[1,2],[2,3],[3,4],[4,5]]
[[1,2,3]]
[]
[[1,2,3,4]]
["ab","bc","cd"]
[]
[[2,4],[1,3,5]]
[[],[]]
)~");
        checkError(R"~(print windows([1,2],0))~", R"~(1:7 窗口的大小须大于 0)~");
        checkError(R"~(print windows([1,2],1.5))~", R"~(1:7 参数应为整数，不能是浮点数)~");
        check(R"~(print parse("{\"a\":[1,2.5,null,true,false,-3e2],\"b\":{},\"c\":[],\"d\":\"\\u4f60\\n\\ud83d\\ude00\\\"\"}") print parse(" 12 ") print parse("99999999999999999999") print parse("{\"a\":1,\"a\":2}") print parse("[[[]]]")
print pretty({"a":[1,"x",{}],"b":{"c":null},"d":[]}) print pretty("s") print parse(pretty([1,{"k":[2]}])))~", R"~({"a":[1,2.5,null,true,false,-300.0],"b":{},"c":[],"d":"你\n😀\""}
12
1e+20
{"a":2}
[[[]]]
{
    "a": [
        1,
        "x",
        {}
    ],
    "b": {
        "c": null
    },
    "d": []
}
"s"
[1,{"k":[2]}]
)~");
        check(R"~(print date(0) print date(1798085701) print date(1798085701,8) print date(-1) print clock(951782400) print timestamp(2026,12,23) print timestamp(2026,12,23,1,2,3) print date(timestamp(2000,2,29)) print leap(2000) print leap(1900) print date(-86400*365*2000))~", R"~(1970-01-01 00:00:00
2026-12-24 04:15:01
2026-12-24 12:15:01
1969-12-31 23:59:59
{"year":2000,"month":2,"day":29,"hour":0,"minute":0,"second":0,"weekday":2}
1797984000
1797987723
2000-02-29 00:00:00
true
false
0-29-05-01 00:00:00
)~");
        checkError(R"~(print timestamp(2026,2,30))~", R"~(1:7 日期不正确)~");
        check(R"~(print duration(0) print duration(59) print duration(60) print duration(90061) print duration(359999) print duration(86400))~", R"~(0秒
59秒
1分0秒
1天1时1分1秒
4天3时59分59秒
1天0时0分0秒
)~");
        checkError(R"~(duration(-1))~", R"~(1:1 时间不能是负数)~");
        checkError(R"~(print duration(1.5))~", R"~(1:7 参数应为整数，不能是浮点数)~");
        checkError(R"~(print parse("[1,]"))~", R"~(1:7 第 4 个字符不符合 JSON 的格式)~");
        checkError(R"~(print parse("01"))~", R"~(1:7 第 2 个字符不符合 JSON 的格式)~");
        checkError(R"~(print parse("\"abc"))~", R"~(1:7 第 5 个字符不符合 JSON 的格式)~");
        checkError(R"~(print parse("[1,"))~", R"~(1:7 第 4 个字符不符合 JSON 的格式)~");
        checkError(R"~(print parse("nul"))~", R"~(1:7 第 1 个字符不符合 JSON 的格式)~");
        checkError(R"~(print frombase("12z",16))~", R"~(1:7 无法把 "12z" 转换为数字)~");
        checkError(R"~(print sort([1,"a"]))~", R"~(1:7 无法对整数和字符串比较大小)~");
        checkError(R"~(x=1 y=sum("ab"))~", R"~(1:7 参数应为数组、元组或集合，不能是字符串)~");
        checkError(R"~(f x ↓{y=upper(x)} f(3))~", R"~(1:9 参数应为字符串，不能是整数)~");
        checkError(R"~(error("自定义"))~", R"~(1:1 自定义)~");
        checkError(R"~(struct m{↑ bad x ↓,r ↑{r=x+[1]}} f bind meta{m}.member("bad") print map([1],f))~", R"~(1:27 无法对整数和数组进行算术运算)~");
        checkError(R"~(print _text("a"))~", R"~(1:7 没有定义函数 '_text')~");
        checkError(R"~(print abs(1,2))~", R"~(1:7 函数 'abs' 需要 1 个参数)~");
        check(R"~(split s ↓,r ↑{r=9} print split("a b") print title("a") print lines("x\ny") len x ↓,r ↑{r=0} print join([1,2]))~", R"~(9
A
["x","y"]
12
)~");
        check(R"~(struct m{↑ two x ↓,r ↑{r=[x,x]}} f bind meta{m}.member("two") print map([1,2],f))~", R"~([[1,1],[2,2]]
)~");
        check("struct m{↑ f x ↓,r ↑{r=x}} print round(rad(180),4) print low([1]) print lower(\"aBC\") print filter([],meta{m}.member(\"f\"))", "3.1416\n0\nabc\n[]\n");
        check(R"~(print "a"<"b" print "b"<="ab" print "你">"z")~", R"~(true
false
true
)~");
        check(R"~(print max("ab","b"))~", R"~(b
)~");
        check(R"~(struct p{↑ a=[1,2]} x=p() print has(x.a,2) print x a=[[1],[2]] b=reverse(a) b[0]=5 print a b=first(a) b[0]=9 print a)~", R"~(true
p{a:[1,2]}
[[1],[2]]
[[1],[2]]
)~");
        check(R"~(global n n=3 b=n t=5 s=sum([1,2]) print t print i)~", R"~(5
0
)~");
        checkError(R"~(a=[1,2] print _text(a))~", R"~(1:15 没有定义函数 '_text')~");
        checkError(R"~(print random(5,5))~", R"~(1:7 随机数的范围是空的)~");
        check(R"~(a=@1,2@ print has(a,2) print a)~", R"~(true
1,2
)~");
        // 条件以集合开头
        check("x=3 s={1,2} if {x}-s=={,}{print 1} else{print 2} if ({x}-s!={,}){print 3} if({x}-{3}=={,}){print 4}", "2\n3\n4\n");
        check("x=1 s={1,2} if false{} else {x}-s=={,}{print 1} else{print 2} if false{} else if {x}-s=={,}{print 5}", "1\n5\n");
        check("if false{} else{a=1} -5→b print a print b if false{} else{a↑} →b print a print b", "1\n-5\n2\n0\n");
        check("n=0 m=0 s={1,2,3} while {1,2}-s=={,}{s↓{2} n↑} print n while i=0;{i}-{0,1}=={,}{i↑ m↑} print m", "1\n2\n");

        // 数组的项数相同时逐项赋值，否则整个赋给每一项
        check("r=[[\"a\",3],[\"b\",4]] r[1]→@w,n@ print w print n @w,n@←[n,w] print w print n", "b\n4\n4\nb\n");
        check("a=[1,2] a→@a[1],a[0]@ print a [1,2,3]→@x,y@ print @x,y@ []→@x,y@ print @x,y@ [5,6]→x←→y print @x,y@",
              "[2,1]\n[1,2,3],[1,2,3]\n[],[]\n5,6\n");
        check("a=[[1],{\"k\":2}] a→@x,y@ x[0]=9 y.k=9 print a print @x,y@", "[[1],{\"k\":2}]\n[9],{\"k\":9}\n");

        // 跨行的字符串
        check("s=\"甲\n 乙\"↑\"丙\" print s t=\"a\r\nb\" u=1 print len(t) print t+\"c\nd\" print u", "甲\n 乙丙\n3\na\nbc\nd\n1\n");
        checkError("a=\"x\nprint \"y\"", "第 1 行开始的字符串漏写了结尾的引号");

        // 标准库中的结构体：递归建立实例，与用户的同名定义互不影响
        check(R"(struct _reader{↑ value r ↑{r=5}}
x=_reader() print x.value() y=parse("[1,{\"a\":[2,{\"b\":\"\\u4f60\\n\"}]},-1.5e2]") print y print len(pretty(y)))",
              "5\n[1,{\"a\":[2,{\"b\":\"你\\n\"}]},-150.0]\n129\n");
        checkError("x=_reader()", "没有定义函数");
        checkError("print parse(\"[1,2\")", "第 5 个字符不符合 JSON 的格式");
        checkError("print accumulate([\"b\",\"a\"])", "算术运算");
        check("print repeat(\"\",5)==\"\" print matmul([1,2],[]) print transpose([[1,2],[3,4]]) print fib(10) a=[3,1,2] b=sort(a) print a",
              "true\n[[],[]]\n[[1,3],[2,4]]\n55\n[3,1,2]\n");
    }

    void testLibrary() {
        check(R"(write("/tmp/rp-library-test.txt","hi") append("/tmp/rp-library-test.txt",5) print read("/tmp/rp-library-test.txt"))",
              "hi5\n");
        check(R"~(print abs(-5) print floor(2.7) print ceil(2.1) print round(2.567,2) print sqrt(16) print max(1,5,3) print min([4,2,8]) print sum([1,2,3.5]) print gcd(12,18) print pi()
print int("42") print float("2.5") print str(12)↑"a" print len("你好") print upper("abc") print split("a,b,c",",") print split(" a  b ") print join([1,2,3],"-") print replace("aXbX","X","yy") print repeat("ab",3)
print find("你好吗","吗") print find([1,2],5) print has({"a":1},"a") print has([1,2],2) print slice([1,2,3,4],1,3) print slice("你好吗",1) print sort([3,1,2]) print reverse("你好") print keys({"a":1,"b":2}) print values({"a":1,"b":2}) print range(3) print range(3,0)
print parse("{\"a\":[1,2.5,null,true],\"b\":\"\\u4f60\"}") print chr(20320) print ord("你") print array("ab") print set([1,1,2]) print type(1.5) seed(3) r=random(10) print r>=0)~", R"~(5
2
3
2.57
4.0
5
2
6.5
6
3.141592653589793
42
2.5
12a
2
ABC
["a","b","c"]
["a","b"]
1-2-3
ayybyy
ababab
2
none
true
true
[2,3]
好吗
[1,2,3]
好你
["a","b"]
[1,2]
[0,1,2]
[3,2,1]
{"a":[1,2.5,null,true],"b":"你"}
你
20320
["a","b"]
{1,2}
浮点数
true
)~");
        check(R"~(max a ↓,b ↓,r ↑{r=0} print max(1,2))~", R"~(0
)~");
        checkError(R"~(print abs())~", R"~(1:7 函数 'abs' 需要 1 个参数)~");
        checkError(R"~(print sqrt(-1))~", R"~(1:7 结果不是有限的实数)~");
        checkError(R"~(print int("x"))~", R"~(1:7 无法把 "x" 转换为数字)~");
        checkError(R"~(print len(5))~", R"~(1:7 参数应为字符串、字节、数组、对象、元组或集合，不能是整数)~");
        checkError(R"~(print parse("[1,"))~", R"~(1:7 第 4 个字符不符合 JSON 的格式)~");
        check(R"~(print parse("{\"a\":1,\"a\":2}"))~", R"~({"a":2}
)~");
        checkError(R"~(print sort([1,"a"]))~", R"~(1:7 无法对整数和字符串比较大小)~");
        check(R"~(print max([]))~", R"~(none
)~");
        check(R"~(print round(2.5) print round(-2.5) print floor(-2.5) print int(-2.5))~", R"~(3
-3
-3
-2
)~");
        check(R"~(print range(3,-1))~", R"~([3,2,1,0]
)~");
        checkError(R"~(print repeat("a",-1))~", R"~(1:7 重复的次数不能是负数)~");
        checkError(R"~(print random(0))~", R"~(1:7 随机数的范围是空的)~");
        checkError(R"~(print read("/nonexistent/x"))~", R"~(1:7 无法读取文件 '/nonexistent/x')~");
        check(R"~(x=[3,1] y=sort(x) y[0]=9 print x print y)~", R"~([3,1]
[9,3]
)~");
        check(R"~(print slice([1,2],5) print slice("abc",-2,2))~", R"~([]
ab
)~");
        check(R"~(sum=3 print sum([1,2]) print sum)~", R"~(3
3
)~");
        checkError(R"~(print abs("a"))~", R"~(1:7 参数应为数字，不能是字符串)~");
        checkError(R"~(print floor(1e300))~", R"~(1:7 整数超出64位范围)~");
        check(R"~(print parse("\"\\ud83d\\ude00\""))~", R"~(😀
)~");
        checkError(R"~(print chr(-1) )~", R"~(1:7 不是有效的字符编码)~");
        checkError(R"~(print replace("a","","b"))~", R"~(1:7 要替换的内容不能为空)~");
        check(R"~(x=[1] x[-1]=5 print find(x,5) print slice(x,-1,1))~", R"~(-1
[5,1]
)~");
        check(R"~(a=[{"k":1}] b=reverse(a) b[0].k=2 print a print keys({"x":1}))~", R"~([{"k":1}]
["x"]
)~");
        check(R"~(f r ↑{r=len("abc")} print f())~", R"~(3
)~");
        check(R"~(max(1,2))~", R"~()~");
        check(R"~(print type(none) print str([1,"a"]))~", R"~(none
[1,"a"]
)~");
        check(R"~(print has("abc","b") print find("abc","z"))~", R"~(true
none
)~");
    }

    int mutations = 6000;  // 环境变量 RP_FUZZ 可以改变个数和随机数
    unsigned argumentSeed = 7;

    // C++ 写的版本生成的 IR，其中包含语法树的全部内容和位置；有错误时是错误信息
    std::string compile(const std::string& name, const std::string& source) {
        rp::Sources files{{name, source}};
        try {
            return rp::generateIR(rp::parse(files), files);
        } catch (const rp::Error& error) {
            return "错误 " + std::to_string(error.location.file) + ":" + std::to_string(error.location.line) + ":" + std::to_string(error.location.column) + " " + error.what();
        }
    }

    // 两个版本对每个程序生成的 IR、报告的错误都相同。comparer 是 Tests/对比.rp
    void compareVersions(const std::filesystem::path& comparer, const std::vector<std::string>& files) {
        constexpr size_t batch = 20000;  // 命令行的长度有限
        for (size_t begin = 0; begin < files.size(); begin += batch) {
            const size_t end = std::min(files.size(), begin + batch);
            std::vector<std::string> command{comparer.string()};
            command.insert(command.end(), files.begin() + static_cast<std::ptrdiff_t>(begin), files.begin() + static_cast<std::ptrdiff_t>(end));
            rp::runProgram(command, "对比.log");
            for (size_t i = begin; i < end; ++i) {
                ++total;
                const std::string source = rp::readFile(files[i]);
                const std::string expected = compile(files[i], source);
                std::string actual = "没有结果";
                if (std::filesystem::exists(files[i] + ".out")) actual = rp::readFile(files[i] + ".out");
                std::filesystem::remove(files[i] + ".out");
                if (actual == expected) continue;
                ++failures;
                size_t k = 0;
                while (k < std::min(actual.size(), expected.size()) && actual[k] == expected[k]) ++k;
                k = k < 80 ? 0 : k - 80;
                std::cerr << "失败: 两个版本的结果不同: " << source.substr(0, 300) << "\n  C++: " << expected.substr(k, 200) << "\n  rp: " << actual.substr(k, 200) << '\n';
            }
        }
    }

    // 执行过的全部用例，改动其中几个 token 得到的程序，随机拼成的文字，以及 rp 写的编译器自己
    void testVersions(const std::filesystem::path& comparer) {
        std::vector<std::string> files;
        const auto add = [&](const std::string& source) {
            files.push_back("对比" + std::to_string(files.size()) + ".rp");
            writeFile(files.back(), source);
        };
        for (const std::string& source : sources) add(source);
        for (const char* name : {"几何.rp", "常量.rp", "子/甲.rp", "错误.rp"}) files.push_back(name);
        files.push_back(RP_SOURCE "/Source/Frontend/Rp/编译器.rp");
        // 改动现有的用例：去掉、重复或换掉其中几个 token
        const std::vector<std::string> all(sources.begin(), sources.end());
        std::vector<std::string> words;
        std::minstd_rand choice(argumentSeed);
        const auto splitSource = [](const std::string& source) {
            std::vector<std::string> result;
            try {
                for (const rp::Token& token : rp::tokenize(source)) {
                    if (token.kind == rp::TokenKind::End) break;
                    std::string text = token.kind == rp::TokenKind::String ? "\"s\"" : token.text;
                    result.push_back((token.spaced ? " " : "") + text);
                }
            } catch (const rp::Error&) {
            }
            return result;
        };
        for (const std::string& source : all) {
            if (source.size() < 200) {
                for (const std::string& word : splitSource(source)) words.push_back(word);
            }
        }
        for (int i = 0; i < mutations; ++i) {
            const std::string& source = all[choice() % all.size()];
            if (source.size() > 400 || source.find("extern") != std::string::npos) continue;
            std::vector<std::string> parts = splitSource(source);
            for (size_t k = 1 + choice() % 3; k-- > 0 && !parts.empty();) {
                const auto at = parts.begin() + static_cast<std::ptrdiff_t>(choice() % parts.size());
                switch (choice() % 4) {
                    case 0:
                        parts.erase(at);
                        break;
                    case 1:
                        parts.insert(at, words[choice() % words.size()]);
                        break;
                    case 2:
                        *at = words[choice() % words.size()];
                        break;
                    default:
                        std::swap(*at, parts[choice() % parts.size()]);
                }
            }
            std::string changed;
            for (const std::string& part : parts) changed += part;
            add(changed);
        }
        const std::vector<std::string> pieces = {"a", "b1", "变量", "，", "0", "1", "01", ".", "1.5", "e", "E+3", "\"", "\\", "\\n", "\\u4f60", "\\ud83d", "\\ude00", "/", "//", "/*", "*/", "*",
                                                 " ", "\t", "\n", "\r\n", "\r", "\x01", "(", ")", "(//)", "]", "{", "}", "-", "=", "!", "<", "↑", "→", "extern", "\"cpp\"", "extern \"cpp\"{", "'", "#", "×", "😀", "\uFEFF"};
        std::minstd_rand random(5);
        for (int i = 0; i < 6000; ++i) {
            std::string source;
            for (size_t k = random() % 12; k-- > 0;) source += pieces[random() % pieces.size()];
            add(source);
        }
        compareVersions(comparer, files);
    }

    std::string readFile(const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), {}};
    }

    void testAttempt() {
        const std::string part = "struct 甲{↑ f a ↓,r ↑{r=10/a} ↑ g{n↑} n ↑} x=甲() m=meta{x} ";
        check(part + "r=attempt(m.member(\"f\"),[5]) print r.ok print r.value", "true\n2.0\n");
        check(part + "r=attempt(m.member(\"f\"),[0]) print r.ok print r.error!=\"\" print r.line print 7", "false\ntrue\n1\n7\n");
        check(part + "f=m.member(\"g\") r=attempt(f) r=attempt(f) print r.ok y=m.member(\"n\") print y", "true\n2\n");
    }

    void testProject() {
        writeFile("项目/主.rp", "import 甲 f r ↑{r=甲.加(1)+乙.加(1)} print f() print 甲.次数");
        writeFile("项目/甲.rp", "↑ 次数 ↑ 加 x ↓,r ↑{次数↑ r=x+1}");
        writeFile("项目/乙.rp", "↑ 加 x ↓,r ↑{r=甲.加(x)*10}");
        writeFile("项目/丙.rp", "import 乙 ↑ 加 r ↑{r=乙.加(0)}");
        const auto project = [](const std::vector<std::string>& files, const std::string& expected) {
            ++total;
            std::ostringstream output;
            rp::Sources loaded{{files[0], readFile(files[0])}};
            try {
                rp::Interpreter(output).run(rp::parse(loaded, {files.begin() + 1, files.end()}));
            } catch (const rp::Error& error) {
                output << loaded[error.location.file].name << ":" << error.location.line << " " << error.what();
            }
            if (output.str().find(expected) != std::string::npos) return;
            ++failures;
            std::cerr << "失败: 项目 " << files[0] << "\n  期望: " << expected << "\n  实际: " << output.str() << '\n';
        };
        project({"项目/主.rp", "项目/甲.rp", "项目/乙.rp"}, "22\n2\n");
        project({"项目/主.rp", "项目/甲.rp", "项目/主.rp", "项目/乙.rp", "项目/丙.rp"}, "22\n2\n");
        project({"项目/主.rp", "项目/乙.rp", "项目/甲.rp"}, "项目/乙.rp:1 ");  // 乙在前面，看不到甲
        project({"项目/主.rp", "项目/丙.rp", "项目/甲.rp", "项目/乙.rp"}, "22\n2\n");  // 丙先导入了乙
        project({"项目/主.rp", "项目/甲.rp", "项目/没有.rp"}, "找不到模块 项目/没有.rp");
    }

    void testModules() {
        writeFile("几何.rp", R"(import 常量 // 只在这个文件中可用
↑ 次数=0
↑ 单位="cm"
比例=2
enum 颜色{红,绿=5,蓝}
struct 点{x ↑=1;y ↑;↑ 移动 d ↓{x↑d}}
↑ 面积 r ↓,s ↑{记录() s=常量.圆周率*r*r}
↑ 放大 x ↓,r ↑{r=x*比例}
记录{次数↑}
↑ 出错{a=1/0}
↑ 原点 p ↑{p=点() p.x=0}
)");
        writeFile("常量.rp", "↑\n圆周率=3.0\n计数\n↑\nprint1 r ↑{r=1}\n");
        writeFile("子/甲.rp", "import \"../常量\" z=import 乙 ↑ 加 r ↑{常量.计数↑ r=z.二()+常量.计数}");
        writeFile("子/乙.rp", "↑ 二 r ↑{r=2}");
        writeFile("环一.rp", "import 环二");
        writeFile("环二.rp", "import 环一");
        writeFile("错误.rp", "↑ a=1\n↑ f{b=)}");
        writeFile("语句.rp", "↑ a=1 print a");
        writeFile("括号.rp", "a=1 }");
        writeFile("1-2.rp", "↑ a=7");

        // 模块也可以直接执行
        for (const std::string name : {"几何.rp", "常量.rp", "错误.rp"}) {
            ++total;
            rp::Sources files{{name, readFile(name)}};
            std::string result;
            try {
                std::ostringstream output;
                rp::Interpreter(output).run(rp::parse(files));
                result = output.str();
            } catch (const rp::Error& error) {
                result = std::to_string(error.location.line) + ":" + std::to_string(error.location.column);
            }
            if (result == (name == "错误.rp" ? "2:7" : "")) continue;
            ++failures;
            std::cerr << "失败: 直接执行模块 " << name << "：" << result << '\n';
        }

        const std::string geometry = "import 几何 ";
        check(geometry + "print 几何.面积(2) print 几何.放大(4) print 几何.次数 几何.次数=9 几何.次数↑ print 几何.次数", "12.0\n8\n1\n10\n");
        check(geometry + "p=几何.点() p.移动(3) print p print 几何.原点() 几何.点 q print q", "点{x:4,y:0}\n点{x:0,y:0}\n点{x:1,y:0}\n");
        check(geometry + "c=几何.颜色.蓝 print c↑ print c 几何.颜色 d print d struct 空间点↑几何.点{z ↑} print 空间点()", "颜色.红\n颜色.红\n颜色.红\n空间点{x:1,y:0,z:0}\n");
        // 函数、结构体中不用写 global；箭头右侧是完整的成员
        check(geometry + "f r ↑{r=几何.放大(5) g{几何.次数↑3} g()} print f() struct s{↑ h r ↑{r=几何.次数}} x=s() print x.h() a=1 a↑几何.次数 print a", "10\n3\n4\n");
        check(geometry + "几何.单位 bind u u=\"m\" print 几何.单位 k=meta{几何} k.member(\"次数\")→n print @n,k.name()@", "m\n0,\"几何\"\n");
        check("g=import 几何 g.次数=1 h=import \"几何.rp\" h.次数↑ print g.次数", "2\n");
        // 同一个文件只有一个实例，路径相对于写有 import 的文件
        check("import \"子/甲\" import 常量 常量.计数=4 print 甲.加() print 常量.计数", "7\n5\n");
        check("m=import \"1-2.rp\" print m.a", "7\n");

        checkError(geometry + "print 几何.比例", "私有");
        checkError(geometry + "几何.记录()", "私有");
        checkError(geometry + "print 常量.圆周率↑ print 几何.没有", "没有");
        checkError(geometry + "几何.出错()", "错误 10:9 除数为0");
        checkError(geometry + "几何=5", "是模块，不能作变量");
        checkError(geometry + "print 几何", "是模块，不能作变量");
        checkError(geometry + "5→几何", "是模块，不能作变量");
        checkError(geometry + "f 几何 ↓{}", "是模块，不能作变量");
        checkError(geometry + "x=几何()", "是模块，不能调用");
        checkError(geometry + "struct s↑几何{}", "已定义的结构体");
        checkError(geometry + "import 几何", "已是模块的名字");
        checkError("import 没有这个文件", "找不到模块 没有这个文件.rp");
        checkError("import 环一", "不能互相导入");
        checkError("import 错误", "错误 2:7");
        checkError("import 语句", "此处应为模块的成员");
        checkError("import 括号", "多余的 '}'");
        checkError("import \"1-2\"", "不能作名字");
        checkError("import", "import 后应为");
        check("a=\nimport 几何 print a==none print 几何.次数", "true\n0\n");
        for (const char* source : {"if true{import 几何}", "f{import 几何}", "struct s{import 几何}", "if import 几何;true{}"}) checkError(source, "");

        // 命名模块：module 声明的模块可散在多个文件里，仍是同一个模块；模块可套模块，↑ 层层穿透导出时才能全名导入
        writeFile("包.rp", "module std{↑ module hello{↑ hello r ↑{r=42} ↑ x=5}}\n");
        writeFile("包二.rp", "module std{↑ module world{↑ hi r ↑{r=9}}}\n");
        writeFile("包三.rp", "module std{module secret{↑ f r ↑{r=1}} ↑ module openly{↑ g r ↑{r=2}}}\n");
        writeFile("包四.rp", "module std{↑ module hello{struct 点{x ↑=1} ↑ mk p ↑{p=点()}}}\n");
        check("import std.hello print std.hello.hello() print std.hello.x", "42\n5\n");
        check("import std print std.hello.hello()", "42\n");
        check("import std.world print std.world.hi()", "9\n");
        check("import std.hello as hello print hello.hello()", "42\n");
        check("h=import std.hello print h.hello()", "42\n");
        check("import std print std.openly.g()", "2\n");
        check("import std.hello q=std.hello.点() print q print std.hello.mk()", "点{x:1}\n点{x:1}\n");
        check("module other{↑ f r ↑{r=3}} print other.f()", "3\n");
        checkError("import std.secret", "没有公有的");
        checkError("import std print std.secret.f()", "私有");
        checkError("import std.hello as hello unimport hello print hello.x", "已被 unimport");
        check("import std.hello as hello unimport hello.hello print hello.x", "5\n");
        checkError("import std.hello as hello unimport hello.hello print hello.hello()", "已被 unimport");
        checkError("import std unimport std.hello print std.hello.hello()", "已被 unimport");
        checkError("struct s{module m{}}", "module 只能写在模块中");
        checkError("import 没有这个模块.hello", "找不到模块");
    }

    // [字符串] 取对象中的键，与 .名字 不同，键名可以是变量的值
    void testKeyIndex() {
        check("a[\"x\"]=5 k=\"y z\" a[k]=6 a[k]↑ print a print a[\"x\"]+a[\"没有\"] print a[k]", "{\"x\":5,\"y z\":7}\n5\n7\n");
        check("a={} a[\"b\"][\"c\"][2]=1 print a b bind a[\"d\"] b=3 print a.d", "{\"b\":{\"c\":[0,0,1]}}\n3\n");
        check("hello=\"k\" a={bind hello:5} a[\"k\"]=6 print a a.hello=\"m\" print a[\"m\"] print a[\"k\"]", "{\"k\":6}\n6\n0\n");
        // 键很多时使用索引，改名、移除、绑定之后仍能找到
        check("a={} while i:0→100{k=\"k\"+str(i) a[k]=i} print a[\"k77\"] a.\"k77\"=\"新\" print a[\"k77\"] print a.新 a→→→\"k5\" print a.k5 print a[\"k99\"] "
              "b=a a→→→ print a.k99 print b.k99 c=\"k3\" a.\"k3\" bind c c=\"改\" print a.改+a.k3 a←←←{\"k3\":9} print a.k3 print len(a)",
              "77\n0\n77\n0\n99\n0\n99\n3\n9\n99\n");
        checkError("struct s{↑ a} x=s() x[\"a\"]=1", "应写作 '.名字'");
    }

    void testBytes() {
        check("b=bytes(\"aé\") print b print len(b) print type(b) print str(b) print array(b) print b[1] print b[9]",
              "bytes([97,195,169])\n3\n字节\naé\n[97,195,169]\n195\n0\n");
        check("b=bytes(3) b[0]=1 b[2]↑ b[4]=9 print b b[-1]=7 print b print b[-1]+b[0] print low(b) b[0]← print b",
              "bytes([1,0,1,0,9])\nbytes([7,1,0,1,0,9])\n8\n-1\nbytes([7,0,0,1,0,9])\n");
        check("a=bytes([1,2]) b=a b[0]=9 print a print b b←←←3 b←←←\"A\" b←←←a print b b→→→1 b→→→ print b print b→→2 b= print b",
              "bytes([1,2])\nbytes([9,2])\nbytes([9,2,3,65,1,2])\nbytes([9,2,3,65])\nbytes([9,2])\nbytes([])\n");
        check("a=bytes(\"ab\") print a+\"c\"+bytes([1]) print a==bytes(\"ab\") print a==\"ab\" print a<bytes(\"b\") a↑ print str(a) a[0]←→a[1] print str(a) x[\"k\"]=a print x print {a,a}",
              "bytes([97,98,99,1])\ntrue\nfalse\ntrue\nabab\nbaab\n{\"k\":bytes([98,97,97,98])}\n{bytes([98,97,97,98])}\n");
        check("b=bytes(\"a,b,,c\") print split(b,\",\") print find(b,\",\",2) print find(b,99) print find(b,\"z\") print count(b,44) print str(slice(b,2,5)) print str(reverse(b)) print has(b,\"b,\")",
              "[bytes([97]),bytes([98]),bytes([]),bytes([99])]\n3\n5\nnone\n3\nb,,\nc,,b,a\ntrue\n");
        check("inc x ↑{x↑} b=bytes([1,2]) inc(b[0]) inc(b[3]) print b while b[0]<5{b[0]↑} print b[0] @1,2@→@b[0],b[1]@ print b print [b[1],7]",
              "bytes([2,2,0,1])\n5\nbytes([1,2,0,1])\n[2,7]\n");
        check("print crc32(\"123456789\") print crc32(bytes(\"6789\"),0,4,crc32(\"12345\")) x=repeat(\"重复abc\",500) y=deflate(x) print len(y)<100 print str(inflate(y))==x print len(inflate(deflate(\"\")))",
              "3421780262\n3421780262\ntrue\ntrue\n0\n");
        checkError("b=bytes(1) b[0]=256", "1:12 字节应为 0 到 255 的整数，不能是 256");
        checkError("b=bytes([255]) b[0]↑", "不能是 256");
        checkError("b=bytes(1) b[0]=\"a\"", "不能是字符串");
        checkError("b=bytes(1) c bind b[0]", "单个字节不能绑定");
        checkError("b=bytes(1) b[0] bind c", "单个字节不能绑定");
        checkError("b=bytes(1) print b[0][0]", "单个字节是整数");
        checkError("b=bytes(1) b[99999999]=1", "太远");
        checkError("print bytes([1,300])", "不能是 300");
        checkError("print str(bytes([255]))", "不是 UTF-8 编码");
        checkError("print bytes([1])-1", "无法对字节和整数进行算术运算");
        checkError("print \"a\"+bytes([1])", "无法对字符串和字节进行算术运算");
        checkError("print inflate(bytes([7,1,2]))", "压缩的内容已损坏");
    }

    void testFiles() {
        check("mkdir(\"f1/子\") write(\"f1/a.txt\",\"你好\") append(\"f1/a.txt\",bytes([33])) print read(\"f1/a.txt\") print readbytes(\"f1/a.txt\",3) print readbytes(\"f1/a.txt\",1,2) print len(readbytes(\"f1/a.txt\",99,5)) "
              "print files(\"f1\") print filesize(\"f1/a.txt\") print isfile(\"f1/a.txt\") print isdir(\"f1\") print stat(\"f1/a.txt\").type print stat(\"没有\") "
              "copy(\"f1/a.txt\",\"f1/b.txt\") move(\"f1/b.txt\",\"f1/子/c.txt\") print exists(\"f1/b.txt\") print read(\"f1/子/c.txt\") delete(\"f1/子/c.txt\") delete(\"f1/子\") delete(\"f1/a.txt\") delete(\"f1\") print exists(\"f1\")",
              "你好!\nbytes([229,165,189,33])\nbytes([189,160])\n0\n[\"a.txt\",\"子\"]\n7\ntrue\ntrue\n文件\nnone\nfalse\n你好!\nfalse\n");
        check("print basename(\"a/b.tar.gz\")+\" \"+dirname(\"a/b.c\")+\" \"+extname(\"a/b.tar.gz\")+\" \"+dirname(\"x\")+\" \"+dirname(\"/x\")+\" \"+extname(\".git\")", "b.tar.gz a .gz . / \n");
        // normpath 只在字符串上化简，realpath 查看磁盘，从根目录开始
        check("print normpath(\"a/b/../c\") print normpath(\"./x//y/\") print normpath(\"/a/./b\") print normpath(\"../x\") print normpath(\"a/../../b\") print normpath(\"\")",
              "a/c\nx/y/\n/a/b\n../x\n../b\n\n");
        check("mkdir(\"np/sub\") print basename(realpath(\"np/sub\")) print basename(realpath(\"np/sub/../.\")) delete(\"np/sub\") delete(\"np\") print exists(\"np\")",
              "sub\nnp\nfalse\n");
        checkError("print realpath(\"没有这个\")", "无法查看 '没有这个'");
        // 映射：修改就是修改文件，赋值和传参后仍是同一个文件
        check("write(\"m1\",\"hello\") m=mmap(\"m1\") m[0]=72 print read(\"m1\") m←←←\"!!\" m→→→ print read(\"m1\") n=m n[6]=63 print read(\"m1\") n↑\"+\" n←← print read(\"m1\") "
              "set1 x ↓{x[0]=65} set1(m) print read(\"m1\") c=bytes(m) c[0]=66 print read(\"m1\") write(\"m1\",\"短\") print str(m) m=; m[0]=1 print read(\"m1\") delete(\"m1\")",
              "Hello\nHello!\nHello!?\nello!?+\nAllo!?+\nAllo!?+\n短\n短\n");
        check("m=mmap(\"m2\") while i:0→100000{m[i]=i%256} print filesize(\"m2\") print readbytes(\"m2\",99998) print mmap(\"m2\")[99999] delete(\"m2\")", "100000\nbytes([158,159])\n159\n");
        checkError("print read(\"没有\")", "1:7 无法读取文件 '没有'");
        checkError("print read(\".\")", "这是一个目录");
        checkError("delete(\"没有\")", "1:1 无法删除 '没有'：不存在");
        checkError("print files(\"没有\")", "无法列出目录 '没有'：No such file or directory");
        checkError("m=mmap(\"没有/a\")", "无法映射文件 '没有/a'：No such file or directory");
        checkError("print filesize(\"没有\")", "文件 '没有' 不存在");
        checkError("m=mmap(\"m4\") delete(\"m4\") m[-1]=1", "下标不能是负数");
        checkError("save([1])", "应为 open 或 mmap 得到的工作簿，不能是数组");
    }

    std::uint32_t crc32(const std::string& text) {
        std::uint32_t result = ~0U;
        for (const char c : text) {
            result ^= static_cast<unsigned char>(c);
            for (int i = 0; i < 8; ++i) result = result >> 1 ^ (result & 1 ? 0xEDB88320U : 0U);
        }
        return ~result;
    }

    // 没有压缩的 ZIP
    std::string makeZip(const std::vector<std::pair<std::string, std::string>>& parts) {
        auto number = [](unsigned long value, int size) {
            std::string result;
            for (; size > 0; --size, value >>= 8) result += static_cast<char>(value & 255);
            return result;
        };
        std::string body;
        std::string list;
        for (const auto& [name, text] : parts) {
            const std::string common = number(20, 2) + number(0, 8) + number(crc32(text), 4) + number(text.size(), 4) +
                                       number(text.size(), 4) + number(name.size(), 2) + number(0, 2);
            list += "PK\1\2" + number(20, 2) + common + number(0, 10) + number(body.size(), 4) + name;
            body += "PK\3\4" + common + name + text;
        }
        return body + list + "PK\5\6" + number(0, 4) + number(parts.size(), 2) + number(parts.size(), 2) + number(list.size(), 4) +
               number(body.size(), 4) + number(0, 2);
    }

    // 含有共用的公式、样式、富文本、注音、计算次序等内容，由其他程序写出的工作簿。prefix 是标签的前缀，如 x:
    std::string sampleBook(const std::string& prefix) {
        const std::string head = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
        const std::string office = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
        const std::string space = prefix.empty() ? "xmlns=\"main\"" : "xmlns:" + prefix.substr(0, prefix.size() - 1) + "=\"main\"";
        auto tagged = [&](const std::string& text) {
            std::string result;
            for (size_t i = 0; i < text.size(); ++i) {
                result += text[i];
                if (text[i] != '<') continue;
                if (text[i + 1] == '/') result += text[++i];
                result += prefix;
            }
            return head + result;
        };
        auto relation = [&](const std::string& id, const std::string& type, const std::string& target) {
            return "<Relationship Id=\"" + id + "\" Type=\"" + office + "/" + type + "\" Target=\"" + target + "\"/>";
        };
        return makeZip({
            {"[Content_Types].xml", head + "<Types><Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"w\"/><Override PartName=\"/xl/calcChain.xml\" ContentType=\"c\"/></Types>"},
            {"_rels/.rels", head + "<Relationships>" + relation("rId1", "officeDocument", "xl/workbook.xml") + "</Relationships>"},
            {"xl/workbook.xml", tagged("<workbook " + space + " xmlns:r=\"" + office + "\"><sheets><sheet name=\"A&amp;B\" sheetId=\"1\" r:id=\"rId1\"/><sheet name=\"C\" sheetId=\"7\" state=\"hidden\" r:id=\"rId2\"/></sheets>"
                                       "<definedNames><definedName name=\"n\" localSheetId=\"1\">C!$A$1</definedName></definedNames><calcPr calcId=\"1\"/></workbook>")},
            {"xl/_rels/workbook.xml.rels", head + "<Relationships>" + relation("rId1", "worksheet", "worksheets/sheet1.xml") + relation("rId2", "worksheet", "/xl/worksheets/sheet2.xml") +
                                               relation("rId3", "sharedStrings", "sharedStrings.xml") + relation("rId4", "calcChain", "calcChain.xml") + "</Relationships>"},
            {"xl/sharedStrings.xml", tagged("<sst " + space + "><si><t>甲</t></si><si/><si><r><t xml:space=\"preserve\">富 </t></r><r><t>文本</t></r></si><si><t>東</t><rPh sb=\"0\" eb=\"1\"><t>ト</t></rPh></si><si><t>&#x4E2D;&#10;&lt;</t></si></sst>")},
            {"xl/calcChain.xml", head + "<calcChain><c r=\"B1\"/></calcChain>"},
            {"xl/worksheets/sheet1.xml",
             tagged("<worksheet " + space + "><dimension ref=\"A1:D3\"/><cols><col min=\"1\" max=\"1\" width=\"20\"/></cols><sheetData>\n<row r=\"1\" spans=\"1:4\" ht=\"30\"><c r=\"A1\" s=\"5\" t=\"s\"><v>0</v></c>"
                    "<c r=\"B1\"><f t=\"shared\" ref=\"B1:B2\" si=\"0\">$A1*2+SUM(A:A)+C$1&amp;\"A1\"&amp;'A1'!A1+LOG10(A1)</f><v>4</v></c><c r=\"C1\" t=\"e\"><v>#N/A</v></c></row>"
                    "<row r=\"2\"><c r=\"A2\" t=\"s\"><v>2</v></c><c r=\"B2\" s=\"3\"><f t=\"shared\" si=\"0\"/><v>5</v></c><c r=\"C2\" t=\"b\"><v>1</v></c><c r=\"D2\" t=\"s\"><v>3</v></c></row>"
                    "<row r=\"3\"><c r=\"A3\" t=\"s\"><v>4</v></c><c r=\"B3\" t=\"s\"><v>1</v></c></row><row r=\"5\" ht=\"9\"/></sheetData><mergeCells><mergeCell ref=\"A8:B8\"/></mergeCells></worksheet>")},
            {"xl/worksheets/sheet2.xml", tagged("<worksheet " + space + "><sheetData><row><c><v>1</v></c><c t='inlineStr'><is><t>x</t></is></c></row><row><c/><c><v>1.5E3</v></c></row></sheetData></worksheet>")},
        });
    }

    void testWorkbook() {
        writeFile("样例.xlsx", sampleBook(""));
        writeFile("前缀.xlsx", sampleBook("x:"));
        const std::string content = "{\"A&B\":{\"A1\":\"甲\",\"B1\":\"=$A1*2+SUM(A:A)+C$1&\\\"A1\\\"&'A1'!A1+LOG10(A1)\",\"C1\":\"#N/A\",\"A2\":\"富 文本\",\"B2\":\"=$A2*2+SUM(A:A)+C$1&\\\"A1\\\"&'A1'!A2+LOG10(A2)\","
                                    "\"C2\":true,\"D2\":\"東\",\"A3\":\"中\\n<\",\"B3\":\"\"},\"C\":{\"A1\":1,\"B1\":\"x\",\"B2\":1500.0}}\n";
        for (const std::string name : {"样例", "前缀"}) {
            const std::string file = "\"" + name + ".xlsx\"";
            check("x=open(" + file + ") print x print results(x)[\"A&B\"].B2 print table(x.C)", content + "5\n[[1,\"x\"],[none,1500.0]]\n");
            // 保存：没有改动的内容原样保留
            check("x=open(" + file + ") s=x[\"A&B\"] s.B1=1 s→→→\"D2\" s.B2=2.5 x.C.D9=false save(x,\"w1.xlsx\") y=open(\"w1.xlsx\") print x==y print y print exists(\"w1.xlsx\") "
                  "b=open(" + file + ") print len(b) delete(\"w1.xlsx\")",
                  "true\n{\"A&B\":{\"A1\":\"甲\",\"B1\":1,\"C1\":\"#N/A\",\"A2\":\"富 文本\",\"B2\":2.5,\"C2\":true,\"A3\":\"中\\n<\",\"B3\":\"\"},\"C\":{\"A1\":1,\"B1\":\"x\",\"B2\":1500.0,\"D9\":false}}\ntrue\n2\n");
            // 映射：每一步之后文件都是完整的
            const std::string mapped = "\"映射" + name + ".xlsx\"";  // 编译对照会同时执行多个用例，文件不能共用
            check("copy(" + file + "," + mapped + ") x=mmap(" + mapped + ") same r ↑{r=open(" + mapped + ")==mmap(" + mapped + ")} s=x[\"A&B\"] "
                  "s.B1=1 print same() s.C1=\"长一些的 & 文字\" print same() s.E5=2 print same() x.C.A1↑ print same() s.B1=\"=A1\" print same() b bind s.B3 b=7 print same() b↑ print s.B3 print same() "
                  "s→→→\"A1\" print same() s←←←{\"AA1\":1,\"Z1\":2,\"A100\":3} print same() x.\"C\"=\"改名\" print same() x.新={\"B2\":1} x.新.A1=\"=B2\" print same() x.改名.A1←→x.新.B2 print same() "
                  "x→→→\"A&B\" print same() s.A1=5 x.新={\"C3\":\"换\"} print same() x.副本=x.改名 x.副本.A1=0 print same() print open(" + mapped + ") delete(" + mapped + ")",
                  "true\ntrue\ntrue\ntrue\ntrue\ntrue\n8\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n{\"改名\":{\"A1\":1,\"B1\":\"x\",\"B2\":1500.0},\"新\":{\"C3\":\"换\"},\"副本\":{\"A1\":0,\"B1\":\"x\",\"B2\":1500.0}}\n");
        }
        // 样式、行高、列宽、合并的单元格保留；共用的公式拆开；计算次序去掉
        check("w=open(\"样例.xlsx\") w[\"A&B\"].A1=9 w[\"A&B\"].A2=none w[\"A&B\"]→→→\"B2\" save(w,\"w3.xlsx\") part name ↓,r ↑{d=readbytes(\"w3.xlsx\") i=find(d,\"PK\") while i!=none{"
              "h=slice(d,i,i+30) n=h[26]+h[27]*256 if str(slice(d,i+30,i+30+n))=name{z=h[18]+h[19]*256 a=i+30+n r=slice(d,a,a+z) if h[8]{r=inflate(r)} r=str(r) i=none} else{i=find(d,bytes([80,75,3,4]),i+1)}}} "
              "print part(\"xl/worksheets/sheet1.xml\") print count(part(\"xl/workbook.xml\"),\"fullCalcOnLoad=\\\"1\\\"\") print has(part(\"[Content_Types].xml\"),\"calcChain\") delete(\"w3.xlsx\")",
              "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<worksheet xmlns=\"main\"><cols><col min=\"1\" max=\"1\" width=\"20\"/></cols><sheetData><row r=\"1\" ht=\"30\"><c r=\"A1\" s=\"5\"><v>9</v></c>"
              "<c r=\"B1\"><f>$A1*2+SUM(A:A)+C$1&amp;&quot;A1&quot;&amp;'A1'!A1+LOG10(A1)</f><v>4</v></c><c r=\"C1\" t=\"e\"><v>#N/A</v></c></row>"
              "<row r=\"2\"><c r=\"B2\" s=\"3\"/><c r=\"C2\" t=\"b\"><v>1</v></c><c r=\"D2\" t=\"s\"><v>3</v></c></row><row r=\"3\"><c r=\"A3\" t=\"s\"><v>4</v></c><c r=\"B3\" t=\"s\"><v>1</v></c></row>"
              "<row r=\"5\" ht=\"9\"></row></sheetData><mergeCells><mergeCell ref=\"A8:B8\"/></mergeCells></worksheet>\n1\nfalse\n");
        // 新建
        check("x=open(\"w4.xlsx\") print x print exists(\"w4.xlsx\") x.表.A1=1 x.表.B1=chr(7)+\"<&>\" x.表[cell(27,1)]=\"=A1\" x.二=cells([[1,none,\"a\"],[2.5]]) save(x) print open(\"w4.xlsx\") print results(open(\"w4.xlsx\")).表.B28 delete(\"w4.xlsx\")",
              "{}\nfalse\n{\"表\":{\"A1\":1,\"B1\":\"_x0007_<&>\",\"B28\":\"=A1\"},\"二\":{\"A1\":1,\"C1\":\"a\",\"A2\":2.5}}\nnone\n");
        check("x=mmap(\"w5.xlsx\") print filesize(\"w5.xlsx\") while i:0→50{while j:0→5{x.甲[cell(i,j)]=i*j}} x.乙.A1=1 while i:20→0{x.乙[cell(i,20-i)]=i x.甲[cell(i,2)]=\"文\"} print open(\"w5.xlsx\")==x "
              "x.甲= print open(\"w5.xlsx\") save(x,\"w6.xlsx\") print open(\"w6.xlsx\")==x delete(\"w5.xlsx\") delete(\"w6.xlsx\")",
              "0\ntrue\n{\"甲\":{},\"乙\":{\"A1\":1,\"T2\":1,\"S3\":2,\"R4\":3,\"Q5\":4,\"P6\":5,\"O7\":6,\"N8\":7,\"M9\":8,\"L10\":9,\"K11\":10,\"J12\":11,\"I13\":12,\"H14\":13,\"G15\":14,\"F16\":15,\"E17\":16,\"D18\":17,\"C19\":18,\"B20\":19,\"A21\":20}}\ntrue\n");
        check("print cell(0,0)+cell(9,25)+cell(0,26)+cell(1048575,16383) print position(\"XFD1048576\") print fromexcel(25570) print toexcel(0)", "A1Z10AA1XFD1048576\n1048575,16383\n86400\n25569.0\n");
        checkError("x=open(\"样例.xlsx\") x.C.a1=1", "1:19 'a1' 不是单元格，应写作 A1 的形式");
        checkError("x=open(\"样例.xlsx\") x.C.A1=[1] save(x,\"w7.xlsx\")", "单元格 A1 中不能是数组");
        checkError("x=open(\"样例.xlsx\") x.\"C\"=\"a/b\"", "中不能有");
        checkError("x=open(\"样例.xlsx\") x.\"C\"=\"a&b\"", "只有大小写不同");
        checkError("x=open(\"样例.xlsx\") x.C=5", "工作表 'C' 应为对象，不能是整数");
        checkError("x=open(\"w8.xlsx\") save(x)", "至少要有一个工作表");
        checkError("write(\"坏.xlsx\",\"PK不是压缩包，只是一些文字，没有别的内容了\") x=open(\"坏.xlsx\")", "'坏.xlsx' 不是 xlsx 文件，或已损坏");
    }

    // 结构体中名字为 (运算符) 的函数
    void testOperators() {
        const std::string type = "struct v{\n↑\nx\ny\n↑\n(+) o ↓,r ↑{r=v() r.x=x+o.x r.y=y+o.y}\n(-) o ↓,r ↑{r=v() r.x=x-o.x r.y=y-o.y}\n(-) r ↑{r=v() r.x=-x r.y=-y}\n(*) k ↓,r ↑{if type(k)=\"v\"{r=x*k.x+y*k.y} else{r=v() r.x=x*k r.y=y*k}}\n(//) k ↓,r ↑{r=v() r.x=x//k r.y=y//k}\n(**) k ↓,r ↑{r=x*x+y*y}\n(<) o ↓,r ↑{r=x*x+y*y<o.x*o.x+o.y*o.y}\n(==) o ↓,r ↑{r=false if type(o)=\"v\"{r=x*x+y*y==o.x*o.x+o.y*o.y}}\n([]) r ↑{r=x}\n(←←←) n ↓{x=n}\n(↑↑↑) n ↓,r ↑{r=str(n)+\"!\"}\n}\nmk a ↓,b ↓,r ↑{r=v() r.x=a r.y=b}\na=mk(1,2) b=mk(3,4)\n";
        check(type + "print a+b print a-b print -a print a*b print a*2 print 2*a print b//2 print b**2 print a print l==0", "v{x:4,y:6}\nv{x:-2,y:-2}\nv{x:-1,y:-2}\n11\nv{x:2,y:4}\nv{x:2,y:4}\nv{x:1,y:2}\n25\nv{x:1,y:2}\ntrue\n");
        check(type + "print a<b print a>b print a<=b print a>=b print a==mk(2,1) print a!=b print a==5 print 5!=a print a<b<mk(9,9) if b→a{print \"大\"}", "true\nfalse\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\ntrue\n大\n");
        check(type + "a↑b print a a↓b print a a↑↑2 print a k=5 k↑↑a print k print @a,b@*2", "v{x:4,y:6}\nv{x:1,y:2}\nv{x:2,y:4}\nv{x:10,y:20}\nv{x:4,y:8},v{x:6,y:8}\n");
        check(type + "l=[5,6,7,8] print l[a] l[b]=0 print l print sort([b,a,mk(0,1)]) print a←←←7 print a↑↑↑2 print a a→←b↑a print a print b", "6\n[5,6,7,0]\n[v{x:0,y:1},v{x:1,y:2},v{x:3,y:4}]\nv{x:7,y:2}\n2!\nv{x:7,y:2}\nv{x:14,y:4}\nv{x:10,y:6}\n");
        check(type + "struct w↑v{(+)↑ o ↓,r ↑{r=\"加\"}} print w()+a print a+w() print -w() print meta{a}.member(\"(+)\").call(b)", "加\nv{x:1,y:2}\nv{x:0,y:0}\nv{x:4,y:6}\n");
        check("struct m{n ↑;(↑) k ↓{n=n+k}\n(↓) k ↓{n=n-k}\n(→) r ↑{n=n*2 r=n}\n(←){n=-n}} a=m() a↑ a↑3 a↓ print a print a→ print a a← print a a↓↓ print a a→→ print a a→→→ print a ", "m{n:3}\n6\nm{n:6}\nm{n:-6}\nm{n:-8}\nm{n:-32}\nm{n:-256}\n");
        const std::string moving = "struct m{n ↑;(↑) k ↓{n=n+k}\n(↓) k ↓{n=n-k}\n(→) r ↑{n=n*2 r=n}\n(←){n=-n}} a=m() ";
        check(moving + "a↑5 b=a a→←b↑ print a print b a→↑↓ print a if a↑;a.n==13{print a} print a z bind a z↑ print a x=[a] x[0]↑ print x a= print a", "m{n:6}\nm{n:6}\nm{n:12}\nm{n:13}\nm{n:12}\nm{n:13}\n[m{n:14}]\nm{n:0}\n");
        checkError("struct s{(+) o ↓{}}", "应有输出参数");
        checkError("struct s{(+) r ↑{}}", "应有一个输入参数");
        checkError("struct s{(←→) o ↓{}}", "可以重载的运算符");
        checkError("struct s{(+ o ↓{}}", "应为 ')'");
        checkError("struct s{(↓) a ↓,b ↓{}}", "最多有一个输入参数");
        checkError("struct s{↓ (↓){}}", "总是公有的");
        checkError("struct s{(↓){}\n(↓){}}", "重复");
        checkError("struct s{(↓)↑{}}", "不能重写");
        checkError("struct s{(↓){}} struct t↑s{(↓){}}", "已有 '(↓)'");
        checkError("struct s{(↓){}} a=s() a↓3", "没有输入参数，不能有右侧");
        checkError("struct s{(↓){}} a=s() a↑", "无法对结构体");
        checkError("struct s{(<) o ↓,r ↑{r=1}} print s()+1", "无法对结构体和整数进行算术运算");
        checkError("struct s{} a=s() print a<1", "无法对结构体");
        checkError("struct s{} l=[1] a=s() print l[a]", "数组下标不能是结构体");
        checkError("struct s{([]) r ↑{r=s()}} l=[1] a=s() print l[a]", "不能是结构体");
        checkError("struct s{(↓){error(\"错\")}} a=s()\na↓", "1:14 错");
        checkError("a=1 a→3", "a→→3");
    }

    // 在工作表中移动的位置
    void testCursor() {
        check("c=cursor(\"B2\") c↓ print c.name() c↓3 print c.name() c→ print c.name() c→→3 print c.name() c←←2 c← c↑ print c.name() c↓↓ c→→ print c.name() c→↓ print c print cursor(4,2).name()",
              "B3\nB6\nC6\nF6\nC5\nE7\n光标{row:7,col:5}\nC5\n");
        check("s={} c=cursor() s[c]=\"甲\" c→;s[c]=\"乙\" c↓;s[c]=3 s[c]↑ print s b bind s[c] b=9 print s[c] c=cursor(\"A1\") while has(s,c){print s[c] c→} d=c d↓ print c==d d↑ print c==d s→→→c.name() print get(s,\"A1\",none)",
              "{\"A1\":\"甲\",\"B1\":\"乙\",\"B2\":4}\n9\n甲\n乙\nfalse\ntrue\n甲\n");
        check("x=mmap(\"光标.xlsx\") x.表.A1=1 s=x.表 c=cursor(\"A1\") while 0→3{v=s[c] c↓;s[c]=v*2} print open(\"光标.xlsx\") delete(\"光标.xlsx\")",
              "{\"表\":{\"A1\":1,\"A2\":2,\"A3\":4,\"A4\":8}}\n");
        checkError("c=cursor(\"A2\") c←", "1:17 从 A2 移到了工作表之外");
        checkError("c=cursor(\"A2\") c↑2", "工作表之外");
        checkError("c=cursor(\"XFD1\") c→", "工作表之外");
        checkError("c=cursor(\"a1\")", "不是单元格");
        checkError("c=cursor() c↓\"x\"", "");
    }

    // rp::value 直接操作 rp 的值；以及 optional、variant、回调等
    void testCppValues() {
        const std::string code = R"rp(x=extern "cpp" "-DBASE=7"{
namespace demo { int twice(int a) { return a * 2; } namespace inner { int twice(int a) { return a * 20; } } }
enum class Color { Red, Green };
Color flip(Color c) { return c == Color::Red ? Color::Green : Color::Red; }
std::optional<int> parse(std::string s) { if (s.empty()) return std::nullopt; return std::stoi(s); }
std::variant<int, std::string> pick(bool b) { if (b) return 5; return "five"; }
int apply(std::function<int(int)> f, int n) { return f(n) + BASE; }
std::function<int(int)> adder(int n) { return [n](int k) { return n + k; }; }
int over(int a) { return a; }
std::string over(std::string a) { return a + "!"; }
int total = 3;
rp::value edit(rp::value v) { v["n"] = v["n"].integer() + 1; v["list"].push(5); return v; }
void put(rp::value& v) { v["z"] = 1; v["l"].push("x"); }
rp::value call(rp::value f, rp::value a) { return f.call("run", a); }
long long sum(rp::value v) { long long s = 0; for (auto item : v) s += item.integer(); return s; }
int fail() { throw rp::error("自己的错误"); }
long long outside() { return rp::global("shared")->integer(); }
exportrp demo::twice, demo::inner::twice as more, flip, parse, pick, apply, adder, over, total, edit, put, call, sum, fail, outside;
exportrp int direct(int a) { return a + 1; }
} struct s{↑ run a ↓,r ↑{r=a*3} ↑} k=s() global shared=77
)rp";
        check(code + "print x.twice(4) print x.more(4) print x.flip(0) print x.parse(\"\") print x.parse(\"12\") print x.pick(true) print x.pick(false)",
              "8\n80\n1\nnone\n12\n5\nfive\n");
        check(code + "print x.apply(meta{k}.member(\"run\"),6) f=x.adder(3) print f(4) print map([1,2],f) print x.over(2) print x.over(\"a\")",
              "25\n7\n[4,5]\n2\na!\n");
        check(code + "print x.total() x.total(8) print x.total() o={\"n\":1,\"list\":[1]} print x.edit(o) print o z={\"l\":[1]} x.put(z) print z",
              "3\n8\n{\"n\":2,\"list\":[1,5]}\n{\"n\":1,\"list\":[1]}\n{\"l\":[1,\"x\"],\"z\":1}\n");
        check(code + "print x.call(k,14) print x.sum([1,2,3]) print x.sum({4,5}) print x.outside() print x.direct(1) g=x.direct print g(5) print g", "42\n6\n9\n77\n2\n6\ncpp{direct}\n");
        checkError(code + "x.fail()", " 自己的错误");
        checkError(code + "x.put({\"l\":[]})", "第 1 个参数可能被修改，必须是变量");
        checkError(code + "x.total(\"a\")", "第 1 个参数应为整数，不能是字符串");
        checkError(code + "print x.none(1)", "没有导出函数 'none'");
        // 选项中的宏与接口中的名字相同
        check("x=extern \"cpp\" \"-DN=3 -DT=int -DF=4 -DA=5 -DX=6\"{T f(T a){return N+F+A+X+a;} struct P{T v;}; exportrp f,P;} print x.f(1) p=x.P(2) print p.v()", "19\n2\n");
        checkError("x=extern \"cpp\" \"-lrpnone\"{int f(){return 1;} exportrp f;} x()", "错误:");
        checkError("x=extern \"cpp\" \"-DA=1\" \"-DB=2\"{int f(){return 1;} exportrp f;}", "此处应为 '{'");
    }

    // C++ 的对象由 C++ 保管，各处用的是同一个
    void testCppObjects() {
        const std::string code = R"rp(x=extern "cpp"{
struct Base { virtual ~Base() = default; std::string name = "base"; virtual int id() const { return 1; } };
struct Child : Base { Child() { name = "child"; } int id() const override { return 2; } };
struct Point { double x, y; double length() const { return std::sqrt(x * x + y * y); } void move(double dx, double dy = 1) { x += dx; y += dy; } };
class Counter { public: explicit Counter(int start) : n(start) {} int next() { return n++; } int operator()(int k) { return n + k; } private: int n; int secret() { return 0; } };
template <class T> class Stack { std::vector<T> v; public: void push(T a) { v.push_back(a); } T pop() { T r = v.back(); v.pop_back(); return r; } std::size_t size() const { return v.size(); } };
std::unique_ptr<Base> make(int k) { if (k == 0) return nullptr; if (k == 1) return std::make_unique<Base>(); return std::make_unique<Child>(); }
Child single;
Base* borrow() { return &single; }
int idOf(const Base& b) { return b.id(); }
double distance(const Point& a, const Point& b) { return std::hypot(a.x - b.x, a.y - b.y); }
exportrp Base, Child, Point, Counter, Stack, make, borrow, idOf, distance;
} )rp";
        check(code + "p=x.Point(3,4) print p.length() p.move(1) print p.y() p.x(10) print p.x() q=x.Point(p) print x.distance(p,q) q.x(9) print x.distance(p,q) print p print type(p)",
              "5.0\n5.0\n10.0\n0.0\n1.0\ncpp{Point}\nPoint\n");
        check(code + "c=x.Counter(5) d=c c.next() print d.next() print c(3) print c==d a=[c] a[0].next() print d.next()", "6\n10\ntrue\n8\n");
        check(code + "b=x.make(2) print b.id() print b.name() print x.idOf(b) print x.make(0) print x.make(1).id() print x.borrow().name() print x.idOf(x.Child())",
              "2\nchild\n2\nnone\n1\nchild\n2\n");
        check(code + "s=x.Stack.specialize(\"T\"=int) t=s() t.push(4) t.push(5) print t.pop() print t.size()", "5\n1\n");
        checkError(code + "c=x.Counter(1) c.secret()", "没有公有的 'secret'");
        checkError(code + "x.idOf(3)", "第 1 个参数应为 C++ 的 Base，不能是整数");
        checkError(code + "x.idOf(x.Point(1,2))", "第 1 个参数应为 C++ 的 Base，不能是C++ 对象");
        checkError(code + "s=x.Stack()", "要先用 specialize 指定模板参数");
    }

    void testUnbind() {
        check("a=1 b bind a unbind b b=2 print a print b", "1\n2\n");
        check("c=[1,2] d bind c e bind c unbind d d.0=9 e.1=8 print c print d", "[1,8]\n[9,2]\n");
        // 没有与别处共用时没有变化，其中的元素仍与别处绑定
        check("x=[1] y=2 x.0 bind y unbind x y=5 print x unbind x.0 y=7 print x", "[5]\n[5]\n");
        check("o={\"k\":1} o.k bind v unbind v v=3 print o o.k bind v unbind o.k o.k=4 print v", "{\"k\":1}\n1\n");
        // 键名
        check("k=\"a\" p={bind k:1} unbind p.\"a\" k=\"z\" print p p.a=2 print p", "{\"a\":1}\n{\"a\":2}\n");
        check("k=\"a\" p={bind k:1} unbind k k=\"z\" print p", "{\"a\":1}\n");
        check("unbind nothing print exists s=[1] s.1 bind s unbind s print s b=bytes([1]) unbind b[0] print b", "0\n[1,[...]]\nbytes([1])\n");
        check("struct s{↑ x=1; ↑} a=s() a.x bind n unbind a.x n=5 print a.x i=0 while i<3{i bind m unbind m m=9 i↑} print i", "1\n3\n");
        checkError("unbind 5", "1:8 unbind 后应为变量，或变量中的一项");
        checkError("unbind a+1", "unbind 后应为变量");
        checkError("unbind=5", "此处应为表达式");
    }

    void testCpp() {
        if (!std::getenv("RP_CXX") && std::system("c++ --version >cpp.log 2>&1") != 0) {
            std::cerr << "没有 C++ 编译器，跳过 extern \"cpp\" 的用例\n";
            return;
        }
        const std::string identity = "x=extern \"cpp\"{template <class T> T f(T a){return a;} exportrp f;} ";
        const std::string plain = "x=extern \"cpp\"{int f(int a){return a;} exportrp f;} ";
        check(R"(x=extern "cpp"{template <class T> hello(T g){}; exportrp hello;} y=x.specialize("T"=int);y(); print x print y print y.form() print x.form() print y.name())",
              "cpp{hello}\ncpp{hello<int>}\n{\"name\":\"hello\",\"types\":{\"T\":\"int\"}}\n{\"name\":\"hello\",\"types\":{\"T\":null}}\nhello\n");
        // 花括号、引号、注释、预处理指令原样交给 C++
        check(R"rp(x=extern "cpp"{
#define OPEN "{"  // {
#include <algorithm>
/* } ' */ int big = 1'000;
inline text(char c, double k = 1.5) { return std::string(OPEN) + c + '}' + R"x(}")x" + (k == 1.5 ? "\\\"" : "没有"); }
extern "C" { int plus(int a, int b) { return a + b + big; } }
exportrp text; exportrp plus
} print x.text("a") print x.text("a",2) print x.plus(1))rp",
              "{a}}\"\\\"\n{a}}\"没有\n1001\n");
        check(R"rp(m=extern "cpp"{
int n = 0;
int count() { return ++n; }
template <class T, int N = 2> T scale(T a, double k = 1.5) { return a * N * k; }
std::map<std::string, std::vector<double>> table(std::tuple<int, std::string> t, std::set<int> s, bool b) {
    return {{std::get<1>(t), {1.5, 2}}, {"n", {double(s.size()), double(b)}}};
}
auto any(auto a, auto b) { return a + b; }
template <class... T> auto sum(T... t) { return (0 + ... + t); }
std::tuple<char, std::pair<int, bool>, std::optional<int>> mixed(std::optional<int> a) { return {'c', {1, true}, a}; }
std::vector<unsigned char> raw(std::vector<unsigned char> x, const char* y, std::string_view z) { x.push_back(y[0]); x.push_back(z[0]); return x; }
exportrp count, scale, table, any, sum, mixed, raw; } m.count() print m.count()
f=m.member("scale") print f.specialize(int)(3) print f.specialize("T"=double,"N"=3)(1.5,1) print m.scale(2.5) t="float" print f.specialize("T"=t)
print m.table(@5,"k"@,{1,2},true) print m.any(1,2.5) print m.any("a","b") print m.sum(1,2,3.5) print m.sum()
print m.mixed(none) print [m.mixed(3)] print m.raw(bytes("a"),"b","c") print f.specialize("T"=int)==f.specialize(int) print f==m)rp",
              "2\n9\n4.5\n7.5\ncpp{scale<float>}\n{\"k\":[1.5,2.0],\"n\":[2.0,1.0]}\n3.5\nab\n6.5\n0\n\"c\",[1,true],none\n[[\"c\",[1,true],3]]\nbytes([97,98,99])\ntrue\nfalse\n");
        // 引用参数写回变量，与输出参数一样
        check(R"rp(m=extern "cpp"{ void up(std::map<std::string,int>& x){x["b"]=2;} template<class T> void push(std::vector<T>& v){v.push_back(v[0]);}
void swap2(int& a,int& b){std::swap(a,b);} exportrp up,push,swap2; } global t={"a":1} set v ↓{m.up(t) m.up(v) print v} global m set2 v ↓{m.up(t) m.up(v) print v}
set2({"c":7}) print t j={"k":["x"]} m.push(j.k) print j p=1 q=2 m.swap2(p,q) print p print q b=[1] c bind b[0] m.swap2(c,p) print b)rp",
              "{\"b\":2,\"c\":7}\n{\"a\":1,\"b\":2}\n{\"k\":[\"x\",\"x\"]}\n2\n1\n[2]\n");
        // 作为参数、放在结构体中、传给库函数
        check(plain + "use g ↓,r ↑{r=g(2)+g(3)} print use(x) struct s{↑ h=0 ↑ run a ↓,r ↑{r=h(a)}} k=s() k.h=x print k.run(4) print map([1,2.0],x) g=meta{k}.member(\"run\") print g(5) print g(\"a\"=6)",
              "5\n4\n[1,2]\n5\n6\n");
        check(R"(x=extern "cpp"{template <class T> T zero(){return T();} exportrp zero;} print x.specialize("T"=std::vector<int>)() print x.specialize("T"=unsigned long)() print x.specialize("T"=string)()+"!")", "[]\n0\n!\n");
        check("x=extern \"cpp\"{\n#include <cmath>\nexportrp hypot;} print x(3.0,4.0)", "5.0\n");
        checkError(plain + "print x(\"a\")", "第 1 个参数应为整数，不能是字符串");
        checkError(plain + "print x(1.5)", "应为整数，不能是 1.5");
        checkError(plain + "print x(3000000000)", "到 2147483647 的整数，不能是 3000000000");
        checkError(plain + "print x(1,2)", "最多有 1 个参数");
        checkError(plain + "print x(\"a\"=1)", "按次序传入");
        checkError(plain + "print x.g(1)", "没有导出函数 'g'");
        checkError(plain + "y=x.specialize(int)", "不是模板");
        checkError(plain + "print x(x)", "第 1 个参数应为整数，不能是C++ 函数");
        checkError(identity + "y=x.specialize(\"U\"=int)", "没有参数 'U'");
        checkError(identity + "y=x.specialize(\"T\"=t)", "'T' 应为 C++ 的类型");
        checkError(identity + "y=x.specialize(int,int)", "只有 1 个参数");
        checkError(identity + "y=x.specialize(int) y.specialize(\"T\"=int)", "已经指定");
        check(identity + "print x([1,\"a\"])", "[1,\"a\"]\n");
        checkError(R"(x=extern "cpp"{void f(int& a){} exportrp f;} x(1))", "第 1 个参数可能被修改，必须是变量");
        checkError(R"(x=extern "cpp"{void f(int a){} exportrp f;} print x(1))", "没有返回值，不能作为值");
        checkError(R"(x=extern "cpp"{void f(){throw std::runtime_error("坏了");} exportrp f;} x())", "1:71 C++ 函数 'f' 抛出异常: 坏了");
        checkError("x=extern \"cpp\"{int f(int a){\n  return b;\n}\nexportrp f;} x(1)", "2:10 C++ 编译错误: ");
        checkError(R"(x=extern "cpp"{template<class T> T* f(T* a){return a;} exportrp f;} y=x.specialize("T"=int))", "不能与这种 C++ 类型互相转换");
        checkError(R"(x=extern "cpp"{int g(); int f(){return g();} exportrp f;} x())", "undefined symbol");
        checkError(R"(x=extern "cpp"{int f(){return 1;} int g(){return 2;} exportrp f,g;} x())", "有多个函数");
        checkError(R"(x=extern "cpp"{int f(){return 1;} exportrp g;})", "1:44 extern \"cpp\" 中没有定义函数 'g'");
        checkError(R"(x=extern "cpp"{int f(){return 1;}})", "没有导出函数");
        checkError(R"(x=extern "cpp"{int f(){return 1;})", "1:15 extern \"cpp\" 的 '{' 没有配对的 '}'");
        checkError(R"(x=extern "c"{})", "extern 后应为 \"cpp\"");
        checkError(R"(extern "cpp"{int f(){return 1;} exportrp f;})", "结果要放入变量");
        checkError("y=5 y(1)", "只有函数才能调用，这里是整数");
        testCppValues();
        testCppObjects();
    }

    void testSyntaxErrors() {
        for (const char* source : {"a", "print", "a= )", "a= b=1", "↓a", "↑a", "while a<1{a↑", "}", "print (a", "a b", "print=1", "a.", "a.x", "a.x bind", "a=1:",
                                   "json=1", "a @ b", "a=1；", "/* x", "print 0x10"}) {
            checkError(source, "");
        }
        checkError("a↑b↑ )", "1:6 ");
        checkError("a=1\n变量 )", "2:4 ");
        checkError("a=\"\xff\"", "UTF-8");
    }

    void testNetwork() {
        check(R"rp(print encodeurl("a b/中") print decodeurl("a%20b%2F%E4%B8%AD%zz%") print query({"a":1,"b":"x y&"}) print query("a=1&b=x+y%26&c")
print parseurl("https://a.com:8443/x y?q=中#t") print parseurl("http://[::1]:80").host print number("x"))rp", R"rp(a%20b%2F%E4%B8%AD
a b/中%zz%
a=1&b=x%20y%26
{"a":"1","b":"x y&","c":""}
{"scheme":"https","host":"a.com","port":8443,"path":"/x%20y?q=%E4%B8%AD"}
[::1]
none
)rp");
        check(R"rp(s=listen(0) c=connect("127.0.0.1",s.port) d=s→→→;
c←←←"第一行\r\n第二" c←←←"行\nabcde" print d.line() print d.line() print d.take(3) e=d c.close() print str(e.rest()) print d→→→;print d.line()
s.timeout=0 print s→→→;s.close())rp", R"rp(第一行
第二行
bytes([97,98,99])
de
none
none
none
)rp");
        const std::string site = R"rp(struct app{
    n ↑
    ↑ index r ↑{r="<h1>你好</h1>"}
    ↑ add a ↓,b ↓,r ↑{n↑ r={"sum":int(a)+int(b)}}
    ↑ echo request ↓,r ↑{r=request.method+" "+request.rest+" "+request.text()}
    ↑ bad r ↑{while i=0;i<3{i↑ if t=i;t==2{r=deep(t)}}}
    ↑ nil r ↑{r=none}
    ↑ quiet{n=100}
    ↑ away r ↑{r=redirect("/a b")}
    ↑ file request ↓,r ↑{r=sendfile(".",request.rest)}
    deep k ↓,r ↑{x=[k,k+"x"]}
}
x=app() global w=website(0,meta{x})
ask m ↓,p ↓,body ↓,r ↑{
    c=connect("127.0.0.1",w.port) c←←←(m+" "+p+" HTTP/1.1\r\nConnection: close\r\nContent-Length: "+str(len(bytes(body)))+"\r\n\r\n"+body)
    while w.step(1)==0{}
    a=split(replace(str(c.rest()),"\r",""),"\n\n") r=split(a[0]," ")[1]+" "+a[1]
}
)rp";
        check(site + R"rp(print ask("GET","/","") print ask("GET","/add?a=3&b=4","") print ask("POST","/add","{\"a\":1,\"b\":2}") print ask("POST","/echo/x/%E4%B8%AD?z","hi")
print ask("GET","/bad","") print ask("GET","/bad","") print ask("GET","/nil","") print ask("GET","/quiet","") print ask("GET","/deep","") print ask("GET","/(+)","") print ask("HEAD","/","") print x)rp", R"rp(200 <h1>你好</h1>
200 {"sum":7}
200 {"sum":3}
200 POST x/中 hi
/bad 出错，第 11 行：无法对整数和字符串进行算术运算
500 程序出错了
/bad 出错，第 11 行：无法对整数和字符串进行算术运算
500 程序出错了
404 没有找到
204 
404 没有这个页面
404 没有这个页面
200 
app{n:100}
)rp");
        check(site + R"rp(write("网站文件.txt","内容") print ask("GET","/file/%E7%BD%91%E7%AB%99%E6%96%87%E4%BB%B6.txt","") print ask("GET","/file/../x","") print ask("GET","/file/%2e%2e/x","") delete("网站文件.txt") print ask("GET","/away","")
c=connect("127.0.0.1",w.port) c←←←"POST /echo HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n" w.step(1) w.step(1) c←←←"2;x\r\nde\r\n0\r\n\r\nGET /nil HTTP/1.1\r\n\r\n" print w.step(1)
c.line() while h=c.line();h!=""{h=c.line()} print str(c.take(11))
d=connect("127.0.0.1",w.port) d←←←"GET / HTTP/1.1\r\nContent-Length: x\r\n\r\n" w.step(1) w.step(1) print d.line())rp", R"rp(200 内容
404 没有这个文件
404 没有这个文件
302 
2
POST  abcde
HTTP/1.1 400 -
)rp");
        checkError(R"rp(s=listen(0) c=connect("127.0.0.1",s.port) c.timeout=0.05 c.line())rp", "没有收到内容");
        checkError(R"rp(connect("127.0.0.1",1))rp", "无法连接 127.0.0.1");
        checkError(R"rp(fetch("ftp://a"))rp", "只支持 http 和 https");
        checkError(R"rp(fetch("http://a",{"methd":1}))rp", "不认识选项");
        checkError(R"rp(connect("a",70000))rp", "端口应为");
        checkError(R"rp(reply(200,1,{"a":"b\r\nc"}) x=网站() )rp", "没有定义函数");
    }

    // 对方是另一个线程中的服务端，因此不放入编译对照
    void testFetch() {
        const int server = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof(address);
        ++total;
        if (::bind(server, reinterpret_cast<sockaddr*>(&address), size) != 0 || ::listen(server, 8) != 0) {
            ++failures;
            std::cerr << "失败: 无法建立服务端\n";
            return;
        }
        ::getsockname(server, reinterpret_cast<sockaddr*>(&address), &size);
        const std::vector<std::string> replies{
            "HTTP/1.1 302 Found\r\nLocation: /b?x=1\r\nContent-Length: 0\r\n\r\n",
            "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nX-A: 1\r\nx-a: 2\r\n\r\n3\r\nabc\r\n4\r\ndefg\r\n0\r\n\r\n",
            "HTTP/1.0 404 Not Found\r\n\r\nuntil close",
            "HTTP/1.1 200 OK\r\nContent-Length: 7\r\n\r\n{\"a\":1}",
        };
        std::string requests;
        std::thread thread([&] {
            for (const std::string& reply : replies) {
                const int client = ::accept(server, nullptr, nullptr);
                char buffer[4096];
                const auto count = ::recv(client, buffer, sizeof(buffer), 0);
                if (count > 0) requests += std::string(buffer, static_cast<size_t>(count)).substr(0, 20) + "\n";
                if (::send(client, reply.data(), reply.size(), 0) < 0) requests += "无法发送\n";
                ::close(client);
            }
        });
        std::ostringstream output;
        const std::string url = "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port));
        try {
            rp::Interpreter(output).run(rp::parse("u=\"" + url + "\" r=fetch(u+\"/a\") print r.text() print r.url==u+\"/b?x=1\" print r.headers[\"x-a\"] "
                                                  "r=fetch(u) print r.status print r.text() print post(u,{\"b\":2}).data().a"));
        } catch (const rp::Error& error) {
            output << error.what();
        }
        thread.join();
        ::close(server);
        const std::string expected = "abcdefg\ntrue\n1, 2\n404\nuntil close\n1\n";
        const bool asked = requests.starts_with("GET /a HTTP/1.1\r\n") && requests.find("GET /b?x=1 HTTP/1.1") != std::string::npos && requests.find("POST / HTTP/1.1") != std::string::npos;
        if (output.str() == expected && asked) return;
        ++failures;
        std::cerr << "失败: fetch\n  实际: " << output.str() << requests << '\n';
    }

    void testImages() {
        check(R"rp(p=image(4,3,"white") p.fill="red" p.pen=none p.rect(1,1,2,1) print p.at(1,1) print p.at(3,1) print p.at(9,9)
p.put(0,0,"#0f08") print p.at(0,0) q=image(p.png()) print q==p print p==image(4,3) print -p==p print (-(-p))==p
a=p+p b=p/p d=p*2 print a.width print b.height print d.at(3,3) r=p.rotate(90) print @r.width,r.height@ print r.at(1,1) print r.at(2,0)
print p.mirror().at(3,0) print p.flip().at(0,2) print p.gray().at(1,1) print p.crop(1,1,2,2).at(0,0) print p.crop(-1,0,2,2).at(0,0)
save(p,"图.png") print image("图.png")==p delete("图.png"))rp", R"rp([255,0,0,255]
[255,255,255,255]
[0,0,0,0]
[0,255,0,136]
true
false
false
true
8
6
[255,64,64,255]
3,4
[255,0,0,255]
[0,255,0,136]
[0,255,0,136]
[0,255,0,136]
[76,76,76,255]
[255,0,0,255]
[0,0,0,0]
true
)rp");
        check(R"rp(p=image(9,9,"white") p.move(1,1) p→→4 p↓3 print @p.x,p.y@ print p.at(3,1) print p.at(3,0) print p.at(5,4) print p.at(6,4) print p.at(6,2)
p.clear("black") p.pen=none p.fill="white" p.circle(4,4,3) print p.at(4,4)[0] print p.at(0,0)[0] print p.at(4,1)[0]>100
n=0 while i:0→81{n↑(p.data[4*i])} print abs(n/255-9*pi())<0.6
p.clear("black") p.polygon([[0,0],[8,0],[8,8],[0,8]]) print p.at(4,4)[0])rp", R"rp(5,4
[0,0,0,255]
[255,255,255,255]
[0,0,0,255]
[255,255,255,255]
[255,255,255,255]
255
0
true
true
255
)rp");
        check(R"rp(p=image(8,8,"white") print p.blur(2).at(3,3) print p.sharpen()==p print p.bright(0.5).at(0,0) print p.fade(0).at(0,0) print p.contrast(0).at(0,0) print p.resize(3,2)==image(3,2,"white")
print color("#f80") print color("Red") print color([1,2,3]) print p.convolve([[0,0,0],[0,1,0],[0,0,0]])==p)rp", R"rp([255,255,255,255]
true
[128,128,128,255]
[255,255,255,0]
[128,128,128,255]
true
[255,136,0,255]
[255,0,0,255]
[1,2,3,255]
true
)rp");
        checkError(R"rp(image("a"))rp", "无法");
        checkError(R"rp(image(bytes("abc")))rp", "不是 PNG");
        checkError(R"rp(x=image(2,2).png() image(slice(x,0,50)))rp", "不完整");
        checkError(R"rp(image(0,1))rp", "正整数");
        checkError(R"rp(color("rd"))rp", "不认识颜色");
        checkError(R"rp(save(image(1,1),"a.jpg"))rp", "只能写成 .png");
        checkError(R"rp(p=image(9,9) write("假字体.ttf","这不是一个字体文件，只是一段文字") p.font="假字体.ttf" p.text(0,0,"a",5))rp", "不是 TrueType");
        if (std::filesystem::exists("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")) {
            check("p=image(60,20,\"white\") p.text(1,1,\"H\",16) n=0 while i:0→1200{if p.data[4*i]<128{n↑}} print 20<n<80 print p.measure(\"HH\",16)==2*p.measure(\"H\",16) print p.measure(\"a\\nbbb\",9)==p.measure(\"bbb\",9)", "true\ntrue\ntrue\n");
        }
    }

    void testInterface() {
        const std::string page = R"rp(struct app{
    ↑
    n
    name=""
    k=30
    big
    todo=[]
    ↑
    ↑ put{if name!=""{todo←←←name name=""}}
    ↑ take i ↓{todo=[] n=i}
    ↑ bad{x=0+"a"}
    secret=5
    ↑ view r ↑{r=heading(n)/(field("name","名字","put")+button("加","put")+button("取","take",7))/str(todo) if n→8{r=field("secret")}}
}
x=app() global w=screen(meta{x},{"title":"<T>"})
send s ↓,r ↑{d=connect("127.0.0.1",w.port) d←←←(s) w.step(1) w.step(1) r=d.line()}
ev s ↓,r ↑{r=send("POST /event HTTP/1.1\r\nHost: localhost\r\nX-RP: 1\r\nConnection: close\r\nContent-Length: "+str(len(bytes(s)))+"\r\n\r\n"+s)}
global c=connect("127.0.0.1",w.port) c←←←"GET /stream HTTP/1.1\r\nHost: localhost\r\n\r\n" w.step(1) w.step(1)
shown{
    s=c.line() while starts(s,"data")==false{s=c.line()} r=parse(slice(s,6)) print r.html if r.error!=""{print r.error}
}
)rp";
        check(page + R"rp(shown print w.pages() ev("{\"set\":\"name\",\"value\":\"<b>\"}") shown ev("{\"call\":\"put\"}") shown print x.todo ev("{\"call\":\"bad\"}") shown
ev("{\"call\":\"take\",\"arg\":7}") shown ev("{\"set\":\"k\",\"value\":\"7.5\"}") ev("{\"set\":\"big\",\"value\":true}") ev("{\"set\":\"secret\",\"value\":1}") ev("{\"call\":\"secret\"}") print x
print send("POST /event HTTP/1.1\r\nHost: localhost\r\n\r\n") print send("GET / HTTP/1.1\r\nHost: evil.com\r\n\r\n") print send("GET / HTTP/1.1\r\nHost: localhost:80\r\n\r\n")
c.close() w.step(1) print w.pages())rp", R"rp(<div class="column"><h1>0</h1><div class="row"><input data-set="name" type="text" placeholder="名字" aria-label="名字" data-call="put" value=""><button data-call="put">加</button><button data-call="take" data-arg="[7]">取</button></div><span>[]</span></div>
1
<div class="column"><h1>0</h1><div class="row"><input data-set="name" type="text" placeholder="名字" aria-label="名字" data-call="put" value="&lt;b&gt;"><button data-call="put">加</button><button data-call="take" data-arg="[7]">取</button></div><span>[]</span></div>
<div class="column"><h1>0</h1><div class="row"><input data-set="name" type="text" placeholder="名字" aria-label="名字" data-call="put" value=""><button data-call="put">加</button><button data-call="take" data-arg="[7]">取</button></div><span>[&quot;&lt;b&gt;&quot;]</span></div>
["<b>"]
错误 第 11 行：无法对整数和字符串进行算术运算
<div class="column"><h1>0</h1><div class="row"><input data-set="name" type="text" placeholder="名字" aria-label="名字" data-call="put" value=""><button data-call="put">加</button><button data-call="take" data-arg="[7]">取</button></div><span>[&quot;&lt;b&gt;&quot;]</span></div>
第 11 行：无法对整数和字符串进行算术运算
<div class="column"><h1>7</h1><div class="row"><input data-set="name" type="text" placeholder="名字" aria-label="名字" data-call="put" value=""><button data-call="put">加</button><button data-call="take" data-arg="[7]">取</button></div><span>[]</span></div>
app{n:7,name:"",k:7.5,big:1,todo:[]}
HTTP/1.1 403 -
HTTP/1.1 403 -
HTTP/1.1 200 OK
0
)rp");
        check(R"rp(e=label("a")+"b"+label(3) print len(e.items) g=e/heading(1) print len(g.items) f=e+image(1,1) print f.items[3].tag print len(e.items)
print label(1).style({"color":"red","width":9,"opacity":0.5}).attributes.style print grid([["a"],[none]]).items[0].items[1].items[0].tag)rp", R"rp(3
2
img
3
color:red;width:9px;opacity:0.5;
td
)rp");
        checkError(R"rp(struct a{x} y=a() screen(meta{y}))rp", "应有公有的函数 view");
        checkError(R"rp(screen(label(1),{"prt":1}))rp", "不认识选项");
        checkError(R"rp(link("a","javascript:x"))rp", "不能使用");
    }

    // 用后端编译为动态库，再由 runner（rprun）执行。比较标准输出、标准错误和退出码
    void testCompiled(const std::string& runner) {
    const auto directory = std::filesystem::temp_directory_path() / ("rp-llvm-" + std::to_string(std::random_device{}()));
        std::filesystem::create_directory(directory);
        const std::vector<std::string> cases(sources.begin(), sources.end());
        std::atomic<size_t> next = 0;
        std::mutex mutex;

        auto work = [&] {
            for (size_t i = next++; i < cases.size(); i = next++) {
                const std::string& source = cases[i];
                const std::string base = (directory / std::to_string(i)).string();
                std::string code;
                std::ostringstream output;
                std::ostringstream errors;
                std::string status = "0";
                rp::Sources files{{"测试.rp", source}};
                {
                    std::lock_guard lock(mutex);  // Runtime 不支持多线程
                    try {
                        rp::Program program = rp::parse(files);
                        code = rp::generateIR(program, files);
                        rp::Interpreter(output).run(program);
                    } catch (const rp::Error& error) {
                        if (code.empty()) continue;  // 语法错误，没有可执行的程序
                        rp::report(errors, files, error);
                        status = "1";
                    }
                }
                std::string failure;
                try {
                    rp::backend::buildShared(code, base + ".so", static_cast<int>(i % 4));  // 各种优化程度都用到
                } catch (const std::exception& error) {
                    failure = error.what();
                }
                if (failure.empty()) {
                    const std::string execute = "\"" + runner + "\" \"" + base + ".so\" >\"" + base + ".out\" 2>\"" + base + ".err\"; echo $? >\"" + base + ".status\"";
                    if (std::system(execute.c_str()) != 0) failure = "无法执行";
                    std::string actual = readFile(base + ".out") + readFile(base + ".err") + readFile(base + ".status");
                    if (actual != output.str() + errors.str() + status + "\n") failure = "编译后的结果: " + actual;
                }
                std::lock_guard lock(mutex);
                ++total;
                if (failure.empty()) continue;
                ++failures;
                std::cerr << "失败: " << source.substr(0, 200) << "\n  解释执行: " << output.str() << errors.str() << "\n  " << failure << '\n';
            }
        };
        std::vector<std::thread> threads;
        for (unsigned i = 0; i < std::max(1u, std::thread::hardware_concurrency()); ++i) threads.emplace_back(work);
        for (std::thread& thread : threads) thread.join();
        std::filesystem::remove_all(directory);
    }

}  // namespace

int main(int argc, char* argv[]) {
    // 在临时目录中执行，用例和文档 import 的模块都写在这里
    const std::string document = argc > 1 ? std::filesystem::absolute(argv[1]).string() : "";
    const auto comparer = std::filesystem::absolute(argc > 2 ? argv[2] : "-");
    const auto directory = std::filesystem::temp_directory_path() / ("rp-test-" + std::to_string(std::random_device{}()));
    std::filesystem::create_directory(directory);
    std::filesystem::current_path(directory);
    ::setenv("XDG_CACHE_HOME", directory.c_str(), 1);  // extern "cpp" 的编译结果，编译后的用例也使用它
    const std::string only = argc > 4 ? argv[4] : "";  // 第四个参数指定只运行一个测试函数
    const struct {
        const char* name;
        void (*fn)();
    } all[] = {{"testBasics", testBasics}, {"testSwitch", testSwitch}, {"testExpressions", testExpressions}, {"testArrowStatement", testArrowStatement}, {"testArrowExpression", testArrowExpression}, {"testMultiValue", testMultiValue}, {"testDivision", testDivision}, {"testReset", testReset}, {"testDownArrow", testDownArrow}, {"testPowers", testPowers}, {"testNames", testNames}, {"testVariable", testVariable}, {"testFlow", testFlow}, {"testTuple", testTuple}, {"testCombinedArrows", testCombinedArrows}, {"testJson", testJson}, {"testKeys", testKeys}, {"testBind", testBind}, {"testBindInside", testBindInside}, {"testLoops", testLoops}, {"testFresh", testFresh}, {"testHeaders", testHeaders}, {"testPriority", testPriority}, {"testElse", testElse}, {"testSets", testSets}, {"testElements", testElements}, {"testIntegers", testIntegers}, {"testFunctions", testFunctions}, {"testStructs", testStructs}, {"testMembers", testMembers}, {"testMeta", testMeta}, {"testNested", testNested}, {"testEnums", testEnums}, {"testSteps", testSteps}, {"testLowerings", testLowerings}, {"testModules", testModules}, {"testLibrary", testLibrary}, {"testRpLibrary", testRpLibrary}, {"testKeyIndex", testKeyIndex}, {"testBytes", testBytes}, {"testFiles", testFiles}, {"testWorkbook", testWorkbook}, {"testOperators", testOperators}, {"testCursor", testCursor}, {"testNetwork", testNetwork}, {"testFetch", testFetch}, {"testImages", testImages}, {"testInterface", testInterface}, {"testCpp", testCpp}, {"testUnbind", testUnbind}, {"testSyntaxErrors", testSyntaxErrors}, {"testProject", testProject}, {"testAttempt", testAttempt}};
    for (const auto& item : all) {
        if (only.empty() || only == item.name) item.fn();
    }
    if (only.empty() && argc > 1) testDocument(document);
    if (const char* count = std::getenv("RP_FUZZ")) {
        mutations = std::atoi(count);
        argumentSeed = static_cast<unsigned>(mutations);
    }
    if (only.empty() && argc > 2 && argv[2] != std::string("-")) testVersions(comparer);
    if (only.empty() && argc > 3) {
        ::setenv("RP_CXXFLAGS", "-DRP_COMPILED", 1);  // 使 C++ 重新编译，其中的全局变量从头开始
        testCompiled(argv[3]);
    }
    std::filesystem::current_path(directory.parent_path());
    std::filesystem::remove_all(directory);
    std::cout << total - failures << "/" << total << " 通过\n";
    return failures == 0 ? 0 : 1;
}
