#include "engine.h"
#include "protocol.h"
#include "checkpoint.h"
#include "performance.h"
#include "transfer_policy.h"
#include "a20_policy.h"
#include <winhttp.h>
#include "ftp_reader.h"
#include "body_reader.h"
#include <array>
#include <iterator>
#if FASTDOWN_ENABLE_TORRENT
#include <libtorrent/session.hpp>
#include <libtorrent/settings_pack.hpp>
#include <libtorrent/torrent_info.hpp>
#include <libtorrent/torrent_handle.hpp>
#include <libtorrent/torrent_status.hpp>
#include <libtorrent/magnet_uri.hpp>
#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/error_code.hpp>
#endif
#include <memory>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <cstdlib>
#include <filesystem>
#include <exception>
#include <functional>
#include <limits>
#include <string>
#include <utility>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "wininet.lib")

namespace fd {
#if FASTDOWN_ENABLE_TORRENT
namespace lt = libtorrent;
#endif
namespace {
using Clock = std::chrono::steady_clock;
constexpr std::int64_t MiB = 1024LL * 1024LL;
constexpr int MaxAttempts = 3;

struct HttpHandle {
    HINTERNET value = nullptr;
    explicit HttpHandle(HINTERNET handle = nullptr) : value(handle) {}
    ~HttpHandle() { if (value) WinHttpCloseHandle(value); }
    void Reset(HINTERNET handle = nullptr) {
        if (value) WinHttpCloseHandle(value);
        value = handle;
    }
    HINTERNET Release() { return std::exchange(value, nullptr); }
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;
    explicit operator bool() const { return value != nullptr; }
};
struct FileHandle {
    HANDLE value = INVALID_HANDLE_VALUE;
    explicit FileHandle(HANDLE handle = INVALID_HANDLE_VALUE) : value(handle) {}
    ~FileHandle() { Close(); }
    void Close() { if (value != INVALID_HANDLE_VALUE) { CloseHandle(value); value = INVALID_HANDLE_VALUE; } }
    explicit operator bool() const { return value != INVALID_HANDLE_VALUE; }
};
struct UrlParts {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 0;
    bool secure = false;
};
struct HeaderData {
    DWORD status = 0;
    bool permanentFailure = false;
    std::int64_t length = -1;
    std::int64_t total = -1;
    std::int64_t first = -1;
    std::int64_t last = -1;
    std::wstring filename;
    std::wstring validator; // ETag or Last-Modified for cross-request consistency.
};

bool Terminal(State state) {
    return state == State::Complete || state == State::Failed ||
           state == State::Cancelled || state == State::HandedOff;
}

void SetState(Job& job, State next, const std::wstring& detail) {
    std::lock_guard<std::mutex> stateLock(job.pauseMutex);
    std::lock_guard<std::mutex> detailLock(job.detailMutex);
    job.detail = detail;
    job.state.store(next);
    if (Terminal(next)) job.paused = false;
}

std::wstring WinError(const wchar_t* step, DWORD number = GetLastError()) {
    wchar_t message[512]{};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, number, 0, message, static_cast<DWORD>(std::size(message)), nullptr);
    std::wstring detail=message;
    while(!detail.empty() && (detail.back()==L'\r'||detail.back()==L'\n'||detail.back()==L' ')) detail.pop_back();
    return std::wstring(step) + L" (Win32 " + std::to_wstring(number) + L")" +
        (detail.empty()?L"":L": "+detail);
}

bool ParseUrl(const std::wstring& raw, UrlParts& parts) {
    URL_COMPONENTS c{};
    c.dwStructSize = sizeof(c);
    wchar_t hostname[2048]{};
    wchar_t pathname[8192]{};
    wchar_t extra[8192]{};
    c.lpszHostName = hostname;
    c.dwHostNameLength = static_cast<DWORD>(_countof(hostname));
    c.lpszUrlPath = pathname;
    c.dwUrlPathLength = static_cast<DWORD>(_countof(pathname));
    c.lpszExtraInfo = extra;
    c.dwExtraInfoLength = static_cast<DWORD>(_countof(extra));
    if (!WinHttpCrackUrl(raw.c_str(), static_cast<DWORD>(raw.size()), 0, &c)) return false;
    if (c.nScheme != INTERNET_SCHEME_HTTP && c.nScheme != INTERNET_SCHEME_HTTPS) return false;
    if (!c.dwHostNameLength) return false;
    parts.host.assign(hostname, c.dwHostNameLength);
    parts.path.assign(pathname, c.dwUrlPathLength);
    if (parts.path.empty()) parts.path = L"/";
    parts.path.append(extra, c.dwExtraInfoLength);
    const auto fragment = parts.path.find(L'#');
    if (fragment != std::wstring::npos) parts.path.erase(fragment);
    parts.port = c.nPort;
    parts.secure = (c.nScheme == INTERNET_SCHEME_HTTPS);
    return true;
}

std::int64_t NumericHeader(HINTERNET request, DWORD query) {
    wchar_t text[128]{};
    DWORD size = sizeof(text);
    if (!WinHttpQueryHeaders(request, query, WINHTTP_HEADER_NAME_BY_INDEX,
                             text, &size, WINHTTP_NO_HEADER_INDEX)) return -1;
    return policy::Decimal64(text);
}

bool ReadContentRange(HINTERNET request, HeaderData& result) {
    wchar_t text[256]{};
    DWORD size = sizeof(text);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"Content-Range",
                             text, &size, WINHTTP_NO_HEADER_INDEX)) return false;
    return policy::ParseByteRange(text,result.first,result.last,result.total);
}

// Each request owns its connection and request handles; a WinHTTP session can be shared.
// A6: small independently testable transfer-safety policies.
bool A6ValidatorMatches(const std::wstring& expected, const std::wstring& observed);
bool A6ValidResponseSize(std::int64_t expected, std::int64_t actual);
bool A6SafeFileOffset(std::int64_t offset, DWORD length);
bool A6FtpWriteAll(HANDLE file, const unsigned char* bytes, DWORD size);
bool A6HttpRangeComplete(std::int64_t first, std::int64_t last, std::int64_t received);
DWORD A6NetworkTimeout(Mode mode);
std::size_t A6FtpBufferSize(Mode mode);
bool IsSafeRangeValidator(const std::wstring& value);
bool HasStrongValidator(const std::wstring& value);
bool IsHttpSuccessStatus(DWORD status);
bool IsCompleteRange(const HeaderData&, std::int64_t, std::int64_t);
using Sink = std::function<bool(const unsigned char*, DWORD, std::int64_t)>;
bool ReadHttpBody(HINTERNET request, std::int64_t first, std::int64_t last,
                  bool validateRange, const Sink& onData, const std::atomic<bool>& stop,
                  HeaderData& result, std::wstring& reason, std::size_t bufferSize) {
    thread_local std::vector<unsigned char> buffer;
    if (buffer.size() != bufferSize) buffer.resize(bufferSize);
    const auto expected = validateRange ? last - first + 1 : result.length;
    const auto read = [&](unsigned char* data, unsigned room, unsigned& count) {
        DWORD received = 0;
        if (!WinHttpReadData(request, data, room, &received)) {
            reason = WinError(L"WinHttpReadData");
            return false;
        }
        count = static_cast<unsigned>(received);
        return true;
    };
    switch (CopyHttpBody(buffer, first >= 0 ? first : 0, expected, read, onData,
                         [&] { return stop.load(); })) {
    case BodyResult::Complete: return true;
    case BodyResult::ReadError: return false;
    case BodyResult::WriteError: reason = L"File write failed or transfer stopped"; break;
    case BodyResult::ShortBody: reason = L"Short HTTP response"; break;
    case BodyResult::Oversize:
        result.permanentFailure = true;
        reason = L"HTTP body exceeded the expected length or file offset range";
        break;
    case BodyResult::Interrupted: reason = L"Cancelled"; break;
    }
    return false;
}

