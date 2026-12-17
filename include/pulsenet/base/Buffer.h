#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pulsenet {

static constexpr uint64_t kBufferDefaultSize = 1024;

class Buffer {
private:
    std::vector<char> _buffer;  // 使用 vector 进行内存空间管理
    uint64_t _reader_idx;       // 读偏移
    uint64_t _writer_idx;       // 写偏移

public:
    Buffer();

    char *Begin();
    const char *Begin() const;
    char *WritePosition();
    char *ReadPosition();
    const char *ReadPosition() const;

    uint64_t TailIdleSize() const;
    uint64_t HeadIdleSize() const;
    uint64_t ReadableSize() const;

    void MoveReadOffset(uint64_t len);
    void MoveWriteOffset(uint64_t len);
    void EnsureWriteSpace(uint64_t len);

    // 写入数据
    void Write(const void *data, uint64_t len);
    void WriteAndPush(const void *data, uint64_t len);
    void WriteString(const std::string &data);
    void WriteStringAndPush(const std::string &data);
    void WriteBuffer(Buffer &data);
    void WriteBufferAndPush(Buffer &data);

    // 读取数据
    void Read(void *buf, uint64_t len) const;
    void ReadAndPop(void *buf, uint64_t len);
    std::string ReadAsString(uint64_t len) const;
    std::string ReadAsStringAndPop(uint64_t len);

    // 网络字节序（大端）整数读取，便于 LV / RPC 协议解析
    int32_t PeekInt32() const;
    void RetrieveInt32();
    int32_t ReadInt32();

    char *FindLF();
    std::string GetLine();
    std::string GetLineAndPop();

    // 使用 readv 分散读直接从 fd 读入缓冲区（小包零二次拷贝，大包借用栈上临时缓冲）
    ssize_t ReadFd(int fd, int *saved_errno = nullptr);

    void Clear();
};

}  // namespace pulsenet
