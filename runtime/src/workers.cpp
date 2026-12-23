#include "workers.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

namespace ds {

namespace {

// A fixed set of threads that sleep until a batch comes. They stay until the program ends (detached:
// the batch they wait for never comes once main returns).
class Pool {
public:
    Pool() {
        const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
        // One core is left for the game's thread (and the high-resolution drawing thread takes part).
        unsigned workers = cores >= 3 ? cores - 2 : cores - 1;
        if (const char* env = std::getenv("RECOMP_RENDER_THREADS"); env && std::atoi(env) > 0)
            workers = static_cast<unsigned>(std::atoi(env)) - 1;  // drawing threads in all, for tests
        for (unsigned i = 0; i < std::min(workers, 63u); ++i) std::thread([this] { work(); }).detach();
        threads_ = static_cast<int>(std::min(workers, 63u)) + 1;
    }
    int threads() const { return threads_; }

    void run(int n, const std::function<void(int)>& fn) {
        if (n <= 0) return;
        std::lock_guard<std::mutex> caller(caller_);
        if (threads_ == 1 || n == 1) {
            for (int i = 0; i < n; ++i) fn(i);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            fn_ = &fn;
            count_ = n;
            next_.store(0);
            done_ = 0;
            ++batch_;
        }
        wake_.notify_all();
        take(fn, n);
        std::unique_lock<std::mutex> lock(mutex_);
        // Also until no worker is still inside take(): one that came late must not see the next batch.
        finished_.wait(lock, [&] { return done_ == count_ && active_ == 0; });
        fn_ = nullptr;
    }

private:
    // Takes tasks of the batch until none is left; counts the ones done.
    void take(const std::function<void(int)>& fn, int n) {
        int mine = 0;
        for (int i; (i = next_.fetch_add(1)) < n;) {
            fn(i);
            ++mine;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        done_ += mine;
        if (done_ == count_) finished_.notify_all();
    }

    void work() {
        uint64_t seen = 0;
        for (;;) {
            const std::function<void(int)>* fn;
            int n;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [&] { return batch_ != seen && fn_; });
                seen = batch_;
                fn = fn_;
                n = count_;
                ++active_;
            }
            take(*fn, n);
            std::lock_guard<std::mutex> lock(mutex_);
            if (--active_ == 0) finished_.notify_all();
        }
    }

    std::mutex caller_, mutex_;
    std::condition_variable wake_, finished_;
    const std::function<void(int)>* fn_ = nullptr;
    int count_ = 0, done_ = 0, active_ = 0;
    std::atomic<int> next_{0};
    uint64_t batch_ = 0;
    int threads_ = 1;
};

Pool& pool() {
    static Pool* p = new Pool;  // never destroyed: detached workers may still wait on it at exit
    return *p;
}

}  // namespace

int worker_threads() { return pool().threads(); }

void parallel_for(int n, const std::function<void(int)>& fn) { pool().run(n, fn); }

}  // namespace ds
