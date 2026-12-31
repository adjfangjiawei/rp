#pragma once

#include <cstring>
#include <memory>

#include <filesystem>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "Diag.h"
#include "Registry.h"
#include "ModuleModel.h"
#include "System.h"

// rp 模块语法（文档第 12 节）：导入解析、可见性检查、逆依赖预编译缓存键与接口；
// 词法见 Lexer.h、语法分析见 Parser.h。本头为伞头：类型实际分布于
// Diag.h（Location/Error）、Registry.h（登记表与声明记录）、ModuleModel.h（解析产物与绑定模型）、
// System.h（驱动 System 与 FileLock）。本层只实现模块系统，不处理变量、函数、
// 结构体、枚举等非 import/module 声明。
