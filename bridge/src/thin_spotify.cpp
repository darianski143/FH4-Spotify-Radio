#include "thin_spotify.h"

#include "bridge_state.h"
#include "fmod_inject.h"
#include "log_file.h"

#include <windows.h>
#include <objbase.h>
#include <wincrypt.h>
#include <tlhelp32.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <wrl.h>
#include <wrl/implements.h>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <set>
#include <sstream>
#include <vector>

#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "mmdevapi.lib")
#pragma comment(lib, "ole32.lib")

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;

namespace bridge {

namespace {

constexpr UINT kMsgRunScripts = WM_APP + 1;
constexpr UINT kMsgShutdown   = WM_APP + 2;
constexpr const wchar_t* kWndClass = L"SpotifyRadioThinClient";
constexpr const wchar_t* kVirtualHost = L"spotify-radio.thin";

// ---------------------------------------------------------------- helpers

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string narrow(const wchar_t* w) {
    if (!w || !*w) return {};
    int n = ::WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, 0);
    if (n > 1) ::WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::string hr_str(HRESULT hr) {
    char buf[16];
    snprintf(buf, sizeof(buf), "0x%08lX", (unsigned long)hr);
    return buf;
}

std::string js_quote(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        switch (c) {
        case '"':  o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '<':  o += "\\u003c"; break;
        default:
            if (c < 0x20) {
                char b[8];
                snprintf(b, sizeof(b), "\\u%04x", c);
                o += b;
            } else {
                o.push_back((char)c);
            }
        }
    }
    return o + "\"";
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back((char)cp);
    } else if (cp < 0x800) {
        out.push_back((char)(0xC0 | (cp >> 6)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back((char)(0xE0 | (cp >> 12)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        out.push_back((char)(0xF0 | (cp >> 18)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
}

// Flat JSON objects only (the page posts one level of keys).
size_t json_value_pos(const std::string& j, const char* key) {
    std::string needle = std::string("\"") + key + "\":";
    size_t k = j.find(needle);
    return k == std::string::npos ? k : k + needle.size();
}

std::string json_str(const std::string& j, const char* key) {
    size_t p = json_value_pos(j, key);
    if (p == std::string::npos || p >= j.size() || j[p] != '"') return {};
    std::string out;
    for (size_t i = p + 1; i < j.size(); ++i) {
        char c = j[i];
        if (c == '"') break;
        if (c != '\\' || i + 1 >= j.size()) { out.push_back(c); continue; }
        char e = j[++i];
        switch (e) {
        case 'n': out.push_back('\n'); break;
        case 't': out.push_back('\t'); break;
        case 'r': break;
        case 'b': case 'f': break;
        case 'u': {
            if (i + 4 >= j.size()) break;
            uint32_t cp = std::stoul(j.substr(i + 1, 4), nullptr, 16);
            i += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < j.size() &&
                j[i + 1] == '\\' && j[i + 2] == 'u') {
                uint32_t lo = std::stoul(j.substr(i + 3, 4), nullptr, 16);
                if (lo >= 0xDC00 && lo < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    i += 6;
                }
            }
            append_utf8(out, cp);
            break;
        }
        default: out.push_back(e);
        }
    }
    return out;
}

double json_num(const std::string& j, const char* key, double def = 0) {
    size_t p = json_value_pos(j, key);
    if (p == std::string::npos) return def;
    try { return std::stod(j.substr(p, 32)); } catch (...) { return def; }
}

bool json_bool(const std::string& j, const char* key) {
    size_t p = json_value_pos(j, key);
    return p != std::string::npos && j.compare(p, 4, "true") == 0;
}

// ---------------------------------------------------------------- DPAPI

bool dpapi_protect(const std::string& in, std::string& out) {
    DATA_BLOB a{(DWORD)in.size(), (BYTE*)in.data()}, b{};
    if (!::CryptProtectData(&a, L"spotify-radio", nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &b)) return false;
    out.assign((char*)b.pbData, b.cbData);
    ::LocalFree(b.pbData);
    return true;
}

bool dpapi_unprotect(const std::string& in, std::string& out) {
    DATA_BLOB a{(DWORD)in.size(), (BYTE*)in.data()}, b{};
    if (!::CryptUnprotectData(&a, nullptr, nullptr, nullptr, nullptr,
                              CRYPTPROTECT_UI_FORBIDDEN, &b)) return false;
    out.assign((char*)b.pbData, b.cbData);
    ::LocalFree(b.pbData);
    return true;
}

// ---------------------------------------------------------------- page

const char* kPlayerHtml = R"HTML(<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>Spotify Radio thin client</title></head>
<body>
<script>
(function () {
  const host = window.chrome && window.chrome.webview;
  function post(o) { try { host.postMessage(JSON.stringify(o)); } catch (e) {} }
  window.addEventListener('error', e => post({type:'error', kind:'script', message:String(e.message)}));
  window.addEventListener('unhandledrejection', e => post({type:'error', kind:'promise', message:String(e.reason)}));

  let waiters = [];
  window.__srSetToken = function (t) {
    const w = waiters; waiters = [];
    w.forEach(cb => { try { cb(t); } catch (e) {} });
  };

  let player = null;
  let last = '';
  function report(s) {
    let o;
    if (!s) {
      o = {type:'state', active:false};
    } else {
      const t = s.track_window && s.track_window.current_track;
      o = {type:'state', active:true, paused:!!s.paused,
           position:s.position|0, duration:s.duration|0,
           uri: t ? String(t.uri) : '',
           title: t ? String(t.name) : '',
           artist: t && t.artists ? t.artists.map(a => a.name).join(', ') : '',
           album: t && t.album ? String(t.album.name) : ''};
    }
    const key = JSON.stringify(o);
    if (key !== last || (o.active && !o.paused)) { last = key; post(o); }
  }

  const ks = [{initDataTypes:['cenc'], audioCapabilities:[{contentType:'audio/mp4; codecs="mp4a.40.2"'}]}];
  if (navigator.requestMediaKeySystemAccess) {
    navigator.requestMediaKeySystemAccess('com.widevine.alpha', ks)
      .then(() => post({type:'log', message:'EME Widevine available'}),
            e => post({type:'log', message:'EME Widevine NOT available: ' + e}));
  } else {
    post({type:'log', message:'EME API missing (not a secure context?)'});
  }

  window.onSpotifyWebPlaybackSDKReady = function () {
    player = new Spotify.Player({
      name: __DEVICE_NAME__,
      getOAuthToken: cb => { waiters.push(cb); post({type:'needToken'}); },
      volume: 1.0
    });
    player.addListener('ready', ({device_id}) => post({type:'ready', device_id}));
    player.addListener('not_ready', ({device_id}) => post({type:'not_ready', device_id}));
    ['initialization_error', 'authentication_error', 'account_error', 'playback_error']
      .forEach(ev => player.addListener(ev, ({message}) =>
        post({type:'error', kind:ev, message:String(message)})));
    player.addListener('player_state_changed', report);
    player.connect().then(ok => post({type:'log', message:'player.connect() -> ' + ok}));
    try { player.activateElement(); } catch (e) {}
    setInterval(() => { if (player) player.getCurrentState().then(report); }, 1000);
  };

  window.__srCmd = function (cmd, arg) {
    if (!player) return;
    switch (cmd) {
      case 'pause': player.pause(); break;
      case 'resume': player.resume(); break;
      case 'next': player.nextTrack(); break;
      case 'previous': player.previousTrack(); break;
      case 'seek': player.seek(arg|0); break;
      case 'rewind':
        player.getCurrentState().then(s => {
          const p = s ? Math.max(0, (s.position|0) - (arg|0)) : 0;
          player.seek(p).then(() => player.resume());
        });
        break;
    }
  };
  post({type:'hello'});
})();
</script>
<script src="https://sdk.scdn.co/spotify-player.js"></script>
</body></html>
)HTML";

// ---------------------------------------------------------------- audio

std::set<DWORD> process_tree(DWORD root) {
    std::set<DWORD> tree{root};
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return tree;
    std::vector<std::pair<DWORD, DWORD>> all;  // pid, parent
    PROCESSENTRY32W pe{sizeof(pe)};
    if (::Process32FirstW(snap, &pe)) {
        do { all.emplace_back(pe.th32ProcessID, pe.th32ParentProcessID); }
        while (::Process32NextW(snap, &pe));
    }
    ::CloseHandle(snap);
    bool grew = true;
    while (grew) {
        grew = false;
        for (auto& [pid, parent] : all) {
            if (tree.count(parent) && !tree.count(pid)) {
                tree.insert(pid);
                grew = true;
            }
        }
    }
    return tree;
}

// Set the volume of every audio session owned by `tree` on every active
// render endpoint. Returns how many sessions matched.
int set_tree_session_volume(const std::set<DWORD>& tree, float volume, bool mute) {
    int matched = 0;
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  IID_PPV_ARGS(&en)))) return 0;
    ComPtr<IMMDeviceCollection> devs;
    if (FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devs))) return 0;
    UINT ndev = 0;
    devs->GetCount(&ndev);
    for (UINT d = 0; d < ndev; ++d) {
        ComPtr<IMMDevice> dev;
        if (FAILED(devs->Item(d, &dev))) continue;
        ComPtr<IAudioSessionManager2> mgr;
        if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                 (void**)mgr.GetAddressOf()))) continue;
        ComPtr<IAudioSessionEnumerator> se;
        if (FAILED(mgr->GetSessionEnumerator(&se))) continue;
        int n = 0;
        se->GetCount(&n);
        for (int i = 0; i < n; ++i) {
            ComPtr<IAudioSessionControl> c;
            if (FAILED(se->GetSession(i, &c))) continue;
            ComPtr<IAudioSessionControl2> c2;
            if (FAILED(c.As(&c2))) continue;
            DWORD pid = 0;
            if (c2->GetProcessId(&pid) != S_OK || !tree.count(pid)) continue;
            ComPtr<ISimpleAudioVolume> vol;
            if (FAILED(c.As(&vol))) continue;
            ++matched;
            float cur = 1.0f;
            vol->GetMasterVolume(&cur);
            if (std::fabs(cur - volume) > 1e-6f) vol->SetMasterVolume(volume, nullptr);
            BOOL m = FALSE;
            vol->GetMute(&m);
            if ((m != FALSE) != mute) vol->SetMute(mute ? TRUE : FALSE, nullptr);
        }
    }
    return matched;
}

