#include "pulsenet/net/Socket.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include "pulsenet/base/Log.h"

namespace pulsenet {

Socket::Socket() : _sockfd(-1) {}

Socket::Socket(int fd) : _sockfd(fd) {}

Socket::~Socket() { Close(); }

int Socket::Fd() const { return _sockfd; }

int Socket::ReleaseFd() {
    int fd = _sockfd;
    _sockfd = -1;
    return fd;
}

bool Socket::Create() {
    if (_sockfd != -1) {
        Close();
    }
    _sockfd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
    if (_sockfd < 0) {
        PULSENET_ERR_LOG("CREATE SOCKET FAILED!!");
        return false;
    }
    return true;
}

bool Socket::Bind(const std::string &ip, uint16_t port) {
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) <= 0) {
        PULSENET_ERR_LOG("BIND INVALID IP: %s", ip.c_str());
        return false;
    }
    socklen_t len = sizeof(struct sockaddr_in);
    int ret = bind(_sockfd, (struct sockaddr *)&addr, len);
    if (ret < 0) {
        PULSENET_ERR_LOG("BIND ADDRESS FAILED!");
        return false;
    }
    return true;
}

bool Socket::Listen(int backlog) {
    int ret = listen(_sockfd, backlog);
    if (ret < 0) {
        PULSENET_ERR_LOG("SOCKET LISTEN FAILED!");
        return false;
    }
    return true;
}

bool Socket::Connect(const std::string &ip, uint16_t port) {
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) <= 0) {
        PULSENET_ERR_LOG("CONNECT INVALID IP: %s", ip.c_str());
        return false;
    }
    socklen_t len = sizeof(struct sockaddr_in);
    int ret = connect(_sockfd, (struct sockaddr *)&addr, len);
    if (ret < 0) {
        PULSENET_ERR_LOG("CONNECT SERVER FAILED!");
        return false;
    }
    return true;
}

int Socket::Accept(int *saved_errno) {
    int newfd = accept4(_sockfd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (newfd < 0) {
        int err = errno;
        if (saved_errno != nullptr) {
            *saved_errno = err;
        }
        if (err != EAGAIN && err != EWOULDBLOCK && err != EINTR && err != EMFILE) {
            PULSENET_ERR_LOG("SOCKET ACCEPT FAILED!");
        }
        return -1;
    }
    return newfd;
}

ssize_t Socket::Recv(void *buf, size_t len, int flag) {
    ssize_t ret = recv(_sockfd, buf, len, flag);
    if (ret == 0) {
        // 对端正常关闭连接（FIN），必须直接返回 -1，避免受旧 errno 干扰
        return -1;
    }
    if (ret < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return 0;
        }
        PULSENET_ERR_LOG("SOCKET RECV FAILED!!");
        return -1;
    }
    return ret;
}

ssize_t Socket::NonBlockRecv(void *buf, size_t len) { return Recv(buf, len, MSG_DONTWAIT); }

ssize_t Socket::Send(const void *buf, size_t len, int flag) {
    ssize_t ret = send(_sockfd, buf, len, flag | MSG_NOSIGNAL);
    if (ret < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return 0;
        }
        PULSENET_ERR_LOG("SOCKET SEND FAILED!!");
        return -1;
    }
    return ret;
}

ssize_t Socket::NonBlockSend(const void *buf, size_t len) {
    if (len == 0) return 0;
    return Send(buf, len, MSG_DONTWAIT);
}

void Socket::Close() {
    if (_sockfd != -1) {
        close(_sockfd);
        _sockfd = -1;
    }
}

bool Socket::CreateServer(uint16_t port, const std::string &ip, bool nonblock, bool reuse_port) {
    if (Create() == false) return false;
    // 必须在 Bind 之前设置 SO_REUSEADDR（以及按需设置 SO_REUSEPORT）才能生效
    ReuseAddress(reuse_port);
    if (nonblock) NonBlock();
    if (Bind(ip, port) == false) {
        Close();
        return false;
    }
    if (Listen() == false) {
        Close();
        return false;
    }
    return true;
}

bool Socket::CreateClient(uint16_t port, const std::string &ip) {
    if (Create() == false) return false;
    if (Connect(ip, port) == false) {
        Close();
        return false;
    }
    return true;
}

void Socket::ReuseAddress(bool reuse_port) {
    int val = 1;
    setsockopt(_sockfd, SOL_SOCKET, SO_REUSEADDR, (void *)&val, sizeof(int));
    if (reuse_port) {
        val = 1;
        setsockopt(_sockfd, SOL_SOCKET, SO_REUSEPORT, (void *)&val, sizeof(int));
    }
}

void Socket::NonBlock() {
    int flag = fcntl(_sockfd, F_GETFL, 0);
    fcntl(_sockfd, F_SETFL, flag | O_NONBLOCK);
}

void Socket::SetTcpNoDelay(bool on) {
    int val = on ? 1 : 0;
    setsockopt(_sockfd, IPPROTO_TCP, TCP_NODELAY, &val, sizeof(val));
}

}  // namespace pulsenet
