#include "protocol.h"
#include "transfer_policy.h"
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <cwctype>
#include <cwchar>
#include <string>
#include <string_view>

#pragma comment(lib, "shell32.lib")

namespace fd {
namespace {
std::wstring Lower(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });
    return value;
}
bool Starts(std::wstring_view text, std::wstring_view prefix) {
    if (text.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        auto c = text[i];
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        if (c != prefix[i]) return false;
    }
    return true;
}
bool Ends(const std::wstring& text, const wchar_t* suffix) {
    const std::size_t n = std::wcslen(suffix);
    return text.size() >= n && text.compare(text.size() - n, n, suffix) == 0;
}
}

bool IsLocalTorrentFile(const std::wstring& input) {
    if (input.size() < 8 || !Starts(std::wstring_view(input).substr(input.size() - 8), L".torrent"))
        return false;
    if (input.find(L"://") != std::wstring::npos) return false;
    const DWORD attributes = GetFileAttributesW(input.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

Protocol Detect(const std::wstring& raw) {
    const auto& input = raw;
    if (Starts(input, L"https://") || Starts(input, L"http://")) return Protocol::Http;
    if (Starts(input, L"ftps://")) return Protocol::Ftps;
    if (Starts(input, L"sftp://")) return Protocol::Sftp;
    if (Starts(input, L"ftp://")) return Protocol::Ftp;
    if (Starts(input, L"magnet:?")) return Protocol::Magnet;
    if (Starts(input, L"ed2k://")) return Protocol::Ed2k;
    if (IsLocalTorrentFile(raw)) return Protocol::Torrent;
    return Protocol::Unsupported;
}

std::wstring ProtocolName(const std::wstring& url) {
    switch (Detect(url)) {
    case Protocol::Http: return Starts(url, L"https://") ? L"HTTPS" : L"HTTP";
    case Protocol::Ftp: return L"FTP";
    case Protocol::Ftps: return L"FTPS";
    case Protocol::Sftp: return L"SFTP";
    case Protocol::Magnet: return L"Magnet";
    case Protocol::Ed2k: return L"ED2K";
    case Protocol::Torrent: return L"BitTorrent";
    default: return L"Unsupported";
    }
}

std::wstring CleanFilename(const std::wstring& raw) {
    std::wstring value;
    value.reserve(std::min<std::size_t>(raw.size(), 180));
    for (wchar_t c : raw) {
        if (value.size() >= 180) break;
        value += (c < 32 || std::wcschr(L"\\/:*?\"<>|", c)) ? L'_' : c;
    }
    while (!value.empty() && (value.back() == L' ' || value.back() == L'.')) value.pop_back();
    if (value.empty() || value == L"." || value == L"..") value = L"download.bin";
    if(policy::ReservedDeviceName(value))value.insert(0,L"_");
    return value;
}

std::wstring FilenameFromUrl(const std::wstring& url) {
    if (IsLocalTorrentFile(url)) {
        const auto slash = url.find_last_of(L"\\/");
        return CleanFilename(url.substr(slash == std::wstring::npos ? 0 : slash + 1));
    }
    if (Detect(url) == Protocol::Magnet) return L"Magnet transfer";
    if (Detect(url) == Protocol::Ed2k) return L"ED2K transfer";
    auto end = url.find_first_of(L"?#");
    std::wstring path = url.substr(0, end);
    const auto scheme=path.find(L"://");
    if(scheme!=std::wstring::npos && path.find(L'/',scheme+3)==std::wstring::npos) return L"download.bin";
    auto slash = path.find_last_of(L"/\\");
    if (slash == std::wstring::npos || slash + 1 >= path.size()) return L"download.bin";
    return CleanFilename(policy::DecodeName(path.substr(slash + 1)));
}

bool IsExecutableFilename(const std::wstring& name) {
    const std::wstring lower = Lower(name);
    const wchar_t* risky[] = {
        L".exe", L".com", L".scr", L".pif", L".bat", L".cmd", L".ps1", L".vbs", L".js", L".msi"
    };
    for (auto suffix : risky) if (Ends(lower, suffix)) return true;
    return false;
}

// These helpers do not imply an internal FTP or ED2K transfer engine.
bool IsHttpUrl(const std::wstring& value) { return Detect(value) == Protocol::Http; }
bool IsTorrentSource(const std::wstring& value) { const Protocol kind = Detect(value); return kind == Protocol::Magnet || kind == Protocol::Torrent; }
bool NeedsExternalHandler(const std::wstring& value) { const Protocol kind = Detect(value); return kind == Protocol::Ftps || kind == Protocol::Sftp || kind == Protocol::Ed2k
#if !FASTDOWN_ENABLE_TORRENT
    || kind == Protocol::Magnet || kind == Protocol::Torrent
#endif
    ; }
bool IsSupportedSource(const std::wstring& value) { return Detect(value) != Protocol::Unsupported; }
bool IsSecureHttpUrl(const std::wstring& value) { return Starts(value, L"https://"); }
bool IsMagnetUrl(const std::wstring& value) { return Detect(value) == Protocol::Magnet; }
bool IsEd2kUrl(const std::wstring& value) { return Detect(value) == Protocol::Ed2k; }
bool IsFtpUrl(const std::wstring& value) { return Detect(value) == Protocol::Ftp; }
bool IsFtpsUrl(const std::wstring& value) { return Starts(value, L"ftps://"); }

bool LaunchExternal(const std::wstring& input, std::wstring& reason) {
    const Protocol protocol = Detect(input);
    // Only recognized protocols or an existing local .torrent file may be handed off.
    if (protocol != Protocol::Ftps && protocol != Protocol::Sftp && protocol != Protocol::Ed2k &&
        protocol != Protocol::Magnet && protocol != Protocol::Torrent) {
        reason = L"This protocol is not eligible for external handoff.";
        return false;
    }
    for (wchar_t c : input) {
        if (c < 32 || c == L'"') { reason = L"Invalid character in external source"; return false; }
    }
    const HINSTANCE result = ShellExecuteW(nullptr, L"open", input.c_str(),
                                           nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) > 32) return true;
    reason = L"External client could not be opened (ShellExecute code " +
        std::to_wstring(reinterpret_cast<INT_PTR>(result)) + L").";
    return false;
}
}