bool Fetch(const UrlParts& parts, HINTERNET connection,
           std::int64_t first, std::int64_t last,
           bool validateRange, const Sink& onData, const std::atomic<bool>& stop,
           HeaderData& result, std::wstring& reason,
           const std::wstring* ifRange, std::int64_t expectedTotal,
           std::size_t bufferSize,
           HttpHandle* retainedStream = nullptr) {
    // Each worker supplies its own connection and receives a fresh request.
    const DWORD flags = parts.secure ? WINHTTP_FLAG_SECURE : 0;
    HttpHandle request(WinHttpOpenRequest(connection, L"GET", parts.path.c_str(),
                                           nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!request) { reason = WinError(L"WinHttpOpenRequest"); return false; }

    // Byte offsets must address the original representation, not gzip-compressed data.
    static constexpr wchar_t identityHeader[] = L"Accept-Encoding: identity\r\n";
    if (!WinHttpAddRequestHeaders(request.value, identityHeader, static_cast<DWORD>(-1),
                                  WINHTTP_ADDREQ_FLAG_ADD)) {
        reason = WinError(L"WinHttpAddRequestHeaders(identity)");
        return false;
    }
    if (first >= 0) {
        wchar_t header[160]{};
        swprintf_s(header, L"Range: bytes=%lld-%lld", first, last);
        if (!WinHttpAddRequestHeaders(request.value, header, static_cast<DWORD>(-1),
                                      WINHTTP_ADDREQ_FLAG_ADD)) {
            reason = WinError(L"WinHttpAddRequestHeaders");
            return false;
        }
    }
    if (ifRange && HasStrongValidator(*ifRange) && first >= 0) {
        // Only values read from the response header are used here. WinHTTP
        // rejects malformed header strings rather than sending them verbatim.
        const std::wstring validatorHeader = L"If-Range: " + *ifRange + L"\r\n";
        if (!WinHttpAddRequestHeaders(request.value, validatorHeader.c_str(),
                                     static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD)) {
            reason = WinError(L"WinHttpAddRequestHeaders(If-Range)");
            return false;
        }
    }
    if (stop) { reason = L"Cancelled"; return false; }
    if (!WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        reason = WinError(L"WinHttpSendRequest");
        return false;
    }
    if (!WinHttpReceiveResponse(request.value, nullptr)) {
        reason = WinError(L"WinHttpReceiveResponse");
        return false;
    }
    DWORD bytes = sizeof(result.status);
    if (!WinHttpQueryHeaders(request.value,
         WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
         WINHTTP_HEADER_NAME_BY_INDEX, &result.status, &bytes,
         WINHTTP_NO_HEADER_INDEX)) {
        reason = L"Missing HTTP status";
        return false;
    }
    if (!IsHttpSuccessStatus(result.status) || (first < 0 && !policy::StreamResponseAllowed(result.status))) {
        reason = L"HTTP " + std::to_wstring(result.status);
        return false;
    }
    wchar_t disposition[8192]{};
    DWORD dispositionBytes=sizeof(disposition);
    if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_CONTENT_DISPOSITION,
            WINHTTP_HEADER_NAME_BY_INDEX, disposition, &dispositionBytes, WINHTTP_NO_HEADER_INDEX)) {
        const auto name=policy::HeaderFilename(disposition);
        if(!name.empty()) result.filename=CleanFilename(name);
    }
    if (!result.filename.empty() && IsExecutableFilename(result.filename)) {
        result.permanentFailure = true;
        reason=L"Server advertises a blocked executable or script filename";
        return false;
    }
    wchar_t encoding[128]{};
    DWORD encodingBytes = sizeof(encoding);
    if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_CONTENT_ENCODING,
                            WINHTTP_HEADER_NAME_BY_INDEX, encoding, &encodingBytes,
                            WINHTTP_NO_HEADER_INDEX) &&
        _wcsicmp(encoding, L"identity") != 0) {
        result.permanentFailure = true;
        reason = L"Server sent compressed bytes despite identity request";
        return false;
    }
    result.length = NumericHeader(request.value, WINHTTP_QUERY_CONTENT_LENGTH);
    ReadContentRange(request.value, result);
    if(first<0 && expectedTotal>=0 && result.length>=0 && result.length!=expectedTotal) {
        result.permanentFailure = true;
        reason=L"Resource length changed since probe"; return false;
    }
    // Prefer a strong ETag. A weak ETag is not valid for If-Range.
    wchar_t validatorBuffer[512]{};
    DWORD validatorSize = sizeof(validatorBuffer);
    if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_ETAG,
                            WINHTTP_HEADER_NAME_BY_INDEX, validatorBuffer,
                            &validatorSize, WINHTTP_NO_HEADER_INDEX) &&
        policy::StrongEntityTag(validatorBuffer)) {
        result.validator = validatorBuffer;
    } else {
        validatorSize = sizeof(validatorBuffer);
        if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_LAST_MODIFIED,
                                WINHTTP_HEADER_NAME_BY_INDEX, validatorBuffer,
                                &validatorSize, WINHTTP_NO_HEADER_INDEX)) {
            result.validator = validatorBuffer;
        }
    }
    // If-Range may be ignored by servers. Reject a mismatching validator
    // even if a server responds 206 to avoid silently mixing file versions.
    if (validateRange && ifRange && HasStrongValidator(*ifRange) &&
        !A6ValidatorMatches(*ifRange, result.validator)) {
        result.permanentFailure = true;
        reason = L"Resource validator changed during segmented transfer";
        return false;
    }
    if (!IsHttpSuccessStatus(result.status)) {
        reason = L"HTTP " + std::to_wstring(result.status);
        return false;
    }
    if (validateRange) {
        if (!IsCompleteRange(result, first, last) || (expectedTotal >= 0 && result.total != expectedTotal)) {
            result.permanentFailure = true;
            reason = L"Server did not return the requested byte range";
            return false;
        }
    }
    if (!onData) {
        if (retainedStream && a20::UseReadyStream(true, result.status))
            retainedStream->Reset(request.Release());
        return true;
    }
    return ReadHttpBody(request.value, first, last, validateRange, onData,
                        stop, result, reason, bufferSize);
}

bool WriteAt(HANDLE file, const unsigned char* source, DWORD count, std::int64_t offset) {
    if (!A6SafeFileOffset(offset, count)) {SetLastError(ERROR_INVALID_PARAMETER);return false;}
    // One event per worker thread, reused for sequential operations on that thread.
    struct WriteEvent { HANDLE value=CreateEventW(nullptr,TRUE,FALSE,nullptr); ~WriteEvent(){if(value)CloseHandle(value);} };
    thread_local WriteEvent event;
    if (!event.value || !ResetEvent(event.value)) return false;
    OVERLAPPED ov{};
    ov.hEvent = event.value;
    const auto position = static_cast<std::uint64_t>(offset);
    ov.Offset = static_cast<DWORD>(position & 0xffffffffULL);
    ov.OffsetHigh = static_cast<DWORD>(position >> 32);
    DWORD written = 0;
    BOOL success = WriteFile(file, source, count, &written, &ov);
    if (!success && GetLastError() == ERROR_IO_PENDING)
        success = GetOverlappedResult(file, &ov, &written, TRUE);
    if(success && written!=count){SetLastError(ERROR_WRITE_FAULT);return false;}
    return success != FALSE;
}

bool WaitUntilRunning(Job& job, const std::atomic<bool>* failed = nullptr) {
    const auto interrupted = [&] { return job.stopping || (failed && failed->load()); };
    if (!job.paused) return !interrupted();
    std::unique_lock<std::mutex> lock(job.pauseMutex);
    job.pauseCondition.wait(lock, [&] { return !job.paused || interrupted(); });
    return !interrupted();
}

// Pause stops the retry clock. Cancel and a fatal sibling error wake the wait immediately.
bool RetryDelay(Job& job, int milliseconds, const std::atomic<bool>* failed = nullptr) {
    const auto interrupted = [&] { return job.stopping || (failed && failed->load()); };
    auto remaining = std::chrono::duration_cast<Clock::duration>(
        std::chrono::milliseconds(std::max(milliseconds, 0)));
    std::unique_lock<std::mutex> lock(job.pauseMutex);
    while (remaining > Clock::duration::zero() && !interrupted()) {
        job.pauseCondition.wait(lock, [&] { return !job.paused || interrupted(); });
        if (interrupted()) break;
        const auto started = Clock::now();
        if (!job.pauseCondition.wait_for(lock, remaining,
                                        [&] { return job.paused || interrupted(); }))
            return true;
        remaining -= Clock::now() - started;
    }
    return !interrupted();
}

