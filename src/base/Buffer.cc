#include "pulsenet/base/Buffer.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cassert>
#include <cerrno>
#include <cstring>
#include <sys/uio.h>

#include "pulsenet/base/Log.h"

namespace pulsenet {

Buffer::Buffer() : _buffer(kBufferDefaultSize), _reader_idx(0), _writer_idx(0) {}

char *Buffer::Begin() { return &*_buffer.begin(); }

const char *Buffer::Begin() const { return &*_buffer.begin(); }

char *Buffer::WritePosition() { return Begin() + _writer_idx; }

char *Buffer::ReadPosition() { return Begin() + _reader_idx; }

const char *Buffer::ReadPosition() const { return Begin() + _reader_idx; }

uint64_t Buffer::TailIdleSize() const { return _buffer.size() - _writer_idx; }

uint64_t Buffer::HeadIdleSize() const { return _reader_idx; }

uint64_t Buffer::ReadableSize() const { return _writer_idx - _reader_idx; }

void Buffer::MoveReadOffset(uint64_t len) {
    if (len == 0) return;
    assert(len <= ReadableSize());
    if (len > ReadableSize()) {
        len = ReadableSize();
    }
    _reader_idx += len;
    // 读空时立即重置偏移量，减少后续写入时的数据搬移；若曾因突发大包扩容超过 64KB，自动缩容防内存驻留
    if (_reader_idx == _writer_idx) {
        _reader_idx = 0;
        _writer_idx = 0;
        if (_buffer.size() > 65536) {
            std::vector<char>(kBufferDefaultSize).swap(_buffer);
        }
    }
}

void Buffer::MoveWriteOffset(uint64_t len) {
    assert(len <= TailIdleSize());
    if (len > TailIdleSize()) {
        len = TailIdleSize();
    }
    _writer_idx += len;
}

void Buffer::EnsureWriteSpace(uint64_t len) {
    if (TailIdleSize() >= len) {
        return;
    }
    if (len <= TailIdleSize() + HeadIdleSize()) {
        uint64_t rsz = ReadableSize();
        std::copy(ReadPosition(), ReadPosition() + rsz, Begin());
        _reader_idx = 0;
        _writer_idx = rsz;
    } else {
        PULSENET_DBG_LOG("RESIZE %lu", static_cast<unsigned long>(_writer_idx + len));
        _buffer.resize(_writer_idx + len);
    }
}

void Buffer::Write(const void *data, uint64_t len) {
    if (len == 0) return;
    EnsureWriteSpace(len);
    const char *d = static_cast<const char *>(data);
    std::copy(d, d + len, WritePosition());
}

void Buffer::WriteAndPush(const void *data, uint64_t len) {
    Write(data, len);
    MoveWriteOffset(len);
}

void Buffer::WriteString(const std::string &data) { Write(data.c_str(), data.size()); }

void Buffer::WriteStringAndPush(const std::string &data) {
    WriteString(data);
    MoveWriteOffset(data.size());
}

void Buffer::WriteBuffer(Buffer &data) {
    if (&data == this) {
        // 避免自追加时 EnsureWriteSpace 扩容导致 data.ReadPosition() 悬空（UAF）
        std::string copy(ReadPosition(), static_cast<size_t>(ReadableSize()));
        Write(copy.data(), copy.size());
        return;
    }
    Write(data.ReadPosition(), data.ReadableSize());
}

void Buffer::WriteBufferAndPush(Buffer &data) {
    uint64_t len = data.ReadableSize();
    WriteBuffer(data);
    MoveWriteOffset(len);
}

void Buffer::Read(void *buf, uint64_t len) const {
    if (len == 0) return;
    assert(len <= ReadableSize());
    if (len > ReadableSize()) {
        len = ReadableSize();
    }
    std::copy(ReadPosition(), ReadPosition() + len, static_cast<char *>(buf));
}

void Buffer::ReadAndPop(void *buf, uint64_t len) {
    Read(buf, len);
    MoveReadOffset(len);
}

std::string Buffer::ReadAsString(uint64_t len) const {
    if (len == 0) return "";
    assert(len <= ReadableSize());
    if (len > ReadableSize()) {
        len = ReadableSize();
    }
    std::string str;
    str.resize(static_cast<size_t>(len));
    Read(&str[0], len);
    return str;
}

std::string Buffer::ReadAsStringAndPop(uint64_t len) {
    assert(len <= ReadableSize());
    if (len > ReadableSize()) {
        len = ReadableSize();
    }
    std::string str = ReadAsString(len);
    MoveReadOffset(len);
    return str;
}

int32_t Buffer::PeekInt32() const {
    assert(ReadableSize() >= sizeof(int32_t));
    if (ReadableSize() < sizeof(int32_t)) {
        return 0;
    }
    int32_t be32 = 0;
    std::memcpy(&be32, ReadPosition(), sizeof(be32));
    return static_cast<int32_t>(ntohl(static_cast<uint32_t>(be32)));
}

void Buffer::RetrieveInt32() { MoveReadOffset(sizeof(int32_t)); }

int32_t Buffer::ReadInt32() {
    int32_t result = PeekInt32();
    RetrieveInt32();
    return result;
}

char *Buffer::FindLF() {
    return static_cast<char *>(memchr(ReadPosition(), '\n', ReadableSize()));
}

std::string Buffer::GetLine() {
    char *pos = FindLF();
    if (pos == nullptr) {
        return "";
    }
    return ReadAsString(pos - ReadPosition() + 1);
}

std::string Buffer::GetLineAndPop() {
    std::string str = GetLine();
    MoveReadOffset(str.size());
    return str;
}

ssize_t Buffer::ReadFd(int fd, int *saved_errno) {
    char extrabuf[65536];
    struct iovec vec[2];
    const uint64_t writable = TailIdleSize();
    vec[0].iov_base = WritePosition();
    vec[0].iov_len = static_cast<size_t>(writable);
    vec[1].iov_base = extrabuf;
    vec[1].iov_len = sizeof(extrabuf);

    // 若缓冲区末尾已有 >= 64KB 空间则只用 vec[0]，否则联合栈缓冲做分散读
    const int iovcnt = (writable < sizeof(extrabuf)) ? 2 : 1;
    const ssize_t n = readv(fd, vec, iovcnt);
    if (n < 0) {
        if (saved_errno != nullptr) {
            *saved_errno = errno;
        }
        return -1;
    }
    if (static_cast<uint64_t>(n) <= writable) {
        MoveWriteOffset(static_cast<uint64_t>(n));
    } else {
        MoveWriteOffset(writable);
        WriteAndPush(extrabuf, static_cast<uint64_t>(n) - writable);
    }
    return n;
}

void Buffer::Clear() {
    _reader_idx = 0;
    _writer_idx = 0;
    if (_buffer.size() > 65536) {
        std::vector<char>(kBufferDefaultSize).swap(_buffer);
    }
}

}  // namespace pulsenet
