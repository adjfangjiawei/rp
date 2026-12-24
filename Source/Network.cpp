#include "Network.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#ifndef __ANDROID__
#include <spawn.h>
#endif
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>

extern char** environ;

namespace rp::network {

    namespace {

        using Clock = std::chrono::steady_clock;

        class Deadline {
          public:
            explicit Deadline(double seconds) : endless(seconds < 0 || seconds > 1e6) {
                if (!endless) end = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
            }
            int left() const {
                if (endless) return -1;
                const auto rest = std::chrono::ceil<std::chrono::milliseconds>(end - Clock::now()).count();
                return static_cast<int>(std::clamp<long long>(rest, 0, INT_MAX));
            }

          private:
            bool endless;
            Clock::time_point end;
        };

        // 系统中的 OpenSSL，第一次用到时加载，因此构建时不需要它
        struct Tls {
            void* library = nullptr;
            void* context = nullptr;
            void* (*create)(void*) = nullptr;
            void (*release)(void*) = nullptr;
            int (*setDescriptor)(void*, int) = nullptr;
            int (*setHost)(void*, const char*) = nullptr;
            long (*control)(void*, int, long, void*) = nullptr;
            int (*connect)(void*) = nullptr;
            int (*read)(void*, void*, int) = nullptr;
            int (*write)(void*, const void*, int) = nullptr;
            int (*reason)(const void*, int) = nullptr;
            long (*verified)(const void*) = nullptr;

            Tls() {
                for (const char* name : {"libssl.so.3", "libssl.so.1.1", "libssl.so", "/opt/homebrew/opt/openssl@3/lib/libssl.3.dylib",
                                         "/usr/local/opt/openssl@3/lib/libssl.3.dylib"}) {
                    if ((library = dlopen(name, RTLD_NOW | RTLD_LOCAL))) break;
                }
                if (!library) return;
                bool complete = true;
                auto find = [&](auto& function, const char* name) {
                    void* symbol = dlsym(library, name);
                    std::memcpy(&function, &symbol, sizeof(symbol));
                    complete = complete && symbol;
                };
                const void* (*method)() = nullptr;
                void* (*newContext)(const void*) = nullptr;
                int (*defaultPaths)(void*) = nullptr;
                void (*setVerify)(void*, int, void*) = nullptr;
                find(method, "TLS_client_method");
                find(newContext, "SSL_CTX_new");
                find(defaultPaths, "SSL_CTX_set_default_verify_paths");
                find(setVerify, "SSL_CTX_set_verify");
                find(create, "SSL_new");
                find(release, "SSL_free");
                find(setDescriptor, "SSL_set_fd");
                find(setHost, "SSL_set1_host");
                find(control, "SSL_ctrl");
                find(connect, "SSL_connect");
                find(read, "SSL_read");
                find(write, "SSL_write");
                find(reason, "SSL_get_error");
                find(verified, "SSL_get_verify_result");
                if (!complete || !(context = newContext(method()))) return;
                defaultPaths(context);
                setVerify(context, 1, nullptr);  // SSL_VERIFY_PEER
            }
        };

        const Tls& tls() {
            static const Tls instance;
            return instance;
        }

        struct Connection {
            int file = -1;
            void* secure = nullptr;
            std::string pending;  // 放回来的内容

            Connection() = default;
            Connection(const Connection&) = delete;
            Connection& operator=(const Connection&) = delete;
            ~Connection() {
                if (secure) tls().release(secure);
                if (file >= 0) ::close(file);
            }
        };

        std::map<long long, std::unique_ptr<Connection>> connections;
        long long lastId = 0;

        long long keep(std::unique_ptr<Connection> connection) {
            connections.emplace(++lastId, std::move(connection));
            return lastId;
        }

        Connection* find(long long id) {
            auto it = connections.find(id);
            return it == connections.end() ? nullptr : it->second.get();
        }

