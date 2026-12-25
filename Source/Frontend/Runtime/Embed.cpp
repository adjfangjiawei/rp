#include <fstream>
#include <iostream>
#include <sstream>

#include "Cpp.h"

// 构建时执行：把标准库嵌入程序。各个文件中 extern "cpp" 的内容合成一个 C++ 文件，与运行时库一起编译，其余的 rp 代码成为字符串。
//   rpembed Bridge.h 源码.cpp 函数.cpp 基本的文件… -- 其余的文件…
// 也可以只编译一个 rp 程序中 名字=extern "cpp"{…} 的内容，与编译出的程序链接后，执行时不需要 C++ 编译器：
//   rpembed --program 函数.cpp 文件…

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
        std::string code;     // C++ 代码
        std::string entries;  // 导出的各个函数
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

        // 取出 source 中的 extern "cpp"{…}，那里只留下换行，使错误信息中的行号不变
        std::string extract(const std::string& path, std::string source) {
            const std::string opening = "\nextern \"cpp\"{";
            for (size_t begin = source.find(opening); begin != std::string::npos; begin = source.find(opening, begin)) {
                const size_t start = begin + opening.size();
                const size_t end = rp::findCppEnd(source, start);
                if (end == std::string::npos) throw std::runtime_error(path + "：extern \"cpp\" 没有配对的 '}'");
                rp::Location location;
                location.line = 2;
                location.column = static_cast<int>(opening.size());
                for (size_t i = 0; i < begin; ++i) location.line += source[i] == '\n';
                add(path, *rp::parseCpp(source.substr(start, end - start), "", "", location));
                std::string blank;
                for (size_t i = begin; i < end; ++i) blank += source[i] == '\n' ? "\n" : "";
                source.replace(begin, end + 1 - begin, blank);
            }
            return source;
        }

        void add(const std::string& path, const rp::CppBlock& block) {
            std::string text = block.text;
            const std::string mark = " \"rp\"\n";
            for (size_t i = text.find(mark); i != std::string::npos; i = text.find(mark, i)) text.replace(i, mark.size(), " \"" + path + "\"\n");
            code += text + "\n#line 1 \"bridge\"\n";
            for (const rp::CppFunction& function : block.functions) {
                code += rp::cppEntry(function, count, "", !function.isDeduced, "", "");
                entries += "    {\"" + function.name + "\", {";
                for (const std::string& input : function.inputs) entries += "\"" + input + "\", ";
                entries += "}, " + std::to_string(function.least) + ", rp_call_" + std::to_string(count++) + "},\n";
            }
        }
    };

}  // namespace

int main(int count, char** arguments) {
    try {
        if (count < 4) throw std::runtime_error("参数不足");
        Library library;
        if (std::string(arguments[1]) == "--runtime") {
            // 把运行时源码嵌入，后端编译用户程序时写出来当作普通代码编进程序
            std::string out = "#include <string>\n#include <utility>\n#include <vector>\n\n"
                              "// 运行时源码（构建时嵌入）。编译程序时随程序一起编译，没有单独的运行时库\n"
                              "namespace rp {\n\nextern const std::vector<std::pair<std::string, std::string>> cppRuntime;\nconst std::vector<std::pair<std::string, std::string>> cppRuntime = {\n";
            for (int i = 3; i < count; ++i) {
                const std::string path = arguments[i];
                const size_t slash = path.find_last_of('/');
                const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
                const std::string content = read(path);
                if (content.find(")rpSrc\"") != std::string::npos) throw std::runtime_error("运行时源码中不能含有 )rpSrc\"：" + path);
                out += "    {\"" + name + "\", std::string(R\"rpSrc(" + content + ")rpSrc\")},\n";
            }
            out += "};\n\n}  // namespace rp\n";
            write(arguments[2], out);
            return 0;
        }
        if (std::string(arguments[1]) == "--program") {
            for (int i = 3; i < count; ++i) library.compile(arguments[i], read(arguments[i]));
            write(arguments[2], "#define RP_LIBRARY\n#include \"Cpp.h\"\n#include \"Library.h\"\n" + library.code);
            return 0;
        }
        std::string source[2];
        int part = 0;
        for (int i = 4; i < count; ++i) {
            const std::string path = arguments[i];
            if (path == "--") {
                ++part;
            } else {
                source[part] += literal(library.extract(path, read(path)));
            }
        }
        write(arguments[2], "#include \"Library.h\"\n\nconst std::string rp::librarySource =\n" + source[0] +
                                "    \"\";\n\nconst std::string rp::extraLibrarySource =\n" + source[1] + "    \"\";\n");
        write(arguments[3], "#define RP_LIBRARY\n#include \"Cpp.h\"\n#include \"Library.h\"\n" + library.code +
                                "\nconst std::vector<rp::LibraryFunction> rp::libraryEntries = {\n" + library.entries +
                                "};\n\nconst std::string rp::cppBridge =\n" + literal(read(arguments[1])) + "    \"\";\n");
        return 0;
    } catch (const rp::Error& error) {
        std::cerr << "第 " << error.location.line << " 行：" << error.what() << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
