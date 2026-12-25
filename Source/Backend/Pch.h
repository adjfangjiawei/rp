#pragma once
// 预编译头：后端各源文件共用的头文件，只解析一次，避免每个文件重复解析

// 项目自己的头文件
#include "Backend.h"
#include "Process.h"

// 标准头文件
#include <algorithm>
#include <atomic>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