class ActivateHandler
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          Microsoft::WRL::FtmBase, IActivateAudioInterfaceCompletionHandler> {
public:
    HANDLE done = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~ActivateHandler() { ::CloseHandle(done); }
    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation*) override {
        ::SetEvent(done);
        return S_OK;
    }
};

struct AudioMode {
    enum Kind { Attenuate, Mute, None } kind = Attenuate;
    double db = -60.0;
};

AudioMode read_audio_mode(const std::filesystem::path& file) {
    AudioMode m;
    std::ifstream f(file);
    std::string word;
    if (!(f >> word)) return m;
    std::transform(word.begin(), word.end(), word.begin(), ::tolower);
    if (word == "none" || word == "off") m.kind = AudioMode::None;
    else if (word == "mute") m.kind = AudioMode::Mute;
    double db;
    if (m.kind == AudioMode::Attenuate && (f >> db) && db < 0 && db >= -100) m.db = db;
    return m;
}

bool service_running(const wchar_t* name) {
    SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    bool running = false;
    if (SC_HANDLE svc = ::OpenServiceW(scm, name, SERVICE_QUERY_STATUS)) {
        SERVICE_STATUS st{};
        running = ::QueryServiceStatus(svc, &st) && st.dwCurrentState == SERVICE_RUNNING;
        ::CloseServiceHandle(svc);
    }
    ::CloseServiceHandle(scm);
    return running;
}

