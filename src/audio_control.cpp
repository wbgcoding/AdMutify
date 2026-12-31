#include "audio_control.h"

#include <audiopolicy.h>
#include <cmath>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdio>
#include <memory>
#include <mutex>

#include "app_messages.h"
#include "crash.h"
#include "media_detector.h"
#include "spotify_watch.h"
#include "util.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr int kMaxCrashSlots = 16;
// Content detection: a session is audible above this peak and master volume.
constexpr float kContentPeak = 0.02f;
constexpr float kContentVolume = 0.01f;
// Capture endpoints that cannot be opened (microphone privacy off) are not retried every poll.
constexpr ULONGLONG kCaptureRetryMs = 10000;

std::string EscapeField(std::wstring_view w) {
    std::string utf8 = WideToUtf8(w);
    std::string out;
    for (unsigned char c : utf8) {
        if (c == '%' || c == '|' || c == '\r' || c == '\n') {
            char buf[4];
            std::snprintf(buf, sizeof(buf), "%%%02X", c);
            out += buf;
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

std::wstring UnescapeField(std::string_view s) {
    std::string utf8;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            unsigned v = 0;
            auto r = std::from_chars(s.data() + i + 1, s.data() + i + 3, v, 16);
            if (r.ec == std::errc() && r.ptr == s.data() + i + 3) {
                utf8 += static_cast<char>(v);
                i += 2;
                continue;
            }
        }
        utf8 += s[i];
    }
    return Utf8ToWide(utf8);
}

class SessionEvents final : public IAudioSessionEvents {
public:
    explicit SessionEvents(HWND hwnd) : hwnd_(hwnd) {}

    std::atomic<bool> userChanged{false};
    // keepUserFlag: a user change already seen stays on record (a level change on a live session).
    void Expect(Mode mode, bool mute, float volume, bool keepUserFlag = false) {
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = true;
        mode_ = mode;
        mute_ = mute;
        volume_ = volume;
        if (!keepUserFlag) userChanged = false;
    }
    void Clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = false;
        userChanged = false;
    }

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
    STDMETHODIMP OnSimpleVolumeChanged(float volume, BOOL mute, LPCGUID context) override {
        if (context && IsEqualGUID(*context, kAdMutifyEventContext)) return S_OK;
        // Every callback carries the full current state, so the latest one decides. A sticky flag kept a session
        // muted after the ad when something unmuted it and muted it again while the ad played.
        bool now = false;
        bool flipped = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!active_) return S_OK;
            now = UserOverrode(mode_, mute_, volume_, mute != FALSE, volume);
            flipped = userChanged.exchange(now) != now;
        }
        if (flipped) {
            const WPARAM info = (mute ? 1u : 0u) | (now ? 2u : 0u) |
                                (static_cast<WPARAM>(std::lround(std::clamp(volume, 0.0f, 1.0f) * 1000.0f)) << 2);
            PostMessageW(hwnd_, WM_APP_AUDIO_FOREIGN, info, context ? static_cast<LPARAM>(context->Data1) : 0);
        }
        return S_OK;
    }
    STDMETHODIMP OnChannelVolumeChanged(DWORD, float[], DWORD, LPCGUID) override { return S_OK; }
    STDMETHODIMP OnGroupingParamChanged(LPCGUID, LPCGUID) override { return S_OK; }
    STDMETHODIMP OnStateChanged(AudioSessionState) override {
        PostMessageW(hwnd_, WM_APP_AUDIO_STATE, 0, 0);
        return S_OK;
    }
    STDMETHODIMP OnSessionDisconnected(AudioSessionDisconnectReason) override {
        PostMessageW(hwnd_, WM_APP_AUDIO_STATE, 0, 0);
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    HWND hwnd_;
    // What AdMutify itself set while an ad is active; a foreign change only counts when it touches the property the
    // current mode controls (mute in mute mode, volume in lower mode). The callback runs on a system thread.
    std::mutex mutex_;
    bool active_ = false;
    Mode mode_ = Mode::Mute;
    bool mute_ = false;
    float volume_ = 1.0f;
};

class SessionNotify final : public IAudioSessionNotification {
public:
    explicit SessionNotify(HWND hwnd) : hwnd_(hwnd) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioSessionNotification)) {
            *ppv = static_cast<IAudioSessionNotification*>(this);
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
    STDMETHODIMP OnSessionCreated(IAudioSessionControl*) override {
        PostMessageW(hwnd_, WM_APP_SESSION_CREATED, 0, 0);
        return S_OK;
    }

private:
    std::atomic<ULONG> ref_{1};
    HWND hwnd_;
};

// Shared with the notification client: a notification still running after the unregister must not touch freed memory.
struct DeviceFlags {
    // The kept device list is stale: set by a device change or a failed read.
    std::atomic<bool> dirty{true};
    // Set while a device change message is queued; cleared when WatchSessions handles it.
    std::atomic<bool> postQueued{false};
};

class DeviceNotify final : public IMMNotificationClient {
public:
    DeviceNotify(HWND hwnd, std::shared_ptr<DeviceFlags> flags) : hwnd_(hwnd), flags_(std::move(flags)) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient*>(this);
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

    STDMETHODIMP OnDeviceStateChanged(LPCWSTR, DWORD) override { return Poke(); }
    STDMETHODIMP OnDeviceAdded(LPCWSTR) override { return Poke(); }
    STDMETHODIMP OnDeviceRemoved(LPCWSTR) override { return Poke(); }
    STDMETHODIMP OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) override { return Poke(); }
    STDMETHODIMP OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    // A default device switch arrives once per role; one rescan covers them all.
    HRESULT Poke() {
        flags_->dirty = true;
        // A failed post must not leave the flag set, or every later notification would be dropped.
        if (!flags_->postQueued.exchange(true) && !PostMessageW(hwnd_, WM_APP_SESSION_CREATED, 0, 0)) flags_->postQueued = false;
        return S_OK;
    }
    std::atomic<ULONG> ref_{1};
    HWND hwnd_;
    std::shared_ptr<DeviceFlags> flags_;
};

struct DeviceRef {
    std::wstring id;
    ComPtr<IAudioSessionManager2> mgr;
};

struct SessionRef {
    DWORD pid = 0;
    std::wstring instanceId;
    std::wstring sessionId;
    ComPtr<IAudioSessionControl> ctrl;
    ComPtr<ISimpleAudioVolume> vol;
};