// Eight small, testable transfer-policy helpers keep decisions centralized.
bool IsRangeResponse(const HeaderData& h) {
    return h.status == 206 && h.total > 0 && h.first == 0 && h.last == 0;
}
bool IsCompleteTransfer(std::int64_t expected, std::int64_t actual) {
    return expected <= 0 || expected == actual;
}
std::int64_t CeilingDiv(std::int64_t n, std::int64_t d) {
    return n / d + (n % d != 0 ? 1 : 0);
}
int ClampWorkerCount(int desired, std::int64_t segments) {
    return static_cast<int>(std::min<std::int64_t>(desired, std::max<std::int64_t>(1, segments)));
}
bool ShouldUseRanges(const HeaderData& h) { return IsRangeResponse(h); }
int RetryBackoffMs(int attempt) { return std::min(2000, 300 * (attempt + 1)); }
std::int64_t SegmentEnd(std::int64_t start, std::int64_t chunk, std::int64_t total) {
    return start + std::min(chunk, total - start) - 1;
}
bool IsSafeRangeValidator(const std::wstring& value) {
    return !value.empty() && value.size() < 500 &&
        value.find(L'\r') == std::wstring::npos &&
        value.find(L'\n') == std::wstring::npos;
}

// A4 transfer policy helpers. They are deliberately side-effect free so their
// invariants can be exercised independently of WinHTTP and libtorrent.
bool IsHttpSuccessStatus(DWORD status) { return status == 200 || status == 206; }
bool IsCompleteRange(const HeaderData& h, std::int64_t first, std::int64_t last) {
    return h.status == 206 && h.first == first && h.last == last && h.total > last;
}
bool IsValidLength(std::int64_t length) { return length >= 0; }
int BoundedHttpWorkers(int requested, std::int64_t segments) {
    return std::clamp(ClampWorkerCount(requested, segments), 1, 24);
}
std::int64_t RemainingSegmentBytes(std::int64_t total, std::int64_t start) {
    return start >= total ? 0 : total - start;
}
bool HasStrongValidator(const std::wstring& value) {
    return policy::StrongEntityTag(value);
}
// A6 helpers: enforce byte integrity without forcing additional allocations.
bool A6ValidatorMatches(const std::wstring& expected, const std::wstring& observed) {
    // A19: require the same strong ETag on each segmented response.
    // Missing or changed validators cannot establish representation identity.
    return expected == observed;
}
bool A6ValidResponseSize(std::int64_t expected, std::int64_t actual) {
    return expected >= 0 && actual == expected;
}
bool A6SafeFileOffset(std::int64_t offset, DWORD length) {
    return offset >= 0 && length > 0 &&
        offset <= (std::numeric_limits<std::int64_t>::max)() - length;
}
bool A6FtpWriteAll(HANDLE file, const unsigned char* bytes, DWORD size) {
    DWORD offset = 0;
    while (offset < size) {
        DWORD written = 0;
        if (!WriteFile(file, bytes + offset, size - offset, &written, nullptr) || written == 0)
            return false;
        offset += written;
    }
    return true;
}
bool A6HttpRangeComplete(std::int64_t first, std::int64_t last, std::int64_t received) {
    return first >= 0 && last >= first && received == last - first + 1;
}
DWORD A6NetworkTimeout(Mode mode) {
    return mode == Mode::Eco ? 45000u : mode == Mode::Balanced ? 35000u : 25000u;
}
std::size_t A6FtpBufferSize(Mode mode) {
    return mode == Mode::Eco ? 64u * 1024u :
           mode == Mode::Balanced ? 256u * 1024u : 1024u * 1024u;
}

bool ShouldPublishTransfer(bool stopped, bool failed, std::int64_t expected, std::int64_t actual) {
    return !stopped && !failed && IsCompleteTransfer(expected, actual);
}

// Limit requests on small objects, while allowing independent I/O on large objects.
std::int64_t SegmentBytes(Mode mode, std::int64_t total) {
    if (total <= 32 * MiB) return 4 * MiB;
    if (mode == Mode::Eco) return 16 * MiB;
    if (mode == Mode::Balanced) return 8 * MiB;
    return total >= 512 * MiB ? 16 * MiB : 8 * MiB;
}

int MaxActiveJobs(Mode mode) {
    switch (mode) {
    case Mode::Eco: return 1;
    case Mode::Balanced: return 3;
    case Mode::Turbo: return 6;
    case Mode::Maximum: return 8;
    }
    return 2;
}

int MaxSegments(Mode mode, std::int64_t total) {
    if (total <= 4 * MiB) return 1;
    int limit = 1;
    switch (mode) {
    case Mode::Eco: limit = 2; break;
    case Mode::Balanced: limit = 8; break;
    case Mode::Turbo: limit = 16; break;
    case Mode::Maximum: limit = 24; break;
    }
    // Network transfers are I/O-bound; do not artificially limit them to CPU count.
    const auto chunk = SegmentBytes(mode, total);
    const int sizeLimit = static_cast<int>(std::min<std::int64_t>(32,
        total / chunk + (total % chunk != 0 ? 1 : 0)));
    return std::max(1, std::min(limit, sizeLimit));
}

std::wstring PartName(const Job& job) {
    return job.destination + L".fastdown." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(job.id) + L".part";
}

bool IsFilePresent(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}
}

// BitTorrent mode policies: bounds prevent excessive peers and scheduler overhead.
namespace {
#if FASTDOWN_ENABLE_TORRENT
int TorrentPeerLimit(Mode mode) {
    switch (mode) {
    case Mode::Eco: return 70;
    case Mode::Balanced: return 160;
    case Mode::Turbo: return 300;
    case Mode::Maximum: return 450;
    }
    return 160;
}
int TorrentUnchokeSlots(Mode mode) {
    switch (mode) {
    case Mode::Eco: return 4;
    case Mode::Balanced: return 8;
    case Mode::Turbo: return 16;
    case Mode::Maximum: return 24;
    }
    return 8;
}
int TorrentActiveDownloads(Mode mode) {
    switch (mode) {
    case Mode::Eco: return 1;
    case Mode::Balanced: return 3;
    case Mode::Turbo: return 6;
    case Mode::Maximum: return 8;
    }
    return 3;
}
lt::settings_pack TorrentModeSettings(Mode mode) {
    lt::settings_pack settings;
    settings.set_int(lt::settings_pack::connections_limit, TorrentPeerLimit(mode));
    settings.set_int(lt::settings_pack::unchoke_slots_limit, TorrentUnchokeSlots(mode));
    settings.set_int(lt::settings_pack::active_downloads, TorrentActiveDownloads(mode));
    settings.set_int(lt::settings_pack::active_limit, TorrentActiveDownloads(mode) + 4);
    return settings;
}
#endif
// Transfer-size-aware HTTP bounds: no pointless 24-way concurrency for tiny files.
int EffectiveHttpWorkers(Mode mode, std::int64_t bytes) {
    if (bytes <= 0) return 1;
    return ClampWorkerCount(MaxSegments(mode, bytes), CeilingDiv(bytes, SegmentBytes(mode, bytes)));
}
// Exponential capped retry backoff with deterministic job-specific jitter.
int TransferBackoffMs(int attempt, unsigned jobId) {
    const int capped = std::min(4, std::max(0, attempt));
    return std::min(3000, (250 << capped) + static_cast<int>(jobId % 113));
}
// A stalled or cancelled job must never occupy a queue slot indefinitely.
// The torrent engine is shared, so only per-session settings are modified.
#if FASTDOWN_ENABLE_TORRENT
bool HasTorrentSession(const std::unique_ptr<lt::session>& session) { return static_cast<bool>(session); }
#endif
}

#if FASTDOWN_ENABLE_TORRENT
struct Manager::TorrentRecord {
    unsigned id = 0;
    lt::torrent_handle handle;
};

#endif
Manager::Manager() {
#if FASTDOWN_ENABLE_TORRENT
    lt::settings_pack settings;
    settings.set_str(lt::settings_pack::listen_interfaces, "0.0.0.0:0");
    settings.set_int(lt::settings_pack::connections_limit, TorrentPeerLimit(mode_.load()));
    settings.set_int(lt::settings_pack::unchoke_slots_limit, TorrentUnchokeSlots(mode_.load()));
    settings.set_int(lt::settings_pack::active_downloads, TorrentActiveDownloads(mode_.load()));
    settings.set_int(lt::settings_pack::active_limit, TorrentActiveDownloads(mode_.load()) + 4);
    try { torrentSession_ = std::make_unique<lt::session>(settings); }
    catch (...) { torrentSession_.reset(); }
#endif
}

Job::Job(unsigned number, std::wstring source, std::wstring target)
    : id(number), url(std::move(source)), destination(std::move(target)),
      displayName(FilenameFromUrl(url)) {}

