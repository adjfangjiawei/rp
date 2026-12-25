#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "Bridge.h"
#include "Bytes.h"

namespace rp {

    struct CppBlock;

    // 标准库只有清单在这里，内容都在 Library 目录的 .rp 文件中，随程序一起编译：
    // 基本的部分先解析，其余用到时才解析；后者可以使用前者，反过来不行，两者的函数不能同名
    inline const std::vector<std::string> basicLibraryFiles = {"基础.rp", "压缩.rp", "数学.rp", "字符串.rp", "容器.rp",
                                                               "JSON.rp", "时间.rp", "文件.rp", "工作簿.rp"};
    inline const std::vector<std::string> extraLibraryFiles = {"网络.rp", "图像.rp", "界面.rp", "插件.rp", "数据库.rp"};

    // 标准库所在的目录：环境变量 RP_LIBRARY_DIR 指定时用它，否则在程序旁边的 Library 目录中找
    std::filesystem::path libraryDirectory();

    // 标准库中 extern "cpp" 导出的函数。参数都是输入
    struct LibraryFunction {
        const char* name;
        std::vector<std::string> inputs;
        size_t least;  // 参数的个数，inputs 中其余的有缺省值
        RpEntry entry;
        int part = 0;  // 所在的分部：1 基本，2 其余
    };

    // 把一个标准库块中导出的函数按名字登记（解析标准库时调用）。函数体第一次用到时才编译，之后留着
    void registerLibraryBlock(const std::shared_ptr<const CppBlock>& block);
    // 从一段 rp 源码中找出全部 extern "cpp" 块并登记，返回抹掉这些块之后的源码（块里只剩换行，行号不变）
    std::string registerLibraryText(const std::string& source, const std::string& directory, int part = 0);
    // 已登记的标准库块本身
    std::vector<std::shared_ptr<const CppBlock>> libraryBlockPtrs();
    // 已登记的标准库函数，按名字排序
    std::vector<const LibraryFunction*> libraryList();
    // 已登记的标准库块（原文、选项、目录、行、列），编译程序时编入程序
    std::vector<std::vector<std::string>> libraryBlockTexts();

    const LibraryFunction* findLibrary(const std::string& name);

}  // namespace rp