struct Entry {
    std::wstring deviceId;
    std::wstring instanceId;
    std::wstring sessionId;
    ComPtr<IAudioSessionControl> ctrl;
    ComPtr<ISimpleAudioVolume> vol;
    ComPtr<IAudioSessionEvents> evIface;
    SessionEvents* ev = nullptr;
    // The session callbacks are registered; only then there is something to unregister.
    bool registered = false;
    bool applied = false;
    Mode appliedMode = Mode::Mute;
    BOOL oldMute = FALSE;
    float oldVolume = 1.0f;
    float appliedVolume = 1.0f;
    int slot = -1;
    uint64_t appliedAt = 0;
    // The user changed this session during the current reaction: Apply skips it until the next full Restore.
    bool overridden = false;
};

enum class Cur { Same, Changed, Unreadable };

// Compares the property the mode controls with what AdMutify applied.
Cur CompareApplied(ISimpleAudioVolume* v, Mode mode, float appliedVolume) {
    if (mode == Mode::Mute) {
        BOOL m = FALSE;
        if (FAILED(v->GetMute(&m))) return Cur::Unreadable;
        return m == TRUE ? Cur::Same : Cur::Changed;
    }
    float vol = 0.0f;
    if (FAILED(v->GetMasterVolume(&vol))) return Cur::Unreadable;
    return std::fabs(vol - appliedVolume) <= 0.001f ? Cur::Same : Cur::Changed;
}

// Puts back only the property the mode controls.
bool PutOld(ISimpleAudioVolume* v, Mode mode, bool oldMute, float oldVolume) {
    if (mode == Mode::Mute) return SUCCEEDED(v->SetMute(oldMute ? TRUE : FALSE, &kAdMutifyEventContext));
    return SUCCEEDED(v->SetMasterVolume(oldVolume, &kAdMutifyEventContext));
}

constexpr size_t kMaxPending = 16;
constexpr ULONGLONG kExeCacheMs = 2000;

uint64_t NowUnix() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return UnixFromFileTimeTicks(FileTimeValue(ft));
}

// Last-write time of a file in unix seconds; 0 when it cannot be read.
uint64_t FileWriteUnix(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    return UnixFromFileTimeTicks(FileTimeValue(fad.ftLastWriteTime));
}

// The crash thread reads a slot without locks while the main thread fills it: every field is written first and
// vol is published last (release), the reader checks vol first (acquire).
struct CrashSlot {
    ISimpleAudioVolume* vol = nullptr;
    BOOL mute = FALSE;
    float volume = 1.0f;
    // Lower mode: the level AdMutify set; the slot restores only while the session still reads that.
    float appliedVolume = 1.0f;
    // The level before the last ChangeLevel: it is what the session still reads while a level change is in flight.
    float previousVolume = 1.0f;
    Mode mode = Mode::Mute;
    SessionEvents* ev = nullptr;
};

std::atomic<AudioControl*> g_active{nullptr};
void (*g_switchHook)() = nullptr;

}  // namespace

struct AudioControl::Impl {
    HWND hwnd = nullptr;
    bool comInited = false;
    bool mtaInited = false;
    CO_MTA_USAGE_COOKIE mtaCookie = nullptr;
    ComPtr<IMMDeviceEnumerator> enumerator;
    std::vector<std::unique_ptr<Entry>> entries;
    ComPtr<IAudioSessionNotification> notify;
    ComPtr<IMMNotificationClient> deviceNotify;
    std::vector<DeviceRef> notifiedDevices;
    std::vector<SavedSession> pending;
    // SwitchMode: the user's values of sessions that already carry the new mode when Apply takes them over.
    std::vector<SavedSession> held;
    CrashSlot slots[kMaxCrashSlots];
    bool crashSlotsFull = false;
    bool registerFailedLogged = false;
    bool stateWriteFailing = false;
    // state.ini could not be read at start (locked): its records are taken over before the next write replaces it.
    bool stateUnread = false;
    // SwitchMode: the file already lists the sessions in both modes until Apply writes the final state.
    bool keepStateFile = false;
    // A mode switch is running: the crash slots do not cover every change yet, only the state file does.
    std::atomic<bool> switching{false};
    wchar_t statePath[MAX_PATH * 2] = {};
    // Activating a session manager per endpoint is slow, so the list is kept until deviceFlags marks it stale.
    std::shared_ptr<DeviceFlags> deviceFlags = std::make_shared<DeviceFlags>();
    std::vector<DeviceRef> devices;
    // Capture endpoints follow the render list: any rebuild of it marks them stale too.
    bool captureDirty = true;
    ULONGLONG captureRetryAt = 0;
    std::vector<DeviceRef> captureDevices;

    // Exe names by PID for the 500 ms content poll, so it does not OpenProcess every session each time. A PID that
    // no poll asked for any more is dropped (PIDs get reused), and so is everything after a break between two polls.
    // Names that could not be read are not kept.
    std::vector<std::pair<DWORD, std::wstring>> exeCache;
    std::vector<DWORD> exeSeen;
    ULONGLONG exePolledAt = 0;

    void BeginExePoll() {
        const ULONGLONG now = GetTickCount64();
        if (now - exePolledAt > kExeCacheMs) exeCache.clear();
        exePolledAt = now;
    }

    std::wstring CachedExeName(DWORD pid) {
        exeSeen.push_back(pid);
        for (auto& c : exeCache)
            if (c.first == pid) return c.second;
        std::wstring name = ExeNameOfPid(pid);
        if (!name.empty()) exeCache.emplace_back(pid, name);
        return name;
    }

    void EndExePoll() {
        for (auto it = exeCache.begin(); it != exeCache.end();) {
            bool seen = false;
            for (DWORD p : exeSeen)
                if (p == it->first) seen = true;
            it = seen ? it + 1 : exeCache.erase(it);
        }
        exeSeen.clear();
    }

    const std::vector<DeviceRef>& Devices() {
        if (deviceFlags->dirty.exchange(false)) {
            bool complete = true;
            devices = EnumDevices(eRender, complete);
            if (!complete) deviceFlags->dirty = true;
            captureDirty = true;
        }
        return devices;
    }

    const std::vector<DeviceRef>& CaptureDevices() {
        if (captureDirty && GetTickCount64() >= captureRetryAt) {
            bool complete = true;
            captureDevices = EnumDevices(eCapture, complete);
            captureDirty = !complete;
            if (!complete) captureRetryAt = GetTickCount64() + kCaptureRetryMs;
        }
        return captureDevices;
    }