LRESULT CALLBACK thin_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

} // namespace

// Friend shim so the window procedure can reach private members.
struct ThinWnd {
    static void run_scripts(ThinSpotify* t) { t->run_script_queue(); }
    static bool running(ThinSpotify* t) { return t->running_.load(); }
};

namespace {
LRESULT CALLBACK thin_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<ThinSpotify*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case kMsgRunScripts:
        if (self) ThinWnd::run_scripts(self);
        return 0;
    case kMsgShutdown:
        ::DestroyWindow(hwnd);
        return 0;
    case WM_TIMER:
        if (self && !ThinWnd::running(self)) ::DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

// ================================================================ ThinSpotify

ThinSpotify::ThinSpotify(std::filesystem::path data_dir, std::string device_name)
    : data_dir_(std::move(data_dir)), device_name_(std::move(device_name)) {
    load_token();
}

ThinSpotify::~ThinSpotify() {
    stop();
}

bool ThinSpotify::enabled() {
    return spotify_oauth::using_custom_client_id();
}

bool ThinSpotify::has_token() const {
    std::lock_guard lk(token_mtx_);
    return !tokens_.refresh_token.empty() &&
           tokens_.client_id == spotify_oauth::client_id();
}

std::string ThinSpotify::device_id() const {
    std::lock_guard lk(state_mtx_);
    return device_id_;
}

LibrespotPlayer::LastTrack ThinSpotify::last_track() const {
    std::lock_guard lk(state_mtx_);
    return track_;
}

std::optional<uint32_t> ThinSpotify::current_position_ms() const {
    if (!ready_.load()) return std::nullopt;
    std::lock_guard lk(state_mtx_);
    if (track_.uri.empty()) return std::nullopt;
    uint64_t pos = position_ms_;
    if (playing_.load()) {
        pos += std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - position_at_).count();
    }
    if (track_.duration_ms && pos > track_.duration_ms) pos = track_.duration_ms;
    return (uint32_t)pos;
}

void ThinSpotify::load_token() {
    std::ifstream f(data_dir_ / "thin" / "token.bin", std::ios::binary);
    if (!f) return;
    std::string enc((std::istreambuf_iterator<char>(f)), {});
    std::string plain;
    if (!dpapi_unprotect(enc, plain)) {
        log::warn("[thin] stored Spotify token could not be decrypted; log in again");
        return;
    }
    std::istringstream in(plain);
    std::string ver, exp;
    spotify_oauth::TokenSet t;
    std::getline(in, ver);
    std::getline(in, t.client_id);
    std::getline(in, t.refresh_token);
    std::getline(in, t.access_token);
    std::getline(in, exp);
    if (ver != "v1" || t.refresh_token.empty()) return;
    try { t.expires_at_unix = std::stoll(exp); } catch (...) { t.expires_at_unix = 0; }
    std::lock_guard lk(token_mtx_);
    tokens_ = t;
}

void ThinSpotify::save_token() {
    std::string plain;
    {
        std::lock_guard lk(token_mtx_);
        plain = "v1\n" + tokens_.client_id + "\n" + tokens_.refresh_token + "\n" +
                tokens_.access_token + "\n" + std::to_string(tokens_.expires_at_unix) + "\n";
    }
    std::string enc;
    if (!dpapi_protect(plain, enc)) {
        log::warn("[thin] could not encrypt the Spotify token; it will not be remembered");
        return;
    }
    std::error_code ec;
    std::filesystem::create_directories(data_dir_ / "thin", ec);
    std::ofstream f(data_dir_ / "thin" / "token.bin", std::ios::binary | std::ios::trunc);
    f.write(enc.data(), (std::streamsize)enc.size());
}

