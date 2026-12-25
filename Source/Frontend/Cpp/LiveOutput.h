#pragma once

#include <condition_variable>  // std::chrono::milliseconds 由它与 <thread> 内部头提供；直接包含 <chrono> 会经 chrono_io 拖入 <format>
#include <cstdio>
#include <mutex>
#include <thread>

namespace rp {

    // 输出到管道时，每隔一小段时间送出缓冲区中的内容，使读取的一方及时看到
    class LiveOutput {
      public:
        LiveOutput() : worker([this] {
            std::unique_lock lock(mutex);
            while (!ended.wait_for(lock, std::chrono::milliseconds(50), [this] { return done; })) std::fflush(stdout);
        }) {}
        ~LiveOutput() {
            {
                std::lock_guard lock(mutex);
                done = true;
            }
            ended.notify_one();
            worker.join();
        }

      private:
        std::mutex mutex;
        std::condition_variable ended;
        bool done = false;
        std::thread worker;
    };

}  // namespace rp
