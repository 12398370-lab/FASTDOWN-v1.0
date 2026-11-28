#include "engine.h"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>
int main(int argc,char** argv){
    if(argc!=4) return 2;
    fd::Manager manager;
    manager.SetMode(fd::Mode::Maximum);
    manager.SetHttpLimit(2);
    const auto key=manager.Add(std::filesystem::path(argv[1]).wstring(),std::filesystem::path(argv[2]).wstring());
    const bool expected=std::string_view(argv[3])=="complete";
    if(!key) return 3;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(25);
    while(std::chrono::steady_clock::now()<deadline){
        auto items=manager.List();
        if(!items.empty()){
            const auto& item=items.front();
            if(item.state==fd::State::Complete||item.state==fd::State::Failed){
                std::wcout<<item.message<<L"\n"<<item.httpRequests<<L" requests, "<<item.retries<<L" retries\n";
                return expected==(item.state==fd::State::Complete)?0:5;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 4;
}
