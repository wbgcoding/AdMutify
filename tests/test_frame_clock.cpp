// Tests for the beat of the soft changes (frame_clock.h).
#include <windows.h>

#include "frame_clock.h"
#include "test.h"

TEST_FILE_GROUP(Logic);

static constexpr UINT kFrame = WM_APP + 1;

// Counts the frames that reach the window within ms milliseconds. answer: each one is reported as drawn.
static int CountFrames(HWND hwnd, unsigned long long ms, bool answer) {
    int count = 0;
    const unsigned long long end = MotionClock() + ms;
    while (MotionClock() < end) {
        MSG msg;
        while (PeekMessageW(&msg, hwnd, kFrame, kFrame, PM_REMOVE)) {
            ++count;
            if (answer) FrameDone();
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT);
    }
    return count;
}

TEST(motion_clock_runs_in_single_milliseconds) {
    const unsigned long long start = MotionClock();
    unsigned long long last = start;
    int steps = 0;
    while (last - start < 60) {
        const unsigned long long now = MotionClock();
        CHECK(now >= last);
        if (now == last) continue;
        ++steps;
        last = now;
    }
    // The tick count of Windows would only manage 4 to 6 steps.
    CHECK(steps >= 20);
}

TEST_INTEGRATION(frames_come_only_while_wanted) {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(hwnd != nullptr);
    CHECK(!FramesRunning());
    CHECK(CountFrames(hwnd, 60, true) == 0);
    StartFrames(hwnd, kFrame);
    CHECK(FramesRunning());
    CHECK(CountFrames(hwnd, 400, true) >= 8);
    // Not reported as drawn, no further one piles up behind it.
    CHECK(CountFrames(hwnd, 200, false) <= 1);
    FrameDone();
    StopFrames();
    CHECK(!FramesRunning());
    CountFrames(hwnd, 60, true);
    CHECK(CountFrames(hwnd, 100, true) == 0);
    // Started again it runs again, also for another window after one that took its last frame with it.
    StartFrames(hwnd, kFrame);
    CountFrames(hwnd, 100, false);
    DestroyWindow(hwnd);
    StopFrames();
    hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    StartFrames(hwnd, kFrame);
    CHECK(CountFrames(hwnd, 400, true) >= 8);
    StopFrames();
    DestroyWindow(hwnd);
}