    std::vector<DeviceRef> EnumDevices(EDataFlow flow, bool& complete) {
        std::vector<DeviceRef> out;
        if (!enumerator) {
            complete = false;
            return out;
        }
        ComPtr<IMMDeviceCollection> coll;
        if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &coll))) {
            complete = false;
            return out;
        }
        UINT n = 0;
        if (FAILED(coll->GetCount(&n))) complete = false;
        for (UINT i = 0; i < n; ++i) {
            ComPtr<IMMDevice> dev;
            LPWSTR id = nullptr;
            if (FAILED(coll->Item(i, &dev)) || FAILED(dev->GetId(&id)) || !id) {
                complete = false;
                continue;
            }
            DeviceRef d;
            d.id = id;
            CoTaskMemFree(id);
            if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                     reinterpret_cast<void**>(d.mgr.GetAddressOf())))) {
                complete = false;
                continue;
            }
            out.push_back(std::move(d));
        }
        return out;
    }

    // capture: the device comes from the capture list; a failure there must not rebuild the render list.
    // withIds false: the poll only needs pid, control and volume, so the id strings are not fetched.
    std::vector<SessionRef> SessionsOf(const DeviceRef& dev, bool spotifyOnly, bool capture = false, bool withIds = true) {
        std::vector<SessionRef> out;
        ComPtr<IAudioSessionEnumerator> se;
        int count = 0;
        if (FAILED(dev.mgr->GetSessionEnumerator(&se)) || FAILED(se->GetCount(&count))) {
            if (capture) {
                captureDirty = true;
                captureRetryAt = GetTickCount64() + kCaptureRetryMs;
            } else {
                deviceFlags->dirty = true;
            }
            return out;
        }
        for (int j = 0; j < count; ++j) {
            ComPtr<IAudioSessionControl> c;
            if (FAILED(se->GetSession(j, &c))) continue;
            ComPtr<IAudioSessionControl2> c2;
            if (FAILED(c.As(&c2))) continue;
            DWORD pid = 0;
            if (FAILED(c2->GetProcessId(&pid))) continue;
            if (spotifyOnly && !IsTargetProcess(pid)) continue;
            SessionRef s;
            s.pid = pid;
            if (withIds) {
                LPWSTR inst = nullptr;
                if (FAILED(c2->GetSessionInstanceIdentifier(&inst)) || !inst) continue;
                s.instanceId = inst;
                CoTaskMemFree(inst);
                LPWSTR sid = nullptr;
                if (SUCCEEDED(c2->GetSessionIdentifier(&sid)) && sid) {
                    s.sessionId = sid;
                    CoTaskMemFree(sid);
                }
            }
            s.ctrl = c;
            if (FAILED(c.As(&s.vol))) continue;
            out.push_back(std::move(s));
        }
        return out;
    }

    Entry* GetOrAdd(const std::wstring& deviceId, SessionRef& s) {
        for (auto& e : entries)
            if (e->deviceId == deviceId && e->instanceId == s.instanceId) return e.get();
        auto e = std::make_unique<Entry>();
        e->deviceId = deviceId;
        e->instanceId = s.instanceId;
        e->sessionId = s.sessionId;
        e->ctrl = s.ctrl;
        e->vol = s.vol;
        e->ev = new SessionEvents(hwnd);
        e->evIface.Attach(e->ev);
        HRESULT hr = s.ctrl->RegisterAudioSessionNotification(e->ev);
        e->registered = SUCCEEDED(hr);
        if (FAILED(hr) && !registerFailedLogged) {
            registerFailedLogged = true;
            Log("session notification failed hr=0x%08lx", static_cast<unsigned long>(hr));
        }
        entries.push_back(std::move(e));
        return entries.back().get();
    }

    void ReleaseSlot(Entry& e) {
        if (e.slot < 0) return;
        // The dump thread may be about to use this slot; a leak during a crash is harmless.
        if (CrashInProgress()) return;
        CrashSlot& s = slots[e.slot];
        ISimpleAudioVolume* vol = s.vol;
        // Unpublish first so the crash thread never sees a half-reset slot.
        std::atomic_ref<ISimpleAudioVolume*>(s.vol).store(nullptr);
        // A crash that began in between may have read the slot already.
        if (CrashInProgress()) return;
        if (s.ev) s.ev->Release();
        s.ev = nullptr;
        if (vol) vol->Release();
        e.slot = -1;
    }

    void ReleaseEntry(Entry& e) {
        ReleaseSlot(e);
        if (e.ctrl && e.registered) e.ctrl->UnregisterAudioSessionNotification(e.evIface.Get());
        e.registered = false;
    }

    static SavedSession Saved(const Entry& e) {
        SavedSession s;
        s.deviceId = e.deviceId;
        s.instanceId = e.instanceId;
        s.sessionId = e.sessionId;
        s.mode = e.appliedMode;
        s.oldMute = e.oldMute != FALSE;
        s.oldVolume = e.oldVolume;
        s.appliedVolume = e.appliedVolume;
        s.savedAt = e.appliedAt;
        return s;
    }

    void SetStatePath(const std::wstring& path) {
        if (path.size() < sizeof(statePath) / sizeof(statePath[0])) wcscpy_s(statePath, path.c_str());
        else statePath[0] = 0;
    }

    // Writes applied entries plus pending records; no records left means no file. A failed write is logged once per
    // streak; the caller goes on (the crash slots still cover a crash), only a kill would lose the record.
    // extra: records that belong into this one write only, after all others.
    bool WriteState(const std::vector<SavedSession>& extra = {}) {
        std::vector<SavedSession> list;
        for (auto& e : entries)
            if (e->applied) list.push_back(Saved(*e));
        // Nothing of our own to save: the unread records stay for the next try.
        if (stateUnread && list.empty() && pending.empty() && extra.empty()) return true;
        std::wstring path = StatePath();
        SetStatePath(path);
        if (stateUnread) {
            const unsigned long readErr = TakeOverUnread(path);
            if (readErr != 0) {
                // Still locked: replacing it now would lose the old values it holds.
                if (!stateWriteFailing) Log("state_write_skipped err=%lu", readErr);
                stateWriteFailing = true;
                return false;
            }
        }
        for (const SavedSession& p : pending) list.push_back(p);
        // A mode switch under way: sessions the new mode has not taken over yet.
        for (const SavedSession& h : held) list.push_back(h);
        list.insert(list.end(), extra.begin(), extra.end());
        bool ok = true;
        unsigned long err = 0;
        if (list.empty()) {
            // A stale file that cannot be deleted must not survive with records: overwrite it with an empty one.
            if (!DeleteFileW(path.c_str())) {
                err = GetLastError();
                if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) ok = WriteFileAtomic(path, FormatStateFile({}), &err);
            }
        } else ok = WriteFileAtomic(path, FormatStateFile(list), &err);
        if (!ok && !stateWriteFailing) Log("state_write_failed err=%lu", err);
        stateWriteFailing = !ok;
        return ok;
    }

    // Reads the file that was locked at start and keeps its records as pending. 0 = nothing unread is left.
    unsigned long TakeOverUnread(const std::wstring& path) {
        std::string text;
        if (!ReadFileUtf8(path, text)) {
            const unsigned long err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) return err ? err : ERROR_READ_FAULT;
        } else {
            std::vector<SavedSession> saved;
            if (ParseStateFile(text, saved)) KeepRecords(saved, path);
        }
        stateUnread = false;
        return 0;
    }

    void KeepRecords(std::vector<SavedSession>& saved, const std::wstring& path) {
        // A file from before the saved time existed: the last write is the best guess for when the state was applied.
        uint64_t fallbackAt = 0;
        for (SavedSession& sv : saved) {
            if (sv.savedAt == 0) {
                if (fallbackAt == 0) fallbackAt = FileWriteUnix(path);
                if (fallbackAt == 0) fallbackAt = NowUnix();
                sv.savedAt = fallbackAt;
            }
            AddPending(sv);
        }
    }

    void AddPending(const SavedSession& rec) {
        for (auto it = pending.begin(); it != pending.end(); ++it) {
            if (it->mode == rec.mode && it->deviceId == rec.deviceId && it->instanceId == rec.instanceId && it->sessionId == rec.sessionId) {
                pending.erase(it);
                break;
            }
        }
        pending.push_back(rec);
        while (pending.size() > kMaxPending) {
            Log("pending_dropped");
            pending.erase(pending.begin());
        }
    }

    bool IsAppliedEntry(const std::wstring& deviceId, const std::wstring& instanceId) const {
        for (auto& e : entries)
            if (e->applied && e->deviceId == deviceId && e->instanceId == instanceId) return true;
        return false;
    }

    // Restores the sessions behind pending records that are alive again. A record is dropped once its
    // session was seen: restored when still in the state AdMutify left it, untouched when the user changed it.
    int ResolvePending(bool forceWrite = false) {
        int restored = 0;
        bool changed = forceWrite;
        if (!pending.empty()) {
            std::vector<bool> done(pending.size(), false);
            const uint64_t now = NowUnix();
            for (auto& dev : Devices()) {
                for (auto& s : SessionsOf(dev, false)) {
                    if (IsAppliedEntry(dev.id, s.instanceId)) continue;
                    // An ended session still answers with the value just written to it, but the restarted app does not
                    // follow it: the record waits for the new session.
                    AudioSessionState st = AudioSessionStateInactive;
                    if (FAILED(s.ctrl->GetState(&st)) || st == AudioSessionStateExpired) continue;
                    for (size_t i = 0; i < pending.size(); ++i) {
                        const SavedSession& p = pending[i];
                        if (p.deviceId != dev.id) continue;
                        // The instance id is unique to one session; the session id repeats across restarts, so it only
                        // counts while the record is young.
                        bool match = p.instanceId == s.instanceId ||
                                     (!p.sessionId.empty() && p.sessionId == s.sessionId && RecordFresh(p.savedAt, now));
                        if (!match) continue;
                        Cur c = CompareApplied(s.vol.Get(), p.mode, p.appliedVolume);
                        if (c == Cur::Unreadable) continue;
                        if (c == Cur::Same) {
                            if (!PutOld(s.vol.Get(), p.mode, p.oldMute, p.oldVolume)) continue;
                            ++restored;
                        }
                        done[i] = true;
                    }
                }
            }
            std::vector<SavedSession> keep;
            for (size_t i = 0; i < pending.size(); ++i)
                if (!done[i] && RecordFresh(pending[i].savedAt, now)) keep.push_back(std::move(pending[i]));
            if (keep.size() != done.size()) changed = true;
            pending = std::move(keep);
        }
        if (changed) WriteState();
        return restored;
    }

    bool TakeHeld(Entry& e) {
        for (auto it = held.begin(); it != held.end(); ++it) {
            if (it->deviceId != e.deviceId || it->instanceId != e.instanceId) continue;
            e.oldMute = it->oldMute ? TRUE : FALSE;
            e.oldVolume = it->oldVolume;
            held.erase(it);
            return true;
        }
        return false;
    }

    // A session opened during a reaction (new stream, process restart) can inherit the applied mute or level.
    // Its live values are then not the user's: take them from a sibling that was applied before this call.
    void InheritOld(Entry& e, Mode mode, const std::vector<Entry*>& fresh) {
        if (e.sessionId.empty()) return;
        const bool liveMute = e.oldMute != FALSE;
        bool m = false;
        float v = 1.0f;
        for (auto& o : entries) {
            if (o.get() == &e || !o->applied || o->appliedMode != mode) continue;
            if (o->deviceId != e.deviceId || o->sessionId != e.sessionId) continue;
            if (std::find(fresh.begin(), fresh.end(), o.get()) != fresh.end()) continue;
            if (InheritedOld(mode, Saved(*o), liveMute, e.oldVolume, m, v)) {
                e.oldMute = m ? TRUE : FALSE;
                e.oldVolume = v;
                return;
            }
        }
        const uint64_t now = NowUnix();
        for (const SavedSession& p : pending) {
            if (p.deviceId != e.deviceId || p.sessionId != e.sessionId || !RecordFresh(p.savedAt, now)) continue;
            if (InheritedOld(mode, p, liveMute, e.oldVolume, m, v)) {
                e.oldMute = m ? TRUE : FALSE;
                e.oldVolume = v;
                return;
            }
        }
    }

    // ChangeLevel: the slot accepts both levels while the write is in flight.
    void SetSlotLevel(const Entry& e, float previous, float now) {
        if (e.slot < 0) return;
        slots[e.slot].previousVolume = previous;
        slots[e.slot].appliedVolume = now;
    }

    void AddCrashSlot(Entry& e) {
        for (int i = 0; i < kMaxCrashSlots; ++i) {
            if (slots[i].vol) continue;
            e.vol->AddRef();
            slots[i].mute = e.oldMute;
            slots[i].volume = e.oldVolume;
            slots[i].appliedVolume = e.appliedVolume;
            slots[i].previousVolume = e.appliedVolume;
            // The slot keeps the callback object alive too: the crash thread may still read it.
            e.ev->AddRef();
            slots[i].ev = e.ev;
            slots[i].mode = e.appliedMode;
            std::atomic_ref<ISimpleAudioVolume*>(slots[i].vol).store(e.vol.Get(), std::memory_order_release);
            e.slot = i;
            return;
        }
        crashSlotsFull = true;
    }

    void RegisterDeviceNotifications() {
        if (!notify) return;
        const std::vector<DeviceRef>& current = Devices();
        // A device that went away, or came back with a new manager, loses its old registration first.
        for (auto it = notifiedDevices.begin(); it != notifiedDevices.end();) {
            bool alive = false;
            for (auto& dev : current)
                if (dev.id == it->id && dev.mgr.Get() == it->mgr.Get()) alive = true;
            if (alive) {
                ++it;
            } else {
                it->mgr->UnregisterSessionNotification(notify.Get());
                it = notifiedDevices.erase(it);
            }
        }
        for (auto& dev : current) {
            bool known = false;
            for (auto& n : notifiedDevices)
                if (n.id == dev.id) known = true;
            if (known) continue;
            // Core Audio delivers OnSessionCreated only after the enumerator was requested on the manager.
            ComPtr<IAudioSessionEnumerator> tmp;
            dev.mgr->GetSessionEnumerator(&tmp);
            if (SUCCEEDED(dev.mgr->RegisterSessionNotification(notify.Get()))) notifiedDevices.push_back(dev);
        }
    }

    // Puts the saved values back. keepOverrides (mode switch inside one reaction): a session the user changed stays
    // marked so Apply leaves it alone until a full restore ends the reaction.
    int RestoreEntries(int* userChanged, bool keepOverrides) {
        if (CrashInProgress()) return 0;
        if (!keepOverrides)
            for (auto& e : entries) e->overridden = false;
        int restored = 0;
        int changed = 0;
        for (auto& e : entries) {
            if (!e->applied) continue;
            // What the session reads now decides: the change callback can arrive late, and a session back at the
            // applied value gets its old value even if a foreign change came in between. Only an unreadable
            // session falls back to the callback's verdict.
            const Cur cur = CompareApplied(e->vol.Get(), e->appliedMode, e->appliedVolume);
            const bool skip = cur == Cur::Unreadable ? e->ev->userChanged.load() : cur == Cur::Changed;
            if (skip) {
                ++changed;
                if (keepOverrides) e->overridden = true;
            } else {
                bool ok = PutOld(e->vol.Get(), e->appliedMode, e->oldMute != FALSE, e->oldVolume);
                AudioSessionState st = AudioSessionStateInactive;
                bool expired = !e->ctrl || FAILED(e->ctrl->GetState(&st)) || st == AudioSessionStateExpired;
                if (ok && !expired) ++restored;
                else AddPending(Impl::Saved(*e));
            }
            e->applied = false;
            e->ev->Clear();
            ReleaseSlot(*e);
        }
        crashSlotsFull = false;
        if (userChanged) *userChanged = changed;
        if (!keepStateFile) WriteState();
        Prune();
        // A session that expired while restoring may already be back (Spotify restarted in between).
        if (!keepOverrides) ResolvePending();
        return restored;
    }

    void Prune() {
        for (auto it = entries.begin(); it != entries.end();) {
            AudioSessionState st = AudioSessionStateInactive;
            bool gone = true;
            if ((*it)->ctrl && SUCCEEDED((*it)->ctrl->GetState(&st))) gone = st == AudioSessionStateExpired;
            if (gone && !(*it)->applied) {
                ReleaseEntry(**it);
                it = entries.erase(it);
            } else {
                ++it;
            }
        }
    }
};

