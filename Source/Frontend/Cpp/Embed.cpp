#include <fstream>
#include <iostream>
#include <sstream>

#include "Cpp.h"

// 构建时执行：把程序中 名字=extern "cpp"{…} 的内容合成为一个 C++ 文件，与编译出的程序链接：
//   rpembed --program 函数.cpp 文件…
// 或把构建时生成的支持代码 IR 嵌入二进制，编译用户程序时交给后端一起编译（见 SupportIR.h）：
//   rpembed --support-ir 输出.cpp Bridge.h 文件.ll…

namespace {

    std::string read(const std::string& path) {
        std::ifstream file(path, std::ios::binary);
        std::ostringstream content;
        content << file.rdbuf();
        if (!file) throw std::runtime_error("无法读取 " + path);
        return content.str();
    }
    void write(const std::string& path, const std::string& content) {
        std::ofstream file(path, std::ios::binary);
        file << content;
        file.close();
        if (!file) throw std::runtime_error("无法写入 " + path);
    }

    // 把任意文本编成代码：按 64KB 分块以原始字符串字面量拼进 std::string，单个十几MB 的字面量词法处理极慢
    std::string embeddedText(const std::string& content) {
        std::string text = "std::string result; result.reserve(" + std::to_string(content.size()) + ");\n";
        for (size_t at = 0; at < content.size(); at += 65536)
            text += "result += R\"rpSrc(" + content.substr(at, 65536) + ")rpSrc\";\n";
        return text;
    }

    std::string literal(const std::string& content) {
        if (content.find(")rplib\"") != std::string::npos) throw std::runtime_error("标准库中不能含有 )rplib\"");
        return "    std::string(R\"rplib(" + content + ")rplib\") +\n";
    }

    struct Library {
        std::string code;  // C++ 代码
        size_t count = 0;

        // 登记 source 中的各段 C++ 代码
        void compile(const std::string& path, const std::string& source) {
            const std::string opening = "=extern \"cpp\"{";
            for (size_t begin = source.find(opening); begin != std::string::npos; begin = source.find(opening, begin)) {
                begin += opening.size();
                const size_t end = rp::findCppEnd(source, begin);
                if (end == std::string::npos) throw std::runtime_error(path + "：extern \"cpp\" 没有配对的 '}'");
                rp::Location location;
                for (size_t i = 0; i < begin; ++i) location.line += source[i] == '\n';
                const std::string text = source.substr(begin, end - begin);
                const auto block = rp::parseCpp(text, "", "", location);
                const size_t first = count;
                add(path, *block);
                code += "static const rp::Prebuilt prebuilt" + std::to_string(first) + "(\n" + literal(text) + "    \"\", {";
                for (size_t i = first; i < count; ++i) code += "rp_call_" + std::to_string(i) + ", ";
                code += "});\n";
            }
        }

        void add(const std::string& path, const rp::CppBlock& block) {
            std::string text = block.text;
            const std::string mark = " \"rp\"\n";
            for (size_t i = text.find(mark); i != std::string::npos; i = text.find(mark, i)) text.replace(i, mark.size(), " \"" + path + "\"\n");
            code += text + "\n#line 1 \"bridge\"\n";
            for (const rp::CppFunction& function : block.functions) {
                code += rp::cppEntry(function, count, "", !function.isDeduced, "", "");
                ++count;
            }
        }
    };

}  // namespace

int main(int count, char** arguments) {
    try {
        if (count < 4) throw std::runtime_error("参数不足");
        Library library;
        if (std::string(arguments[1]) == "--bridge-text") {
            // 生成编进支持代码的 cppBridge 定义：内容与 --support-ir 给宿主的那份相同。
            // 宿主用支持代码原生对象时 cppBridge 由这份定义（SupportIR.cpp 里不再定义），
            // 编进用户程序时支持代码靠这份才能即时编译桥（见 Cpp.cpp 的 Native::compile）
            const std::string bridge = read(arguments[3]);
            if (bridge.find(")rpSrc\"") != std::string::npos) throw std::runtime_error("Bridge.h 中不能含有 )rpSrc\"");
            write(arguments[2],
                  "#include <string>\n\nnamespace rp {\n\nnamespace {\n\nstd::string rpBridgeText() {\n" +
                      embeddedText(bridge) +
                      "return result;\n}\n\n}  // namespace\n\n"
                      "const std::string cppBridge = rpBridgeText();\n\n}  // namespace rp\n");
            return 0;
        }
        if (std::string(arguments[1]) == "--support-ir") {
            // 把支持代码的 IR 模块（构建时由 clang++ -emit-llvm 生成）和 Bridge.h 嵌入（分块见 embeddedText）
            std::string out = "#include <string>\n#include <vector>\n\nnamespace rp {\n\nnamespace {\n";
            std::string bridge;
            std::vector<std::string> builders;
            for (int i = 3; i < count; ++i) {
                const std::string path = arguments[i];
                const size_t slash = path.find_last_of('/');
                const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
                const std::string content = read(path);
                if (content.find(")rpSrc\"") != std::string::npos) throw std::runtime_error("嵌入的内容中不能含有 )rpSrc\"：" + path);
                if (name == "Bridge.h") {
                    bridge = content;
                    continue;
                }
                const std::string function = "rpEmbedded" + std::to_string(builders.size());
                builders.push_back(function);
                out += "std::string " + function + "() {\n" + embeddedText(content) + "return result;\n}\n";
            }
            // 传了 Bridge.h 才在这里定义 cppBridge；宿主用支持代码原生对象时由 BridgeText.cpp 定义，避免重复定义
            if (!bridge.empty())
                out += "std::string rpEmbeddedBridge() {\n" + embeddedText(bridge) + "return result;\n}\n\n";
            out += "}  // namespace\n\n"
                   "extern const std::vector<std::string> cppSupportIr;\nconst std::vector<std::string> cppSupportIr = {";
            for (const std::string& function : builders) out += function + "(), ";
            out += "};\n";
            if (!bridge.empty())
                out += "\nextern const std::string cppBridge;\nconst std::string cppBridge = rpEmbeddedBridge();\n";
            out += "\n}  // namespace rp\n";
            write(arguments[2], out);
            return 0;
        }
        if (std::string(arguments[1]) == "--program") {
            for (int i = 3; i < count; ++i) library.compile(arguments[i], read(arguments[i]));
            write(arguments[2], "#define RP_LIBRARY\n#include \"Cpp.h\"\n#include \"Library.h\"\n" + library.code);
            return 0;
        }
        throw std::runtime_error("用法：rpembed --program <输出> <文件>…，或 --support-ir <输出> <文件>…，或 --bridge-text <输出> Bridge.h");
        return 0;
    } catch (const rp::Error& error) {
        std::cerr << "第 " << error.location.line << " 行：" << error.what() << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