void ThinSpotify::publish_connection() {
    if (!state_store_) return;
    state_store_->set_spotify_connection(ready_.load(), has_token(), device_id());
    state_store_->set_spotify_playing(playing_.load());
}

bool ThinSpotify::authenticate(const spotify_oauth::TokenSet& tokens) {
    if (tokens.access_token.empty()) return false;
    if (tokens.refresh_token.empty()) {
        log::warn("[thin] login returned no refresh token; playback will stop when the "
                  "access token expires (~1h)");
    }
    {
        std::lock_guard lk(token_mtx_);
        tokens_ = tokens;
    }
    save_token();
    log::info("[thin] developer-app login stored; (re)starting the web player");
    std::lock_guard lk(lifecycle_mtx_);
    if (running_.load()) stop_locked();
    active_ = true;
    launch_locked();
    publish_connection();
    return true;
}

void ThinSpotify::start() {
    std::lock_guard lk(lifecycle_mtx_);
    active_ = true;
    if (!has_token()) {
        log::info("[thin] developer app configured but not logged in yet: use "
                  "\"Log in with Spotify\" in the web UI");
    }
    launch_locked();
    publish_connection();
}

void ThinSpotify::stop() {
    std::lock_guard lk(lifecycle_mtx_);
    active_ = false;
    stop_locked();
    publish_connection();
}

void ThinSpotify::launch_locked() {
    if (running_.load() || !active_ || !has_token()) return;
    running_ = true;
    ready_ = false;
    playing_ = false;
    browser_pid_ = 0;
    captured_frames_ = 0;
    audible_frames_ = 0;
    {
        std::lock_guard lk(script_mtx_);
        scripts_.clear();
    }
    if (service_running(L"NahimicService")) {
        log::warn("[thin] NahimicService is running. Audio enhancement APOs like Nahimic "
                  "can silence the captured Spotify audio; if Spotify plays but the "
                  "radio stays silent, disable audio enhancements for your output "
                  "device or stop NahimicService.");
    }
    ui_thread_ = std::thread([this] { ui_thread_fn(); });
    token_thread_ = std::thread([this] { token_thread_fn(); });
    capture_thread_ = std::thread([this] { capture_thread_fn(); });
}

void ThinSpotify::stop_locked() {
    if (!running_.exchange(false)) {
        if (ui_thread_.joinable()) ui_thread_.join();
        if (token_thread_.joinable()) token_thread_.join();
        if (capture_thread_.joinable()) capture_thread_.join();
        return;
    }
    token_cv_.notify_all();
    // Capture first: it restores the browser's session volume, which needs
    // the browser (and its audio session) still alive.
    if (capture_thread_.joinable()) capture_thread_.join();
    if (token_thread_.joinable()) token_thread_.join();
    if (HWND h = (HWND)hwnd_.load()) ::PostMessageW(h, kMsgShutdown, 0, 0);
    if (ui_thread_.joinable()) ui_thread_.join();
    ready_ = false;
    playing_ = false;
    log::info("[thin] web player stopped");
}

// ------------------------------------------------------------ commands

void ThinSpotify::post_script(std::string js) {
    {
        std::lock_guard lk(script_mtx_);
        scripts_.push_back(std::move(js));
    }
    if (HWND h = (HWND)hwnd_.load()) ::PostMessageW(h, kMsgRunScripts, 0, 0);
}

void ThinSpotify::run_script_queue() {
    auto* wv = static_cast<ICoreWebView2*>(webview_);
    std::deque<std::string> q;
    {
        std::lock_guard lk(script_mtx_);
        q.swap(scripts_);
    }
    if (!wv) return;
    for (auto& s : q) wv->ExecuteScript(widen(s).c_str(), nullptr);
}

void ThinSpotify::pause() {
    post_script("window.__srCmd&&__srCmd('pause')");
}

void ThinSpotify::resume() {
    post_script("window.__srCmd&&__srCmd('resume')");
}

void ThinSpotify::resume_rewound(uint32_t rewind_ms) {
    post_script("window.__srCmd&&__srCmd('rewind'," + std::to_string(rewind_ms) + ")");
}

bool ThinSpotify::seek(uint32_t position_ms) {
    if (!ready_) return false;
    post_script("window.__srCmd&&__srCmd('seek'," + std::to_string(position_ms) + ")");
    return true;
}

bool ThinSpotify::next_track() {
    if (!ready_) return false;
    post_script("window.__srCmd&&__srCmd('next')");
    return true;
}

bool ThinSpotify::previous_track() {
    if (!ready_) return false;
    post_script("window.__srCmd&&__srCmd('previous')");
    return true;
}

void ThinSpotify::push_token_to_page() {
    std::string at;
    {
        std::lock_guard lk(token_mtx_);
        at = tokens_.access_token;
    }
    if (!at.empty()) post_script("window.__srSetToken&&__srSetToken(" + js_quote(at) + ")");
}

