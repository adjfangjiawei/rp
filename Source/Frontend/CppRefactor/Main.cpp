// 重构中的 C++ 编译版前端骨架（refactor 分支，见同目录 README.md）。
// 本文件目前只是架子：命令行入口与用法的桩，具体功能（词法、语法、编译期检查、生成代码）
// 按逐项指定的顺序再实现，不在这里预设实现。
#include <cstdio>
#include <cstring>

namespace {

void usage() {
    std::printf(
        "rp-refactor（重构骨架）\n"
        "用法: rp-refactor [--help|--version]\n"
        "说明: 本分支只搭架子，编译功能尚未实现，将逐项实现并在重构 issue 中记录。\n");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0)) {
        usage();
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--version") == 0) {
        std::printf("rp-refactor skeleton\n");
        return 0;
    }
    if (argc < 2) {
        usage();
        return 0;
    }
    // 骨架阶段：任何编译请求都明确报告尚未实现，不静默假装成功。
    std::fprintf(stderr, "rp-refactor: 骨架阶段，编译功能尚未实现（待逐项开发）。\n");
    return 1;
}