Manager::~Manager() {
    scheduler_.Hold(true);
    CancelAll();
    scheduler_.Stop();
    scheduler_.Join();
#if FASTDOWN_ENABLE_TORRENT
    {
        std::lock_guard<std::mutex> lock(torrentMutex_);
        for (auto& item : torrents_) {
            if (item && item->handle.is_valid() && torrentSession_)
                torrentSession_->remove_torrent(item->handle);
        }
        torrents_.clear();
    }
    torrentSession_.reset();
#endif
}

std::shared_ptr<Job> Manager::Find(unsigned id) const {
    std::lock_guard<std::mutex> lock(jobsMutex_);
    const auto it = std::lower_bound(jobs_.begin(), jobs_.end(), id,
        [](const auto& job, unsigned value) { return job->id < value; });
    return it != jobs_.end() && (*it)->id == id ? *it : nullptr;
}

bool Manager::HasActiveDuplicate(const std::wstring& url, const std::wstring& path) const {
    std::lock_guard<std::mutex> lock(jobsMutex_);
    const auto it = indexedSources_.find({url, path});
    const auto job = it == indexedSources_.end() ? nullptr : it->second.lock();
    return job && !Terminal(job->state);
}

void Manager::DropIndexLocked(const Job& job) {
    const auto entry = indexedSources_.find({job.url, job.destination});
    if (entry == indexedSources_.end()) return;
    const auto current = entry->second.lock();
    if (!current || current.get() == &job) indexedSources_.erase(entry);
}

unsigned Manager::Add(const std::wstring& url, const std::wstring& destination,
                      TransferQueue::Time earliest, const std::wstring& scheduleLabel) {
    const Protocol protocol = Detect(url);
    if (protocol == Protocol::Unsupported || (destination.empty() && !NeedsExternalHandler(url))) return 0;
    const SourceKey key{url, destination};
    std::lock_guard<std::mutex> lock(jobsMutex_);
    const auto entry = indexedSources_.find(key);
    const auto existing = entry == indexedSources_.end() ? nullptr : entry->second.lock();
    if (existing && !Terminal(existing->state)) return 0;
    auto job = std::make_shared<Job>(nextID_.fetch_add(1), url, destination);
    job->detail = scheduleLabel.empty() ? L"Waiting for a transfer slot" : scheduleLabel;
    jobs_.push_back(job);
    try {
        indexedSources_.insert_or_assign(key, job);
        if (!scheduler_.Submit(job->id, earliest, [this, job] { Run(job); }))
            SetState(*job, State::Failed, L"Transfer worker unavailable");
    } catch (...) {
        SetState(*job, State::Failed, L"Unable to queue transfer");
    }
    return job->id;
}

void Manager::Run(const std::shared_ptr<Job>& job) {
    if (!WaitUntilRunning(*job)) {
        SetState(*job, State::Cancelled, L"Cancelled before transfer started");
        return;
    }
    try {
        switch (Detect(job->url)) {
        case Protocol::Http:
            RunHttp(job);
            break;
        case Protocol::Ftp:
            RunFtp(job);
            break;
        case Protocol::Torrent:
        case Protocol::Magnet:
            RunTorrent(job);
            break;
        case Protocol::Ftps:
        case Protocol::Sftp:
        case Protocol::Ed2k: {
            if (!WaitUntilRunning(*job)) {
                SetState(*job, State::Cancelled, L"Cancelled");
                break;
            }
            std::wstring reason;
            if (LaunchExternal(job->url, reason))
                SetState(*job, State::HandedOff, L"Opened in an external protocol client");
            else
                SetState(*job, State::Failed, reason);
            break;
        }
        default:
            SetState(*job, State::Failed, L"Unsupported URL scheme");
            break;
        }
    } catch (...) {
#if FASTDOWN_ENABLE_TORRENT
        if (Detect(job->url) == Protocol::Torrent || Detect(job->url) == Protocol::Magnet)
            RemoveTorrent(job->id);
#endif
        SetState(*job, State::Failed, L"Transfer engine exception");
    }
}

