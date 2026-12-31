// 子模块声明合并（mergeChildModule）：多文件同名子模块以不同导出标志声明时在合并点报错。
// 登记表本体（NamedRegistry 的 interning/行走）为头内实现，见 Registry.h。
#include "ModuleInternal.h"

namespace rp::modules {

    void mergeChildModule(System& system, int parentNode, const std::string& childName, bool exported,
                          const Location& declaration) {
        NamedChild& child = system.named_.childSlot(parentNode, childName);
        // intern 可能已建占位条目(childIndex>=0, declaration 空): 此时不算已合并, 不得误判冲突;
        // 已合并条目的 declaration 必已落盘, 故以 declaration 是否为空判首次合并(与旧语义等价)。
        const bool firstMerge = child.declaration.file.empty();
        if (firstMerge) child.declaration = declaration;
        if (!firstMerge && child.exported != exported) {
            const std::string previous = child.declaration.file.empty()
                                             ? "声明位置未知"
                                             : "在 " + describeLocation(child.declaration) + " 声明";
            const std::string fullChild = parentNode == 0 ? childName : system.named_.fullName(parentNode) + "." + childName;
            throw Error(declaration, "子模块 '" + fullChild + "' 导出标志冲突：此前" + previous + "为" +
                                         (child.exported ? "导出" : "私有") + "，此处声明为" + (exported ? "导出" : "私有") +
                                         "，不能合并");
        }
        child.exported = exported;
    }

}  // namespace rp::modules
