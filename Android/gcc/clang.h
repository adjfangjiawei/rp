// 使 bionic 的头文件能由 GCC 编译：去掉只有 clang 才有的写法
#pragma once
#ifndef __clang__
#define _Nonnull
#define _Nullable
#define _Null_unspecified
#define __availability__(...) __unused__
#define BIONIC_IOCTL_NO_SIGNEDNESS_OVERLOAD
#endif
