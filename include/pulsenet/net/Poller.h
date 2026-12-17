#pragma once

#include <sys/epoll.h>
#include <unordered_map>
#include <vector>

#include "pulsenet/net/Channel.h"

namespace pulsenet {

static constexpr int kMaxEpollEvents = 1024;

class Poller {
private:
    int _epfd;
    struct epoll_event _evs[kMaxEpollEvents];
    std::unordered_map<int, Channel *> _channels;

private:
    void Update(Channel *channel, int op);
    bool HasChannel(Channel *channel) const;

public:
    Poller();
    ~Poller();

    Poller(const Poller &) = delete;
    Poller &operator=(const Poller &) = delete;

    void UpdateEvent(Channel *channel);
    void RemoveEvent(Channel *channel);
    void Poll(std::vector<Channel *> *active);
};

}  // namespace pulsenet
