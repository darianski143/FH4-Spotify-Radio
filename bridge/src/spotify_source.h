// Spotify AudioSource adapter.
//
// Keeps LibrespotPlayer as the implementation owner while exposing the
// source-neutral control surface used by SourceManager.

#pragma once

#include "audio_source.h"
#include "librespot.h"
#include "thin_spotify.h"

namespace bridge {

class SpotifySource final : public AudioSource {
public:
    explicit SpotifySource(LibrespotPlayer& player, ThinSpotify* thin = nullptr);

    const char* id() const override;
    const char* display_name() const override;

    bool is_connected() const override;
    bool is_playing() const override;
    SourceTrack last_track() const override;
    std::optional<uint32_t> current_position_ms() const override;

    void pause_at_audio_boundary() override;
    void resume_rewound(uint32_t rewind_ms) override;
    bool restart_current_track() override;
    bool next_track() override;
    bool previous_track() override;
    SourceCapabilities capabilities() const override;
    bool seek(uint32_t position_ms) override;
    void on_activated() override;
    void on_deactivated() override;
    void set_pcm_enabled(bool enabled) override;

    void set_volume_normalization(bool enabled) override;
    void set_equalizer(bool enabled,
                       const std::array<float, 5>& bands_db) override;
    void publish_state(BridgeStateStore& store) const override;

private:
    // Thin mode: a developer Client ID is configured, so the Web Playback SDK
    // client plays instead of librespot.
    bool thin() const { return thin_ && ThinSpotify::enabled(); }

    LibrespotPlayer& player_;
    ThinSpotify* thin_ = nullptr;
    bool advertise_for_selection_on_next_activation_ = false;
};

} // namespace bridge
