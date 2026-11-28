#include "checkpoint.h"
#include "a20_policy.h"
#include <array>
#include "transfer_policy.h"
#include <algorithm>
#include <limits>

namespace fd {
namespace {
bool ExactWrite(HANDLE file, const void* buffer, DWORD bytes) {
    const auto* data = static_cast<const unsigned char*>(buffer);
    DWORD done = 0;
    while (done < bytes) {
        DWORD written = 0;
        if (!WriteFile(file, data + done, bytes - done, &written, nullptr) || written == 0)
            return false;
        done += written;
    }
    return true;
}
bool ExactRead(HANDLE file, void* buffer, DWORD bytes) {
    auto* data = static_cast<unsigned char*>(buffer);
    DWORD done = 0;
    while (done < bytes) {
        DWORD received = 0;
        if (!ReadFile(file, data + done, bytes - done, &received, nullptr) || received == 0)
            return false;
        done += received;
    }
    return true;
}
bool SeekTo(HANDLE file, std::int64_t offset) {
    LARGE_INTEGER position{};
    position.QuadPart = offset;
    return SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != FALSE;
}
} // namespace

ResumeJournal::~ResumeJournal() { Close(); }
void ResumeJournal::Close() noexcept {
    if (file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }
}

bool ResumeJournal::StrongETag(const std::wstring& text) {
    return policy::StrongEntityTag(text);
}

std::uint64_t ResumeJournal::StableHash(const std::wstring& value) noexcept {
    // Deterministic FNV-1a over UTF-16 code units on Windows.
    std::uint64_t hash = 14695981039346656037ULL;
    for (wchar_t code : value) {
        const unsigned unit = static_cast<unsigned>(code);
        hash ^= unit & 0xffu;
        hash *= 1099511628211ULL;
        hash ^= (unit >> 8) & 0xffu;
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::wstring ResumeJournal::PartialPath(const std::wstring& destination,
                                        const std::wstring& url) {
    static constexpr wchar_t digits[] = L"0123456789abcdef";
    std::uint64_t value = StableHash(url);
    wchar_t hex[17]{};
    for (int i = 15; i >= 0; --i) { hex[i] = digits[value & 15u]; value >>= 4u; }
    return destination + L".fastdown." + hex + L".part";
}

bool ResumeJournal::Open(const std::wstring& path, const std::wstring& source,
                         const std::wstring& etag, std::int64_t total,
                         std::int64_t chunk, bool existing, std::wstring& error) {
    Close();
    complete_.clear();
    durableBytes_ = 0;
    stagedCount_ = 0;
    poisoned_ = false;
    if (!StrongETag(etag) || total <= 0 || chunk <= 0) {
        error = L"Persistent HTTP resume requires a strong ETag and known size";
        return false;
    }
    const std::uint64_t count = static_cast<std::uint64_t>(total / chunk) + (total % chunk != 0);
    if (count == 0 || count > 1000000) {
        error = L"Too many segments for checkpoint journal";
        return false;
    }
    path_ = path;
    header_ = {Magic, 1, StableHash(source), StableHash(etag), total, chunk, count};
    file_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ, nullptr, existing ? OPEN_EXISTING : CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) {
        error = L"Cannot open HTTP resume journal (Win32 " + std::to_wstring(GetLastError()) + L")";
        return false;
    }
    if (!existing) {
        complete_.assign(static_cast<std::size_t>(count), 0);
        if (!ExactWrite(file_, &header_, sizeof(header_)) || !FlushFileBuffers(file_)) {
            error = L"Cannot initialize HTTP checkpoint journal";
            Close();
            DeleteFileW(path.c_str());
            return false;
        }
        return true;
    }
    Header stored{};
    LARGE_INTEGER length{};
    const auto headerBytes = static_cast<std::int64_t>(sizeof(Header));
    const auto recordBytes = static_cast<std::int64_t>(sizeof(Record));
    if (!GetFileSizeEx(file_, &length) || length.QuadPart < headerBytes ||
        !SeekTo(file_, 0) || !ExactRead(file_, &stored, sizeof(stored)) ||
        stored.magic != header_.magic || stored.version != header_.version ||
        stored.urlHash != header_.urlHash || stored.etagHash != header_.etagHash ||
        stored.total != header_.total ||
        !a20::ValidCheckpointGeometry(stored.total, stored.chunk, stored.count)) {
        error = L"HTTP partial file has an incompatible checkpoint. Move or remove both sidecars.";
        Close();
        return false;
    }
    header_ = stored;
    complete_.assign(static_cast<std::size_t>(stored.count), 0);
    const std::int64_t bodyBytes = length.QuadPart - headerBytes;
    const std::int64_t records = bodyBytes / recordBytes;
    if (records > 1000000) {
        error = L"HTTP resume journal contains too many records";
        Close();
        return false;
    }
    std::array<Record, 2048> batch{};
    for (std::int64_t i = 0; i < records;) {
        const auto take = static_cast<std::size_t>(
            std::min<std::int64_t>(records - i, batch.size()));
        if (!ExactRead(file_, batch.data(), static_cast<DWORD>(take * sizeof(Record)))) {
            error = L"Cannot read HTTP resume records";
            Close();
            return false;
        }
        for (std::size_t j = 0; j < take; ++j) {
            const auto& record = batch[j];
            if (record.index >= stored.count ||
                record.check != (record.index ^ header_.urlHash ^ RecordSalt)) {
                error = L"HTTP resume journal is corrupt. Move or remove both sidecars.";
                Close();
                return false;
            }
            MarkDurable(record.index);
        }
        i += static_cast<std::int64_t>(take);
    }
    // Drop a torn trailing record from a previous crash before appending.
    const std::int64_t end = headerBytes + records * recordBytes;
    if (length.QuadPart != end && (!SeekTo(file_, end) || !SetEndOfFile(file_))) {
        error = L"Cannot repair partial checkpoint record";
        Close();
        return false;
    }
    return true;
}

bool ResumeJournal::IsComplete(std::uint64_t index) const noexcept {
    std::lock_guard<std::mutex> guard(lock_);
    return index < complete_.size() && complete_[static_cast<std::size_t>(index)] == 2;
}

void ResumeJournal::MarkDurable(std::uint64_t index) noexcept {
    auto& state = complete_[static_cast<std::size_t>(index)];
    if (state == 2) return;
    state = 2;
    durableBytes_ += std::min(header_.chunk, header_.total -
                              static_cast<std::int64_t>(index) * header_.chunk);
}

std::int64_t ResumeJournal::CompletedBytes() const noexcept {
    std::lock_guard<std::mutex> guard(lock_);
    return durableBytes_;
}

std::vector<std::uint32_t> ResumeJournal::MissingSegments() const {
    std::lock_guard<std::mutex> guard(lock_);
    std::vector<std::uint32_t> missing;
    if (durableBytes_ == header_.total) return missing;
    for (std::size_t i = 0; i < complete_.size(); ++i)
        if (complete_[i] == 0) missing.push_back(static_cast<std::uint32_t>(i));
    return missing;
}

bool ResumeJournal::FlushLocked(HANDLE payload, std::wstring& error) {
    if (poisoned_ || file_ == INVALID_HANDLE_VALUE) {
        error = L"Checkpoint writer is unavailable";
        return false;
    }
    if (!stagedCount_) return true;
    const auto bytes = static_cast<DWORD>(stagedCount_ * sizeof(Record));
    // A crash may leave part of an index batch. Every complete record describes
    // payload bytes flushed before the first record of that batch was appended.
    if (!FlushFileBuffers(payload) || !ExactWrite(file_, staged_.data(), bytes) ||
        !FlushFileBuffers(file_)) {
        poisoned_ = true;
        error = L"Could not flush checkpoint data. Restart to read the last durable records.";
        return false;
    }
    for (std::size_t i = 0; i < stagedCount_; ++i) MarkDurable(staged_[i].index);
    stagedCount_ = 0;
    return true;
}

bool ResumeJournal::FlushPending(HANDLE payload, std::wstring& error) {
    std::lock_guard<std::mutex> guard(lock_);
    return FlushLocked(payload, error);
}

bool ResumeJournal::Stage(std::uint64_t index, HANDLE payload, unsigned batch, std::wstring& error) {
    std::lock_guard<std::mutex> guard(lock_);
    if (poisoned_ || index >= complete_.size() || file_ == INVALID_HANDLE_VALUE) {
        error = L"Cannot stage HTTP checkpoint";
        return false;
    }
    auto& state = complete_[static_cast<std::size_t>(index)];
    if (state == 0) {
        staged_[stagedCount_++] = {index, index ^ header_.urlHash ^ RecordSalt};
        state = 1;
    }
    const auto limit = std::clamp<std::size_t>(batch, 1, staged_.size());
    return stagedCount_ < limit || FlushLocked(payload, error);
}

bool ResumeJournal::Commit(std::uint64_t index, HANDLE payload, std::wstring& error) {
    return Stage(index, payload, 1, error);
}
} // namespace fd