bool UserOverrode(Mode mode, bool expectedMute, float expectedVolume, bool newMute, float newVolume) {
    if (mode == Mode::Mute) return newMute != expectedMute;
    return std::fabs(newVolume - expectedVolume) > 0.001f;
}

uint64_t UnixFromFileTimeTicks(uint64_t ticks) {
    // 100 ns ticks since 1601 to seconds since 1970; earlier than 1970 is unknown (0).
    const uint64_t seconds = ticks / 10000000ULL;
    return seconds > 11644473600ULL ? seconds - 11644473600ULL : 0;
}

bool RecordFresh(uint64_t savedAt, uint64_t nowUnix) {
    // A clock set back leaves savedAt in the future: that still counts as young.
    return savedAt != 0 && (savedAt >= nowUnix || nowUnix - savedAt <= kPendingMaxAgeSeconds);
}

bool InheritedOld(Mode mode, const SavedSession& sibling, bool liveMute, float liveVolume, bool& oldMute, float& oldVolume) {
    if (sibling.mode != mode) return false;
    bool same = mode == Mode::Mute ? liveMute : std::fabs(liveVolume - sibling.appliedVolume) <= 0.001f;
    if (!same) return false;
    oldMute = sibling.oldMute;
    oldVolume = sibling.oldVolume;
    return true;
}

