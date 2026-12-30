#pragma once
// 变量解析器（原 System::resolveVariables 正文）：状态与全部绑定/走查逻辑的宿主。
// 经 System 的 friend 访问其成员（sys_）；resolveVariables 仅薄封装 run()。
#include "VariablesInternal.h"

#include <functional>

namespace rp::modules {
    class System;

    namespace variables {

        class VarResolver {
          public:
            explicit VarResolver(System& sys) : sys_(sys) {}
            void run();

          private:
            System& sys_;
        };

    }  // namespace variables
}  // namespace rp::modules
