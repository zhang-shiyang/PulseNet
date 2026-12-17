#include "pulsenet/net/Channel.h"

#include <sys/epoll.h>

#include "pulsenet/net/EventLoop.h"

namespace pulsenet {

Channel::Channel(EventLoop *loop, int fd) : _fd(fd), _loop(loop), _events(0), _revents(0) {}

int Channel::Fd() const { return _fd; }

uint32_t Channel::Events() const { return _events; }

void Channel::SetREvents(uint32_t events) { _revents = events; }

void Channel::SetReadCallback(const EventCallback &cb) { _read_callback = cb; }

void Channel::SetWriteCallback(const EventCallback &cb) { _write_callback = cb; }

void Channel::SetErrorCallback(const EventCallback &cb) { _error_callback = cb; }

void Channel::SetCloseCallback(const EventCallback &cb) { _close_callback = cb; }

void Channel::SetEventCallback(const EventCallback &cb) { _event_callback = cb; }

bool Channel::Readable() const { return (_events & EPOLLIN) != 0; }

bool Channel::Writable() const { return (_events & EPOLLOUT) != 0; }

void Channel::EnableRead() {
    _events |= EPOLLIN;
    Update();
}

void Channel::EnableWrite() {
    _events |= EPOLLOUT;
    Update();
}

void Channel::DisableRead() {
    _events &= ~EPOLLIN;
    Update();
}

void Channel::DisableWrite() {
    _events &= ~EPOLLOUT;
    Update();
}

void Channel::DisableAll() {
    _events = 0;
    Update();
}

void Channel::Remove() { _loop->RemoveEvent(this); }

void Channel::Update() { _loop->UpdateEvent(this); }

void Channel::HandleEvent() {
    if ((_revents & EPOLLHUP) && !(_revents & EPOLLIN)) {
        if (_close_callback) _close_callback();
    }
    if (_revents & EPOLLERR) {
        if (_error_callback) _error_callback();
    }
    if ((_revents & EPOLLIN) || (_revents & EPOLLRDHUP) || (_revents & EPOLLPRI)) {
        if (_read_callback) _read_callback();
    }
    if (_revents & EPOLLOUT) {
        if (_write_callback) _write_callback();
    }
    if (_event_callback) _event_callback();
}

}  // namespace pulsenet
