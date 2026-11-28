#include "transfer_queue.h"
#include <algorithm>
#include <system_error>
#include <utility>

namespace fd {
TransferQueue::~TransferQueue() {
    Stop();
    Join();
}

TransferQueue::Entries::iterator TransferQueue::Find(unsigned id) {
    return std::find_if(pending_.begin(), pending_.end(),
                        [id](const Entry& entry) { return entry.id == id; });
}

void TransferQueue::GrowLocked() {
    if (held_ || stopping_) return;
    const auto wanted = std::min<std::size_t>(limit_, active_ + pending_.size());
    while (threads_.size() < wanted) {
        try {
            threads_.emplace_back(&TransferQueue::Dispatch, this);
        } catch (const std::system_error&) {
            if (threads_.empty()) throw;
            break; // Existing workers can still drain the queue.
        }
    }
}

bool TransferQueue::Submit(unsigned id, Time earliest, Action action) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || !action) return false;
    // Create the first waiter even if the queue is held. This gives Submit
    // a way to report thread creation failure before accepting the first job.
    if (threads_.empty()) {
        try { threads_.reserve(8); threads_.emplace_back(&TransferQueue::Dispatch, this); }
        catch (const std::system_error&) { return false; }
    }
    pending_.push_back({id, earliest, std::move(action), false});
    GrowLocked();
    changed_.notify_one();
    return true;
}

void TransferQueue::Dispatch() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        if (stopping_) return;
        auto until = Time::max();
        auto ready = pending_.end();
        if (!held_ && active_ < limit_) {
            const auto now = std::chrono::system_clock::now();
            for (auto it = pending_.begin(); it != pending_.end(); ++it) {
                if (it->paused) continue;
                if (it->earliest <= now) { ready = it; break; }
                until = std::min(until, it->earliest);
            }
        }
        if (ready == pending_.end()) {
            if (until == Time::max()) changed_.wait(lock);
            else changed_.wait_until(lock, until);
            continue;
        }
        Action run = std::move(ready->run);
        pending_.erase(ready);
        ++active_;
        lock.unlock();
        try { run(); } catch (...) { /* The manager translates job errors to task states. */ }
        run = {};
        lock.lock();
        --active_;
        changed_.notify_all();
    }
}

bool TransferQueue::Pause(unsigned id, bool paused) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = Find(id);
    if (it == pending_.end()) return false;
    it->paused = paused;
    changed_.notify_all();
    return true;
}

bool TransferQueue::Move(unsigned id, bool first) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = Find(id);
    if (it == pending_.end()) return false;
    pending_.splice(first ? pending_.begin() : pending_.end(), pending_, it);
    changed_.notify_all();
    return true;
}

bool TransferQueue::Remove(unsigned id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = Find(id);
    if (it == pending_.end()) return false;
    pending_.erase(it);
    changed_.notify_all();
    return true;
}

std::vector<unsigned> TransferQueue::ClearPending() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<unsigned> ids;
    ids.reserve(pending_.size());
    for (const auto& entry : pending_) ids.push_back(entry.id);
    pending_.clear();
    changed_.notify_all();
    return ids;
}

void TransferQueue::Hold(bool held) {
    std::lock_guard<std::mutex> lock(mutex_);
    held_ = held;
    GrowLocked();
    changed_.notify_all();
}

bool TransferQueue::Held() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return held_;
}

void TransferQueue::SetLimit(unsigned limit) {
    std::lock_guard<std::mutex> lock(mutex_);
    limit_ = std::clamp(limit, 1u, 8u);
    GrowLocked();
    changed_.notify_all();
}

unsigned TransferQueue::Active() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_;
}

std::size_t TransferQueue::Threads() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return threads_.size();
}

void TransferQueue::Stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
    pending_.clear();
    changed_.notify_all();
}

void TransferQueue::Join() {
    // Stop has already excluded future submissions. Only the owning thread joins.
    for (auto& thread : threads_) if (thread.joinable()) thread.join();
}

HttpSlots::Lease::Lease(Lease&& other) noexcept
    : owner_(std::exchange(other.owner_, nullptr)) {}

HttpSlots::Lease& HttpSlots::Lease::operator=(Lease&& other) noexcept {
    if (this != &other) {
        Release();
        owner_ = std::exchange(other.owner_, nullptr);
    }
    return *this;
}

void HttpSlots::Lease::Release() {
    if (auto* slot = std::exchange(owner_, nullptr)) {
        std::lock_guard<std::mutex> lock(slot->mutex_);
        --slot->active_;
        slot->changed_.notify_one();
    }
}

HttpSlots::Lease HttpSlots::Acquire(const std::atomic<bool>& stopped,
                                   const std::atomic<bool>* failed) {
    std::unique_lock<std::mutex> lock(mutex_);
    const auto interrupted = [&] { return stopped.load() || (failed && failed->load()); };
    changed_.wait(lock, [&] { return interrupted() || active_ < limit_; });
    if (interrupted()) return {};
    ++active_;
    return Lease(this);
}

void HttpSlots::SetLimit(unsigned limit) {
    std::lock_guard<std::mutex> lock(mutex_);
    limit_ = std::clamp(limit, 1u, 32u);
    changed_.notify_all();
}

void HttpSlots::Wake() {
    std::lock_guard<std::mutex> lock(mutex_);
    changed_.notify_all();
}

unsigned HttpSlots::Limit() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return limit_;
}

unsigned HttpSlots::Active() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_;
}
}
