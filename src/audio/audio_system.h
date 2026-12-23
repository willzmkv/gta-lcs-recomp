#pragma once

#include <cstddef>
#include <cstdint>

namespace lcs::audio {

bool init_audio_system();
void shutdown_audio_system();
bool is_audio_initialized();

void queue_video_audio(const int16_t* interleaved_stereo_44100, size_t frame_count);
void clear_video_audio();

// audio.output: 0 stereo, 1 mono, 2 left and right swapped.
void set_output_mode(int mode);
void apply_output_mode(int16_t* stereo, size_t frame_count, int mode);

// While another window has the focus (game.background). Paused: nothing advances.
enum class BackgroundMode { Normal, Muted, Paused };
void set_background_mode(BackgroundMode mode);

} // namespace lcs::audio
