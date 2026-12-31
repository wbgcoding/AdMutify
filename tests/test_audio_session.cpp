// Mute and restore against a real Core Audio session: the test process opens a silent render stream and points
// AdMutify at itself, so no other app's audio is ever touched.
#include <windows.h>

#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "app_messages.h"
#include "audio_control.h"
#include "settings.h"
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

    // A level above 0 fills the stream with that constant sample: the meter sees it, nobody hears it.
    explicit SilentStream(float level = 0.0f) {
        ComPtr<IMMDeviceEnumerator> en;
        ComPtr<IMMDevice> dev;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return;
        if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return;
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) return;
        WAVEFORMATEX* fmt = nullptr;
        if (FAILED(client->GetMixFormat(&fmt))) return;
        const HRESULT init = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 10000000, 0, fmt, nullptr);
        const UINT32 channels = fmt->nChannels;
        const bool isFloat = fmt->wBitsPerSample == 32;
        CoTaskMemFree(fmt);
        if (FAILED(init)) return;
        ComPtr<IAudioRenderClient> render;
        UINT32 frames = 0;
        BYTE* data = nullptr;
        if (FAILED(client->GetBufferSize(&frames)) || FAILED(client->GetService(IID_PPV_ARGS(&render)))) return;
        if (SUCCEEDED(render->GetBuffer(frames, &data))) {
            const bool constant = level > 0.0f && isFloat;
            if (constant) std::fill_n(reinterpret_cast<float*>(data), static_cast<size_t>(frames) * channels, level);
            render->ReleaseBuffer(frames, constant ? 0 : AUDCLNT_BUFFERFLAGS_SILENT);
        }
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
    bool VolumeIs(float expected) {
        float v = -1.0f;
        return SUCCEEDED(vol->GetMasterVolume(&v)) && std::fabs(v - expected) < 0.005f;
    }
};

