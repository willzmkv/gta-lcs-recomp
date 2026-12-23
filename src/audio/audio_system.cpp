#include "audio_system.h"
#include "dualsense_haptics.h"
#include "openal_bridge.h"
#include "settings/settings.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <iostream>
#include <mutex>
#include <utility>
#include <vector>

#if defined(LCS_HAS_SDL3)
#include <SDL3/SDL.h>
#endif

namespace lcs::audio {

static std::mutex s_video_audio_mutex;
static std::deque<int16_t> s_video_pcm_fifo;

void queue_video_audio(const int16_t* interleaved_stereo_44100, size_t frame_count) {
    if (!interleaved_stereo_44100 || frame_count == 0) return;
    std::lock_guard<std::mutex> lock(s_video_audio_mutex);
    constexpr size_t kMaxBufferedSamples = 44100 * 2 * 2; // 2s stereo cap
    if (s_video_pcm_fifo.size() > kMaxBufferedSamples) {
        size_t drop = s_video_pcm_fifo.size() - kMaxBufferedSamples;
        drop &= ~size_t(1);
        s_video_pcm_fifo.erase(s_video_pcm_fifo.begin(), s_video_pcm_fifo.begin() + static_cast<ptrdiff_t>(drop));
    }
    const size_t n = frame_count * 2;
    s_video_pcm_fifo.insert(s_video_pcm_fifo.end(), interleaved_stereo_44100, interleaved_stereo_44100 + n);
}

void clear_video_audio() {
    std::lock_guard<std::mutex> lock(s_video_audio_mutex);
    s_video_pcm_fifo.clear();
}

static std::mutex s_voice_mutex;
static std::deque<int16_t> s_voice;

static std::atomic<bool> s_voice_paused{false};

void queue_radio_voice(const int16_t* mono_44100, size_t frame_count) {
    std::lock_guard<std::mutex> lock(s_voice_mutex);
    s_voice.insert(s_voice.end(), mono_44100, mono_44100 + frame_count);
}

void clear_radio_voice() {
    std::lock_guard<std::mutex> lock(s_voice_mutex);
    s_voice.clear();
}

void pause_radio_voice(bool paused) { s_voice_paused.store(paused, std::memory_order_relaxed); }

bool radio_voice_playing() {
    std::lock_guard<std::mutex> lock(s_voice_mutex);
    return !s_voice.empty();
}

static std::atomic<int> s_output_mode{0};
static std::atomic<BackgroundMode> s_background{BackgroundMode::Normal};

void set_output_mode(int mode) { s_output_mode.store(mode, std::memory_order_relaxed); }
void set_background_mode(BackgroundMode mode) { s_background.store(mode, std::memory_order_relaxed); }

void apply_output_mode(int16_t* stereo, size_t frame_count, int mode) {
    if (mode == 1) {
        for (size_t i = 0; i < frame_count; ++i) {
            stereo[i * 2] = stereo[i * 2 + 1] = static_cast<int16_t>((stereo[i * 2] + stereo[i * 2 + 1]) / 2);
        }
    } else if (mode == 2) {
        for (size_t i = 0; i < frame_count; ++i) std::swap(stereo[i * 2], stereo[i * 2 + 1]);
    }
}

#if defined(LCS_HAS_SDL3)
static SDL_AudioStream* s_audio_stream = nullptr;

static void SDLCALL audio_stream_callback(void* userdata, SDL_AudioStream* stream, int additional_amount, int total_amount) {
    (void)userdata;
    (void)total_amount;
    if (additional_amount <= 0) return;

    size_t frame_count = static_cast<size_t>(additional_amount) / (2 * sizeof(int16_t));
    if (frame_count == 0) return;

    static thread_local std::vector<int16_t> mix_buffer;
    mix_buffer.resize(frame_count * 2);

    const BackgroundMode background = s_background.load(std::memory_order_relaxed);
    if (background == BackgroundMode::Paused) { // nothing advances: the sounds go on from here
        std::fill(mix_buffer.begin(), mix_buffer.end(), int16_t(0));
        SDL_PutAudioStreamData(stream, mix_buffer.data(), static_cast<int>(frame_count * 2 * sizeof(int16_t)));
        return;
    }

    OpenALBridge::instance().mix_samples(mix_buffer.data(), frame_count, 44100);

    {
        std::lock_guard<std::mutex> lock(s_video_audio_mutex);
        const size_t avail = std::min(mix_buffer.size(), s_video_pcm_fifo.size());
        for (size_t i = 0; i < avail; i++) {
            int32_t mixed = static_cast<int32_t>(mix_buffer[i]) + static_cast<int32_t>(s_video_pcm_fifo[i]);
            mix_buffer[i] = static_cast<int16_t>(std::clamp(mixed, -32768, 32767));
        }
        if (avail > 0) {
            s_video_pcm_fifo.erase(s_video_pcm_fifo.begin(), s_video_pcm_fifo.begin() + static_cast<ptrdiff_t>(avail));
        }
    }

    // The police radio: to the controller's speaker alone, or over the rest, at the volume of the effects
    auto& controller = DualSenseHaptics::instance();
    const int speaker = controller.speaker_mode();
    static thread_local std::vector<int16_t> radio;
    radio.assign(frame_count * 2, 0);
    if (!s_voice_paused.load(std::memory_order_relaxed)) {
        const auto& cfg = lcs::settings::get();
        // The recordings are at full level: half of it over the rest of the game, which has its own peaks.
        const int volume = std::clamp(cfg.audio_sfx, 0, 100) * (speaker == 2 ? std::clamp(cfg.audio_volume, 0, 100) : 50);
        std::lock_guard<std::mutex> lock(s_voice_mutex);
        const size_t n = std::min(frame_count, s_voice.size());
        for (size_t i = 0; i < n; ++i) radio[i * 2] = radio[i * 2 + 1] = static_cast<int16_t>(s_voice[i] * volume / 10000);
        s_voice.erase(s_voice.begin(), s_voice.begin() + static_cast<ptrdiff_t>(n));
    }
    if (speaker != 2) {
        for (size_t i = 0; i < mix_buffer.size(); ++i)
            mix_buffer[i] = static_cast<int16_t>(std::clamp(mix_buffer[i] + radio[i], -32768, 32767));
    }

    // The master volume, over everything (the DualSense's haptics take the mix before it)
    if (const int volume = lcs::settings::get().audio_volume; volume < 100) {
        for (int16_t& v : mix_buffer) v = static_cast<int16_t>(v * std::max(volume, 0) / 100);
    }

    static const bool s_silent = [] {
        const char* e = std::getenv("LCS_BENCHMARK");
        return e && e[0] == '1';
    }();
    apply_output_mode(mix_buffer.data(), frame_count, s_output_mode.load(std::memory_order_relaxed));
    if (s_silent || background == BackgroundMode::Muted) std::fill(mix_buffer.begin(), mix_buffer.end(), int16_t(0));
    if (speaker) {
        const bool silent = s_silent || background == BackgroundMode::Muted;
        if (speaker == 2 && silent) std::fill(radio.begin(), radio.end(), int16_t(0));
        controller.push_speaker_s16(speaker == 1 ? mix_buffer.data() : radio.data(), frame_count, 44100);
        if (speaker == 1) std::fill(mix_buffer.begin(), mix_buffer.end(), int16_t(0));  // all of it there, none here
    }
    SDL_PutAudioStreamData(stream, mix_buffer.data(), static_cast<int>(frame_count * 2 * sizeof(int16_t)));
}
#endif

bool init_audio_system() {
#if defined(LCS_HAS_SDL3)
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        std::cerr << "[Audio] Failed to initialize SDL3 audio subsystem: " << SDL_GetError() << "\n";
        return false;
    }

    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16LE;
    spec.channels = 2;
    spec.freq = 44100;

