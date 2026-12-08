// C++ threading on CykOS: built with the i686-cykos cross toolchain
// (posix thread model). Prints "cxxthreads: N failed".
#include <atomic>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <future>
#include <latch>
#include <mutex>
#include <numeric>
#include <queue>
#include <semaphore>
#include <shared_mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

static int failed;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL line %d: %s\n", __LINE__, #cond); failed++; } } while (0)

static std::atomic<int> tls_destroyed{0};
struct Tracker {
    int value = 1;
    ~Tracker() { tls_destroyed++; }
};
thread_local Tracker tracker;
thread_local std::string tls_name = "init";

int main() {
    // std::thread + mutex
    {
        long counter = 0;
        std::mutex m;
        std::vector<std::thread> ts;
        for (int i = 0; i < 6; i++)
            ts.emplace_back([&] { for (int k = 0; k < 10000; k++) { std::lock_guard g(m); counter++; } });
        for (auto& t : ts) t.join();
        CHECK(counter == 60000);
    }
    // atomics
    {
        std::atomic<long> a{0};
        std::vector<std::thread> ts;
        for (int i = 0; i < 4; i++) ts.emplace_back([&] { for (int k = 0; k < 20000; k++) a.fetch_add(1); });
        for (auto& t : ts) t.join();
        CHECK(a == 80000);
    }
    // condition_variable queue
    {
        std::mutex m;
        std::condition_variable cv;
        std::queue<int> q;
        bool done = false;
        long sum = 0;
        std::thread consumer([&] {
            std::unique_lock lk(m);
            for (;;) {
                cv.wait(lk, [&] { return !q.empty() || done; });
                while (!q.empty()) { sum += q.front(); q.pop(); }
                if (done) break;
            }
        });
        for (int i = 1; i <= 1000; i++) { { std::lock_guard g(m); q.push(i); } cv.notify_one(); }
        { std::lock_guard g(m); done = true; }
        cv.notify_one();
        consumer.join();
        CHECK(sum == 500500);
    }
    // async / future / promise, exceptions across threads
    {
        auto f = std::async(std::launch::async, [] { return 6 * 7; });
        CHECK(f.get() == 42);
        auto g = std::async(std::launch::async, []() -> int { throw std::runtime_error("boom"); });
        bool caught = false;
        try { g.get(); } catch (const std::runtime_error& e) { caught = std::string(e.what()) == "boom"; }
        CHECK(caught);
        std::promise<std::string> p;
        auto pf = p.get_future();
        std::thread([&] { p.set_value("hello"); }).join();
        CHECK(pf.get() == "hello");
    }
    // thread_local: fresh per thread, destructors run at thread exit
    {
        tracker.value = 5;
        tls_name = "main";
        std::thread t([] { CHECK(tracker.value == 1 && tls_name == "init"); tls_name = "worker"; });
        t.join();
        CHECK(tls_destroyed == 1 && tracker.value == 5 && tls_name == "main");
    }
    // jthread + stop_token, condition_variable_any with stop
    {
        std::atomic<int> ticks{0};
        {
            std::jthread j([&](std::stop_token st) {
                while (!st.stop_requested()) { ticks++; std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }   // requests stop and joins
        CHECK(ticks > 0);
    }
    // shared_mutex, counting_semaphore, latch, barrier (atomic wait/notify)
    {
        std::shared_mutex sm;
        int value = 0;
        std::vector<std::thread> ts;
        for (int i = 0; i < 4; i++)
            ts.emplace_back([&, i] {
                for (int k = 0; k < 500; k++) {
                    if (i == 0) { std::unique_lock w(sm); value++; }
                    else { std::shared_lock r(sm); (void)value; }
                }
            });
        for (auto& t : ts) t.join();
        CHECK(value == 500);

        std::counting_semaphore<4> sem(0);
        std::latch latch(3);
        std::atomic<int> phases{0};
        std::barrier bar(3, [&]() noexcept { phases++; });
        std::vector<std::thread> ws;
        for (int i = 0; i < 3; i++)
            ws.emplace_back([&] {
                latch.count_down();
                bar.arrive_and_wait();
                bar.arrive_and_wait();
                sem.release();
            });
        latch.wait();
        for (int i = 0; i < 3; i++) sem.acquire();
        for (auto& t : ws) t.join();
        CHECK(phases == 2);
    }
    // sleep_for and hardware_concurrency
    {
        auto t0 = std::chrono::steady_clock::now();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(ms >= 45 && ms < 1000);
        CHECK(std::thread::hardware_concurrency() >= 1);
        CHECK(std::this_thread::get_id() != std::thread::id());
    }
    std::printf("cxxthreads: %d failed\n", failed);
    return failed != 0;
}
