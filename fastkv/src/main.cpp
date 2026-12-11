#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <list>
#include <string>
#include <thread>

#include "protocol.hpp"
#include "store.hpp"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace {

volatile std::sig_atomic_t g_stop = 0;

extern "C" void on_signal(int) { g_stop = 1; }

constexpr std::size_t kMaxLineBytes = 1 << 20;

bool send_all(int fd, const std::string& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

void serve_client(int fd, fastkv::CommandHandler& handler) {
    std::string buffer;
    char chunk[4096];
    bool open = true;

    while (open) {
        const ssize_t n = ::recv(fd, chunk, sizeof chunk, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        buffer.append(chunk, static_cast<std::size_t>(n));

        std::size_t start = 0;
        std::size_t pos;
        while (open && (pos = buffer.find('\n', start)) != std::string::npos) {
            std::string line = buffer.substr(start, pos - start);
            start = pos + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();

            const fastkv::Reply reply = handler.execute(line);
            if (!reply.text.empty() && !send_all(fd, reply.text + "\r\n")) open = false;
            if (reply.close) open = false;
        }
        buffer.erase(0, start);

        if (open && buffer.size() > kMaxLineBytes) {
            send_all(fd, "-ERR line too long\r\n");
            break;
        }
    }
}

class Server {
public:
    explicit Server(fastkv::CommandHandler& handler) : handler_(handler) {}

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    ~Server() {
        stop_workers();
        if (listen_fd_ >= 0) ::close(listen_fd_);
    }

    bool start(const std::string& host, std::uint16_t port) {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) {
            std::perror("socket");
            return false;
        }

        const int yes = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
            std::cerr << "invalid bind address: " << host << '\n';
            return false;
        }
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) {
            std::perror("bind");
            return false;
        }
        if (::listen(listen_fd_, SOMAXCONN) < 0) {
            std::perror("listen");
            return false;
        }
        return true;
    }

    void run() {
        while (!g_stop) {
            pollfd pfd{listen_fd_, POLLIN, 0};
            const int ready = ::poll(&pfd, 1, 500);
            reap_finished();
            if (ready <= 0) continue;

            const int fd = ::accept(listen_fd_, nullptr, nullptr);
            if (fd < 0) continue;
            spawn(fd);
        }
        stop_workers();
    }

private:
    struct Worker {
        int fd = -1;
        std::thread thread;
        std::atomic<bool> done{false};
    };

    void spawn(int fd) {
        workers_.emplace_back();
        Worker& worker = workers_.back();
        worker.fd = fd;
        try {
            worker.thread = std::thread([this, &worker] {
                try {
                    serve_client(worker.fd, handler_);
                } catch (...) {
                }
                worker.done = true;
            });
        } catch (const std::system_error&) {
            ::close(fd);
            workers_.pop_back();
        }
    }

    void reap_finished() {
        for (auto it = workers_.begin(); it != workers_.end();) {
            if (it->done) {
                it->thread.join();
                ::close(it->fd);
                it = workers_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void stop_workers() {
        for (auto& worker : workers_) ::shutdown(worker.fd, SHUT_RDWR);
        for (auto& worker : workers_) {
            if (worker.thread.joinable()) worker.thread.join();
            ::close(worker.fd);
        }
        workers_.clear();
    }

    fastkv::CommandHandler& handler_;
    int listen_fd_ = -1;
    std::list<Worker> workers_;  // only touched from the accept thread
};

bool parse_port(const char* text, std::uint16_t& out) {
    unsigned value = 0;
    const char* end = text + std::strlen(text);
    auto [ptr, ec] = std::from_chars(text, end, value);
    if (ec != std::errc{} || ptr != end || value == 0 || value > 65535) return false;
    out = static_cast<std::uint16_t>(value);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::uint16_t port = 6379;
    std::string host = "127.0.0.1";

    if (argc > 1 && !parse_port(argv[1], port)) {
        std::cerr << "usage: " << argv[0] << " [port] [bind-address]\n";
        return 1;
    }
    if (argc > 2) host = argv[2];

    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    std::signal(SIGPIPE, SIG_IGN);

    fastkv::KVStore store;
    fastkv::CommandHandler handler(store);
    Server server(handler);

    if (!server.start(host, port)) return 1;
    std::cout << "fastkv listening on " << host << ':' << port << std::endl;

    server.run();
    std::cout << "fastkv stopped" << std::endl;
    return 0;
}