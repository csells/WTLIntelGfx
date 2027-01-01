// nvrm-agdc-call.h against a stand-in for the kernel's thread calls on real threads: a call that asks for itself, others that
// ask from outside, and an end at any moment, also while a run is off the queue and has not started.
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>
typedef void *thread_call_param_t; typedef void (*thread_call_func_t)(thread_call_param_t, thread_call_param_t);
struct Call { thread_call_func_t f; std::mutex m; std::condition_variable c; bool waits = false, quit = false; std::atomic<bool> taken{false}; std::atomic<int> inside{0}; std::thread t; };
typedef Call *thread_call_t; typedef std::mutex IOLock;
enum { THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE, kMillisecondScale }; static std::atomic<int> early{0};
static void nap(int us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
static bool none = false;
static Call *thread_call_allocate_with_options(thread_call_func_t f, void *, int, int) {
    if (none) return nullptr;
    Call *c = new Call; c->f = f; c->t = std::thread([c] { for (;;) { { std::unique_lock<std::mutex> l(c->m); c->c.wait(l, [c] { return c->waits || c->quit; }); if (!c->waits) return; c->waits = false; c->taken = true; } nap(20); c->inside++; assert(c->inside == 1); c->f(nullptr, nullptr); c->inside--; c->taken = false; } }); return c; }
static bool thread_call_enter(Call *c) { std::lock_guard<std::mutex> l(c->m); bool was = c->waits; c->waits = true; c->c.notify_one(); return was; }
static bool thread_call_enter_delayed(Call *c, uint64_t) { return thread_call_enter(c); }
static bool thread_call_cancel(Call *c) { std::lock_guard<std::mutex> l(c->m); if (c->taken) early++; bool was = c->waits; c->waits = false; return was; }
static bool thread_call_free(Call *c) { { std::lock_guard<std::mutex> l(c->m); assert(!c->waits); c->quit = true; c->c.notify_one(); } c->t.join(); delete c; return true; }
static IOLock *IOLockAlloc() { return new std::mutex; } static void IOLockFree(IOLock *l) { delete l; } static void IOLockLock(IOLock *l) { l->lock(); } static void IOLockUnlock(IOLock *l) { l->unlock(); } static void IOSleep(int) { nap(50); }
static void clock_interval_to_deadline(uint32_t ms, int, uint64_t *w) { *w = ms; }
#define FBLOG(...) ((void)0)
#include "../nvrm-agdc-call.h"
static NvdaAgdcCall a, w; static std::atomic<bool> gone{false}; static std::atomic<int> runs{0}, late{0}; static int left;
static void work(void *, void *) { if (gone) late++; runs++; nap(10); w.done(); }
static void again(void *, void *) { if (gone) late++; w.ask(0); if (left-- > 0) a.ask(1); a.done(); }
int main() {
    assert(!a.ask(0)); none = true; assert(!a.begin(again) && !a.lock && !a.ask(0)); none = false;   // before it has begun, and when it cannot
    for (int i = 0; i < 2000; i++) {
        gone = false; left = i % 40; assert(w.begin(work) && a.begin(again)); assert(a.ask(1)); std::vector<std::thread> o; for (int k = 0; k < 2; k++) o.emplace_back([i] { for (int j = 0; j < i % 7; j++) w.ask(0); });
        nap(i % 300); a.end("a"); assert(a.busy == 0 && !a.ask(0)); w.end("w"); gone = true; assert(w.busy == 0 && !w.call && !a.call); for (auto &t : o) t.join(); assert(!w.ask(0) && w.busy == 0);
    }
    a.forget(); w.forget(); assert(!w.ask(0));
    assert(late == 0 && early > 0 && runs > 0); printf("PASS call: %d runs, %d ends with a run taken off the queue\n", (int)runs, (int)early); }
