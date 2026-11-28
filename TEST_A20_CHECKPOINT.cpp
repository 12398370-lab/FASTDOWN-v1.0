#include "checkpoint.h"

#include <cassert>
#include <filesystem>
#include <iostream>

int main(int argc, char** argv) {
    assert(argc == 2); // Pass an empty, disposable test directory.
    const std::filesystem::path directory(argv[1]);
    const auto payloadPath = (directory / "a20-payload.part").wstring();
    const auto journalPath = (directory / "a20-journal.idx").wstring();
    const HANDLE payload = CreateFileW(payloadPath.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    assert(payload != INVALID_HANDLE_VALUE);
    constexpr std::int64_t MiB = 1024 * 1024;
    constexpr std::int64_t total = 2049 * 4 * MiB + 37;
    const std::wstring url = L"https://example.test/download.bin";
    const std::wstring tag = L"\"version-one\"";
    std::wstring error;
    fd::ResumeJournal journal;
    assert(journal.Open(journalPath, url, tag, total, 4 * MiB, false, error));
    assert(journal.Commit(0, payload, error));
    assert(journal.Commit(2049, payload, error));
    journal.Close();

    // Append a torn tail to exercise repair, then reopen in a different mode.
    auto tail = CreateFileW(journalPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    assert(tail != INVALID_HANDLE_VALUE);
    LARGE_INTEGER end{};
    assert(SetFilePointerEx(tail, end, nullptr, FILE_END));
    DWORD written = 0;
    const unsigned char torn[]{1, 2, 3};
    assert(WriteFile(tail, torn, sizeof(torn), &written, nullptr) && written == sizeof(torn));
    assert(CloseHandle(tail));

    assert(journal.Open(journalPath, url, tag, total, 16 * MiB, true, error));
    assert(journal.ChunkBytes() == 4 * MiB);
    assert(journal.IsComplete(0) && !journal.IsComplete(1) && journal.IsComplete(2049));
    assert(journal.CompletedBytes() == 4 * MiB + 37);
    assert(journal.Commit(1, payload, error));
    journal.Close();
    assert(journal.Open(journalPath, url, tag, total, 8 * MiB, true, error));
    assert(journal.CompletedBytes() == 8 * MiB + 37);
    journal.Close();
    assert(!journal.Open(journalPath, url, L"\"version-two\"", total, 16 * MiB, true, error));
    assert(CloseHandle(payload));
    assert(DeleteFileW(payloadPath.c_str()));
    assert(DeleteFileW(journalPath.c_str()));
    std::cout << "Checkpoint creation, cross-mode reopen, torn-tail repair and ETag rejection passed\n";
}
