#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace rp {

    // TCP 连接，以整数编号。失败时不抛出异常，原因在 error 中。时间以秒计，负数表示一直等待
    namespace network {
        struct Opened {
            long long id = 0;
            std::string peer;  // 对方的地址
            int port = 0;      // 监听的端口
            std::string error;
        };
        Opened dial(const std::string& host, int port, bool secure, double timeout);  // secure 时使用 TLS，并验证证书
        Opened listen(const std::string& host, int port);                             // port 为 0 时由系统选择
        Opened accept(long long id, double timeout);                                  // 没有连接时 id 为 0

        enum class Status { Data, Closed, Timeout };
        Status receive(long long id, size_t most, double timeout, std::string& data);  // 有内容就返回，不等到 most 个
        void unread(long long id, std::string_view data);                              // 放回去，下次先读到它
        bool send(long long id, std::string_view data, double timeout);
        std::vector<long long> wait(const std::vector<long long>& ids, double timeout);  // 其中有内容可读或已断开的
        void close(long long id);

        void browse(const std::string& url);  // 用系统的浏览器打开，没有图形界面时没有效果
    }  // namespace network

}  // namespace rp