// ------------------------------------------------------------ page events

void ThinSpotify::on_web_message(const std::string& j) {
    std::string type = json_str(j, "type");
    if (type == "needToken") {
        token_requested_ = true;
        token_cv_.notify_all();
    } else if (type == "hello") {
        log::info("[thin] player page loaded");
    } else if (type == "ready") {
        {
            std::lock_guard lk(state_mtx_);
            device_id_ = json_str(j, "device_id");
        }
        ready_ = true;
        log::info("[thin] Web Playback SDK ready: pick \"" + device_name_ +
                  "\" in Spotify Connect (phone or desktop app) to play on the radio");
        publish_connection();
    } else if (type == "not_ready") {
        ready_ = false;
        playing_ = false;
        log::warn("[thin] Web Playback SDK device went offline");
        publish_connection();
    } else if (type == "error") {
        std::string kind = json_str(j, "kind"), msg = json_str(j, "message");
        log::warn("[thin] " + kind + ": " + msg);
        if (kind == "account_error") {
            log::warn("[thin] Spotify says this account cannot use the Web Playback SDK "
                      "(Premium is required)");
        } else if (kind == "authentication_error") {
            token_requested_ = true;
            token_cv_.notify_all();
        }
    } else if (type == "log") {
        log::info("[thin] page: " + json_str(j, "message"));
    } else if (type == "state") {
        bool active = json_bool(j, "active");
        bool paused = json_bool(j, "paused");
        bool now_playing = active && !paused;
        std::string uri = json_str(j, "uri");
        bool changed = false;
        LibrespotPlayer::LastTrack snapshot;
        {
            std::lock_guard lk(state_mtx_);
            if (active) {
                position_ms_ = (uint32_t)json_num(j, "position");
                position_at_ = std::chrono::steady_clock::now();
                if (!uri.empty() && uri != track_.uri) {
                    changed = true;
                    track_ = {};
                    track_.uri = uri;
                    track_.title = json_str(j, "title");
                    track_.artist = json_str(j, "artist");
                    track_.album = json_str(j, "album");
                    track_.duration_ms = (uint32_t)json_num(j, "duration");
                    snapshot = track_;
                }
            }
        }
        if (changed) {
            log::info("[thin] TrackChange: " + snapshot.title + " - " + snapshot.artist);
            if (state_store_) {
                state_store_->set_track(snapshot.uri, snapshot.title, snapshot.artist,
                                        snapshot.album, snapshot.duration_ms);
            }
        }
        bool was = playing_.exchange(now_playing);
        if (was != now_playing) {
            if (state_store_) {
                state_store_->set_spotify_playing(now_playing);
                state_store_->set_spotify_transferred_away(!active);
            }
            log::info(std::string("[thin] playback ") +
                      (now_playing ? "playing" : active ? "paused" : "inactive (not on this device)"));
        }
    }
}

// ------------------------------------------------------------ UI thread

