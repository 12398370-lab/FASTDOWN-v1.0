#include "body_reader.h"
#include "transfer_queue.h"
#include "workspace_geometry.h"
#include <cassert>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <thread>

using namespace std::chrono_literals;

int main() {
    fd::TransferQueue jobs;
    jobs.SetLimit(1);
    jobs.Hold(true);
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<int> order;
    const auto record = [&](int id) {
        std::lock_guard<std::mutex> lock(mutex);
        order.push_back(id);
        changed.notify_all();
    };
    assert(jobs.Submit(1, {}, [&] { record(1); }));
    assert(jobs.Submit(2, {}, [&] { record(2); }));
    assert(jobs.Submit(3, fd::TransferQueue::Time::clock::now()+200ms, [&] { record(3); }));
    assert(jobs.Submit(4, {}, [&] { record(4); }));
    assert(jobs.Remove(4));
    assert(jobs.Move(2,true));
    assert(jobs.Move(1,false));
    assert(jobs.Pause(1,true));
    assert(jobs.Active()==0);
    jobs.Hold(false);
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(changed.wait_for(lock,3s,[&] { return order.size()==2; }));
        assert((order==std::vector<int>{2,3}));
    }
    assert(jobs.Pause(1,false));
    {
        std::unique_lock<std::mutex> lock(mutex);
        assert(changed.wait_for(lock,3s,[&] { return order.size()==3; }));
        assert(order.back()==1 && jobs.Threads()==1);
    }
    jobs.Stop();
    jobs.Join();

    fd::HttpSlots slots;
    slots.SetLimit(1);
    std::atomic<bool> cancel{false};
    std::atomic<bool> exited{false};
    auto lease=slots.Acquire(cancel);
    assert(lease && slots.Active()==1);
    std::thread waiter([&] { assert(!slots.Acquire(cancel)); exited=true; });
    cancel=true;
    slots.Wake();
    waiter.join();
    assert(exited && slots.Active()==1);
    lease.Release();
    assert(slots.Active()==0);

    constexpr unsigned bytes=32*1024*1024, fragment=4096;
    unsigned read=0, writes=0, received=0;
    std::vector<unsigned char> buffer(512*1024);
    const auto source = [&](unsigned char* p,unsigned room,unsigned& n) {
        n=std::min({room,fragment,bytes-read});
        std::memset(p,0xa9,n);
        read+=n;
        return true;
    };
    const auto sink = [&](const unsigned char* p,unsigned n,std::int64_t off) {
        assert(off==12+received);
        assert(std::all_of(p,p+n,[](unsigned char c){return c==0xa9;}));
        received+=n;
        ++writes;
        return true;
    };
    const auto noStop=[] { return false; };
    using fd::BodyResult;
    assert(fd::CopyHttpBody(buffer,12,bytes,source,sink,noStop)==BodyResult::Complete);
    assert(received==bytes && writes<bytes/fragment);
    assert(fd::CopyHttpBody(buffer,0,1,source,sink,noStop)==BodyResult::ShortBody);
    assert(fd::CopyHttpBody(buffer,0,-1,
        [](auto*,unsigned room,unsigned& n){n=room+1;return true;},sink,noStop)==BodyResult::Oversize);
    assert(fd::CopyHttpBody(buffer,0,0,source,sink,[] {return true;})==BodyResult::Interrupted);
    std::cout<<"PASS queue ordering, scheduling, hold, cancel, HTTP slots and body validation\n"
             <<"32 MiB, 4 KiB reads: "<<bytes/fragment<<" immediate writes vs "<<writes<<" buffered writes\n";
}
