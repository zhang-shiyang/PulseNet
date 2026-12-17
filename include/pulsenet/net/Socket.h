#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <sys/types.h>

namespace pulsenet {

static constexpr int kMaxListen = 1024;

class Socket {
private:
    int _sockfd;

public:
    Socket();
    explicit Socket(int fd);
    ~Socket();

    Socket(const Socket &) = delete;
    Socket &operator=(const Socket &) = delete;

    int Fd() const;
    int ReleaseFd();
    bool Create();
    bool Bind(const std::string &ip, uint16_t port);
    bool Listen(int backlog = kMaxListen);
    bool Connect(const std::string &ip, uint16_t port);
    int Accept(int *saved_errno = nullptr);

    ssize_t Recv(void *buf, size_t len, int flag = 0);
    ssize_t NonBlockRecv(void *buf, size_t len);
    ssize_t Send(const void *buf, size_t len, int flag = 0);
    ssize_t NonBlockSend(const void *buf, size_t len);

    void Close();

    bool CreateServer(uint16_t port, const std::string &ip = "0.0.0.0", bool nonblock = false,
                      bool reuse_port = false);
    bool CreateClient(uint16_t port, const std::string &ip);

    void ReuseAddress(bool reuse_port = false);
    void NonBlock();
    void SetTcpNoDelay(bool on);
};

}  // namespace pulsenet
