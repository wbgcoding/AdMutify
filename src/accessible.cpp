#include "accessible.h"

#include <commctrl.h>
#include <initguid.h>
#include <oleacc.h>
#include <wrl/client.h>

namespace {

constexpr UINT_PTR kNameSubclass = 77;

Microsoft::WRL::ComPtr<IAccPropServices> Services() {
    Microsoft::WRL::ComPtr<IAccPropServices> services;
    CoCreateInstance(__uuidof(CAccPropServices), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&services));
    return services;
}

// Holds the name that is set and takes it back when the control is destroyed.
LRESULT CALLBACK NameProc(HWND h, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data) {
    if (msg == WM_NCDESTROY) {
        if (auto services = Services()) services->ClearHwndProps(h, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, &PROPID_ACC_NAME, 1);
        RemoveWindowSubclass(h, &NameProc, id);
        delete reinterpret_cast<std::wstring*>(data);
    }
    return DefSubclassProc(h, msg, wParam, lParam);
}

}  // namespace

void SetAccessibleName(HWND control, const std::wstring& name) {
    if (!control) return;
    DWORD_PTR data = 0;
    GetWindowSubclass(control, &NameProc, kNameSubclass, &data);
    auto* current = reinterpret_cast<std::wstring*>(data);
    if (current && *current == name) return;
    auto services = Services();
    if (!services || FAILED(services->SetHwndPropStr(control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, PROPID_ACC_NAME, name.c_str())))
        return;
    if (current) {
        *current = name;
    } else {
        auto* held = new std::wstring(name);
        if (!SetWindowSubclass(control, &NameProc, kNameSubclass, reinterpret_cast<DWORD_PTR>(held))) delete held;
    }
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, control, OBJID_CLIENT, CHILDID_SELF);
}
