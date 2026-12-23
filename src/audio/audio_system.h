#pragma once

#include <cstddef>
#include <cstdint>

namespace lcs::audio {

bool init_audio_system();
void shutdown_audio_system();
bool is_audio_initialized();

void queue_video_audio(const int16_t* interleaved_stereo_44100, size_t frame_count);
void clear_video_audio();

// The police radio's voice, mono: in the game's sound, or with pad.ds_speaker = 2 on the DualSense's speaker alone.
void queue_radio_voice(const int16_t* mono_44100, size_t frame_count);
void clear_radio_voice();
void pause_radio_voice(bool paused);
bool radio_voice_playing();

// audio.output: 0 stereo, 1 mono, 2 left and right swapped.
void set_output_mode(int mode);
void apply_output_mode(int16_t* stereo, size_t frame_count, int mode);

// While another window has the focus (game.background). Paused: nothing advances.
enum class BackgroundMode { Normal, Muted, Paused };
void set_background_mode(BackgroundMode mode);

} // namespace lcs::audio