void ThinSpotify::ui_thread_fn() {
    using CreateEnvFn = HRESULT(STDAPICALLTYPE*)(
        PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
        ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    std::error_code ec;
    auto page_dir = data_dir_ / "thin";
    std::filesystem::create_directories(page_dir, ec);
    {
        std::string html = kPlayerHtml;
        auto pos = html.find("__DEVICE_NAME__");
        if (pos != std::string::npos) html.replace(pos, 15, js_quote(device_name_));
        std::ofstream f(page_dir / "player.html", std::ios::binary | std::ios::trunc);
        f << html;
    }

    HMODULE loader = ::LoadLibraryW((data_dir_ / "WebView2Loader.dll").c_str());
    if (!loader) loader = ::LoadLibraryW(L"WebView2Loader.dll");
    auto create = loader ? (CreateEnvFn)::GetProcAddress(
                               loader, "CreateCoreWebView2EnvironmentWithOptions")
                         : nullptr;
    if (!create) {
        log::error("[thin] WebView2Loader.dll missing from the spotify-radio folder; "
                   "the thin client cannot start");
        running_ = false;
        ::CoUninitialize();
        return;
    }

    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = thin_wndproc;
    wc.hInstance = hinst;
    wc.lpszClassName = kWndClass;
    ::RegisterClassW(&wc);

    while (running_.load()) {
        HWND hwnd = ::CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kWndClass,
                                      L"Spotify Radio", WS_POPUP, -32000, -32000, 640, 480,
                                      nullptr, nullptr, hinst, nullptr);
        if (!hwnd) {
            log::error("[thin] could not create the player window");
            break;
        }
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)this);
        ::SetTimer(hwnd, 1, 250, nullptr);
        hwnd_ = hwnd;

        ComPtr<ICoreWebView2Controller> controller;
        ComPtr<ICoreWebView2> webview;

        auto options = Make<CoreWebView2EnvironmentOptions>();
        options->put_AdditionalBrowserArguments(
            L"--autoplay-policy=no-user-gesture-required "
            L"--disable-background-media-suspend "
            L"--disable-renderer-backgrounding "
            L"--disable-background-timer-throttling "
            L"--disable-backgrounding-occluded-windows "
            L"--disable-features=CalculateNativeWinOcclusion");

        auto user_data = data_dir_ / "wv2";
        std::filesystem::create_directories(user_data, ec);
        std::wstring folder = page_dir.wstring();

        HRESULT hr = create(
            nullptr, user_data.c_str(), options.Get(),
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [&, hwnd](HRESULT r, ICoreWebView2Environment* env) -> HRESULT {
                    if (FAILED(r) || !env) {
                        log::error("[thin] WebView2 environment failed " + hr_str(r) +
                                   " (is the Microsoft Edge WebView2 Runtime installed?)");
                        ::PostMessageW(hwnd, kMsgShutdown, 0, 0);
                        return S_OK;
                    }
                    return env->CreateCoreWebView2Controller(
                        hwnd,
                        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                            [&, hwnd](HRESULT r2, ICoreWebView2Controller* c) -> HRESULT {
                                if (FAILED(r2) || !c) {
                                    log::error("[thin] WebView2 controller failed " +
                                               hr_str(r2));
                                    ::PostMessageW(hwnd, kMsgShutdown, 0, 0);
                                    return S_OK;
                                }
                                controller = c;
                                controller->get_CoreWebView2(&webview);
                                RECT rc{0, 0, 640, 480};
                                controller->put_Bounds(rc);
                                controller->put_IsVisible(TRUE);
                                webview_ = webview.Get();

                                UINT32 pid = 0;
                                webview->get_BrowserProcessId(&pid);
                                browser_pid_ = pid;
                                log::info("[thin] WebView2 started (browser pid " +
                                          std::to_string(pid) + ")");

                                ComPtr<ICoreWebView2Settings> st;
                                if (SUCCEEDED(webview->get_Settings(&st))) {
                                    st->put_AreDefaultContextMenusEnabled(FALSE);
                                    st->put_IsStatusBarEnabled(FALSE);
                                }
                                ComPtr<ICoreWebView2_3> wv3;
                                if (SUCCEEDED(webview.As(&wv3))) {
                                    wv3->SetVirtualHostNameToFolderMapping(
                                        kVirtualHost, folder.c_str(),
                                        COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                                }
                                EventRegistrationToken tok;
                                webview->add_WebMessageReceived(
                                    Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                        [this](ICoreWebView2*,
                                               ICoreWebView2WebMessageReceivedEventArgs* a)
                                            -> HRESULT {
                                            LPWSTR s = nullptr;
                                            if (SUCCEEDED(a->TryGetWebMessageAsString(&s)) && s) {
                                                on_web_message(narrow(s));
                                                ::CoTaskMemFree(s);
                                            }
                                            return S_OK;
                                        }).Get(),
                                    &tok);
                                webview->add_ProcessFailed(
                                    Callback<ICoreWebView2ProcessFailedEventHandler>(
                                        [hwnd](ICoreWebView2*,
                                               ICoreWebView2ProcessFailedEventArgs* a)
                                            -> HRESULT {
                                            COREWEBVIEW2_PROCESS_FAILED_KIND k{};
                                            a->get_ProcessFailedKind(&k);
                                            log::warn("[thin] WebView2 process failed (kind " +
                                                      std::to_string((int)k) + ")");
                                            ::PostMessageW(hwnd, kMsgShutdown, 0, 0);
                                            return S_OK;
                                        }).Get(),
                                    &tok);
                                std::wstring url = std::wstring(L"https://") + kVirtualHost +
                                                   L"/player.html";
                                webview->Navigate(url.c_str());
                                run_script_queue();
                                return S_OK;
                            }).Get());
                }).Get());
        if (FAILED(hr)) {
            log::error("[thin] CreateCoreWebView2EnvironmentWithOptions failed " + hr_str(hr) +
                       " (install the Microsoft Edge WebView2 Runtime)");
            ::DestroyWindow(hwnd);
        }

        MSG msg;
        while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }

        webview_ = nullptr;
        hwnd_ = nullptr;
        browser_pid_ = 0;
        ready_ = false;
        playing_ = false;
        publish_connection();
        if (controller) controller->Close();
        webview.Reset();
        controller.Reset();

        if (FAILED(hr)) break;
        // Restart after a crash; back off a little.
        for (int i = 0; i < 50 && running_.load(); ++i) ::Sleep(100);
        if (running_.load()) log::info("[thin] restarting the web player");
    }
    ::UnregisterClassW(kWndClass, hinst);
    ::CoUninitialize();
}

// ------------------------------------------------------------ token thread

