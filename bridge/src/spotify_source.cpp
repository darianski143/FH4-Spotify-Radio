#include "spotify_source.h"

#include "bridge_state.h"
#include <utility>

namespace bridge {

SpotifySource::SpotifySource(LibrespotPlayer& player, ThinSpotify* thin)
    : player_(player), thin_(thin) {}

const char* SpotifySource::id() const {
    return "spotify";
}

const char* SpotifySource::display_name() const {
    return "Spotify";
}

bool SpotifySource::is_connected() const {
    if (thin()) return thin_->is_connected();
    return player_.is_connected();
}

bool SpotifySource::is_playing() const {
    if (thin()) return thin_->is_playing();
    return player_.is_playing();
}

std::optional<uint32_t> SpotifySource::current_position_ms() const {
    if (thin()) return thin_->current_position_ms();
    if (!player_.is_connected()) return std::nullopt;
    return player_.current_position_ms();
}

SourceTrack SpotifySource::last_track() const {
    auto t = thin() ? thin_->last_track() : player_.last_track();
    SourceTrack out;
    out.uri = std::move(t.uri);
    out.title = std::move(t.title);
    out.artist = std::move(t.artist);
    out.album = std::move(t.album);
    out.duration_ms = t.duration_ms;
    out.artwork_key = std::move(t.artwork_key);
    out.artwork_mime = std::move(t.artwork_mime);
    out.artwork_bytes = std::move(t.artwork_bytes);
    out.artwork_loading = t.artwork_loading;
    return out;
}

void SpotifySource::pause_at_audio_boundary() {
    if (thin()) { thin_->pause(); return; }
    player_.pause_at_audio_boundary();
}

void SpotifySource::resume_rewound(uint32_t rewind_ms) {
    if (thin()) { thin_->resume_rewound(rewind_ms); return; }
    player_.resume_rewound(rewind_ms);
}

bool SpotifySource::restart_current_track() {
    if (thin()) return thin_->seek(0);
    return player_.seek(0);
}

bool SpotifySource::seek(uint32_t position_ms) {
    if (thin()) return thin_->seek(position_ms);
    return player_.seek(position_ms);
}

bool SpotifySource::next_track() {
    if (thin()) return thin_->next_track();
    return player_.next_track();
}

bool SpotifySource::previous_track() {
    if (thin()) return thin_->previous_track();
    return false;
}

SourceCapabilities SpotifySource::capabilities() const {
    SourceCapabilities caps;
    if (thin()) {
        caps.previous = true;
        caps.seek = true;
    }
    return caps;
}

void SpotifySource::on_activated() {
    if (thin()) {
        player_.stop();
        thin_->start();
        return;
    }
    if (thin_) thin_->stop();
    player_.start(advertise_for_selection_on_next_activation_);
    advertise_for_selection_on_next_activation_ = false;
}

void SpotifySource::on_deactivated() {
    advertise_for_selection_on_next_activation_ = true;
    if (thin_) thin_->stop();
    player_.stop();
}

void SpotifySource::set_pcm_enabled(bool enabled) {
    player_.set_pcm_enabled(enabled);
    if (thin_) thin_->set_pcm_enabled(enabled);
}

void SpotifySource::set_volume_normalization(bool enabled) {
    player_.set_volume_normalization(enabled);
}

void SpotifySource::set_equalizer(bool enabled,
                                  const std::array<float, 5>& bands_db) {
    player_.set_equalizer(enabled, bands_db);
}

void SpotifySource::publish_state(BridgeStateStore& store) const {
    if (thin()) {
        store.set_spotify_connection(thin_->is_connected(), thin_->has_token(),
                                     thin_->device_id());
        store.set_spotify_playing(thin_->is_playing());
        return;
    }
    store.set_spotify_connection(player_.is_connected(),
                                 player_.blob_cached(),
                                 player_.spotify_device_id());
    store.set_spotify_playing(player_.is_playing());
}

} // namespace bridge
