#pragma once
#include <cstdint>
#include <memory>
#include <string>

namespace fd {
// The FTP translation unit alone includes WinINet. The engine uses WinHTTP.
class FtpReader {
public:
    FtpReader();
    ~FtpReader();
    FtpReader(const FtpReader&) = delete;
    FtpReader& operator=(const FtpReader&) = delete;
    bool Open(const std::wstring& url, unsigned timeoutMs, std::wstring& reason);
    bool Read(unsigned char* data, unsigned capacity, unsigned& count);
    std::int64_t Size() const noexcept { return size_; }
private:
    struct Handles;
    std::unique_ptr<Handles> handles_;
    std::int64_t size_ = -1;
};
}