void ThinSpotify::token_thread_fn() {
    while (running_.load()) {
        {
            std::unique_lock lk(token_wait_mtx_);
            token_cv_.wait_for(lk, std::chrono::seconds(30), [this] {
                return !running_.load() || token_requested_.load();
            });
        }
        if (!running_.load()) break;
        bool requested = token_requested_.exchange(false);
        spotify_oauth::TokenSet t;
        {
            std::lock_guard lk(token_mtx_);
            t = tokens_;
        }
        long long now = (long long)::time(nullptr);
        bool refreshed = false;
        if (t.expires_at_unix - now < 300 && !t.refresh_token.empty()) {
            std::string err;
            if (spotify_oauth::refresh(t, err)) {
                {
                    std::lock_guard lk(token_mtx_);
                    tokens_ = t;
                }
                save_token();
                refreshed = true;
                log::info("[thin] access token refreshed");
            } else {
                log::warn("[thin] token refresh failed: " + err);
                if (err.find("revoked") != std::string::npos ||
                    err.find("invalid") != std::string::npos) {
                    log::warn("[thin] log in again from the web UI");
                }
                std::unique_lock lk(token_wait_mtx_);
                token_cv_.wait_for(lk, std::chrono::seconds(15),
                                   [this] { return !running_.load(); });
                if (requested) token_requested_ = true;
                continue;
            }
        }
        if (requested || refreshed) push_token_to_page();
    }
}

// ------------------------------------------------------------ capture thread

