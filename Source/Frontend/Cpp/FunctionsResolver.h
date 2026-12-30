#pragma once
// 函数解析器（原 System::resolveFunctions 正文）：跨文件函数校验与调用目标解析的宿主。
// 经 System 的 friend 访问其成员（sys_）；resolveFunctions 仅薄封装 run()。
#include "ModuleInternal.h"

#include <functional>

namespace rp::modules {
    class System;

    namespace functions {

        class FuncResolver {
          public:
            explicit FuncResolver(System& sys) : sys_(sys) {}
            void run();

          private:
            System& sys_;
        };

    }  // namespace functions
}  // namespace rp::modules