        bool waitFor(int file, short events, const Deadline& deadline) {
            pollfd entry{file, events, 0};
            while (true) {
                const int count = ::poll(&entry, 1, deadline.left());
                if (count > 0) return true;
                if (count == 0 || errno != EINTR) return false;
            }
        }

        // TLS 的一次操作之后是否应当等待后重试
        bool retry(const Connection& connection, int result, const Deadline& deadline) {
            const int reason = tls().reason(connection.secure, result);
            if (reason == 2) return waitFor(connection.file, POLLIN, deadline);   // SSL_ERROR_WANT_READ
            if (reason == 3) return waitFor(connection.file, POLLOUT, deadline);  // SSL_ERROR_WANT_WRITE
            return false;
        }

        void prepare(int file) {
            ::fcntl(file, F_SETFL, ::fcntl(file, F_GETFL) | O_NONBLOCK);
            ::fcntl(file, F_SETFD, FD_CLOEXEC);
            const int on = 1;
            ::setsockopt(file, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
            std::signal(SIGPIPE, SIG_IGN);  // 对方已断开时由返回值得知
        }

        struct Addresses {
            addrinfo* list = nullptr;
            std::string error;

            Addresses(const std::string& host, int port, int flags) {
                addrinfo hints{};
                hints.ai_socktype = SOCK_STREAM;
                hints.ai_flags = flags;
                const int code = ::getaddrinfo(host.empty() ? nullptr : host.c_str(), std::to_string(port).c_str(), &hints, &list);
                if (code != 0) error = std::string("找不到主机，") + ::gai_strerror(code);
            }
            Addresses(const Addresses&) = delete;
            ~Addresses() {
                if (list) ::freeaddrinfo(list);
            }
        };

        std::string nameOf(const sockaddr_storage& address, socklen_t size) {
            char host[NI_MAXHOST] = "";
            ::getnameinfo(reinterpret_cast<const sockaddr*>(&address), size, host, sizeof(host), nullptr, 0, NI_NUMERICHOST);
            return host;
        }

        // 运行本程序的应用（如安卓上的 IDE）可以用环境变量 RP_HOST=端口:口令 提供代办的服务，代替系统中的 OpenSSL 和浏览器。
        // 连接后发一行 "口令 请求"，得到一行 OK 或失败的原因；请求为 "tls 主机 端口" 时，之后收发的就是解密后的内容
        bool hosted() { return std::getenv("RP_HOST") != nullptr; }

        std::unique_ptr<Connection> askHost(const std::string& request, const Deadline& deadline, std::string& error) {
            const std::string setting = std::getenv("RP_HOST");
            const size_t colon = setting.find(':');
            auto connection = std::make_unique<Connection>();
            error = "无法连接宿主应用";
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            address.sin_port = htons(static_cast<uint16_t>(std::atoi(setting.c_str())));
            connection->file = ::socket(AF_INET, SOCK_STREAM, 0);
            if (colon == std::string::npos || connection->file < 0) return nullptr;
            if (::connect(connection->file, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) return nullptr;
            prepare(connection->file);
            const std::string line = setting.substr(colon + 1) + " " + request + "\n";
            if (::send(connection->file, line.data(), line.size(), 0) != static_cast<ssize_t>(line.size())) return nullptr;
            std::string reply;
            for (char c = 0; c != '\n';) {  // 逐个读，不取走后面的内容
                if (!waitFor(connection->file, POLLIN, deadline)) {
                    error = "超时";
                    return nullptr;
                }
                const ssize_t count = ::recv(connection->file, &c, 1, 0);
                if (count < 0 && (errno == EAGAIN || errno == EINTR)) continue;
                if (count <= 0) return nullptr;
                if (c != '\n') reply += c;
            }
            error = reply == "OK" ? "" : reply;
            return error.empty() ? std::move(connection) : nullptr;
        }

    }  // namespace

    Opened dial(const std::string& host, int port, bool secure, double timeout) {
        const Deadline deadline(timeout);
        Opened result;
        if (secure && hosted()) {
            auto connection = askHost("tls " + host + " " + std::to_string(port), deadline, result.error);
            if (!connection) return result;
            result.peer = host;
            result.port = port;
            result.id = keep(std::move(connection));
            return result;
        }
        const Addresses addresses(host, port, 0);
        result.error = addresses.error;
        auto connection = std::make_unique<Connection>();
        for (const addrinfo* item = addresses.list; item; item = item->ai_next) {
            connection = std::make_unique<Connection>();
            connection->file = ::socket(item->ai_family, item->ai_socktype, item->ai_protocol);
            if (connection->file < 0) {
                result.error = std::strerror(errno);
                continue;
            }
            prepare(connection->file);
            int code = ::connect(connection->file, item->ai_addr, item->ai_addrlen) == 0 ? 0 : errno;
            if (code == EINPROGRESS) {
                code = ETIMEDOUT;
                socklen_t size = sizeof(code);
                if (waitFor(connection->file, POLLOUT, deadline)) ::getsockopt(connection->file, SOL_SOCKET, SO_ERROR, &code, &size);
            }
            result.error = code == 0 ? "" : std::strerror(code);
            if (code != 0) continue;
            sockaddr_storage address{};
            std::memcpy(&address, item->ai_addr, item->ai_addrlen);
            result.peer = nameOf(address, item->ai_addrlen);
            break;
        }
        if (!result.error.empty()) return result;

        if (secure) {
            const Tls& library = tls();
            if (!library.context) {
                result.error = "系统中没有 OpenSSL，不能使用 TLS";
                return result;
            }
            connection->secure = library.create(library.context);
            library.setDescriptor(connection->secure, connection->file);
            library.setHost(connection->secure, host.c_str());
            library.control(connection->secure, 55, 0, const_cast<char*>(host.c_str()));  // SSL_CTRL_SET_TLSEXT_HOSTNAME
            for (int code = 0; (code = library.connect(connection->secure)) != 1;) {
                if (retry(*connection, code, deadline)) continue;
                const long verified = library.verified(connection->secure);
                result.error = verified != 0 ? "证书无效，代码 " + std::to_string(verified) : deadline.left() == 0 ? "超时" : "TLS 握手失败";
                return result;
            }
        }
        result.port = port;
        result.id = keep(std::move(connection));
        return result;
    }

    Opened listen(const std::string& host, int port) {
        Opened result;
        const Addresses addresses(host, port, AI_PASSIVE);
        result.error = addresses.error;
        for (const addrinfo* item = addresses.list; item; item = item->ai_next) {
            auto connection = std::make_unique<Connection>();
            connection->file = ::socket(item->ai_family, item->ai_socktype, item->ai_protocol);
            if (connection->file >= 0) {
                prepare(connection->file);
                const int on = 1;
                ::setsockopt(connection->file, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
            }
            if (connection->file < 0 || ::bind(connection->file, item->ai_addr, item->ai_addrlen) != 0 || ::listen(connection->file, 128) != 0) {
                result.error = std::strerror(errno);
                continue;
            }
            sockaddr_storage address{};
            socklen_t size = sizeof(address);
            ::getsockname(connection->file, reinterpret_cast<sockaddr*>(&address), &size);
            result.port = ntohs(address.ss_family == AF_INET6 ? reinterpret_cast<const sockaddr_in6&>(address).sin6_port
                                                              : reinterpret_cast<const sockaddr_in&>(address).sin_port);
            result.error.clear();
            result.id = keep(std::move(connection));
            break;
        }
        return result;
    }

    Opened accept(long long id, double timeout) {
        const Deadline deadline(timeout);
        Opened result;
        Connection* listener = find(id);
        while (listener) {
            sockaddr_storage address{};
            socklen_t size = sizeof(address);
            const int file = ::accept(listener->file, reinterpret_cast<sockaddr*>(&address), &size);
            if (file >= 0) {
                prepare(file);
                auto connection = std::make_unique<Connection>();
                connection->file = file;
                result.peer = nameOf(address, size);
                result.id = keep(std::move(connection));
                return result;
            }
            if (errno == ECONNABORTED || errno == EINTR) continue;
            if ((errno != EAGAIN && errno != EWOULDBLOCK) || !waitFor(listener->file, POLLIN, deadline)) break;
        }
        return result;
    }

    Status receive(long long id, size_t most, double timeout, std::string& data) {
        const Deadline deadline(timeout);
        Connection* connection = find(id);
        if (!connection) return Status::Closed;
        if (!connection->pending.empty()) {
            data = connection->pending.substr(0, most);
            connection->pending.erase(0, most);
            return Status::Data;
        }
        data.resize(most);
        while (true) {
            if (connection->secure) {
                const int count = tls().read(connection->secure, data.data(), static_cast<int>(std::min<size_t>(most, INT_MAX)));
                if (count > 0) {
                    data.resize(static_cast<size_t>(count));
                    return Status::Data;
                }
                const int reason = tls().reason(connection->secure, count);
                if (reason != 2 && reason != 3) return Status::Closed;
                if (!retry(*connection, count, deadline)) return Status::Timeout;
                continue;
            }
            const ssize_t count = ::recv(connection->file, data.data(), most, 0);
            if (count > 0) {
                data.resize(static_cast<size_t>(count));
                return Status::Data;
            }
            if (count < 0 && errno == EINTR) continue;
            if (count == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) return Status::Closed;
            if (!waitFor(connection->file, POLLIN, deadline)) return Status::Timeout;
        }
    }

    void unread(long long id, std::string_view data) {
        if (Connection* connection = find(id)) connection->pending.insert(0, data);
    }

    bool send(long long id, std::string_view data, double timeout) {
        const Deadline deadline(timeout);
        Connection* connection = find(id);
        if (!connection) return false;
        while (!data.empty()) {
            if (connection->secure) {
                const int count = tls().write(connection->secure, data.data(), static_cast<int>(std::min<size_t>(data.size(), 1 << 14)));
                if (count > 0) {
                    data.remove_prefix(static_cast<size_t>(count));
                } else if (!retry(*connection, count, deadline)) {
                    return false;
                }
                continue;
            }
            const ssize_t count = ::send(connection->file, data.data(), data.size(), 0);
            if (count >= 0) {
                data.remove_prefix(static_cast<size_t>(count));
            } else if (errno != EINTR && ((errno != EAGAIN && errno != EWOULDBLOCK) || !waitFor(connection->file, POLLOUT, deadline))) {
                return false;
            }
        }
        return true;
    }

    std::vector<long long> wait(const std::vector<long long>& ids, double timeout) {
        const Deadline deadline(timeout);
        std::vector<long long> ready;
        std::vector<pollfd> entries;
        for (long long id : ids) {
            Connection* connection = find(id);
            if (!connection || !connection->pending.empty()) ready.push_back(id);
            entries.push_back({connection ? connection->file : -1, POLLIN, 0});
        }
        if (!ready.empty()) return ready;
        const int count = ::poll(entries.data(), static_cast<nfds_t>(entries.size()), deadline.left());
        for (size_t i = 0; count > 0 && i < ids.size(); ++i) {
            if (entries[i].revents != 0) ready.push_back(ids[i]);
        }
        return ready;
    }

    void close(long long id) { connections.erase(id); }

    void browse(const std::string& url) {
        if (hosted()) {
            std::string error;
            askHost("open " + url, Deadline(5), error);
            return;
        }
#ifndef __ANDROID__  // 安卓上只能由宿主应用打开
#ifdef __APPLE__
        const char* command = "open";
#else
        const char* command = "xdg-open";
        if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY")) return;
#endif
        std::string name = command;
        std::string address = url;
        char* arguments[] = {name.data(), address.data(), nullptr};
        pid_t process = 0;
        ::posix_spawnp(&process, command, nullptr, nullptr, arguments, environ);
#endif
    }

}  // namespace rp::network
