// The build has no threads. media_parity.cpp starts some to compare results: run each job at once instead.
#pragma once
#include <thread>
namespace std {
struct serial_thread {
    template <class F> explicit serial_thread(F f) { f(); }
    void join() {}
};
}
#define thread serial_thread
