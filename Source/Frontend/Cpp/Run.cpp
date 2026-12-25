// rprun：只执行编译好的程序（rpc -o 程序.so），不含前端和后端，因此很小。导出的安卓应用使用它
//   rprun [--live] 程序.so
#include <exception>
#include <iostream>
#include <optional>
#include <string>

#include "Compiled.h"
#include "LiveOutput.h"

int main(int count, char** arguments) {
    const bool isLive = count == 3 && std::string(arguments[1]) == "--live";
    if (count != 2 && !isLive) {
        std::cerr << "用法: " << arguments[0] << " [--live] <程序.so>\n";
        return 1;
    }
    try {
        std::optional<rp::LiveOutput> live;
        if (isLive) live.emplace();
        const std::string path = arguments[count - 1];
        return rp::runCompiled(path.find('/') == std::string::npos ? "./" + path : path);
    } catch (const std::exception& error) {
        std::cerr << "错误: " << error.what() << '\n';
        return 1;
    }
}
