#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <list>
#include <mutex>
#include <thread>
#include <vector>

namespace fd {

// Queue order applies to ready tasks. Delayed and paused entries retain their positions.
class TransferQueue {
public:
    using Time = std::chrono::system_clock::time_point;
    using Action = std::function<void()>;
    TransferQueue() = default;
    ~TransferQueue();
    TransferQueue(const TransferQueue&) = delete;
    TransferQueue& operator=(const TransferQueue&) = delete;

    bool Submit(unsigned id, Time earliest, Action action);
    bool Pause(unsigned id, bool paused);
    bool Move(unsigned id, bool first);
    bool Remove(unsigned id);
    std::vector<unsigned> ClearPending();
    void Hold(bool held);
    bool Held() const;
    void SetLimit(unsigned limit);
    unsigned Active() const;
    std::size_t Threads() const;
    void Stop();
    void Join();

private:
    struct Entry {
        unsigned id;
        Time earliest;
        Action run;
        bool paused = false;
    };
    using Entries = std::list<Entry>;
    Entries::iterator Find(unsigned id);
    void GrowLocked();
    void Dispatch();

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    Entries pending_;
    std::vector<std::thread> threads_;
    unsigned limit_ = 3;
    unsigned active_ = 0;
    bool held_ = false;
    bool stopping_ = false;
};

// One application-wide gate covers probe, range and stream requests.
class HttpSlots {
public:
    class Lease {
    public:
        Lease() = default;
        ~Lease() { Release(); }
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept;
        Lease& operator=(Lease&& other) noexcept;
        explicit operator bool() const noexcept { return owner_ != nullptr; }
        void Release();
    private:
        friend class HttpSlots;
        explicit Lease(HttpSlots* owner) : owner_(owner) {}
        HttpSlots* owner_ = nullptr;
    };

    Lease Acquire(const std::atomic<bool>& stopped, const std::atomic<bool>* failed = nullptr);
    void SetLimit(unsigned limit);
    void Wake();
    unsigned Limit() const;
    unsigned Active() const;
private:
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    unsigned limit_ = 8;
    unsigned active_ = 0;
};

}