float LoweredVolume(float oldVolume, int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    return oldVolume * static_cast<float>(percent) / 100.0f;
}

std::string FormatStateFile(const std::vector<SavedSession>& sessions) {
    std::string out = "version=2\r\n";
    for (const SavedSession& s : sessions) {
        char oldVol[32];
        char appliedVol[32];
        std::snprintf(oldVol, sizeof(oldVol), "%.9g", static_cast<double>(s.oldVolume));
        std::snprintf(appliedVol, sizeof(appliedVol), "%.9g", static_cast<double>(s.appliedVolume));
        out += "session=" + EscapeField(s.deviceId) + "|" + EscapeField(s.instanceId) + "|" + EscapeField(s.sessionId) + "|" +
               (s.mode == Mode::Mute ? "m" : "l") + "|" + (s.oldMute ? "1" : "0") + "|" + oldVol + "|" + appliedVol + "|" +
               std::to_string(s.savedAt) + "\r\n";
    }
    return out;
}

namespace {

bool ParseVolume(std::string_view f, float& v) {
    if (f.empty()) return false;
    float x = 0.0f;
    auto r = std::from_chars(f.data(), f.data() + f.size(), x);
    if (r.ec != std::errc() || r.ptr != f.data() + f.size()) return false;
    if (!std::isfinite(x) || x < 0.0f || x > 1.0f) return false;
    v = x;
    return true;
}

}  // namespace

