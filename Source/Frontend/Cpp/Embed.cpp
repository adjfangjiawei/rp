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
        if (std::string(arguments[1]) == "--support-ir") {
            // 把支持代码的 IR 模块（构建时由 clang++ -emit-llvm 生成）和 Bridge.h 嵌入
            std::string out = "#include <string>\n#include <vector>\n\n"
                              "namespace rp {\n\nextern const std::vector<std::string> cppSupportIr;\nconst std::vector<std::string> cppSupportIr = {\n";
            std::string bridge;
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
                out += "    std::string(R\"rpSrc(" + content + ")rpSrc\"),\n";
            }
            if (bridge.empty()) throw std::runtime_error("--support-ir 的文件里要有 Bridge.h");
            out += "};\n\nextern const std::string cppBridge;\nconst std::string cppBridge = std::string(R\"rpSrc(" + bridge + ")rpSrc\");\n\n}  // namespace rp\n";
            write(arguments[2], out);
            return 0;
        }
        if (std::string(arguments[1]) == "--program") {
            for (int i = 3; i < count; ++i) library.compile(arguments[i], read(arguments[i]));
            write(arguments[2], "#define RP_LIBRARY\n#include \"Cpp.h\"\n#include \"Library.h\"\n" + library.code);
            return 0;
        }
        throw std::runtime_error("用法：rpembed --program <输出> <文件>…，或 --support-ir <输出> <文件>…");
        return 0;
    } catch (const rp::Error& error) {
        std::cerr << "第 " << error.location.line << " 行：" << error.what() << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