void Manager::RunFtp(const std::shared_ptr<Job>& job) {
    if (IsExecutableFilename(FilenameFromUrl(job->url))) {
        SetState(*job, State::Failed, L"Executable and script downloads are blocked by default");
        return;
    }
    if (IsFilePresent(job->destination)) {
        SetState(*job, State::Failed, L"Destination exists; overwrite prevented");
        return;
    }
    const std::wstring temporary = PartName(*job);
    FileHandle file(CreateFileW(temporary.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        SetState(*job, State::Failed, WinError(L"Cannot create FTP temporary file"));
        return;
    }
    struct Cleanup {
        FileHandle& file;
        const std::wstring& path;
        bool published = false;
        ~Cleanup() {
            file.Close();
            if (!published) DeleteFileW(path.c_str());
        }
    } cleanup{file, temporary};
    SetState(*job, State::Probing, L"Connecting to FTP server");
    FtpReader reader;
    std::wstring error;
    if (!reader.Open(job->url, A6NetworkTimeout(mode_.load()), error)) {
        SetState(*job, State::Failed, error);
        return;
    }
    const auto expected = reader.Size();
    if (expected >= 0) job->totalBytes = expected;
    SetState(*job, State::Downloading,
             L"FTP binary stream (anonymous, passive mode)");
    std::vector<unsigned char> buffer(A6FtpBufferSize(mode_.load()));
    bool complete = false;
    DWORD lastError = ERROR_SUCCESS;
    while (!job->stopping) {
        if (!WaitUntilRunning(*job)) break;
        unsigned read = 0;
        if (!reader.Read(buffer.data(), static_cast<unsigned>(buffer.size()), read)) {
            lastError = GetLastError();
            break;
        }
        if (read == 0) { complete = true; break; }
        if (!policy::StreamWriteAllowed(job->completeBytes.load(), read, expected)) {
            lastError = ERROR_INVALID_DATA;
            break;
        }
        if (!A6FtpWriteAll(file.value, buffer.data(), read)) {
            lastError = GetLastError();
            break;
        }
        job->completeBytes.fetch_add(read);
    }
    const std::int64_t received = job->completeBytes.load();
    if (expected < 0 && complete) job->totalBytes = received;
    const bool valid = !job->stopping && complete && (expected < 0 || expected == received);
    const bool flushed = valid && FlushFileBuffers(file.value) != FALSE;
    file.Close();
    if (!flushed) {
        if (job->stopping) SetState(*job, State::Cancelled, L"FTP transfer cancelled");
        else SetState(*job, State::Failed, complete
            ? L"FTP file-size verification or disk flush failed"
            : L"FTP read/write failed (Win32 " + std::to_wstring(lastError) + L")");
        return;
    }
    if (job->stopping) {
        SetState(*job, State::Cancelled, L"FTP transfer cancelled");
        return;
    }
    if (!MoveFileExW(temporary.c_str(), job->destination.c_str(), MOVEFILE_WRITE_THROUGH)) {
        SetState(*job, State::Failed, L"FTP final file publication failed");
        return;
    }
    cleanup.published = true;
    SetState(*job, State::Complete, L"FTP download completed and flushed");
}

void Manager::RunTorrent(const std::shared_ptr<Job>& job) {
#if FASTDOWN_ENABLE_TORRENT
    if (!torrentSession_) {
        SetState(*job, State::Failed, L"Internal BitTorrent session is unavailable");
        return;
    }
    std::error_code fsError;
    std::filesystem::create_directories(std::filesystem::path(job->destination), fsError);
    if (fsError) {
        SetState(*job, State::Failed, L"Cannot create BitTorrent destination directory");
        return;
    }
    auto toUtf8 = [](const std::wstring& value) -> std::string {
        if (value.empty()) return {};
        const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
            static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
        if (n <= 0) return {};
        std::string out(static_cast<std::size_t>(n), '\0');
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
            static_cast<int>(value.size()), out.data(), n, nullptr, nullptr) != n) return {};
        return out;
    };
    const std::string savePath = toUtf8(job->destination);
    if (savePath.empty()) {
        SetState(*job, State::Failed, L"Invalid destination path encoding");
        return;
    }
    lt::error_code error;
    lt::add_torrent_params params;
    const Protocol protocol = Detect(job->url);
    if (protocol == Protocol::Magnet) {
        const std::string magnet = toUtf8(job->url);
        if (magnet.empty()) {
            SetState(*job, State::Failed, L"Invalid Magnet URI encoding");
            return;
        }
        params = lt::parse_magnet_uri(magnet, error);
        if (error) {
            SetState(*job, State::Failed, L"Magnet parsing failed");
            return;
        }
    } else if (protocol == Protocol::Torrent) {
        if (!IsLocalTorrentFile(job->url)) {
            SetState(*job, State::Failed, L"Torrent file no longer exists");
            return;
        }
        const std::string torrentPath = toUtf8(job->url);
        if (torrentPath.empty()) {
            SetState(*job, State::Failed, L"Invalid torrent path encoding");
            return;
        }
        params.ti = std::make_shared<lt::torrent_info>(torrentPath, error);
        if (error || !params.ti) {
            SetState(*job, State::Failed, L"Torrent metadata could not be parsed");
            return;
        }
    } else {
        SetState(*job, State::Failed, L"Unsupported BitTorrent source");
        return;
    }
    params.save_path = savePath;
    if (job->stopping) {
        SetState(*job, State::Cancelled, L"Cancelled before adding torrent");
        return;
    }
    lt::torrent_handle handle = torrentSession_->add_torrent(std::move(params), error);
    if (error || !handle.is_valid()) {
        SetState(*job, State::Failed, L"Could not add torrent to internal session");
        return;
    }
    auto record = std::make_shared<TorrentRecord>();
    record->id = job->id;
    record->handle = handle;
    {
        std::lock_guard<std::mutex> lock(torrentMutex_);
        torrents_.push_back(record);
    }
    if (job->paused) handle.pause();
    SetState(*job, State::Probing,
             L"Torrent added to FASTDOWN internal BitTorrent session");
    bool completed = false;
    bool handlePaused = job->paused.load();
    while (!job->stopping) {
        if (!handle.is_valid()) break;
        if (job->paused) {
            if (!handlePaused) { handle.pause(); handlePaused = true; }
            std::unique_lock<std::mutex> lock(job->pauseMutex);
            job->pauseCondition.wait_for(lock, std::chrono::milliseconds(300), [&] {
                return !job->paused.load() || job->stopping.load();
            });
            continue;
        }
        if (handlePaused) { handle.resume(); handlePaused = false; }
        const lt::torrent_status status = handle.status();
        if(status.errc) {
            SetState(*job, State::Failed, L"BitTorrent error code " + std::to_wstring(status.errc.value()));
            RemoveTorrent(job->id); return;
        }
        job->completeBytes = std::max<std::int64_t>(0, status.total_wanted_done);
        job->liveBytes = 0;
        job->totalBytes = std::max<std::int64_t>(0, status.total_wanted);
        job->downloadRate = static_cast<std::uint64_t>(std::max(0, status.download_rate));
        job->uploadRate = static_cast<std::uint64_t>(std::max(0, status.upload_rate));
        job->seeds = std::max(0, status.num_seeds);
        job->peers = std::max(0, status.num_peers);
        if (status.state == lt::torrent_status::downloading_metadata ||
            status.state == lt::torrent_status::checking_files ||
            status.state == lt::torrent_status::checking_resume_data)
            job->state = State::Probing;
        else
            job->state = State::Downloading;
        {
            std::lock_guard<std::mutex> lock(job->detailMutex);
            job->detail = L"Seeds: " + std::to_wstring(job->seeds.load()) +
                L" | Peers: " + std::to_wstring(job->peers.load());
        }
        if (status.state == lt::torrent_status::finished ||
            status.state == lt::torrent_status::seeding) {
            completed = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    if (job->stopping) {
        RemoveTorrent(job->id);
        SetState(*job, State::Cancelled, L"BitTorrent transfer cancelled");
    } else if (completed) {
        RemoveTorrent(job->id); // Stop seeding; keep downloaded data.
        SetState(*job, State::Complete, L"BitTorrent download completed");
    } else {
        RemoveTorrent(job->id);
        SetState(*job, State::Failed, L"BitTorrent handle became invalid");
    }
#else
    if (!WaitUntilRunning(*job)) { SetState(*job,State::Cancelled,L"Cancelled"); return; }
    std::wstring reason;
    if (LaunchExternal(job->url,reason)) SetState(*job,State::HandedOff,L"Opened in registered BitTorrent client; progress is external");
    else SetState(*job,State::Failed,reason);
#endif
}

void Manager::RemoveTorrent(unsigned id) {
#if FASTDOWN_ENABLE_TORRENT
    std::shared_ptr<TorrentRecord> record;
    {
        std::lock_guard<std::mutex> lock(torrentMutex_);
        auto it = std::find_if(torrents_.begin(), torrents_.end(), [id](const auto& item) {
            return item && item->id == id;
        });
        if (it == torrents_.end()) return;
        record = *it;
        torrents_.erase(it);
    }
    if (torrentSession_ && record->handle.is_valid())
        torrentSession_->remove_torrent(record->handle);
#else
    (void)id;
#endif
}

void Manager::RunHttp(const std::shared_ptr<Job>& job) {
    if (IsExecutableFilename(FilenameFromUrl(job->url))) {
        SetState(*job, State::Failed, L"Executable and script downloads are blocked by default");
        return;
    }
    SetState(*job, State::Probing, L"Checking server range support");
    UrlParts url;
    if (!ParseUrl(job->url, url)) {
        SetState(*job, State::Failed, L"Invalid HTTP or HTTPS URL");
        return;
    }
    HttpHandle session(WinHttpOpen(L"FASTDOWN1.0/A21", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        SetState(*job, State::Failed, WinError(L"WinHttpOpen"));
        return;
    }
    const Mode transferMode = mode_.load();
    const auto modeIndex = static_cast<unsigned>(transferMode);
    const auto bufferSize = a20::HttpBufferKiB.at(modeIndex) * 1024u;
    const unsigned competingJobs = scheduler_.Active();
    const auto workerShare = a20::WorkerShare(a20::HttpWorkerBudget.at(modeIndex), competingJobs);
    if (!WinHttpSetTimeouts(session.value, 12000, 15000, 30000, 30000)) {
        SetState(*job, State::Failed, WinError(L"WinHttpSetTimeouts"));
        return;
    }
    DWORD connectionLimit = static_cast<DWORD>(MaxSegments(transferMode, 512 * MiB));
    WinHttpSetOption(session.value, WINHTTP_OPTION_MAX_CONNS_PER_SERVER,
                     &connectionLimit, sizeof(connectionLimit));
    DWORD redirectLimit = 8;
    WinHttpSetOption(session.value, WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS,
                     &redirectLimit, sizeof(redirectLimit));

    HttpHandle streamingConnection(WinHttpConnect(session.value, url.host.c_str(), url.port, 0));
    if (!streamingConnection) {
        SetState(*job, State::Failed, WinError(L"WinHttpConnect"));
        return;
    }
    auto probeSlot = httpSlots_.Acquire(job->stopping);
    if (!probeSlot) { SetState(*job, State::Cancelled, L"Cancelled before HTTP probe"); return; }
    HttpHandle readyStream;
    HeaderData probe;
    std::wstring reason;
    ++job->httpRequests;
    bool probed = Fetch(url, streamingConnection.value, 0, 0, false, {}, job->stopping, probe,
                        reason, nullptr, -1, bufferSize, &readyStream);
    const bool safeRange = probed && policy::UseVerifiedRanges(
        probe.status, probe.first, probe.last, probe.total, probe.validator);
    if (!job->stopping && ((!probed && !probe.permanentFailure && policy::RangeProbeFallback(probe.status)) ||
        (probed && probe.status == 206 && !safeRange))) {
        probe = HeaderData{};
        reason.clear();
        ++job->httpRequests;
        probed = Fetch(url, streamingConnection.value, -1, -1, false, {}, job->stopping, probe,
                       reason, nullptr, -1, bufferSize, &readyStream);
    }
    if (!probed) {
        SetState(*job, job->stopping ? State::Cancelled : State::Failed,
                 job->stopping ? L"Cancelled" : reason);
        return;
    }
    std::wstring finalDestination=job->destination;
    if (!probe.filename.empty()) {
        const auto automaticName=FilenameFromUrl(job->url);
        const auto original=std::filesystem::path(job->destination);
        if (original.filename().wstring()==automaticName &&
            (policy::OpaqueGuidName(automaticName) || automaticName==L"download.bin")) {
            finalDestination=(original.parent_path()/probe.filename).wstring();
        }
        std::lock_guard<std::mutex> lock(job->detailMutex);
        job->displayName=probe.filename;
        job->resolvedDestination=finalDestination;
    }
    const bool ranged = safeRange && ShouldUseRanges(probe);
    if (ranged) {
        streamingConnection.Reset();
        probeSlot.Release();
    }
    const std::int64_t total = ranged ? probe.total :
        (probe.status == 200 ? probe.length : -1);
    if (!ranged && probe.status != 200) {
        SetState(*job, State::Failed, L"Unexpected HTTP response to range probe");
        return;
    }
    job->totalBytes = std::max<std::int64_t>(0, total);
    if (job->stopping) {
        SetState(*job, State::Cancelled, L"Cancelled");
        return;
    }
    if (IsFilePresent(finalDestination)) {
        SetState(*job, State::Failed, L"Destination already exists: overwrite prevented");
        return;
    }
    // A7: restart-safe checkpoints only for known-size ranged responses with
    // a strong ETag. Otherwise use the established non-resumable temporary file.
    const std::int64_t resumeChunk = ranged && total > 0
        ? SegmentBytes(transferMode, total) : 0;
    const std::int64_t resumeCount = resumeChunk > 0 ? CeilingDiv(total, resumeChunk) : 0;
    const bool persistentResume = ranged && total > 0 && resumeCount <= 1000000 &&
        ResumeJournal::StrongETag(probe.validator);
    const std::wstring temporary = persistentResume
        ? ResumeJournal::PartialPath(job->destination, job->url) : PartName(*job);
    const std::wstring indexPath = temporary + L".idx";
    const bool partExists = persistentResume && IsFilePresent(temporary);
    const bool indexExists = persistentResume && IsFilePresent(indexPath);
    if (persistentResume && partExists != indexExists) {
        SetState(*job, State::Failed,
            L"HTTP resume sidecars are incomplete. Move both .part and .idx files to restart.");
        return;
    }
    const bool resumeExisting = persistentResume && partExists;
    FileHandle file(CreateFileW(temporary.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, resumeExisting ? OPEN_EXISTING : CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr));
    if (!file) {
        SetState(*job, State::Failed, WinError(L"Cannot open temporary download file"));
        return;
    }
    struct TemporaryCleanup {
        FileHandle& file;
        const std::wstring& path;
        bool disposable;
        ~TemporaryCleanup() {
            if (!disposable) return;
            file.Close();
            DeleteFileW(path.c_str());
        }
    } cleanup{file, temporary, !persistentResume};
    LARGE_INTEGER currentSize{};
    if (resumeExisting && (!GetFileSizeEx(file.value, &currentSize) || currentSize.QuadPart != total)) {
        SetState(*job, State::Failed, L"HTTP resume partial file has unexpected size");
        return;
    }
    if (ranged && total > 0 && !resumeExisting) {
        LARGE_INTEGER target{};
        target.QuadPart = total;
        if (!SetFilePointerEx(file.value, target, nullptr, FILE_BEGIN) ||
            !SetEndOfFile(file.value)) {
            file.Close();
            DeleteFileW(temporary.c_str());
            SetState(*job, State::Failed, L"Could not reserve destination size");
            return;
        }
    }
    std::unique_ptr<ResumeJournal> journal;
    if (persistentResume) {
        journal = std::make_unique<ResumeJournal>();
        std::wstring error;
        if (!journal->Open(indexPath, job->url, probe.validator, total, resumeChunk,
                           resumeExisting, error)) {
            if (!resumeExisting) { file.Close(); DeleteFileW(temporary.c_str()); }
            SetState(*job, State::Failed, error);
            return;
        }
        job->completeBytes.store(journal->CompletedBytes());
    }
    SetState(*job, State::Downloading, L"Receiving HTTP data");
    std::atomic<bool> failed{false};
    std::mutex failureMutex;
    std::wstring firstFailure;
    auto fail = [&](const std::wstring& message) {
        {
            std::lock_guard<std::mutex> lock(job->pauseMutex);
            failed = true;
        }
        job->pauseCondition.notify_all();
        httpSlots_.Wake();
        std::lock_guard<std::mutex> lock(failureMutex);
        if (firstFailure.empty()) firstFailure = message;
    };

    if (ranged && total > 0) {
        const std::int64_t chunk = journal ? journal->ChunkBytes() : resumeChunk;
        const std::int64_t count = CeilingDiv(total, chunk);
        const bool resuming = journal && job->completeBytes.load() > 0;
        const auto missing = resuming ? journal->MissingSegments() : std::vector<std::uint32_t>{};
        const std::int64_t workCount = resuming ? static_cast<std::int64_t>(missing.size()) : count;
        const int threads = BoundedHttpWorkers(
            EffectiveHttpWorkers(transferMode, total), workCount);
        const int workerCount = workCount ? std::min(threads, static_cast<int>(workerShare)) : 0;
        std::atomic<std::int64_t> next{0};
        // A14: admission is based on active in-flight claims, not worker indices.
        // A worker that finishes early cannot strand higher-index workers behind
        // a reduced target. All remaining workers can compete for a permit.
        const unsigned maximumWorkers = static_cast<unsigned>(workerCount);
        std::atomic<unsigned> activeWorkers{performance::InitialConcurrencyForMode(maximumWorkers, modeIndex)};
        std::atomic<unsigned> inFlightClaims{0};
        std::mutex admissionMutex;
        std::condition_variable admissionChanged;
        std::atomic<bool> samplingDone{false};
        std::mutex samplerMutex;
        std::condition_variable samplerWake;
        std::vector<std::thread> pool;
        pool.reserve(workerCount); // Allocate before starting a joinable sampler.
        std::thread sampler;
        if (workerCount > 1) sampler = std::thread([&] {
            auto lastTime = Clock::now();
            // Include bytes currently being written, not only completed segments.
            // A failed segment can roll back liveBytes; reset the baseline in that case.
            auto lastBytes = performance::SampledTransferBytes(job->completeBytes.load(), job->liveBytes.load());
            std::uint64_t priorRate = 0;
            unsigned stableSamples = 0;
            unsigned adaptationCooldown = 0;
            while (!samplingDone.load() && !failed.load() && !job->stopping.load()) {
                { std::unique_lock<std::mutex> lock(samplerMutex);
                  samplerWake.wait_for(lock,std::chrono::milliseconds(performance::SamplerSleepMs(250)),[&]{return samplingDone.load();}); }
                if(samplingDone.load())break;
                if (!performance::ShouldSampleThroughput(job->paused.load(), job->stopping.load(), failed.load())) {
                    lastTime = Clock::now();
                    lastBytes = performance::SampledTransferBytes(job->completeBytes.load(), job->liveBytes.load());
                    priorRate = 0;
                    stableSamples = 0;
                    adaptationCooldown = 0;
                    continue;
                }
                const auto now = Clock::now();
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTime).count();
                if (!performance::SampleWindowReady(static_cast<std::uint64_t>(elapsed), 2000)) continue;
                const auto sampled = performance::SampledTransferBytes(job->completeBytes.load(), job->liveBytes.load());
                const bool valid = !performance::ThroughputCounterRolledBack(lastBytes, sampled);
                const auto delta = performance::ThroughputWindowDelta(lastBytes, sampled);
                const auto rate = performance::BytesPerSecond(delta, static_cast<std::uint64_t>(elapsed));
                stableSamples = performance::NextStableSample(stableSamples, valid && priorRate != 0, 4);
                if (!valid) adaptationCooldown = 0;
                const unsigned before = activeWorkers.load();
                if (performance::CanRetuneTarget(stableSamples, adaptationCooldown)) {
                    const unsigned proposed = performance::AdaptiveTargetAfterSample(
                        before, maximumWorkers, priorRate, rate, stableSamples, valid);
                    activeWorkers.store(proposed);
                    if (proposed != before) admissionChanged.notify_all();
                    adaptationCooldown = performance::AdaptiveCooldownAfterChange(
                        adaptationCooldown, proposed != before);
                } else {
                    adaptationCooldown = performance::AdaptiveCooldownAfterChange(adaptationCooldown, false);
                }
                priorRate = valid ? rate : 0;
                lastBytes = sampled;
                lastTime = now;
            }
        });
        try {
            for (int n = 0; n < workerCount; ++n) {
                pool.emplace_back([&] {
                try {
                HttpHandle connection;
                while (!failed && !job->stopping) {
                    // Do not claim additional work during Pause.
                    if (!WaitUntilRunning(*job, &failed)) break;
                    if (next.load() >= workCount) break;
                    unsigned observed = inFlightClaims.load();
                    if (!performance::CanAdmitClaim(observed, activeWorkers.load()) ||
                        !inFlightClaims.compare_exchange_weak(observed, observed + 1)) {
                        // A17: workers sleep on a condition variable instead of polling
                        // every 25 ms. Timed wake provides a cancellation fallback.
                        std::unique_lock<std::mutex> lock(admissionMutex);
                        admissionChanged.wait_for(lock,
                            std::chrono::milliseconds(performance::HttpPermitWaitMilliseconds(job->paused.load())),
                            [&] {
                                return failed.load() ||
                                    performance::HttpPermitWakeRequired(
                                        inFlightClaims.load(), activeWorkers.load(),
                                        next.load() >= workCount, job->stopping.load());
                            });
                        continue;
                    }
                    struct PermitGuard {
                        std::atomic<unsigned>& count; std::condition_variable& signal;
                        ~PermitGuard(){count.fetch_sub(1);signal.notify_one();}
                    } permit{inFlightClaims,admissionChanged};
                    const auto claim = next.fetch_add(1);
                    if (claim >= workCount) break;
                    const std::int64_t index = resuming ? missing[static_cast<std::size_t>(claim)] : claim;
                    const std::int64_t start = index * chunk;
                    const std::int64_t end = SegmentEnd(start, chunk, total);
                    bool success = false;
                    for (int attempt = 0; attempt < MaxAttempts && !job->stopping && !failed; ++attempt) {
                        std::int64_t current = 0;
                        bool diskFailed=false;
                        std::wstring diskReason;
                        HeaderData response;
                        std::wstring localError;
                        auto requestSlot = httpSlots_.Acquire(job->stopping, &failed);
                        if (!requestSlot) break;
                        if (!connection) connection.Reset(WinHttpConnect(session.value, url.host.c_str(), url.port, 0));
                        if (!connection) { fail(WinError(L"Connect HTTP range worker")); break; }
                        ++job->httpRequests;
                        if (attempt) ++job->retries;
                        const bool ok = Fetch(url, connection.value, start, end, true,
                            [&](const unsigned char* data, DWORD amount, std::int64_t offset) {
                                if (!WaitUntilRunning(*job, &failed)) return false;
                                if (!performance::HttpSegmentWriteAllowed(current, amount, end - start + 1)) return false;
                                if (!WriteAt(file.value, data, amount, offset)) {
                                    diskFailed=true; diskReason=WinError(L"Range disk write failed"); return false;
                                }
                                current += amount;
                                job->liveBytes.fetch_add(amount);
                                return true;
                            }, job->stopping, response, localError,
                            &probe.validator, total, bufferSize);
                        requestSlot.Release();
                        if (ok) {
                            if (journal && !journal->Stage(static_cast<std::uint64_t>(index),
                                                          file.value, 1u << modeIndex, localError)) {
                                job->liveBytes.fetch_sub(current);
                                fail(localError);
                                break;
                            }
                            job->completeBytes.fetch_add(current);
                            job->liveBytes.fetch_sub(current);
                            success = true;
                            break;
                        }
                        job->liveBytes.fetch_sub(current);
                        if(diskFailed) { fail(diskReason); break; }
                        // A17: do not retry permanent HTTP responses or a changed ETag.
                        if (performance::RetryHttpSegment(response.status,
                                static_cast<unsigned>(attempt),
                                static_cast<unsigned>(MaxAttempts),
                                job->stopping.load(), response.permanentFailure)) {
                            if (!RetryDelay(*job, TransferBackoffMs(attempt, job->id), &failed)) break;
                        } else if (!job->stopping) {
                            fail(localError.empty() ? L"Range transfer failed" : localError);
                        }
                    }
                    if (!success && !job->stopping) break;
                }
                } catch (...) {
                    fail(L"HTTP worker exception; partial data will not be published");
                    admissionChanged.notify_all();
                }
                });
            }
        } catch (...) {
            fail(L"Could not start all HTTP workers");
            admissionChanged.notify_all();
            {std::lock_guard<std::mutex> lock(samplerMutex);samplingDone=true;}
            samplerWake.notify_one();
            if (sampler.joinable()) sampler.join();
            for (auto& thread : pool) if (thread.joinable()) thread.join();
            throw;
        }
        for (auto& thread : pool) if (thread.joinable()) thread.join();
        {std::lock_guard<std::mutex> lock(samplerMutex);samplingDone=true;}
        samplerWake.notify_one();
        if (sampler.joinable()) sampler.join();
    } else {
        // Unknown-size or non-range downloads use a single streaming request.
        // Retain the connection across retries to avoid unnecessary setup work.
        bool success = false;
        for (int attempt = 0; attempt < MaxAttempts && !job->stopping && !failed; ++attempt) {
            job->completeBytes = 0;
            bool diskFailed=false;
            std::wstring diskReason;
            HeaderData response;
            std::wstring localError;
            const auto write = [&](const unsigned char* data, DWORD amount, std::int64_t offset) {
                    if (!WaitUntilRunning(*job)) return false;
                    if (!policy::StreamWriteAllowed(offset, amount, total)) {
                        response.permanentFailure = true;
                        return false;
                    }
                    if (!WriteAt(file.value, data, amount, offset)) {
                        diskFailed=true; diskReason=WinError(L"Stream disk write failed"); return false;
                    }
                    job->completeBytes.fetch_add(amount);
                    return true;
                };
            bool ok = false;
            if (readyStream) {
                response = probe;
                ok = ReadHttpBody(readyStream.value, -1, -1, false, write,
                                  job->stopping, response, localError, bufferSize);
                readyStream.Reset();
                probeSlot.Release();
            } else {
                auto requestSlot = httpSlots_.Acquire(job->stopping, &failed);
                if (!requestSlot) break;
                ++job->httpRequests;
                if (attempt) ++job->retries;
                ok = Fetch(url, streamingConnection.value, -1, -1, false, write, job->stopping,
                           response, localError, nullptr, total, bufferSize);
            }
            if (ok) {
                success = true;
                if (job->totalBytes == 0) job->totalBytes = job->completeBytes.load();
                break;
            }
            if(diskFailed) { fail(diskReason); break; }
            const bool streamRetryable = a20::RetryStream(
                response.status, static_cast<unsigned>(attempt), MaxAttempts,
                job->stopping, response.permanentFailure);
            if (streamRetryable) {
                if (!RetryDelay(*job, TransferBackoffMs(attempt, job->id))) break;
            } else if (!job->stopping) fail(localError);
        }
        if (!success && !job->stopping && !failed) fail(L"Single-stream request failed");
    }
    if (journal) {
        std::wstring journalError;
        if (!journal->FlushPending(file.value, journalError)) fail(journalError);
        else if (!job->stopping && !failed && journal->CompletedBytes() != total)
            fail(L"Checkpoint is missing completed ranges");
    }
    // No partially written file is ever published under its final filename.
    if (!ShouldPublishTransfer(job->stopping.load(), failed.load(),
                               total, job->completeBytes.load())) {
        file.Close();
        if (job->stopping) SetState(*job, State::Cancelled,
            persistentResume ? L"Cancelled; verified HTTP segments retained for next launch" : L"Cancelled");
        else SetState(*job, State::Failed,
            failed ? (firstFailure.empty() ? L"Transfer failed" : firstFailure)
                   : L"Verified byte count does not match the response");
        return;
    }
    // Unknown-length transfers can shrink on a successful retry.
    const std::int64_t finalSize = job->completeBytes.load();
    LARGE_INTEGER size{};
    size.QuadPart = finalSize;
    if (!SetFilePointerEx(file.value, size, nullptr, FILE_BEGIN) ||
        !SetEndOfFile(file.value) || !FlushFileBuffers(file.value)) {
        file.Close();
        SetState(*job, State::Failed, L"Final size or disk flush failed");
        return;
    }
    file.Close();
    if (job->stopping) {
        SetState(*job, State::Cancelled, L"Cancelled; verified ranges retained when resumable");
        return;
    }
    if (journal) journal->Close();
    if (!MoveFileExW(temporary.c_str(), finalDestination.c_str(), MOVEFILE_WRITE_THROUGH)) {
        SetState(*job, State::Failed, WinError(L"Could not publish completed file"));
        return;
    }
    cleanup.disposable = false;
    if (persistentResume) DeleteFileW(indexPath.c_str());
    SetState(*job, State::Complete, persistentResume
        ? L"Completed; checkpoint journal verified and cleared" : L"Completed and flushed to disk");
}

bool Manager::Pause(unsigned id) {
    auto job = Find(id);
    if (!job) return false;
    {
        std::lock_guard<std::mutex> lock(job->pauseMutex);
        if (Terminal(job->state) || job->paused || job->stopping) return false;
        job->paused = true;
        scheduler_.Pause(id, true);
    }
#if FASTDOWN_ENABLE_TORRENT
    {
        std::lock_guard<std::mutex> lock(torrentMutex_);
        for (const auto& record : torrents_)
            if (record->id == id && record->handle.is_valid()) record->handle.pause();
    }
#endif
    job->pauseCondition.notify_all();
    return true;
}
bool Manager::Resume(unsigned id) {
    auto job = Find(id);
    if (!job) return false;
    {
        std::lock_guard<std::mutex> lock(job->pauseMutex);
        if (Terminal(job->state) || !job->paused || job->stopping) return false;
        job->paused = false;
        scheduler_.Pause(id, false);
    }
#if FASTDOWN_ENABLE_TORRENT
    {
        std::lock_guard<std::mutex> lock(torrentMutex_);
        for (const auto& record : torrents_)
            if (record->id == id && record->handle.is_valid()) record->handle.resume();
    }
#endif
    job->pauseCondition.notify_all();
    return true;
}
bool Manager::Cancel(unsigned id) {
    auto job = Find(id);
    if (!job) return false;
    {
        std::lock_guard<std::mutex> lock(job->pauseMutex);
        if (Terminal(job->state) || job->stopping) return false;
        job->stopping = true;
        job->paused = false;
    }
#if FASTDOWN_ENABLE_TORRENT
    {
        std::lock_guard<std::mutex> lock(torrentMutex_);
        for (const auto& record : torrents_)
            if (record->id == id && record->handle.is_valid()) record->handle.pause();
    }
#endif
    if (scheduler_.Remove(id)) SetState(*job, State::Cancelled, L"Cancelled while queued");
    httpSlots_.Wake();
    job->pauseCondition.notify_all();
    return true;
}
void Manager::PauseAll() {
    for (const auto& job : List()) Pause(job.id);
}
void Manager::ResumeAll() {
    for (const auto& job : List()) Resume(job.id);
}
void Manager::CancelAll() {
    std::lock_guard<std::mutex> lock(jobsMutex_);
    for (auto& job : jobs_) {
        {
            std::lock_guard<std::mutex> stateLock(job->pauseMutex);
            if (Terminal(job->state)) continue;
            job->stopping = true;
            job->paused = false;
        }
        job->pauseCondition.notify_all();
    }
    const auto removed = scheduler_.ClearPending();
    for (const auto id : removed) {
        const auto it = std::lower_bound(jobs_.begin(), jobs_.end(), id,
            [](const auto& job, unsigned value) { return job->id < value; });
        if (it != jobs_.end() && (*it)->id == id) SetState(**it, State::Cancelled, L"Cancelled while queued");
    }
    httpSlots_.Wake();
}
unsigned Manager::Retry(unsigned id) {
    const auto job = Find(id);
    if (!job || (job->state != State::Failed && job->state != State::Cancelled)) return 0;
    return Add(job->url, job->destination);
}
std::size_t Manager::RetryFailed() {
    std::vector<std::pair<std::wstring, std::wstring>> pending;
    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        for (const auto& job : jobs_)
            if (job->state == State::Failed || job->state == State::Cancelled)
                pending.emplace_back(job->url, job->destination);
    }
    std::size_t created = 0;
    for (const auto& item : pending) if (Add(item.first, item.second)) ++created;
    return created;
}
std::size_t Manager::RemoveFinished() {
    std::vector<std::shared_ptr<Job>> removed;
    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        auto it = std::remove_if(jobs_.begin(), jobs_.end(), [&](const auto& job) {
            if (!Terminal(job->state)) return false;
            DropIndexLocked(*job);
            removed.push_back(job);
            return true;
        });
        jobs_.erase(it, jobs_.end());
    }
    for (const auto& job : removed) {
        RemoveTorrent(job->id);
    }
    return removed.size();
}
bool Manager::RemoveTerminal(unsigned id) {
    std::shared_ptr<Job> removed;
    {
        std::lock_guard<std::mutex> lock(jobsMutex_);
        const auto it = std::find_if(jobs_.begin(), jobs_.end(),
            [id](const auto& job) { return job->id == id && Terminal(job->state); });
        if (it == jobs_.end()) return false;
        removed = *it;
        DropIndexLocked(*removed);
        jobs_.erase(it);
    }
    RemoveTorrent(id);
    return true;
}
std::vector<Snapshot> Manager::List() const {
    std::vector<std::shared_ptr<Job>> copy;
    { std::lock_guard<std::mutex> lock(jobsMutex_); copy = jobs_; }
    std::vector<Snapshot> result;
    result.reserve(copy.size());
    for (const auto& job : copy) {
        Snapshot s;
        s.id = job->id;
        s.httpRequests = job->httpRequests.load();
        s.retries = job->retries.load();
        s.url = job->url;
        s.destination = job->destination;
        s.done = performance::ClampedSnapshotBytes(job->completeBytes.load(), job->liveBytes.load());
        s.total = job->totalBytes.load();
        if(s.total>0)s.done=std::min(s.done,s.total);
        s.downloadRate = job->downloadRate.load();
        s.uploadRate = job->uploadRate.load();
        s.seeds = job->seeds.load();
        s.peers = job->peers.load();
        {
            std::lock_guard<std::mutex> stateLock(job->pauseMutex);
            std::lock_guard<std::mutex> lock(job->detailMutex);
            s.state = job->state.load();
            if (!Terminal(s.state) && job->paused) s.state = State::Paused;
            s.message = job->detail;
            s.displayName = job->displayName;
            if (!job->resolvedDestination.empty()) s.destination = job->resolvedDestination;
        }
        result.push_back(std::move(s));
    }
    return result;
}
void Manager::SetMode(Mode value) {
    mode_ = value;
    // Keep libtorrent's shared session in sync with the selected performance mode.
    // Changing peer limits is not a promise of higher throughput: excessive peers
    // can increase CPU load and congestion on weak Wi-Fi networks.
    #if FASTDOWN_ENABLE_TORRENT
    if (HasTorrentSession(torrentSession_)) {
        torrentSession_->apply_settings(TorrentModeSettings(value));
    }
    #endif
    scheduler_.SetLimit(static_cast<unsigned>(MaxActiveJobs(value)));
    SetHttpLimit(httpLimitChoice_.load());
}

