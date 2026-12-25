#pragma once
// 预编译头：用 rp 写的编译器的原生桥（各 .rp 文件 extern "cpp" 块生成的一个 C++ 文件）共用。
// 该文件以 RP_LIBRARY 定义全量 Bridge.h 与各块共用的标准头，解析一次约 2 秒；
// rpc 构建时顺带建成（与种子库的翻译单元并行），rpc-rp0/rpc-rp 的原生桥编译直接加载，
// 不再每次生成时重解析一遍全量 Bridge（原生桥是 rpc-rp0 构建里最长的单步）。

#define RP_LIBRARY

#include "Cpp.h"
#include "Library.h"

#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>