    s_audio_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_stream_callback, nullptr);
    if (!s_audio_stream) {
        std::cerr << "[Audio] Failed to open SDL3 audio device stream: " << SDL_GetError() << "\n";
        return false;
    }

    if (!SDL_ResumeAudioStreamDevice(s_audio_stream)) {
        std::cerr << "[Audio] Failed to resume SDL3 audio device stream: " << SDL_GetError() << "\n";
    }

    SDL_AudioSpec src_spec{}, dst_spec{};
    if (SDL_GetAudioStreamFormat(s_audio_stream, &src_spec, &dst_spec)) {
        std::cout << "[Audio] SDL3 stream format: src=(" << src_spec.freq << " Hz, ch=" << src_spec.channels
                  << ", fmt=0x" << std::hex << static_cast<int>(src_spec.format) << std::dec
                  << ") -> dst=(" << dst_spec.freq << " Hz, ch=" << dst_spec.channels
                  << ", fmt=0x" << std::hex << static_cast<int>(dst_spec.format) << std::dec << ")\n";
    }
    DualSenseHaptics::instance().start();
    return true;
#else
    std::cout << "[Audio] SDL3 not available. Audio output disabled.\n";
    return false;
#endif
}

void shutdown_audio_system() {
    DualSenseHaptics::instance().stop();
#if defined(LCS_HAS_SDL3)
    if (s_audio_stream) {
        SDL_DestroyAudioStream(s_audio_stream);
        s_audio_stream = nullptr;
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    std::cout << "[Audio] Audio subsystem shut down.\n";
#endif
}

bool is_audio_initialized() {
#if defined(LCS_HAS_SDL3)
    return s_audio_stream != nullptr;
#else
    return false;
#endif
}

} // namespace lcs::audio
