// nvrm-agdc-call.h: a thread call that can be ended for good. Every run is counted before it is queued, by whoever queues it, so
// that nothing is ever queued or running that the count does not hold: end() refuses new ones, takes back what still waits and
// then waits for the count, which also covers a run the system has taken off its queue and not started. (Kexts have no
// thread_call_cancel_wait.) tests/call_test.cpp runs it against threads.
#pragma once
struct NvdaAgdcCall {
    thread_call_t call = nullptr; IOLock *lock = nullptr; bool ended = true; int busy = 0;
    bool begin(thread_call_func_t f)
    {
        if (!lock && !(lock = IOLockAlloc())) return false;
        // ONCE: one that is asked for during a run comes after it, never beside it
        if (!call && !(call = thread_call_allocate_with_options(f, nullptr, THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE))) { forget(); return false; }
        IOLockLock(lock); ended = false; IOLockUnlock(lock); return true;
    }
    bool ask(uint32_t ms)   // false: it has ended. One that waits already stays the only one.
    {
        if (!lock) return false;
        IOLockLock(lock); const bool yes = !ended;
        if (yes) {
            uint64_t when = 0; if (ms) clock_interval_to_deadline(ms, kMillisecondScale, &when);
            busy++; if (ms ? thread_call_enter_delayed(call, when) : thread_call_enter(call)) busy--;
        }
        IOLockUnlock(lock); return yes;
    }
    void done(void) { IOLockLock(lock); busy--; IOLockUnlock(lock); }   // the last thing a run does
    void end(const char *what)
    {
        if (!lock) return;
        IOLockLock(lock); ended = true; if (call && thread_call_cancel(call)) busy--; IOLockUnlock(lock);
        for (int i = 1;; i++) {
            IOLockLock(lock); const int n = busy; IOLockUnlock(lock); if (n == 0) break;
            IOSleep(10); if (i % 200 == 0) FBLOG("%s: still running after %d s, waiting for it", what, i / 100);
        }
        if (call) { thread_call_free(call); call = nullptr; }   // the lock stays: a late ask() finds that this has ended
    }
    void forget(void) { if (lock) { IOLockFree(lock); lock = nullptr; } }   // after end(), once nobody is left who could ask
};