void ThinSpotify::capture_thread_fn() {
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    const AudioMode mode = read_audio_mode(data_dir_ / "thin-audio.txt");
    // Attenuation ladder (dB). Starts at the configured level; relaxed when
    // Spotify plays but nothing is captured (APO gating very quiet streams).
    std::vector<double> ladder{mode.db};
    for (double step : {-40.0, -25.0, -12.0}) {
        if (step > ladder.back()) ladder.push_back(step);
    }
    size_t rung = 0;
    bool pre_volume_capture = false;
    std::set<DWORD> touched_tree;

    auto target_volume = [&]() -> float {
        if (mode.kind != AudioMode::Attenuate) return 1.0f;
        return (float)std::pow(10.0, ladder[rung] / 20.0);
    };

    while (running_.load()) {
        DWORD pid = browser_pid_.load();
        if (!pid) { ::Sleep(200); continue; }

        AUDIOCLIENT_ACTIVATION_PARAMS ap{};
        ap.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        ap.ProcessLoopbackParams.TargetProcessId = pid;
        ap.ProcessLoopbackParams.ProcessLoopbackMode =
            PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
        PROPVARIANT pv{};
        pv.vt = VT_BLOB;
        pv.blob.cbSize = sizeof(ap);
        pv.blob.pBlobData = reinterpret_cast<BYTE*>(&ap);

        auto handler = Make<ActivateHandler>();
        ComPtr<IActivateAudioInterfaceAsyncOperation> op;
        HRESULT hr = ::ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                                                   __uuidof(IAudioClient), &pv,
                                                   handler.Get(), &op);
        ComPtr<IAudioClient> client;
        if (SUCCEEDED(hr) && ::WaitForSingleObject(handler->done, 5000) == WAIT_OBJECT_0) {
            HRESULT act = E_FAIL;
            ComPtr<IUnknown> unk;
            op->GetActivateResult(&act, &unk);
            if (SUCCEEDED(act) && unk) unk.As(&client);
            hr = act;
        }
        if (!client) {
            log::warn("[thin] WASAPI process loopback activation failed " + hr_str(hr) +
                      "; retrying");
            for (int i = 0; i < 30 && running_.load(); ++i) ::Sleep(100);
            continue;
        }

        bool is_float = true;
        WAVEFORMATEX fmt{};
        fmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        fmt.nChannels = FmodInject::kPcmChannels;
        fmt.nSamplesPerSec = FmodInject::kPcmSampleRate;
        fmt.wBitsPerSample = 32;
        fmt.nBlockAlign = fmt.nChannels * fmt.wBitsPerSample / 8;
        fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
        const DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, &fmt, nullptr);
        if (FAILED(hr)) {
            // Re-activate for a PCM16 attempt (an IAudioClient initializes once).
            log::warn("[thin] float capture refused " + hr_str(hr) + "; falling back to PCM16");
            client.Reset();
            auto h2 = Make<ActivateHandler>();
            ComPtr<IActivateAudioInterfaceAsyncOperation> op2;
            if (SUCCEEDED(::ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                                                        __uuidof(IAudioClient), &pv,
                                                        h2.Get(), &op2)) &&
                ::WaitForSingleObject(h2->done, 5000) == WAIT_OBJECT_0) {
                HRESULT act = E_FAIL;
                ComPtr<IUnknown> unk;
                op2->GetActivateResult(&act, &unk);
                if (SUCCEEDED(act) && unk) unk.As(&client);
            }
            is_float = false;
            fmt.wFormatTag = WAVE_FORMAT_PCM;
            fmt.wBitsPerSample = 16;
            fmt.nBlockAlign = fmt.nChannels * 2;
            fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
            hr = client ? client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0,
                                             &fmt, nullptr)
                        : E_FAIL;
            if (FAILED(hr)) {
                log::error("[thin] WASAPI capture init failed " + hr_str(hr));
                for (int i = 0; i < 50 && running_.load(); ++i) ::Sleep(100);
                continue;
            }
        }

        HANDLE evt = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
        client->SetEventHandle(evt);
        ComPtr<IAudioCaptureClient> cap;
        client->GetService(IID_PPV_ARGS(&cap));
        if (!cap || FAILED(client->Start())) {
            log::error("[thin] WASAPI capture could not start");
            ::CloseHandle(evt);
            for (int i = 0; i < 50 && running_.load(); ++i) ::Sleep(100);
            continue;
        }
        log::info(std::string("[thin] WASAPI process loopback active (") +
                  (is_float ? "float32" : "pcm16") + " 44.1 kHz stereo, browser pid " +
                  std::to_string(pid) + ")");
        if (!is_float && mode.kind == AudioMode::Attenuate) {
            log::warn("[thin] PCM16 capture: attenuation would destroy quality, "
                      "using mute mode instead");
        }

        std::vector<int16_t> out;
        auto last_maint = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        auto silent_since = std::chrono::steady_clock::now();
        bool logged_flowing = false, warned_silent = false;
        float window_raw_peak = 0.0f;

        while (running_.load() && browser_pid_.load() == pid) {
            ::WaitForSingleObject(evt, 100);

            auto now = std::chrono::steady_clock::now();
            const bool attenuate = mode.kind == AudioMode::Attenuate && is_float;
            const float vol = attenuate ? target_volume() : 1.0f;
            const bool mute = mode.kind == AudioMode::Mute ||
                              (mode.kind == AudioMode::Attenuate && !is_float);
            const float gain = (attenuate && !pre_volume_capture) ? 1.0f / vol : 1.0f;

            if (now - last_maint > std::chrono::seconds(1)) {
                last_maint = now;
                if (mode.kind != AudioMode::None) {
                    touched_tree = process_tree(pid);
                    set_tree_session_volume(touched_tree, vol, mute);
                }
                // Capture done before the session volume? Then do not boost.
                if (attenuate && !pre_volume_capture && window_raw_peak > vol * 4.0f &&
                    vol < 0.2f) {
                    pre_volume_capture = true;
                    log::info("[thin] capture is taken before the session volume; "
                              "gain compensation disabled");
                }
                window_raw_peak = 0.0f;

                // Playing but nothing reaches us.
                if (playing_.load()) {
                    if (now - silent_since > std::chrono::seconds(6) && attenuate &&
                        rung + 1 < ladder.size()) {
                        ++rung;
                        silent_since = now;
                        log::warn("[thin] Spotify is playing but no audio is captured; "
                                  "relaxing browser attenuation to " +
                                  std::to_string((int)ladder[rung]) +
                                  " dB (audio enhancements such as Nahimic may gate "
                                  "quiet streams)");
                    } else if (now - silent_since > std::chrono::seconds(10) && !warned_silent) {
                        warned_silent = true;
                        log::warn("[thin] Spotify reports playback but no audio has been "
                                  "captured for 10 s. Check: audio enhancements / Nahimic "
                                  "off, the EME line above, and that \"" + device_name_ +
                                  "\" is the active Spotify Connect device.");
                    }
                } else {
                    silent_since = now;
                }
            }

            UINT32 packet = 0;
            while (SUCCEEDED(cap->GetNextPacketSize(&packet)) && packet > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD bflags = 0;
                if (FAILED(cap->GetBuffer(&data, &frames, &bflags, nullptr, nullptr))) break;
                out.resize((size_t)frames * 2);
                float peak = 0.0f;
                if ((bflags & AUDCLNT_BUFFERFLAGS_SILENT) || !data) {
                    std::fill(out.begin(), out.end(), (int16_t)0);
                } else if (is_float) {
                    const float* f = reinterpret_cast<const float*>(data);
                    for (size_t i = 0; i < out.size(); ++i) {
                        float a = std::fabs(f[i]);
                        if (a > peak) peak = a;
                        float v = std::clamp(f[i] * gain, -1.0f, 1.0f);
                        out[i] = (int16_t)std::lrintf(v * 32767.0f);
                    }
                } else {
                    const int16_t* s = reinterpret_cast<const int16_t*>(data);
                    for (size_t i = 0; i < out.size(); ++i) {
                        out[i] = s[i];
                        float a = std::fabs(s[i] / 32768.0f);
                        if (a > peak) peak = a;
                    }
                }
                cap->ReleaseBuffer(frames);
                if (peak > window_raw_peak) window_raw_peak = peak;

                captured_frames_ += frames;
                if (peak * gain > 1e-4f) {
                    audible_frames_ += frames;
                    silent_since = std::chrono::steady_clock::now();
                    warned_silent = false;
                    if (!logged_flowing) {
                        logged_flowing = true;
                        log::info("[thin] captured audio flowing (gain x" +
                                  std::to_string((int)std::lround(gain)) + ")");
                    }
                }

                auto* fi = g_fmod_inject;
                if (pcm_enabled_.load() && fi && fi->is_playing() && frames) {
                    fi->feed_pcm_s16(out.data(), frames, FmodInject::kPcmChannels);
                }
            }
        }

        client->Stop();
        ::CloseHandle(evt);
    }

    // Give the browser its normal volume back (Windows remembers per-app
    // volumes, and the WebView2 runtime is shared with other apps).
    if (!touched_tree.empty()) set_tree_session_volume(touched_tree, 1.0f, false);
    ::CoUninitialize();
}

} // namespace bridge