bool ParseStateFile(std::string_view text, std::vector<SavedSession>& out, bool* newer) {
    out.clear();
    if (newer) *newer = false;
    size_t pos = 0;
    bool sawVersion = false;
    bool versionOk = true;
    while (pos <= text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        if (line.rfind("version=", 0) == 0) {
            int v = 0;
            std::string_view num = line.substr(8);
            auto r = std::from_chars(num.data(), num.data() + num.size(), v);
            sawVersion = true;
            const bool parsed = r.ec == std::errc() && r.ptr == num.data() + num.size();
            if (!parsed || v != 2) versionOk = false;
            if (parsed && v > 2 && newer) *newer = true;
            continue;
        }
        if (line.rfind("session=", 0) != 0) continue;
        std::string_view rest = line.substr(8);
        std::string_view parts[8];
        int n = 0;
        size_t start = 0;
        while (n < 8) {
            size_t bar = rest.find('|', start);
            if (bar == std::string_view::npos) {
                parts[n++] = rest.substr(start);
                break;
            }
            parts[n++] = rest.substr(start, bar - start);
            start = bar + 1;
        }
        // The eighth field (saved time) is missing in files from before it existed: 0 = unknown.
        if (n != 7 && n != 8) continue;
        if (parts[3] != "m" && parts[3] != "l") continue;
        if ((parts[4] != "0" && parts[4] != "1")) continue;
        SavedSession s;
        if (!ParseVolume(parts[5], s.oldVolume) || !ParseVolume(parts[6], s.appliedVolume)) continue;
        s.deviceId = UnescapeField(parts[0]);
        s.instanceId = UnescapeField(parts[1]);
        s.sessionId = UnescapeField(parts[2]);
        s.mode = parts[3] == "m" ? Mode::Mute : Mode::Lower;
        s.oldMute = parts[4] == "1";
        if (n == 8) {
            auto r = std::from_chars(parts[7].data(), parts[7].data() + parts[7].size(), s.savedAt);
            if (parts[7].empty() || r.ec != std::errc() || r.ptr != parts[7].data() + parts[7].size()) continue;
        }
        out.push_back(std::move(s));
    }
    if (!sawVersion || !versionOk) {
        out.clear();
        return false;
    }
    return true;
}

AudioControl::AudioControl() : impl_(std::make_unique<Impl>()) {}

AudioControl::~AudioControl() {
    Shutdown();
    if (CrashInProgress()) static_cast<void>(impl_.release());
}

bool AudioControl::Init(HWND notifyWindow) {
    if (impl_->enumerator) return true;
    impl_->hwnd = notifyWindow;
    // A retry after a failed start must not take COM or the MTA a second time.
    if (!impl_->comInited) impl_->comInited = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    if (!impl_->mtaInited && CoIncrementMTAUsage(&impl_->mtaCookie) == S_OK) impl_->mtaInited = true;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&impl_->enumerator))))
        return false;
    impl_->notify.Attach(new SessionNotify(notifyWindow));
    impl_->deviceNotify.Attach(new DeviceNotify(notifyWindow, impl_->deviceFlags));
    if (FAILED(impl_->enumerator->RegisterEndpointNotificationCallback(impl_->deviceNotify.Get())))
        impl_->deviceNotify.Reset();
    // New sessions are announced from the start, so a Spotify that starts hidden later is noticed.
    impl_->RegisterDeviceNotifications();
    g_active.store(this);
    return true;
}

void AudioControl::Shutdown() {
    if (!impl_) return;
    AudioControl* self = this;
    g_active.compare_exchange_strong(self, nullptr);
    // The dump thread may be using the slots: nothing is taken down under it, the process ends anyway.
    if (CrashInProgress()) return;
    UnwatchSessions();
    impl_->deviceFlags->postQueued = false;
    for (auto& n : impl_->notifiedDevices)
        if (impl_->notify) n.mgr->UnregisterSessionNotification(impl_->notify.Get());
    impl_->notifiedDevices.clear();
    impl_->devices.clear();
    impl_->deviceFlags->dirty = true;
    // Everything holding a COM pointer goes before COM is torn down below.
    impl_->captureDevices.clear();
    impl_->captureDirty = true;
    impl_->exeCache.clear();
    impl_->notify.Reset();
    if (impl_->enumerator && impl_->deviceNotify)
        impl_->enumerator->UnregisterEndpointNotificationCallback(impl_->deviceNotify.Get());
    impl_->deviceNotify.Reset();
    impl_->enumerator.Reset();
    if (impl_->mtaInited) CoDecrementMTAUsage(impl_->mtaCookie);
    impl_->mtaInited = false;
    if (impl_->comInited) CoUninitialize();
    impl_->comInited = false;
}

int AudioControl::Apply(Mode mode, int percent) {
    if (CrashInProgress()) return 0;
    // A restarted app can come back with the mute AdMutify left behind: undo that before reading old values.
    if (impl_->stateUnread) LoadStateFile(nullptr, 1);
    else impl_->ResolvePending();
    std::vector<Entry*> fresh;
    // Sessions SwitchMode has already set to the new mode.
    std::vector<Entry*> taken;
    for (auto& dev : impl_->Devices()) {
        for (auto& s : impl_->SessionsOf(dev, true)) {
            Entry* e = impl_->GetOrAdd(dev.id, s);
            if (e->applied || e->overridden) continue;
            if (FAILED(e->vol->GetMute(&e->oldMute)) || FAILED(e->vol->GetMasterVolume(&e->oldVolume))) continue;
            if (impl_->TakeHeld(*e)) taken.push_back(e);
            else impl_->InheritOld(*e, mode, fresh);
            e->applied = true;
            e->appliedAt = NowUnix();
            e->appliedMode = mode;
            e->appliedVolume = mode == Mode::Mute ? e->oldVolume : LoweredVolume(e->oldVolume, percent);
            fresh.push_back(e);
        }
    }
    if (fresh.empty()) return 0;

    impl_->WriteState();
    int written = 0;
    bool failed = false;
    for (Entry* e : fresh) {
        impl_->AddCrashSlot(*e);
        // Expected right before the write, not before the state file: the session still reads its old values
        // until then, and a callback in that gap would be taken for a user change.
        if (mode == Mode::Mute) e->ev->Expect(mode, true, e->oldVolume);
        else e->ev->Expect(mode, e->oldMute != FALSE, e->appliedVolume);
        HRESULT hr = mode == Mode::Mute ? e->vol->SetMute(TRUE, &kAdMutifyEventContext)
                                        : e->vol->SetMasterVolume(LoweredVolume(e->oldVolume, percent), &kAdMutifyEventContext);
        if (SUCCEEDED(hr)) {
            ++written;
            continue;
        }
        // Nothing changed on that session, so there is nothing to give back later. One taken over from a mode switch
        // carries the new mode already: its old values wait for the session to come back.
        if (std::find(taken.begin(), taken.end(), e) != taken.end()) impl_->AddPending(Impl::Saved(*e));
        impl_->ReleaseSlot(*e);
        e->applied = false;
        e->ev->Clear();
        failed = true;
    }
    if (failed) impl_->WriteState();
    return written;
}

int AudioControl::Restore(int* userChanged) { return impl_->RestoreEntries(userChanged, false); }

