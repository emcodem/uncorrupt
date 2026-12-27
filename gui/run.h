// One recovery on a thread of its own, with its results in a folder on disk.
#pragma once
#include "../core/web/messages.h"
#include "json.h"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

std::string utf8(const std::wstring &s);
std::wstring wide(const std::string &s);
std::wstring extended(const std::wstring &path);        // absolute and with the prefix that allows more than 260 characters
std::wstring shown(const std::wstring &path);           // without that prefix

// Makes a new folder "NAME recovered" for the input in parent and tries it out. Empty: nothing can be written there.
std::wstring make_folder(const std::wstring &parent, const std::wstring &input);

class Run {
public:
    struct Job {
        std::wstring input, reference, folder;          // extended paths; no reference: empty. The folder exists and belongs to this run
        uncorrupt::Hints hints;
        std::function<void(const Json &)> emit;         // called on the run's thread
        std::function<std::string(std::vector<uint8_t>)> keep;       // the address under which the page finds these bytes
        std::function<std::string(const std::wstring &)> serve;      // the same for a file
    };
    explicit Run(Job job);
    ~Run();                                             // stops it and waits
    void again(const uncorrupt::Hints &hints);
    void stop();                                        // soon, without waiting
    bool wait(unsigned ms);                             // whether it has ended
    bool working() const { return busy; }
private:
    struct Made { std::wstring path; uint64_t size, time; };
    void work();
    void deliver(uncorrupt::Report rep);
    std::wstring settle(const std::string &name);
    const Job job;
    std::vector<std::string> parts;                     // names of the files being written
    std::vector<Made> made;                             // what this run has finished so far
    std::mutex lock;
    std::condition_variable wake;
    std::optional<uncorrupt::Hints> next;
    std::atomic<bool> stopped = false, busy = true;
    std::thread thread;
};