// Counts the moments in which the session is unmuted at more than half volume.
class LoudWatcher final : public IAudioSessionEvents {
public:
    std::atomic<int> loud{0};
    std::atomic<int> events{0};

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = riid == __uuidof(IUnknown) || riid == __uuidof(IAudioSessionEvents) ? static_cast<IAudioSessionEvents*>(this) : nullptr;
        if (*ppv) AddRef();
        return *ppv ? S_OK : E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP OnDisplayNameChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    STDMETHODIMP OnIconPathChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    STDMETHODIMP OnSimpleVolumeChanged(float volume, BOOL mute, LPCGUID) override {
        if (!mute && volume > 0.5f) ++loud;
        ++events;
        return S_OK;
    }
    STDMETHODIMP OnChannelVolumeChanged(DWORD, float[], DWORD, LPCGUID) override { return S_OK; }
    STDMETHODIMP OnGroupingParamChanged(LPCGUID, LPCGUID) override { return S_OK; }
    STDMETHODIMP OnStateChanged(AudioSessionState) override { return S_OK; }
    STDMETHODIMP OnSessionDisconnected(AudioSessionDisconnectReason) override { return S_OK; }

private:
    std::atomic<ULONG> ref_{1};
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

bool StateFileExists() { return GetFileAttributesW(StatePath().c_str()) != INVALID_FILE_ATTRIBUTES; }

// Runs the body with a real session of this process standing in for Spotify, starting unmuted at the given volume.
template <typename Body>
void WithLiveSession(float volume, Body body) {
    // Hosted CI runners have no audio output device, so there is no session to change.
    if (GetEnvironmentVariableW(L"CI", nullptr, 0) != 0) {
        std::printf("note: CI run, real session check skipped\n");
        return;
    }
    SetTargetProcessName(OwnExeName());
    {
        AudioControl ac;
        CHECK(ac.Init(nullptr));
        SilentStream s;
        CHECK(s.ok);
        if (s.ok) {
            s.vol->SetMute(FALSE, nullptr);
            s.vol->SetMasterVolume(volume, nullptr);
            body(ac, s);
            s.vol->SetMute(FALSE, nullptr);
            s.vol->SetMasterVolume(1.0f, nullptr);
        }
        ac.Shutdown();
        DeleteFileW(StatePath().c_str());
    }
    SetTargetProcessName(L"Spotify.exe");
}

bool g_switchCrashClean = true;
ISimpleAudioVolume* g_switchVolume = nullptr;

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

TEST(audio_switch_mode_never_lets_the_full_volume_through) {
    if (GetEnvironmentVariableW(L"CI", nullptr, 0) != 0) {
        std::printf("note: CI run, real session switch check skipped\n");
        return;
    }
    SetTargetProcessName(OwnExeName());
    {
        AudioControl ac;
        CHECK(ac.Init(nullptr));
        SilentStream s;
        CHECK(s.ok);
        if (s.ok) {
            s.vol->SetMute(FALSE, nullptr);
            s.vol->SetMasterVolume(0.8f, nullptr);
            CHECK(ac.Apply(Mode::Lower, 20) >= 1);
            Sleep(200);
            LoudWatcher* watch = new LoudWatcher;
            s.ctrl->RegisterAudioSessionNotification(watch);

            CHECK(ac.SwitchMode(Mode::Mute, 20) >= 1);
            CHECK(s.Muted());
            CHECK(WaitFor(watch->events, 2));
            float v = 0.0f;
            s.vol->GetMasterVolume(&v);
            CHECK(v > 0.79f && v < 0.81f);

            const int before = watch->events;
            CHECK(ac.SwitchMode(Mode::Lower, 20) >= 1);
            CHECK(!s.Muted());
            CHECK(WaitFor(watch->events, before + 2));
            Sleep(100);
            s.vol->GetMasterVolume(&v);
            CHECK(v > 0.15f && v < 0.17f);
            CHECK(watch->loud == 0);

            s.ctrl->UnregisterAudioSessionNotification(watch);
            watch->Release();
            // The user's own values come back, not the ones of the mode before.
            CHECK(ac.Restore() >= 1);
            CHECK(!s.Muted());
            s.vol->GetMasterVolume(&v);
            CHECK(v > 0.79f && v < 0.81f);
            CHECK(GetFileAttributesW(StatePath().c_str()) == INVALID_FILE_ATTRIBUTES);
            s.vol->SetMasterVolume(1.0f, nullptr);
        }
        ac.Shutdown();
    }
    SetTargetProcessName(L"Spotify.exe");
}

TEST(audio_forget_user_changes_lets_the_next_reaction_apply) {
    if (GetEnvironmentVariableW(L"CI", nullptr, 0) != 0) {
        std::printf("note: CI run, real session override check skipped\n");
        return;
    }
    SetTargetProcessName(OwnExeName());
    {
        AudioControl ac;
        CHECK(ac.Init(nullptr));
        SilentStream s;
        CHECK(s.ok);
        if (s.ok) {
            s.vol->SetMute(FALSE, nullptr);
            s.vol->SetMasterVolume(1.0f, nullptr);
            CHECK(ac.Apply(Mode::Mute, 20) >= 1);
            CHECK(ac.ForgetUserChanges() == 0);
            CHECK(s.Muted());
            // Undone by hand: left alone until the change is taken as the new normal.
            s.vol->SetMute(FALSE, nullptr);
            ac.Apply(Mode::Mute, 20);
            CHECK(!s.Muted());
            CHECK(ac.ForgetUserChanges() == 1);
            CHECK(ac.Apply(Mode::Mute, 20) == 1);
            CHECK(s.Muted());

            // The same after a change of mode, which keeps the hand-made change marked.
            s.vol->SetMute(FALSE, nullptr);
            s.vol->SetMasterVolume(0.6f, nullptr);
            ac.SwitchMode(Mode::Lower, 20);
            float v = 0.0f;
            s.vol->GetMasterVolume(&v);
            CHECK(v > 0.59f && v < 0.61f);
            CHECK(ac.ForgetUserChanges() == 1);
            CHECK(ac.Apply(Mode::Lower, 50) >= 1);
            s.vol->GetMasterVolume(&v);
            CHECK(v > 0.29f && v < 0.31f);
            ac.Restore();
            s.vol->GetMasterVolume(&v);
            CHECK(v > 0.59f && v < 0.61f);
            s.vol->SetMasterVolume(1.0f, nullptr);
        }
        ac.Shutdown();
    }
    SetTargetProcessName(L"Spotify.exe");
}

TEST(audio_unread_state_file_is_never_overwritten) {
    if (GetEnvironmentVariableW(L"CI", nullptr, 0) != 0) {
        std::printf("note: CI run, unread state file check skipped\n");
        return;
    }
    SetTargetProcessName(OwnExeName());
    {
        AudioControl ac;
        CHECK(ac.Init(nullptr));
        SilentStream s;
        CHECK(s.ok);
        if (s.ok) {
            s.vol->SetMute(FALSE, nullptr);
            const std::wstring path = StatePath();
            EnsureDirectory(DataDir());
            SavedSession rec;
            rec.deviceId = L"no-such-device";
            rec.instanceId = L"i";
            rec.sessionId = L"s";
            FILETIME ft;
            GetSystemTimeAsFileTime(&ft);
            rec.savedAt = UnixFromFileTimeTicks((static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
            CHECK(WriteFileAtomic(path, FormatStateFile({rec})));
            // Readers are locked out, a replace would still go through: that is how the old record got lost.
            HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            CHECK(lock != INVALID_HANDLE_VALUE);
            CHECK(ac.RestoreFromStateFile() == 0);
            CHECK(ac.Apply(Mode::Mute, 20) >= 1);
            CHECK(s.Muted());
            CloseHandle(lock);
            std::string text;
            std::vector<SavedSession> saved;
            CHECK(ReadFileUtf8(path, text));
            CHECK(ParseStateFile(text, saved));
            CHECK(saved.size() == 1 && saved[0].deviceId == rec.deviceId);

            // The next write takes the old record over instead of dropping it.
            CHECK(ac.SwitchMode(Mode::Lower, 20) >= 1);
            CHECK(ac.PendingCount() == 1);
            saved.clear();
            CHECK(ReadFileUtf8(path, text));
            CHECK(ParseStateFile(text, saved));
            CHECK(saved.size() >= 2);
            CHECK(ac.Restore() >= 1);
            CHECK(!s.Muted());
            CHECK(ac.PendingCount() == 1);
            saved.clear();
            CHECK(ReadFileUtf8(path, text));
            CHECK(ParseStateFile(text, saved));
            CHECK(saved.size() == 1 && saved[0].deviceId == rec.deviceId);
            DeleteFileW(path.c_str());
        }
        ac.Shutdown();
    }
    SetTargetProcessName(L"Spotify.exe");
}

TEST(audio_crash_restore_brings_mute_and_volume_back) {
    WithLiveSession(0.8f, [](AudioControl& ac, SilentStream& s) {
        CHECK(ac.Apply(Mode::Mute, 20) >= 1);
        CHECK(s.Muted());
        CHECK(StateFileExists());
        CHECK(RestoreAudioUnsafe());
        CHECK(!s.Muted());
        CHECK(!StateFileExists());
        ac.Restore();

        CHECK(ac.Apply(Mode::Lower, 20) >= 1);
        CHECK(s.VolumeIs(0.16f));
        CHECK(RestoreAudioUnsafe());
        CHECK(s.VolumeIs(0.8f));
        CHECK(!StateFileExists());
        ac.Restore();
    });
    // Nothing active, nothing left behind.
    CHECK(RestoreAudioUnsafe());
}

TEST(audio_crash_restore_keeps_a_user_change) {
    WithLiveSession(0.8f, [](AudioControl& ac, SilentStream& s) {
        CHECK(ac.Apply(Mode::Lower, 20) >= 1);
        s.vol->SetMasterVolume(0.5f, nullptr);
        RestoreAudioUnsafe();
        CHECK(s.VolumeIs(0.5f));
        ac.Restore();
        CHECK(s.VolumeIs(0.5f));
    });
}

// Between the two halves of a mode switch only the state file knows every change, so a crash there must leave it.
TEST(audio_crash_during_mode_switch_keeps_the_state_file) {
    WithLiveSession(0.8f, [](AudioControl& ac, SilentStream& s) {
        CHECK(ac.Apply(Mode::Lower, 20) >= 1);
        g_switchCrashClean = true;
        SetSwitchHookForTests([] {
            g_switchCrashClean = RestoreAudioUnsafe();
            CHECK(StateFileExists());
        });
        ac.SwitchMode(Mode::Mute, 20);
        SetSwitchHookForTests(nullptr);
        CHECK(!g_switchCrashClean);
        ac.Restore();
        CHECK(!s.Muted());
        CHECK(s.VolumeIs(0.8f));

        // Outside a switch the crash path cleans up again.
        CHECK(ac.Apply(Mode::Mute, 20) >= 1);
        CHECK(RestoreAudioUnsafe());
        ac.Restore();
    });
}

// The volume was already lowered for the new mode when the user unmuted: their unmute stays, the lowered volume must not.
TEST(audio_user_change_during_mode_switch_gets_the_volume_back) {
    WithLiveSession(0.8f, [](AudioControl& ac, SilentStream& s) {
        CHECK(ac.Apply(Mode::Mute, 20) >= 1);
        g_switchVolume = s.vol.Get();
        SetSwitchHookForTests([] { g_switchVolume->SetMute(FALSE, nullptr); });
        ac.SwitchMode(Mode::Lower, 20);
        SetSwitchHookForTests(nullptr);
        g_switchVolume = nullptr;
        CHECK(!s.Muted());
        CHECK(s.VolumeIs(0.8f));
        CHECK(ac.PendingCount() == 0);
        ac.Restore();
        CHECK(s.VolumeIs(0.8f));
    });
}

TEST(audio_next_start_restores_what_a_killed_run_left) {
    for (Mode mode : {Mode::Mute, Mode::Lower}) {
        WithLiveSession(0.8f, [mode](AudioControl& ac, SilentStream& s) {
            {
                AudioControl killed;
                CHECK(killed.Init(nullptr));
                CHECK(killed.Apply(mode, 20) >= 1);
                // Goes without a restore, like a process that was ended from outside.
                killed.Shutdown();
            }
            CHECK(StateFileExists());
            CHECK(mode == Mode::Mute ? s.Muted() : s.VolumeIs(0.16f));
            bool ignored = true;
            CHECK(ac.RestoreFromStateFile(&ignored) >= 1);
            CHECK(!ignored);
            CHECK(!s.Muted());
            CHECK(s.VolumeIs(0.8f));
            CHECK(ac.PendingCount() == 0);
            CHECK(!StateFileExists());
        });
    }
}

TEST(audio_change_level_moves_only_what_is_lowered) {
    WithLiveSession(0.8f, [](AudioControl& ac, SilentStream& s) {
        CHECK(ac.ChangeLevel(50) == 0);
        CHECK(s.VolumeIs(0.8f));
        const int held = ac.Apply(Mode::Lower, 20);
        CHECK(held >= 1);
        CHECK(ac.ChangeLevel(50) == held);
        CHECK(s.VolumeIs(0.4f));
        CHECK(ac.Restore() == held);
        CHECK(s.VolumeIs(0.8f));

        // A volume the user set by hand stays through a level change and the restore.
        CHECK(ac.Apply(Mode::Lower, 20) == held);
        s.vol->SetMasterVolume(0.6f, nullptr);
        CHECK(ac.ChangeLevel(50) == held - 1);
        CHECK(s.VolumeIs(0.6f));
        ac.Restore();
        CHECK(s.VolumeIs(0.6f));
    });
}

// Windows can report a volume the user set just before the ad only after AdMutify has lowered it. That late report is no
// new choice: the level change and the restore after a crash still work.
TEST(audio_late_report_of_an_older_change_is_ignored) {
    WithLiveSession(0.8f, [](AudioControl& ac, SilentStream& s) {
        int levelMissed = 0;
        int restoreMissed = 0;
        for (int i = 0; i < 60; ++i) {
            for (float v : {0.5f, 0.6f, 0.7f, 0.8f}) s.vol->SetMasterVolume(v, nullptr);
            CHECK(ac.Apply(Mode::Lower, 20) >= 1);
            Sleep(5);
            ac.ChangeLevel(50);
            if (!s.VolumeIs(0.4f)) ++levelMissed;
            RestoreAudioUnsafe();
            if (!s.VolumeIs(0.8f)) ++restoreMissed;
            ac.Restore();
        }
        CHECK(levelMissed == 0);
        CHECK(restoreMissed == 0);
    });
}

TEST(audio_audible_needs_more_than_an_open_stream) {
    WithLiveSession(1.0f, [](AudioControl& ac, SilentStream&) {
        CHECK(ac.IsSpotifyAudioActive());
        CHECK(!ac.IsSpotifyAudible());
        SilentStream faint(0.003f);
        CHECK(faint.ok);
        bool audible = false;
        for (int i = 0; i < 80 && !audible; ++i) {
            audible = ac.IsSpotifyAudible();
            if (!audible) Sleep(10);
        }
        CHECK(audible);
    });
}