int AudioControl::SwitchMode(Mode mode, int percent) {
    if (CrashInProgress()) return 0;
    // The new mode is set before the old one is given back, so the full volume never comes through in between.
    // The state file knows both meanwhile; Apply then takes the sessions over with the user's real values.
    std::vector<std::pair<Entry*, SavedSession>> ahead;
    for (auto& e : impl_->entries) {
        if (!e->applied || e->appliedMode == mode) continue;
        if (CompareApplied(e->vol.Get(), e->appliedMode, e->appliedVolume) != Cur::Same) continue;
        SavedSession rec = Impl::Saved(*e);
        BOOL mute = FALSE;
        float volume = 1.0f;
        if (FAILED(e->vol->GetMute(&mute)) || FAILED(e->vol->GetMasterVolume(&volume))) continue;
        // Only the property the running mode controls carries our value; the other one is the user's.
        if (e->appliedMode == Mode::Mute) rec.oldVolume = volume;
        else rec.oldMute = mute != FALSE;
        rec.mode = mode;
        rec.appliedVolume = mode == Mode::Mute ? rec.oldVolume : LoweredVolume(rec.oldVolume, percent);
        rec.savedAt = NowUnix();
        ahead.emplace_back(e.get(), std::move(rec));
    }
    if (!ahead.empty()) {
        std::vector<SavedSession> extra;
        for (auto& a : ahead) extra.push_back(a.second);
        impl_->WriteState(extra);
        impl_->switching = true;
        for (auto& [e, rec] : ahead) {
            const HRESULT hr = mode == Mode::Mute ? e->vol->SetMute(TRUE, &kAdMutifyEventContext)
                                                  : e->vol->SetMasterVolume(rec.appliedVolume, &kAdMutifyEventContext);
            if (SUCCEEDED(hr)) impl_->held.push_back(rec);
        }
    }
    if (g_switchHook) g_switchHook();
    impl_->keepStateFile = !impl_->held.empty();
    impl_->RestoreEntries(nullptr, true);
    impl_->keepStateFile = false;
    const int n = Apply(mode, percent);
    if (!impl_->held.empty()) {
        // Apply did not take it over. Changed by the user right now: what the new mode set ahead is undone here. Gone
        // (Spotify ended right now): its values wait for the session to come back.
        for (const SavedSession& rec : impl_->held) impl_->AddPending(rec);
        impl_->held.clear();
        impl_->ResolvePending(true);
    }
    impl_->switching = false;
    return n;
}

int AudioControl::ForgetUserChanges() {
    if (CrashInProgress()) return 0;
    int found = 0;
    for (auto& e : impl_->entries) {
        if (e->applied) {
            const Cur cur = CompareApplied(e->vol.Get(), e->appliedMode, e->appliedVolume);
            if (cur == Cur::Same || (cur == Cur::Unreadable && !e->ev->userChanged)) continue;
            e->applied = false;
            e->ev->Clear();
            impl_->ReleaseSlot(*e);
        } else if (!e->overridden) {
            continue;
        }
        e->overridden = false;
        ++found;
    }
    if (found > 0) impl_->WriteState();
    return found;
}

int AudioControl::ChangeLevel(int percent) {
    if (CrashInProgress()) return 0;
    int changed = 0;
    struct Item {
        Entry* e;
        float previous;
    };
    std::vector<Item> items;
    for (auto& e : impl_->entries) {
        if (!e->applied || e->appliedMode != Mode::Lower) continue;
        // What the session reads now decides, like in RestoreEntries: the report of a change made before the ad can
        // arrive late. The flag goes down before the read, so a change after it is seen again.
        const bool flagged = e->ev->userChanged.exchange(false);
        const Cur cur = CompareApplied(e->vol.Get(), Mode::Lower, e->appliedVolume);
        if (cur == Cur::Changed || (cur == Cur::Unreadable && flagged)) {
            e->ev->userChanged = true;
            continue;
        }
        items.push_back({e.get(), e->appliedVolume});
    }
    if (items.empty()) return 0;
    // The state file knows the new level before the volume changes, like in Apply: a kill in between must not
    // look like a user change at the next start.
    for (Item& it : items) {
        it.e->appliedVolume = LoweredVolume(it.e->oldVolume, percent);
        impl_->SetSlotLevel(*it.e, it.previous, it.e->appliedVolume);
    }
    impl_->WriteState();
    bool failed = false;
    for (Item& it : items) {
        Entry* e = it.e;
        // Expected before the write so the change callback it triggers is not taken for the user.
        e->ev->Expect(Mode::Lower, e->oldMute != FALSE, e->appliedVolume, true);
        // The user moved the slider since the check above: their value stays, nothing is written.
        bool wrote = CompareApplied(e->vol.Get(), Mode::Lower, it.previous) != Cur::Changed &&
                     SUCCEEDED(e->vol->SetMasterVolume(e->appliedVolume, &kAdMutifyEventContext));
        // The old level is no longer AdMutify's: found there later, it is the user's choice.
        if (wrote) impl_->SetSlotLevel(*e, e->appliedVolume, e->appliedVolume);
        if (wrote && !e->ev->userChanged) {
            ++changed;
        } else if (wrote) {
            // A late callback of a change the user made before our write: if our value is what the session reads
            // now, our write won and the flag is stale, so the restore stays correct.
            float now = 0.0f;
            if (SUCCEEDED(e->vol->GetMasterVolume(&now)) && std::fabs(now - e->appliedVolume) <= 0.001f) {
                e->ev->userChanged = false;
                ++changed;
            }
        } else {
            // The session still sits at the old level: the entry keeps describing that.
            e->appliedVolume = it.previous;
            impl_->SetSlotLevel(*e, it.previous, it.previous);
            e->ev->Expect(Mode::Lower, e->oldMute != FALSE, it.previous, true);
            failed = true;
        }
    }
    if (failed) impl_->WriteState();
    return changed;
}

int AudioControl::RestoreFromStateFile(bool* fileIgnored) {
    // A file locked at start (scanner, sync client) is retried briefly, then once more before the next reaction.
    return LoadStateFile(fileIgnored, 3);
}

int AudioControl::LoadStateFile(bool* fileIgnored, int tries) {
    impl_->stateUnread = false;
    if (fileIgnored) *fileIgnored = false;
    std::string text;
    const std::wstring path = StatePath();
    // A missing file means nothing to restore.
    for (int attempt = 1; !ReadFileUtf8(path, text); ++attempt) {
        const unsigned long err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return 0;
        Log("state_read_failed err=%lu try=%d", err, attempt);
        if (attempt >= tries) {
            impl_->stateUnread = true;
            return impl_->ResolvePending();
        }
        Sleep(200);
    }
    std::vector<SavedSession> saved;
    bool newer = false;
    if (!ParseStateFile(text, saved, &newer)) {
        if (fileIgnored) *fileIgnored = true;
        // A newer version's records cannot be read here. They stay for that version until the next reaction here
        // writes its own.
        if (newer) Log("state_file_newer_kept");
        else DeleteFileW(path.c_str());
        return 0;
    }
    impl_->KeepRecords(saved, path);
    return impl_->ResolvePending(true);
}

bool AudioControl::StateUnread() const { return impl_->stateUnread; }

