#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "ftp_reader.h"
#include <windows.h>
#include <wininet.h>
#include <limits>

namespace fd {
struct FtpReader::Handles {
    HINTERNET internet = nullptr;
    HINTERNET connection = nullptr;
    HINTERNET file = nullptr;
    ~Handles() {
        if (file) InternetCloseHandle(file);
        if (connection) InternetCloseHandle(connection);
        if (internet) InternetCloseHandle(internet);
    }
};

FtpReader::FtpReader() : handles_(std::make_unique<Handles>()) {}
FtpReader::~FtpReader() = default;

bool FtpReader::Open(const std::wstring& url, unsigned timeoutMs, std::wstring& reason) {
    const auto error = [&](const wchar_t* step) {
        const auto code = GetLastError();
        reason = std::wstring(step) + L" (Win32 " + std::to_wstring(code) + L")";
        return false;
    };
    if (url.size() > 8192) { reason = L"FTP address exceeds 8192 characters"; return false; }
    URL_COMPONENTSW parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = 1;
    parts.dwUserNameLength = parts.dwPasswordLength = 1;
    if (!InternetCrackUrlW(url.c_str(), static_cast<DWORD>(url.size()), 0, &parts) ||
        parts.nScheme != INTERNET_SCHEME_FTP || !parts.dwHostNameLength ||
        parts.dwUrlPathLength < 2 || parts.dwUserNameLength || parts.dwPasswordLength ||
        parts.dwExtraInfoLength) {
        reason = L"Anonymous FTP requires a host and file path without URL credentials";
        return false;
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    const std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (path.back() == L'/') { reason = L"FTP source points to a directory"; return false; }
    auto& h = *handles_;
    h.internet = InternetOpenW(L"FASTDOWN1.0/A21", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!h.internet) return error(L"Open FTP session");
    DWORD timeout = timeoutMs;
    for (const DWORD option : {INTERNET_OPTION_CONNECT_TIMEOUT, INTERNET_OPTION_RECEIVE_TIMEOUT,
                               INTERNET_OPTION_SEND_TIMEOUT}) {
        if (!InternetSetOptionW(h.internet, option, &timeout, sizeof(timeout)))
            return error(L"Set FTP timeout");
    }
    h.connection = InternetConnectW(h.internet, host.c_str(), parts.nPort, L"anonymous",
        L"fastdown@example.invalid", INTERNET_SERVICE_FTP, INTERNET_FLAG_PASSIVE, 0);
    if (!h.connection) return error(L"Connect to FTP server");
    h.file = FtpOpenFileW(h.connection, path.c_str(), GENERIC_READ,
                          FTP_TRANSFER_TYPE_BINARY | INTERNET_FLAG_RELOAD, 0);
    if (!h.file) return error(L"Open FTP file");
    DWORD high = 0;
    SetLastError(ERROR_SUCCESS);
    const DWORD low = FtpGetFileSize(h.file, &high);
    if (low != INVALID_FILE_SIZE || GetLastError() == ERROR_SUCCESS) {
        const auto size = (static_cast<std::uint64_t>(high) << 32) | low;
        if (size > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            reason = L"FTP file exceeds the supported file offset range";
            return false;
        }
        size_ = static_cast<std::int64_t>(size);
    }
    return true;
}

bool FtpReader::Read(unsigned char* data, unsigned capacity, unsigned& count) {
    DWORD received = 0;
    const auto ok = InternetReadFile(handles_->file, data, capacity, &received);
    count = static_cast<unsigned>(received);
    return ok != FALSE;
}
}
