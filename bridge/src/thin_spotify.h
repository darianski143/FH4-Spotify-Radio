// Spotify "thin client": the Web Playback SDK in a hidden WebView2.
//
// Used instead of librespot when the user registered their own Spotify
// developer app (custom Client ID). Spotify streams through its official web
// player, so there is no AES_KEY_ERROR, and the device shows up in Spotify
// Connect like any web player.
//
//   WebView2 (hidden window, own STA thread)
//     -> https://fh4radio.thin/player.html  (local folder, secure context)
//     -> Spotify Web Playback SDK  (device "FH4 Radio")
//   WASAPI process loopback (browser process tree only)
//     -> float32 44.1 kHz stereo -> gain -> s16 -> FmodInject::feed_pcm_s16
//
// The browser's own output is attenuated through its audio session volume so
// the user only hears Spotify through the in-game station. Process loopback
// captures after the session volume, so the capture is scaled back up by the
// same factor (float capture keeps the precision). Some audio "enhancement"
// APOs (Nahimic, Sonic Studio...) gate very quiet streams; when Spotify plays
// but nothing is captured the attenuation is relaxed step by step and the log
// says so.

#pragma once

#include "librespot.h"
#include "spotify_oauth.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace bridge {

class BridgeStateStore;

class ThinSpotify {
public:
    // `data_dir` is <game>/spotify-radio. WebView2Loader.dll is loaded from
    // there; the page, token and WebView2 profile live under it.
    ThinSpotify(std::filesystem::path data_dir, std::string device_name);
    ~ThinSpotify();

    ThinSpotify(const ThinSpotify&) = delete;
    ThinSpotify& operator=(const ThinSpotify&) = delete;

    void set_state_store(BridgeStateStore* s) { state_store_ = s; }

    // Thin mode is on while a custom developer Client ID is configured.
    static bool enabled();

    // Start/stop the hidden player. start() without a stored token only marks
    // the source active; the player launches as soon as a login arrives.
    void start();
    void stop();

    // New tokens from the OAuth redirect (developer app login).
    bool authenticate(const spotify_oauth::TokenSet& tokens);

    bool has_token() const;
    bool is_connected() const { return ready_.load(); }
    bool is_playing() const { return playing_.load(); }
    std::string device_id() const;
    LibrespotPlayer::LastTrack last_track() const;
    std::optional<uint32_t> current_position_ms() const;

    void pause();
    void resume();
    void resume_rewound(uint32_t rewind_ms);
    bool seek(uint32_t position_ms);
    bool next_track();
    bool previous_track();
    void set_pcm_enabled(bool enabled) { pcm_enabled_.store(enabled); }

private:
    void ui_thread_fn();
    void capture_thread_fn();
    void token_thread_fn();
    void post_script(std::string js);
    void on_web_message(const std::string& json);
    void push_token_to_page();
    void load_token();
    void save_token();
    void publish_connection();
    void launch_locked();
    void stop_locked();
    void run_script_queue();
    friend struct ThinWnd;

    std::filesystem::path data_dir_;
    std::string device_name_;
    BridgeStateStore* state_store_ = nullptr;

    std::mutex lifecycle_mtx_;
    bool active_ = false;              // source selected by the user
    std::atomic<bool> running_{false}; // player threads alive
    std::thread ui_thread_;
    std::thread capture_thread_;
    std::thread token_thread_;
    std::condition_variable token_cv_;
    std::mutex token_wait_mtx_;

    mutable std::mutex token_mtx_;
    spotify_oauth::TokenSet tokens_;

    std::mutex script_mtx_;
    std::deque<std::string> scripts_;
    std::atomic<void*> hwnd_{nullptr};
    void* webview_ = nullptr;  // ICoreWebView2*, UI thread only
    std::atomic<bool> token_requested_{false};
    std::atomic<uint32_t> browser_pid_{0};

    std::atomic<bool> ready_{false};
    std::atomic<bool> playing_{false};
    std::atomic<bool> pcm_enabled_{true};
    mutable std::mutex state_mtx_;
    std::string device_id_;
    LibrespotPlayer::LastTrack track_;
    uint32_t position_ms_ = 0;
    std::chrono::steady_clock::time_point position_at_{};

    // Capture diagnostics.
    std::atomic<uint64_t> captured_frames_{0};
    std::atomic<uint64_t> audible_frames_{0};
};

} // namespace bridge
