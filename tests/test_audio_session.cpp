// Mute and restore against a real Core Audio session: the test process opens a silent render stream and points
// AdMutify at itself, so no other app's audio is ever touched.
#include <windows.h>

#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>

#include "app_messages.h"
#include "audio_control.h"
#include "spotify_watch.h"
#include "test.h"

TEST_FILE_GROUP(Integration);

using Microsoft::WRL::ComPtr;

namespace {

// Counts mute and volume changes that did not come from AdMutify, so a test can wait until they were delivered.
class ForeignCounter final : public IAudioSessionEvents {
public:
    std::atomic<int> count{0};

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioSessionEvents)) {
            *ppv = static_cast<IAudioSessionEvents*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP OnDisplayNameChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    STDMETHODIMP OnIconPathChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    STDMETHODIMP OnSimpleVolumeChanged(float, BOOL, LPCGUID context) override {
        if (!context || !IsEqualGUID(*context, kAdMutifyEventContext)) ++count;
        return S_OK;
    }
    STDMETHODIMP OnChannelVolumeChanged(DWORD, float[], DWORD, LPCGUID) override { return S_OK; }
    STDMETHODIMP OnGroupingParamChanged(LPCGUID, LPCGUID) override { return S_OK; }
    STDMETHODIMP OnStateChanged(AudioSessionState) override { return S_OK; }
    STDMETHODIMP OnSessionDisconnected(AudioSessionDisconnectReason) override { return S_OK; }

private:
    std::atomic<ULONG> ref_{1};
};

// A started, silent shared-mode stream on the default output: it gives this process its own audio session.
struct SilentStream {
    ComPtr<IAudioClient> client;
    ComPtr<ISimpleAudioVolume> vol;
    ComPtr<IAudioSessionControl> ctrl;
    bool ok = false;

    SilentStream() {
        ComPtr<IMMDeviceEnumerator> en;
        ComPtr<IMMDevice> dev;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return;
        if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return;
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) return;
        WAVEFORMATEX* fmt = nullptr;
        if (FAILED(client->GetMixFormat(&fmt))) return;
        const HRESULT init = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 10000000, 0, fmt, nullptr);
        CoTaskMemFree(fmt);
        if (FAILED(init)) return;
        ComPtr<IAudioRenderClient> render;
        UINT32 frames = 0;
        BYTE* data = nullptr;
        if (FAILED(client->GetBufferSize(&frames)) || FAILED(client->GetService(IID_PPV_ARGS(&render)))) return;
        if (SUCCEEDED(render->GetBuffer(frames, &data))) render->ReleaseBuffer(frames, AUDCLNT_BUFFERFLAGS_SILENT);
        if (FAILED(client->GetService(IID_PPV_ARGS(&vol))) || FAILED(client->GetService(IID_PPV_ARGS(&ctrl)))) return;
        ok = SUCCEEDED(client->Start());
    }
    ~SilentStream() {
        if (vol) vol->SetMute(FALSE, nullptr);
        if (client) client->Stop();
    }
    bool Muted() {
        BOOL m = FALSE;
        return SUCCEEDED(vol->GetMute(&m)) && m == TRUE;
    }
};

bool WaitFor(const std::atomic<int>& value, int atLeast) {
    for (int i = 0; i < 200; ++i) {
        if (value >= atLeast) return true;
        Sleep(10);
    }
    return false;
}

wchar_t* OwnExeName() {
    static wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t* slash = wcsrchr(path, L'\\');
    return slash ? slash + 1 : path;
}

}  // namespace

TEST(audio_restore_after_foreign_unmute_and_remute) {
    // Hosted CI runners have no audio output device, so there is no session to mute.
    if (GetEnvironmentVariableW(L"CI", nullptr, 0) != 0) {
        std::printf("note: CI run, real session mute check skipped\n");
        return;
    }
    SetTargetProcessName(OwnExeName());
    {
        AudioControl ac;
        // A message-only window stands in for the app window, so the foreign change reports can be read back.
        HWND sink = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
        CHECK(sink != nullptr);
        CHECK(ac.Init(sink));
        SilentStream s;
        CHECK(s.ok);
        if (s.ok) {
            s.vol->SetMute(FALSE, nullptr);
            ForeignCounter* counter = new ForeignCounter;
            s.ctrl->RegisterAudioSessionNotification(counter);

            // Something outside AdMutify unmutes and mutes again while the ad plays: the session ends up in
            // AdMutify's state, so the ad end must still unmute it.
            // Earlier tests in this process may have left more sessions of it (the ad music player): all are held.
            const int held = ac.Apply(Mode::Mute, 20);
            CHECK(held >= 1);
            CHECK(s.Muted());
            const int before = counter->count;
            s.vol->SetMute(FALSE, nullptr);
            s.vol->SetMute(TRUE, nullptr);
            CHECK(WaitFor(counter->count, before + 2));
            // Each flip of the override verdict is reported once: first the unmute, then the mute back.
            int reports = 0;
            int lastOverride = -1;
            int firstOverride = -1;
            for (int i = 0; i < 200 && reports < 2; ++i) {
                MSG m;
                while (PeekMessageW(&m, sink, WM_APP_AUDIO_FOREIGN, WM_APP_AUDIO_FOREIGN, PM_REMOVE)) {
                    lastOverride = static_cast<int>((m.wParam >> 1) & 1);
                    if (reports++ == 0) firstOverride = lastOverride;
                }
                if (reports < 2) Sleep(10);
            }
            CHECK(reports == 2);
            CHECK(firstOverride == 1);
            CHECK(lastOverride == 0);
            int changed = -1;
            CHECK(ac.Restore(&changed) == held);
            CHECK(changed == 0);
            CHECK(!s.Muted());

            // A foreign unmute that stays is the user's choice: the restore leaves it alone and reports it.
            const int held2 = ac.Apply(Mode::Mute, 20);
            CHECK(held2 >= 1);
            CHECK(s.Muted());
            const int before2 = counter->count;
            s.vol->SetMute(FALSE, nullptr);
            CHECK(WaitFor(counter->count, before2 + 1));
            changed = -1;
            CHECK(ac.Restore(&changed) == held2 - 1);
            CHECK(changed == 1);
            CHECK(!s.Muted());

            s.ctrl->UnregisterAudioSessionNotification(counter);
            counter->Release();
        }
        if (sink) DestroyWindow(sink);
        // The stream goes before AdMutify's teardown releases COM on this thread.
    }
    SetTargetProcessName(L"Spotify.exe");
}
