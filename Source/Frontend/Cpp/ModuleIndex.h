#pragma once

// 未实现（GitHub #17 第 3 节第 5 项存档）：跨运行的全局模块名索引（GlobalModuleIndex 等价物）。
//
// 拟职责（仅声明层）：在缓存目录维护一份持久索引，键为模块全名，值为声明过该模块的规范文件
// 列表；resolve 结束或接口落盘时增量更新，发现阶段（Discovery）按名查询命中即可省去目录
// 指纹重算与整目录 peek。跨运行按名查找的失效判据与接口账本一致（内容哈希+size+mtime）。
//
// 边界：索引内容只允许是模块名→声明文件的声明层事实。成员级索引（变量/函数/结构体/枚举的
// 名字、种类、导出标志）属 #17 明文禁止的越界登记，本文件不得演变为成员登记表。
// 现状替代：每目录一份持久 DirectoryMap（指纹+根名→文件，见 DirectoryStore.cpp），
// 冷路径才整目录 peek 顶层声明。
namespace rp::modules {

    class GlobalModuleIndex {
      public:
        GlobalModuleIndex() = delete;  // 未实现：骨架阶段仅占位，勿实例化
    };

}  // namespace rp::modules