int AudioControl::PendingCount() const { return static_cast<int>(impl_->pending.size()); }

bool AudioControl::IsSpotifyAudioActive() {
    // Sessions already being watched answer a positive case without enumerating the devices.
    for (auto& e : impl_->entries) {
        AudioSessionState st = AudioSessionStateInactive;
        if (e->ctrl && SUCCEEDED(e->ctrl->GetState(&st)) && st == AudioSessionStateActive) return true;
    }
    for (auto& dev : impl_->Devices()) {
        for (auto& s : impl_->SessionsOf(dev, true, false, false)) {
            AudioSessionState st = AudioSessionStateInactive;
            if (SUCCEEDED(s.ctrl->GetState(&st)) && st == AudioSessionStateActive) return true;
        }
    }
    return false;
}

bool AudioControl::IsSpotifyAudible() {
    // Watched sessions are asked directly first; a new session not watched yet is found by the device scan.
    auto audible = [](const auto& ctrl) {
        AudioSessionState st = AudioSessionStateInactive;
        if (!ctrl || FAILED(ctrl->GetState(&st)) || st != AudioSessionStateActive) return false;
        ComPtr<IAudioMeterInformation> meter;
        float peak = 0.0f;
        return SUCCEEDED(ctrl.As(&meter)) && SUCCEEDED(meter->GetPeakValue(&peak)) && peak > 0.001f;
    };
    for (auto& e : impl_->entries)
        if (audible(e->ctrl)) return true;
    for (auto& dev : impl_->Devices())
        for (auto& s : impl_->SessionsOf(dev, true, false, false))
            if (audible(s.ctrl)) return true;
    return false;
}

bool AudioControl::IsContentSoundPlaying(std::wstring* exeName) {
    if (!impl_->enumerator) return false;
    struct PollEnd {
        Impl* impl;
        ~PollEnd() { impl->EndExePoll(); }
    } pollEnd{impl_.get()};
    impl_->BeginExePoll();
    const DWORD self = GetCurrentProcessId();
    std::vector<std::wstring> candidates;
    for (auto& dev : impl_->Devices()) {
        for (auto& s : impl_->SessionsOf(dev, false, false, false)) {
            if (s.pid == 0 || s.pid == self) continue;
            ComPtr<IAudioSessionControl2> c2;
            if (FAILED(s.ctrl.As(&c2)) || c2->IsSystemSoundsSession() == S_OK) continue;
            AudioSessionState st = AudioSessionStateInactive;
            if (FAILED(s.ctrl->GetState(&st)) || st != AudioSessionStateActive) continue;
            ComPtr<IAudioMeterInformation> meter;
            float peak = 0.0f;
            if (FAILED(s.ctrl.As(&meter)) || FAILED(meter->GetPeakValue(&peak)) || peak <= kContentPeak) continue;
            BOOL muted = FALSE;
            float vol = 0.0f;
            if (FAILED(s.vol->GetMute(&muted)) || muted || FAILED(s.vol->GetMasterVolume(&vol)) || vol <= kContentVolume) continue;
            std::wstring exe = impl_->CachedExeName(s.pid);
            if (exe.empty() || !IsContentApp(exe) || IsTargetProcess(s.pid)) continue;
            bool known = false;
            for (const std::wstring& c : candidates)
                if (EqualsNoCase(c, exe)) known = true;
            if (!known) candidates.push_back(std::move(exe));
        }
    }
    if (candidates.empty()) return false;

    // A call keeps the microphone open in the same app: such an app does not count.
    for (auto& dev : impl_->CaptureDevices()) {
        // Nothing left to rule out: the remaining capture devices are not enumerated.
        if (candidates.empty()) break;
        for (auto& s : impl_->SessionsOf(dev, false, true, false)) {
            if (candidates.empty()) break;
            AudioSessionState st = AudioSessionStateInactive;
            if (s.pid == 0 || FAILED(s.ctrl->GetState(&st)) || st != AudioSessionStateActive) continue;
            std::wstring exe = impl_->CachedExeName(s.pid);
            for (auto it = candidates.begin(); it != candidates.end();) {
                if (EqualsNoCase(*it, exe)) it = candidates.erase(it);
                else ++it;
            }
        }
    }
    if (candidates.empty()) return false;
    if (exeName) *exeName = candidates.front();
    return true;
}

bool AudioControl::HasAppliedSessions() const {
    for (auto& e : impl_->entries)
        if (e->applied) return true;
    return false;
}

void AudioControl::WatchSessions() {
    impl_->deviceFlags->postQueued = false;
    impl_->Prune();
    if (impl_->stateUnread) LoadStateFile(nullptr, 1);
    else impl_->ResolvePending();
    impl_->RegisterDeviceNotifications();
    for (auto& dev : impl_->Devices())
        for (auto& s : impl_->SessionsOf(dev, true)) impl_->GetOrAdd(dev.id, s);
}

void AudioControl::UnwatchSessions() {
    for (auto& e : impl_->entries) impl_->ReleaseEntry(*e);
    impl_->entries.clear();
}

bool AudioControl::RestoreUnsafe() {
    bool allRestored = true;
    for (int i = 0; i < kMaxCrashSlots; ++i) {
        CrashSlot& s = impl_->slots[i];
        ISimpleAudioVolume* vol = std::atomic_ref<ISimpleAudioVolume*>(s.vol).load();
        if (!vol) continue;
        // Write only while the session still reads what AdMutify applied. The callback's verdict can be late in both
        // directions, so it only counts for a session that cannot be read.
        Cur cur = CompareApplied(vol, s.mode, s.appliedVolume);
        if (cur == Cur::Unreadable && s.ev && s.ev->userChanged) continue;
        if (cur == Cur::Changed && s.mode == Mode::Lower) cur = CompareApplied(vol, s.mode, s.previousVolume);
        if (cur == Cur::Changed) continue;
        HRESULT hr = s.mode == Mode::Mute ? vol->SetMute(s.mute, &kAdMutifyEventContext)
                                          : vol->SetMasterVolume(s.volume, &kAdMutifyEventContext);
        if (FAILED(hr)) allRestored = false;
    }
    // The crash handler never rewrites files: pending records stay on disk for the next start, and so does
    // the record of a session that could not be restored here.
    const bool clean = allRestored && !impl_->crashSlotsFull && impl_->pending.empty() && !impl_->stateUnread &&
                       !impl_->switching;
    if (clean && impl_->statePath[0]) DeleteFileW(impl_->statePath);
    return clean;
}

void SetSwitchHookForTests(void (*hook)()) { g_switchHook = hook; }

bool RestoreAudioUnsafe() {
    AudioControl* active = g_active.load();
    return active ? active->RestoreUnsafe() : true;
}
