// Spotify OAuth (Authorization Code + PKCE) for the bridge.
//
// Used as an alternative to Zeroconf pairing: Zeroconf discovery is blocked for
// packaged/GamePass installs (the controller can't reach the in-AppContainer
// pairing HTTP server). OAuth is entirely OUTBOUND — the device fetches a token
// and logs in to Spotify directly — so it works inside the sandbox, and the
// device then appears via Spotify's cloud device list instead of local mDNS.
//
// Uses Spotify's public "keymaster" client_id (the one every librespot project
// uses): no app registration, no per-user cap, loopback redirect, no secret
// (PKCE). The access token only bootstraps the first login; librespotc then
// persists a reusable credential to credentials.dat for silent logins after.

#pragma once

#include <filesystem>
#include <string>

namespace bridge::spotify_oauth {

// Client ID used for the OAuth login. Defaults to Spotify's public desktop
// ("keymaster") id. The user can register their own app on
// developer.spotify.com and paste its Client ID in the web UI; it is persisted
// to `file` (one line) and used for every later login. PKCE, so no secret.
void init_client_id_store(const std::filesystem::path& file);
std::string client_id();
bool using_custom_client_id();
// Set (32 hex chars) or clear ("" -> back to the default) the custom Client ID.
bool set_client_id(const std::string& id, std::string& error);

// Build the Spotify authorize URL. Generates and stores a fresh PKCE verifier +
// CSRF state + the redirect_uri for the subsequent exchange. `redirect_uri` is
// the loopback URL the browser is redirected back to (e.g.
// "http://127.0.0.1:8103/login").
std::string build_authorize_url(const std::string& redirect_uri);

// True if `state` matches the state from the most recent build_authorize_url
// (CSRF guard for the auto-capture redirect handler).
bool state_matches(const std::string& state);

// Exchange an authorization code for an access token over HTTPS (WinHTTP, all
// outbound). Uses the verifier + redirect_uri stored by build_authorize_url.
// Returns true and fills `access_token`; otherwise false and fills `error`.
bool exchange_code(const std::string& code,
                   std::string& access_token,
                   std::string& error);

// Token set from the most recent successful exchange_code (refresh token and
// lifetime included). The thin client (Web Playback SDK) needs the refresh
// token to keep a valid access token for hours; librespot only needs the
// access token once.
struct TokenSet {
    std::string access_token;
    std::string refresh_token;
    std::string client_id;
    long long   expires_at_unix = 0;
};
TokenSet last_exchanged_tokens();

// Refresh an access token (PKCE public client: no secret). Spotify may rotate
// the refresh token; `tokens` is updated in place.
bool refresh(TokenSet& tokens, std::string& error);

} // namespace bridge::spotify_oauth
