#pragma once

#include <windows.h>

#define WM_APP_SHOW (WM_APP + 1)
#define WM_APP_TRAY (WM_APP + 2)
#define WM_APP_AUDIO_STATE (WM_APP + 3)
#define WM_APP_SESSION_CREATED (WM_APP + 4)
#define WM_APP_MUSIC (WM_APP + 5)
#define WM_APP_MEDIA_SESSION (WM_APP + 6)
// A change from outside AdMutify on a session it holds: wParam bit 0 = mute, bit 1 = counts as user override,
// bits 2+ = volume in permille; lParam = first field of the caller's event context GUID (0 when none).
#define WM_APP_AUDIO_FOREIGN (WM_APP + 7)
