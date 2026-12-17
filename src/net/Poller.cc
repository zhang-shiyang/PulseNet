#include "pulsenet/net/Poller.h"

#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

#include "pulsenet/base/Log.h"

namespace pulsenet {

Poller::Poller() {
    _epfd = epoll_create1(EPOLL_CLOEXEC);
    if (_epfd < 0) {
        PULSENET_ERR_LOG("EPOLL CREATE FAILED!!");
        abort();
    }
}

Poller::~Poller() {
    if (_epfd >= 0) {
        close(_epfd);
        _epfd = -1;
    }
}

void Poller::Update(Channel *channel, int op) {
    int fd = channel->Fd();
    struct epoll_event ev;
    std::memset(&ev, 0, sizeof(ev));
    ev.data.fd = fd;
    ev.events = channel->Events();
    int ret = epoll_ctl(_epfd, op, fd, &ev);
    if (ret < 0) {
        PULSENET_ERR_LOG("EPOLLCTL FAILED!");
    }
}

bool Poller::HasChannel(Channel *channel) const {
    return _channels.find(channel->Fd()) != _channels.end();
}

void Poller::UpdateEvent(Channel *channel) {
    if (!HasChannel(channel)) {
        _channels.insert(std::make_pair(channel->Fd(), channel));
        Update(channel, EPOLL_CTL_ADD);
        return;
    }
    Update(channel, EPOLL_CTL_MOD);
}

void Poller::RemoveEvent(Channel *channel) {
    auto it = _channels.find(channel->Fd());
    if (it != _channels.end()) {
        _channels.erase(it);
        Update(channel, EPOLL_CTL_DEL);
    }
}

void Poller::Poll(std::vector<Channel *> *active) {
    int nfds = epoll_wait(_epfd, _evs, kMaxEpollEvents, -1);
    if (nfds < 0) {
        if (errno == EINTR) {
            return;
        }
        PULSENET_ERR_LOG("EPOLL WAIT ERROR:%s", strerror(errno));
        abort();
    }
    for (int i = 0; i < nfds; i++) {
        auto it = _channels.find(_evs[i].data.fd);
        assert(it != _channels.end());
        it->second->SetREvents(_evs[i].events);
        active->push_back(it->second);
    }
}

}  // namespace pulsenet