void Manager::SetHttpLimit(unsigned choice) {
    choice = std::min(choice, 32u);
    httpLimitChoice_.store(choice);
    const auto mode = static_cast<unsigned>(mode_.load());
    httpSlots_.SetLimit(choice ? choice : a20::HttpWorkerBudget.at(mode));
}

std::wstring StateName(State state) {
    switch (state) {
    case State::Queued: return L"Queued";
    case State::Probing: return L"Connecting";
    case State::Downloading: return L"Downloading";
    case State::Paused: return L"Paused";
    case State::Complete: return L"Complete";
    case State::Failed: return L"Failed";
    case State::Cancelled: return L"Cancelled";
    case State::HandedOff: return L"External client";
    }
    return L"Unknown";
}
std::wstring ModeName(Mode mode) {
    switch (mode) {
    case Mode::Eco: return L"Eco";
    case Mode::Balanced: return L"Balanced";
    case Mode::Turbo: return L"Turbo";
    case Mode::Maximum: return L"Maximum";
    }
    return L"Balanced";
}
std::wstring HumanBytes(std::int64_t bytes) {
    const wchar_t* units[] = {L"B", L"KiB", L"MiB", L"GiB", L"TiB"};
    int index = 0;
    double number = static_cast<double>(std::max<std::int64_t>(0, bytes));
    while (number >= 1024.0 && index < 4) { number /= 1024.0; ++index; }
    wchar_t text[64]{};
    swprintf_s(text, L"%.1f %s", number, units[index]);
    return text;
}
std::wstring HumanRate(double bytesPerSecond) {
    if (!std::isfinite(bytesPerSecond)) bytesPerSecond = 0;
    return HumanBytes(static_cast<std::int64_t>(std::max(0.0, bytesPerSecond))) + L"/s";
}
}
