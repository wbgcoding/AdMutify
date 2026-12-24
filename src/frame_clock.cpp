#include "frame_clock.h"

#include <dwmapi.h>

#include <atomic>

namespace {

std::atomic<HWND> g_target{nullptr};
std::atomic<UINT> g_msg{0};
std::atomic<bool> g_pending{false};
HANDLE g_running = nullptr;

// Without a screen to wait for (locked, remote, switched off) the wait returns at once.
constexpr int kQuickWaits = 3;
constexpr DWORD kFallbackMs = 10;

DWORD WINAPI Beat(void*) {
    int quick = 0;
    for (;;) {
        WaitForSingleObject(g_running, INFINITE);
        const unsigned long long before = MotionClock();
        const bool waited = SUCCEEDED(DwmFlush()) && MotionClock() - before >= 1;
        quick = waited ? 0 : quick + 1;
        if (quick >= kQuickWaits) Sleep(kFallbackMs);
        const HWND target = g_target;
        if (target && !g_pending.exchange(true) && !PostMessageW(target, g_msg, 0, 0)) g_pending = false;
    }
}

}  // namespace

unsigned long long MotionClock() {
    static const long long frequency = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<unsigned long long>(now.QuadPart / frequency * 1000 + now.QuadPart % frequency * 1000 / frequency);
}

void StartFrames(HWND target, UINT msg) {
    if (!g_running) {
        g_running = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!g_running) return;
        // Sleeps between motions and ends with the process.
        HANDLE thread = CreateThread(nullptr, 64 * 1024, &Beat, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (!thread) {
            CloseHandle(g_running);
            g_running = nullptr;
            return;
        }
        SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
        CloseHandle(thread);
    }
    // A frame posted to a window that is gone never reports back.
    if (g_target != target) g_pending = false;
    g_msg = msg;
    g_target = target;
    SetEvent(g_running);
}

void StopFrames() {
    g_target = nullptr;
    if (g_running) ResetEvent(g_running);
}

bool FramesRunning() { return g_target != nullptr; }

void FrameDone() { g_pending = false; }
