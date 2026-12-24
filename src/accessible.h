#pragma once

#include <windows.h>

#include <string>

// Gives a control the name screen readers announce, where its window text does not say what it is. Setting the same
// name again does nothing; the name goes away with the window.
void SetAccessibleName(HWND control, const std::wstring& name);
