#include "media_session.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>

#include <algorithm>
#include <cwctype>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "crash.h"
#include "util.h"

namespace {

bool ContainsNoCase(std::wstring_view hay, std::wstring_view needle) {
    if (needle.empty() || hay.size() < needle.size()) return false;
    for (size_t i = 0; i + needle.size() <= hay.size(); ++i)
        if (EqualsNoCase(hay.substr(i, needle.size()), needle)) return true;
    return false;
}

// Spotify shows a bare dash as the window title of an unnamed spot; no song or episode is titled like that.
bool IsDashOnly(std::wstring_view title) {
    const std::wstring_view t = Trim(title);
    if (t.empty()) return false;
    for (wchar_t c : t)
        if (c != L'-' && c != L'\x2013' && c != L'\x2014') return false;
    return true;
}

}  // namespace

bool IsAdTrack(const MediaTrack& t) {
    return t.valid && t.trackNumber == 0 && t.album.empty() && !t.nextEnabled && !t.prevEnabled;
}

bool TrackMatchesTitle(const MediaTrack& t, std::wstring_view windowTitle) {
    // A track without a title cannot vouch for any window title.
    if (!t.valid || t.title.empty()) return false;
    // Spotify keeps stray spaces in session fields (a spot titled "Good Food für deinen Alltag " in both places);
    // comparing them untrimmed held such an ad audible for the whole settle time.
    const std::wstring_view title = Trim(windowTitle);
    const std::wstring trackTitle(Trim(t.title));
    if (trackTitle.empty()) return false;
    if (title == trackTitle) return true;
    const std::wstring artist(Trim(t.artist));
    return !artist.empty() && title == artist + L" - " + trackTitle;
}

bool IsContentTrack(const MediaTrack& t) { return t.valid && !t.album.empty(); }

bool PauseRulesOutAd(const MediaTrack& t, AdState current) { return t.valid && t.paused && current != AdState::Ad; }

TitleKind MergeMediaTrack(TitleKind kind, AdState current, const MediaTrack& t, std::wstring_view windowTitle,
                          uint64_t msSinceTitleChange) {
    if (!t.valid) return kind;
    const bool matches = TrackMatchesTitle(t, windowTitle);
    if (matches && IsAdTrack(t)) return TitleKind::Ad;
    // At the start of a spot Spotify still offers previous from the track before, often until the spot ends.
    // Where the title already points to an ad that is not asked, so the mute does not wait for the title debounce;
    // a song-like title keeps the strict check (a local file without album tags at the end of the queue).
    if (kind != TitleKind::Music && matches && t.trackNumber == 0 && t.album.empty() && !t.nextEnabled)
        return TitleKind::Ad;
    // A title without " - " reads as an ad, but podcast episodes look like that too; the session shows them with
    // their show as album, which a Spotify spot never has.
    if (kind == TitleKind::Ad && matches && IsContentTrack(t)) return TitleKind::Music;
    // Such a title is not muted before the session has caught up with it, so an episode start does not dip.
    if (kind == TitleKind::Ad && current != AdState::Ad && !matches && msSinceTitleChange < kMediaSettleMs &&
        !IsDashOnly(windowTitle))
        return TitleKind::Music;
    if (kind == TitleKind::Music && current == AdState::Ad && !matches && msSinceTitleChange < kMediaSettleMs)
        return TitleKind::Ad;
    // Inside an ad break Spotify can flash the next song for a moment, title and session both, with skip controls
    // still off; a song that has really started turns them on. Holding for the settle time bridges the flash.
    if (kind == TitleKind::Music && current == AdState::Ad && matches && !t.nextEnabled && !t.prevEnabled &&
        msSinceTitleChange < kMediaSettleMs)
        return TitleKind::Ad;
    return kind;
}

namespace wmc = winrt::Windows::Media::Control;

constexpr DWORD kRequestRetryMs = 2000;
constexpr DWORD kRequestRetryMaxMs = 5 * 60 * 1000;
constexpr DWORD kManagerQuietMs = 60 * 1000;

struct MediaSession::Impl {
    struct Watched {
        wmc::GlobalSystemMediaTransportControlsSession session{nullptr};
        winrt::event_token props{};
        winrt::event_token playback{};
    };

