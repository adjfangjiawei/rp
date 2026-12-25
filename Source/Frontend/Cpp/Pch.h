#pragma once
// 预编译头：前端各源文件共用的头文件，只解析一次，避免每个文件重复解析。
// 只放各文件确实共用的项目头与常用标准头，其余由各 .cpp 自己包含（构建实测：
// 全量标准头的大 PCH 在 g++ 下建起来比省下的解析更贵，故只在 clang 下用这个 PCH）

#include "AST.h"
#include "Bridge.h"
#include "Bytes.h"
#include "Cpp.h"
#include "Error.h"
#include "Path.h"
#include "Runtime.h"
#include "Value.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
