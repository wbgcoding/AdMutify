#pragma once

// Beat of all soft changes: one message per picture the screen shows, at its own refresh rate, and only while
// something moves. A thread waits for the screen, so the window's thread stays free between two frames.

#include <windows.h>

// Milliseconds for motions. GetTickCount64 only steps every 10 to 16 ms, which would make even motions jerk.
unsigned long long MotionClock();

// Posts msg to target once per frame. Already running, it only takes over the target.
void StartFrames(HWND target, UINT msg);
void StopFrames();
bool FramesRunning();
// The posted frame has been drawn; the next one is only posted after this, so frames never pile up.
void FrameDone();