    HWND notify = nullptr;
    UINT message = 0;
    std::thread thread;
    // Shared with the event handlers: one may still run after it was revoked.
    std::shared_ptr<void> wake;
    HANDLE stop = nullptr;
    mutable std::mutex mutex;
    MediaTrack snapshot;
    bool failureLogged = false;

    Impl() {
        if (HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr)) wake.reset(event, CloseHandle);
        stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    ~Impl() {
        if (stop) CloseHandle(stop);
    }

    void LogFailure(int32_t hr) {
        if (failureLogged) return;
        failureLogged = true;
        Log("media_session_unavailable hr=0x%08lx", static_cast<unsigned long>(hr));
    }

    void Publish(const MediaTrack& t) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (snapshot == t) return;
            snapshot = t;
        }
        PostMessageW(notify, message, 0, 0);
    }

    static bool IsSpotify(const wmc::GlobalSystemMediaTransportControlsSession& s) {
        return ContainsNoCase(std::wstring_view(s.SourceAppUserModelId()), L"spotify");
    }

    static MediaTrack Read(const wmc::GlobalSystemMediaTransportControlsSession& s) {
        MediaTrack t;
        // Both calls may hand back null while a session is going away; calling into null would crash.
        auto op = s.TryGetMediaPropertiesAsync();
        if (!op) return t;
        auto props = op.get();
        auto info = s.GetPlaybackInfo();
        wmc::GlobalSystemMediaTransportControlsSessionPlaybackControls controls{nullptr};
        if (info) controls = info.Controls();
        if (!props || !controls) return t;
        t.title = props.Title().c_str();
        t.artist = props.Artist().c_str();
        t.album = props.AlbumTitle().c_str();
        t.trackNumber = static_cast<uint32_t>(props.TrackNumber());
        t.nextEnabled = controls.IsNextEnabled();
        t.prevEnabled = controls.IsPreviousEnabled();
        const auto status = info.PlaybackStatus();
        t.paused = status == wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Paused ||
                   status == wmc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Stopped;
        t.valid = true;
        return t;
    }

    static void Unwatch(Watched& w) {
        // Each handler is revoked on its own: a failure on the first must not leave the second behind.
        if (w.session) {
            try {
                if (w.props) w.session.MediaPropertiesChanged(w.props);
            } catch (...) {
            }
            try {
                if (w.playback) w.session.PlaybackInfoChanged(w.playback);
            } catch (...) {
            }
        }
        w.session = nullptr;
    }

    void Refresh(const wmc::GlobalSystemMediaTransportControlsSessionManager& manager, std::vector<Watched>& watched) {
        const auto poke = [event = wake](auto&&, auto&&) { SetEvent(event.get()); };
        std::vector<wmc::GlobalSystemMediaTransportControlsSession> spotify;
        if (auto sessions = manager.GetSessions())
            for (auto const& s : sessions) {
                // A session that is just ending must not hide the others.
                try {
                    if (s && IsSpotify(s)) spotify.push_back(s);
                } catch (const winrt::hresult_error& e) {
                    LogFailure(e.code());
                }
            }

        // Drop watches of sessions that are gone, add the new ones.
        for (size_t i = watched.size(); i-- > 0;) {
            bool still = false;
            for (auto const& s : spotify)
                if (s == watched[i].session) still = true;
            if (!still) {
                Unwatch(watched[i]);
                watched.erase(watched.begin() + static_cast<std::ptrdiff_t>(i));
            }
        }
        for (auto const& s : spotify) {
            auto w = std::find_if(watched.begin(), watched.end(), [&](const Watched& known) { return known.session == s; });
            if (w == watched.end()) {
                watched.push_back(Watched{s});
                w = watched.end() - 1;
            }
            // A registration that failed is tried again at the next refresh.
            try {
                if (!w->props) w->props = s.MediaPropertiesChanged(poke);
                if (!w->playback) w->playback = s.PlaybackInfoChanged(poke);
            } catch (const winrt::hresult_error& e) {
                LogFailure(e.code());
            }
        }

        if (spotify.empty()) {
            Publish(MediaTrack{});
            return;
        }
        // Prefer the system's current session when it is Spotify's.
        wmc::GlobalSystemMediaTransportControlsSession pick = spotify.front();
        // Another app's session that is just ending must not hide Spotify's.
        try {
            if (auto cur = manager.GetCurrentSession(); cur && IsSpotify(cur)) pick = cur;
        } catch (const winrt::hresult_error& e) {
            LogFailure(e.code());
        }
        Publish(Read(pick));
    }

    void Run() {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
        } catch (const winrt::hresult_error& e) {
            LogFailure(e.code());
            return;
        } catch (...) {
            LogFailure(static_cast<int32_t>(E_FAIL));
            return;
        }
        while (WatchService()) {
        }
        winrt::uninit_apartment();
    }

    // The media service was restarted or is gone.
    static bool ServiceLost(int32_t hr) {
        return hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE) || hr == HRESULT_FROM_WIN32(RPC_S_CALL_FAILED) ||
               hr == RPC_E_DISCONNECTED || hr == RPC_E_SERVER_DIED || hr == RPC_E_SERVER_DIED_DNE;
    }

    // Watches the sessions until the stop (false) or until a new manager is due (true). After a restart of the media
    // service the old manager goes on answering from memory and sends no event, so a quiet one is replaced now and then.
    bool WatchService() {
        std::vector<Watched> watched;
        wmc::GlobalSystemMediaTransportControlsSessionManager manager{nullptr};
        winrt::event_token sessionsToken{};
        // Right after signing in the media service may not answer yet: ask again, less and less often.
        for (DWORD wait = kRequestRetryMs;; wait = std::min(wait * 2, kRequestRetryMaxMs)) {
            try {
                manager = wmc::GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
                if (manager) sessionsToken = manager.SessionsChanged([event = wake](auto&&, auto&&) { SetEvent(event.get()); });
            } catch (const winrt::hresult_error& e) {
                LogFailure(e.code());
                manager = nullptr;
            } catch (const std::exception&) {
                LogFailure(static_cast<int32_t>(E_FAIL));
                manager = nullptr;
            }
            // No service, no track: an old one must not go on deciding about ads.
            if (!manager) Publish(MediaTrack{});
            if (manager || WaitForSingleObject(stop, wait) != WAIT_TIMEOUT) break;
        }

        const HANDLE handles[2] = {stop, wake.get()};
        bool first = true;
        bool renew = false;
        while (manager && !renew) {
            // A stop that came in while the manager was requested must not start another blocking read.
            if (WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) break;
            if (!first) {
                const DWORD w = WaitForMultipleObjects(2, handles, FALSE, kManagerQuietMs);
                renew = w == WAIT_TIMEOUT;
                if (w != WAIT_OBJECT_0 + 1) break;
            }
            first = false;
            try {
                Refresh(manager, watched);
            } catch (const winrt::hresult_error& e) {
                LogFailure(e.code());
                Publish(MediaTrack{});
                if (ServiceLost(e.code())) {
                    WaitForSingleObject(stop, kRequestRetryMs);
                    renew = true;
                }
            } catch (const std::exception&) {
                LogFailure(static_cast<int32_t>(E_FAIL));
                Publish(MediaTrack{});
            }
        }

        for (Watched& w : watched) Unwatch(w);
        watched.clear();
        if (manager) {
            try {
                manager.SessionsChanged(sessionsToken);
            } catch (...) {
            }
        }
        return renew && WaitForSingleObject(stop, 0) != WAIT_OBJECT_0;
    }
};

MediaSession::MediaSession() : impl_(std::make_unique<Impl>()) {}

MediaSession::~MediaSession() { Stop(); }

void MediaSession::Start(HWND notify, UINT message) {
    if (impl_->thread.joinable() || !impl_->wake || !impl_->stop) return;
    impl_->notify = notify;
    impl_->message = message;
    ResetEvent(impl_->stop);
    Impl* impl = impl_.get();
    impl->thread = std::thread([impl] {
        try {
            impl->Run();
        } catch (...) {
            Log("media_session thread_failed");
        }
    });
}

void MediaSession::Stop() {
    if (!impl_->thread.joinable()) return;
    SetEvent(impl_->stop);
    // A media session call can hang inside the system; shutdown must still go on to restore the volume. A thread
    // that does not end in time is left behind together with its state, which lives until the process ends.
    if (WaitForSingleObject(impl_->thread.native_handle(), kStopWaitMs) != WAIT_OBJECT_0) {
        Log("media_session_stop_timeout");
        impl_->thread.detach();
        static_cast<void>(impl_.release());
        impl_ = std::make_unique<Impl>();
        return;
    }
    impl_->thread.join();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->snapshot = MediaTrack{};
}

MediaTrack MediaSession::Snapshot() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->snapshot;
}
