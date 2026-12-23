#include "video_player.h"

#include <iostream>
#include <filesystem>

#if defined(LCS_PLATFORM_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")

using Microsoft::WRL::ComPtr;

namespace lcs::graphics {

struct VideoPlayer::VideoPlayerImpl {
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> video_type;
    ComPtr<IMFMediaType> audio_type;
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t stride = 0;
    double frame_duration = 0.0;
    int64_t current_time = 0;
    uint32_t audio_channels = 0;
    uint32_t audio_sample_rate = 0;
    bool has_audio_stream = false;
    bool audio_eos = false;
    bool com_initialized = false;
    bool mf_started = false;
    bool playing = false;
    bool loop = false;
    std::string filepath;

    ~VideoPlayerImpl() {
        close();
    }

    void refresh_media_metrics() {
        if (!reader) return;
        ComPtr<IMFMediaType> actual_type;
        if (FAILED(reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &actual_type)) || !actual_type) {
            return;
        }
        UINT32 w = 0, h = 0;
        if (SUCCEEDED(MFGetAttributeSize(actual_type.Get(), MF_MT_FRAME_SIZE, &w, &h)) && w > 0 && h > 0) {
            width = w;
            height = h;
        }
        UINT32 fps_num = 0, fps_den = 1;
        if (SUCCEEDED(MFGetAttributeRatio(actual_type.Get(), MF_MT_FRAME_RATE, &fps_num, &fps_den)) &&
            fps_num > 0 && fps_den > 0) {
            frame_duration = static_cast<double>(fps_den) / static_cast<double>(fps_num);
        } else if (frame_duration <= 0.0) {
            frame_duration = 1.0 / 30.0;
        }
        UINT32 raw_stride = 0;
        if (SUCCEEDED(actual_type->GetUINT32(MF_MT_DEFAULT_STRIDE, &raw_stride)) && raw_stride != 0) {
            stride = static_cast<int32_t>(raw_stride);
        } else {
            stride = static_cast<int32_t>(width * 4);
        }
    }

    bool open(const std::string& path, bool loop_) {
        close();
        loop = loop_;
        filepath = path;

        // Windows N has no Media Foundation. lcs.exe loads it on first use (/DELAYLOAD), so a missing DLL is
        // found here; the video is skipped.
        if (!LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) ||
            !LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            std::cerr << "[VideoPlayer] Windows has no Media Foundation (Media Feature Pack): video skipped\n";
            return false;
        }

        HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(com_hr)) {
            com_initialized = true;
        } else if (com_hr != RPC_E_CHANGED_MODE) {
            std::cerr << "[VideoPlayer] CoInitializeEx failed: 0x" << std::hex << com_hr << std::dec << "\n";
        }

        HRESULT hr = MFStartup(MF_VERSION);
        if (FAILED(hr)) {
            std::cerr << "[VideoPlayer] MFStartup failed: 0x" << std::hex << hr << std::dec << "\n";
            close();
            return false;
        }
        mf_started = true;

        int wlen = MultiByteToWideChar(CP_UTF8, 0, filepath.c_str(), -1, nullptr, 0);
        std::wstring wpath(wlen > 0 ? static_cast<size_t>(wlen) : 1, L'\0');
        if (wlen > 0) {
            MultiByteToWideChar(CP_UTF8, 0, filepath.c_str(), -1, wpath.data(), wlen);
        } else {
            wpath.assign(filepath.begin(), filepath.end());
        }

        ComPtr<IMFAttributes> attrs;
        hr = MFCreateAttributes(&attrs, 2);
        if (SUCCEEDED(hr) && attrs) {
            attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
            attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        }

        hr = MFCreateSourceReaderFromURL(wpath.c_str(), attrs.Get(), &reader);
        if (FAILED(hr) || !reader) {
            std::cerr << "[VideoPlayer] MFCreateSourceReaderFromURL failed for " << filepath
                      << ": 0x" << std::hex << hr << std::dec << "\n";
            close();
            return false;
        }

        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        hr = reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);
        if (FAILED(hr)) {
            std::cerr << "[VideoPlayer] SetStreamSelection failed: 0x" << std::hex << hr << std::dec << "\n";
            close();
            return false;
        }

        hr = MFCreateMediaType(&video_type);
        if (FAILED(hr) || !video_type) {
            std::cerr << "[VideoPlayer] MFCreateMediaType failed: 0x" << std::hex << hr << std::dec << "\n";
            close();
            return false;
        }

        hr = video_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        if (FAILED(hr)) { close(); return false; }

        hr = video_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        if (FAILED(hr)) { close(); return false; }

        hr = reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, video_type.Get());
        if (FAILED(hr)) {
            std::cerr << "[VideoPlayer] SetCurrentMediaType failed: 0x" << std::hex << hr << std::dec << "\n";
            close();
            return false;
        }

        refresh_media_metrics();

        // Also enable & decode the first audio stream as S16 PCM 44100 Hz stereo (optional; silent videos still work).
        has_audio_stream = false;
        audio_eos = false;
        if (SUCCEEDED(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE))) {
            ComPtr<IMFMediaType> req_audio;
            if (SUCCEEDED(MFCreateMediaType(&req_audio)) && req_audio) {
                req_audio->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                req_audio->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                req_audio->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
                req_audio->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
                req_audio->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                req_audio->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
                req_audio->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 44100 * 4);
                if (SUCCEEDED(reader->SetCurrentMediaType(
                        static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, req_audio.Get()))) {
                    audio_type = req_audio;
                    has_audio_stream = true;
                    audio_channels = 2;
                    audio_sample_rate = 44100;
                    ComPtr<IMFMediaType> cur_audio;
                    if (SUCCEEDED(reader->GetCurrentMediaType(
                            static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &cur_audio)) && cur_audio) {
                        UINT32 ch = 0, sr = 0;
                        if (SUCCEEDED(cur_audio->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch)) && ch > 0) audio_channels = ch;
                        if (SUCCEEDED(cur_audio->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr)) && sr > 0) audio_sample_rate = sr;
                    }
                }
            }
        }

        std::cout << "[VideoPlayer] Opened: " << filepath << " (" << width << "x" << height
                  << ", frame_dur=" << frame_duration << "s, stride=" << stride
                  << ", audio=" << (has_audio_stream ? (std::to_string(audio_sample_rate) + "Hz/" + std::to_string(audio_channels) + "ch") : "none")
                  << ")\n";
        return (width > 0 && height > 0);
    }

    void close() {
        reader.Reset();
        video_type.Reset();
        audio_type.Reset();
        width = 0;
        height = 0;
        stride = 0;
        frame_duration = 0.0;
        current_time = 0;
        audio_channels = 0;
        audio_sample_rate = 0;
        has_audio_stream = false;
        audio_eos = false;
        playing = false;
        if (mf_started) {
            MFShutdown();
            mf_started = false;
        }
        if (com_initialized) {
            CoUninitialize();
            com_initialized = false;
        }
    }

    bool read_frame(std::vector<uint8_t>& out_rgba, int64_t& out_timestamp) {
        if (!reader) return false;

        ComPtr<IMFSample> sample;
        DWORD stream_index = 0;
        DWORD flags = 0;
        LONGLONG timestamp = 0;

        for (int tries = 0; tries < 16; tries++) {
            sample.Reset();
            flags = 0;
            HRESULT hr = reader->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                0,
                &stream_index,
                &flags,
                &timestamp,
                &sample
            );

            if (FAILED(hr)) {
                std::cerr << "[VideoPlayer] ReadSample failed: 0x" << std::hex << hr << std::dec << "\n";
                return false;
            }

            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                refresh_media_metrics();
            }

            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (loop) {
                    PROPVARIANT var;
                    PropVariantInit(&var);
                    var.vt = VT_I8;
                    var.hVal.QuadPart = 0;
                    reader->SetCurrentPosition(GUID_NULL, var);
                    PropVariantClear(&var);
                    current_time = 0;
                    continue;
                }
                playing = false;
                return false;
            }

            if (sample) break;
        }

        if (!sample || width == 0 || height == 0) return false;

        ComPtr<IMFMediaBuffer> buffer;
        HRESULT hr = sample->ConvertToContiguousBuffer(&buffer);
        if (FAILED(hr) || !buffer) return false;

        BYTE* data = nullptr;
        DWORD max_len = 0, cur_len = 0;
        hr = buffer->Lock(&data, &max_len, &cur_len);
        if (FAILED(hr) || !data) return false;

        // Convert Media Foundation BGRX (with possibly padded/negative stride) to top-down RGBA8.
        out_rgba.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
        int32_t abs_stride = (stride != 0) ? (stride < 0 ? -stride : stride) : static_cast<int32_t>(width * 4);
        for (uint32_t y = 0; y < height; y++) {
            uint32_t src_y = (stride < 0) ? (height - 1 - y) : y;
            size_t row_off = static_cast<size_t>(src_y) * static_cast<size_t>(abs_stride);
            if (row_off + static_cast<size_t>(width) * 4 > cur_len) break;
            const uint8_t* src_row = data + row_off;
            uint8_t* dst_row = out_rgba.data() + static_cast<size_t>(y) * static_cast<size_t>(width) * 4;
            for (uint32_t x = 0; x < width; x++) {
                dst_row[x * 4 + 0] = src_row[x * 4 + 2]; // R
                dst_row[x * 4 + 1] = src_row[x * 4 + 1]; // G
                dst_row[x * 4 + 2] = src_row[x * 4 + 0]; // B
                dst_row[x * 4 + 3] = 255;                // A
            }
        }

        buffer->Unlock();
        current_time = timestamp;
        out_timestamp = timestamp;
        return true;
    }

    bool read_audio_samples(std::vector<int16_t>& out_stereo_44100, int64_t& out_timestamp) {
        out_stereo_44100.clear();
        if (!reader || !has_audio_stream || audio_eos) return false;

        ComPtr<IMFSample> sample;
        DWORD stream_index = 0;
        DWORD flags = 0;
        LONGLONG timestamp = 0;

        for (int tries = 0; tries < 8; tries++) {
            sample.Reset();
            flags = 0;
            HRESULT hr = reader->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                0,
                &stream_index,
                &flags,
                &timestamp,
                &sample
            );
            if (FAILED(hr)) return false;
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                ComPtr<IMFMediaType> cur_audio;
                if (SUCCEEDED(reader->GetCurrentMediaType(
                        static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &cur_audio)) && cur_audio) {
                    UINT32 ch = 0, sr = 0;
                    if (SUCCEEDED(cur_audio->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch)) && ch > 0) audio_channels = ch;
                    if (SUCCEEDED(cur_audio->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr)) && sr > 0) audio_sample_rate = sr;
                }
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                audio_eos = true;
                return false;
            }
            if (sample) break;
        }
        if (!sample) return false;

        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) || !buffer) return false;
        BYTE* data = nullptr;
        DWORD max_len = 0, cur_len = 0;
        if (FAILED(buffer->Lock(&data, &max_len, &cur_len)) || !data || cur_len == 0) return false;

        uint32_t ch = std::max(1u, audio_channels);
        size_t in_frames = cur_len / (ch * sizeof(int16_t));
        const int16_t* pcm = reinterpret_cast<const int16_t*>(data);

        if (audio_sample_rate == 44100 && ch == 2) {
            out_stereo_44100.assign(pcm, pcm + in_frames * 2);
        } else if (in_frames > 0 && audio_sample_rate > 0) {
            size_t out_frames = static_cast<size_t>((static_cast<uint64_t>(in_frames) * 44100ULL) / audio_sample_rate);
            out_stereo_44100.resize(out_frames * 2);
            for (size_t i = 0; i < out_frames; i++) {
                size_t src_i = std::min(in_frames - 1, (i * audio_sample_rate) / 44100ULL);
                int16_t l = pcm[src_i * ch];
                int16_t r = (ch >= 2) ? pcm[src_i * ch + 1] : l;
                out_stereo_44100[i * 2 + 0] = l;
                out_stereo_44100[i * 2 + 1] = r;
            }
        }

        buffer->Unlock();
        out_timestamp = timestamp;
        return !out_stereo_44100.empty();
    }

    void play() { playing = true; }
    void pause() { playing = false; }
    void seek(int64_t time_100ns) {
        if (!reader) return;
        PROPVARIANT var;
        PropVariantInit(&var);
        var.vt = VT_I8;
        var.hVal.QuadPart = time_100ns;
        reader->SetCurrentPosition(GUID_NULL, var);
        PropVariantClear(&var);
        current_time = time_100ns;
        audio_eos = false;
    }
    bool is_playing() const { return playing; }
    bool has_audio() const { return has_audio_stream; }
    uint32_t get_width() const { return width; }
    uint32_t get_height() const { return height; }
    double get_frame_duration() const { return frame_duration; }
};

VideoPlayer::VideoPlayer() : pimpl(std::make_unique<VideoPlayerImpl>()) {}
VideoPlayer::~VideoPlayer() = default;

bool VideoPlayer::open(const std::string& path, bool loop) {
    return pimpl->open(path, loop);
}

void VideoPlayer::close() {
    pimpl->close();
}

bool VideoPlayer::read_frame(std::vector<uint8_t>& out_rgba, int64_t& out_timestamp) {
    return pimpl->read_frame(out_rgba, out_timestamp);
}

bool VideoPlayer::read_audio_samples(std::vector<int16_t>& out_stereo_44100, int64_t& out_timestamp_100ns) {
    return pimpl->read_audio_samples(out_stereo_44100, out_timestamp_100ns);
}

void VideoPlayer::play() { pimpl->play(); }
void VideoPlayer::pause() { pimpl->pause(); }
void VideoPlayer::seek(int64_t time_100ns) { pimpl->seek(time_100ns); }
bool VideoPlayer::is_playing() const { return pimpl->is_playing(); }
bool VideoPlayer::has_audio() const { return pimpl->has_audio(); }
uint32_t VideoPlayer::get_width() const { return pimpl->get_width(); }
uint32_t VideoPlayer::get_height() const { return pimpl->get_height(); }
double VideoPlayer::get_frame_duration() const { return pimpl->get_frame_duration(); }

} // namespace lcs::graphics

#else

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace lcs::graphics {

namespace {

bool spawn_pipe_reader(const std::vector<std::string>& args, int& out_fd, pid_t& out_pid) {
    int pipefd[2]{-1, -1};
    if (pipe2(pipefd, O_CLOEXEC) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& s : args) argv.push_back(const_cast<char*>(s.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    close(pipefd[1]);
    out_fd = pipefd[0];
    out_pid = pid;
    return true;
}

void close_pipe_reader(int& fd, pid_t& pid) {
    if (fd >= 0) {
        close(fd);
        fd = -1;
    }
    if (pid > 0) {
        kill(pid, SIGKILL);
        int status = 0;
        waitpid(pid, &status, 0);
        pid = -1;
    }
}

bool read_exact(int fd, void* dst, size_t bytes, size_t& out_got) {
    out_got = 0;
    auto* p = static_cast<uint8_t*>(dst);
    while (out_got < bytes) {
        ssize_t n = read(fd, p + out_got, bytes - out_got);
        if (n > 0) {
            out_got += static_cast<size_t>(n);
        } else if (n == 0) {
            return false; // EOF
        } else {
            if (errno == EINTR) continue;
            return false;
        }
    }
    return true;
}

std::string run_cmd_stdout(const std::vector<std::string>& args) {
    int fd = -1;
    pid_t pid = -1;
    if (!spawn_pipe_reader(args, fd, pid)) return {};
    std::string out;
    char buf[512];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n > 0) out.append(buf, static_cast<size_t>(n));
        else if (n == 0) break;
        else if (errno != EINTR) break;
    }
    close(fd);
    int status = 0;
    waitpid(pid, &status, 0);
    return out;
}

} // namespace

struct VideoPlayer::VideoPlayerImpl {
    int video_fd = -1;
    pid_t video_pid = -1;
    int audio_fd = -1;
    pid_t audio_pid = -1;
    uint32_t width = 0;
    uint32_t height = 0;
    double frame_duration = 1.0 / 30.0;
    int64_t frame_index = 0;
    int64_t audio_frames_read = 0;
    bool has_audio_stream = false;
    bool audio_eos = false;
    bool playing = false;
    bool loop = false;
    std::string filepath;

    ~VideoPlayerImpl() { close(); }

    bool start_decoders(double seek_sec = 0.0) {
        close_pipe_reader(video_fd, video_pid);
        close_pipe_reader(audio_fd, audio_pid);

        std::vector<std::string> vargs = {"ffmpeg", "-v", "error", "-nostdin"};
        if (seek_sec > 0.0) {
            vargs.push_back("-ss");
            vargs.push_back(std::to_string(seek_sec));
        }
        vargs.insert(vargs.end(), {
            "-i", filepath, "-map", "0:v:0", "-f", "rawvideo", "-pix_fmt", "rgba", "-"
        });
        if (!spawn_pipe_reader(vargs, video_fd, video_pid)) {
            return false;
        }

        audio_eos = !has_audio_stream;
        if (has_audio_stream) {
            std::vector<std::string> aargs = {"ffmpeg", "-v", "error", "-nostdin"};
            if (seek_sec > 0.0) {
                aargs.push_back("-ss");
                aargs.push_back(std::to_string(seek_sec));
            }
            aargs.insert(aargs.end(), {
                "-i", filepath, "-map", "0:a:0", "-f", "s16le", "-ac", "2", "-ar", "44100", "-"
            });
            if (!spawn_pipe_reader(aargs, audio_fd, audio_pid)) {
                has_audio_stream = false;
                audio_eos = true;
            }
        }
        return true;
    }

    bool open(const std::string& path, bool loop_) {
        close();
        if (!std::filesystem::is_regular_file(path)) return false;
        filepath = path;
        loop = loop_;

        // Probe video dimensions & frame rate with ffprobe
        const std::string vinfo = run_cmd_stdout({
            "ffprobe", "-v", "error", "-select_streams", "v:0",
            "-show_entries", "stream=width,height,r_frame_rate",
            "-of", "csv=p=0", filepath
        });
        unsigned w = 0, h = 0, fnum = 30, fden = 1;
        if (std::sscanf(vinfo.c_str(), "%u,%u,%u/%u", &w, &h, &fnum, &fden) < 2 || w == 0 || h == 0) {
            std::cerr << "[VideoPlayer] ffprobe failed for " << filepath << " (is ffmpeg/ffprobe installed?)\n";
            return false;
        }
        width = w;
        height = h;
        frame_duration = (fnum > 0 && fden > 0) ? (static_cast<double>(fden) / static_cast<double>(fnum)) : (1.0 / 30.0);

        const std::string ainfo = run_cmd_stdout({
            "ffprobe", "-v", "error", "-select_streams", "a:0",
            "-show_entries", "stream=channels",
            "-of", "csv=p=0", filepath
        });
        has_audio_stream = (!ainfo.empty() && std::atoi(ainfo.c_str()) > 0);
        frame_index = 0;
        audio_frames_read = 0;

        if (!start_decoders(0.0)) {
            close();
            return false;
        }
        playing = true;
        std::cout << "[VideoPlayer] Opened (FFmpeg Linux): " << filepath
                  << " (" << width << "x" << height << ", " << (1.0 / frame_duration) << " fps"
                  << (has_audio_stream ? ", audio=yes" : ", audio=no") << ")\n";
        return true;
    }

    void close() {
        close_pipe_reader(video_fd, video_pid);
        close_pipe_reader(audio_fd, audio_pid);
        width = 0;
        height = 0;
        frame_index = 0;
        audio_frames_read = 0;
        has_audio_stream = false;
        audio_eos = true;
        playing = false;
    }

    bool read_frame(std::vector<uint8_t>& out_rgba, int64_t& out_timestamp_100ns) {
        if (!playing || video_fd < 0 || width == 0 || height == 0) return false;
        const size_t frame_bytes = static_cast<size_t>(width) * height * 4;
        out_rgba.resize(frame_bytes);
        size_t got = 0;
        if (!read_exact(video_fd, out_rgba.data(), frame_bytes, got)) {
            if (loop && start_decoders(0.0)) {
                frame_index = 0;
                audio_frames_read = 0;
                if (!read_exact(video_fd, out_rgba.data(), frame_bytes, got)) {
                    playing = false;
                    return false;
                }
            } else {
                playing = false;
                return false;
            }
        }
        out_timestamp_100ns = static_cast<int64_t>(static_cast<double>(frame_index) * frame_duration * 10000000.0);
        ++frame_index;
        return true;
    }

    bool read_audio_samples(std::vector<int16_t>& out_stereo_44100, int64_t& out_timestamp_100ns) {
        if (!playing || !has_audio_stream || audio_eos || audio_fd < 0) return false;
        constexpr size_t kChunkFrames = 2048;
        constexpr size_t kChunkBytes = kChunkFrames * 2 * sizeof(int16_t);
        out_stereo_44100.resize(kChunkFrames * 2);
        size_t got = 0;
        read_exact(audio_fd, out_stereo_44100.data(), kChunkBytes, got);
        const size_t frames_got = got / (2 * sizeof(int16_t));
        if (frames_got == 0) {
            audio_eos = true;
            out_stereo_44100.clear();
            return false;
        }
        out_stereo_44100.resize(frames_got * 2);
        out_timestamp_100ns = (audio_frames_read * 10000000LL) / 44100LL;
        audio_frames_read += static_cast<int64_t>(frames_got);
        return true;
    }

    void play() { playing = (video_fd >= 0); }
    void pause() { playing = false; }
    void seek(int64_t time_100ns) {
        if (filepath.empty()) return;
        const double sec = std::max(0.0, static_cast<double>(time_100ns) / 10000000.0);
        frame_index = static_cast<int64_t>(sec / std::max(1e-6, frame_duration));
        audio_frames_read = static_cast<int64_t>(sec * 44100.0);
        start_decoders(sec);
    }
    bool is_playing() const { return playing; }
    bool has_audio() const { return has_audio_stream; }
    uint32_t get_width() const { return width; }
    uint32_t get_height() const { return height; }
    double get_frame_duration() const { return frame_duration; }
};

VideoPlayer::VideoPlayer() : pimpl(std::make_unique<VideoPlayerImpl>()) {}
VideoPlayer::~VideoPlayer() = default;
bool VideoPlayer::open(const std::string& path, bool loop) { return pimpl->open(path, loop); }
void VideoPlayer::close() { pimpl->close(); }
bool VideoPlayer::read_frame(std::vector<uint8_t>& out_rgba, int64_t& out_timestamp_100ns) {
    return pimpl->read_frame(out_rgba, out_timestamp_100ns);
}
bool VideoPlayer::read_audio_samples(std::vector<int16_t>& out_stereo_44100, int64_t& out_timestamp_100ns) {
    return pimpl->read_audio_samples(out_stereo_44100, out_timestamp_100ns);
}
void VideoPlayer::play() { pimpl->play(); }
void VideoPlayer::pause() { pimpl->pause(); }
void VideoPlayer::seek(int64_t time_100ns) { pimpl->seek(time_100ns); }
bool VideoPlayer::is_playing() const { return pimpl->is_playing(); }
bool VideoPlayer::has_audio() const { return pimpl->has_audio(); }
uint32_t VideoPlayer::get_width() const { return pimpl->get_width(); }
uint32_t VideoPlayer::get_height() const { return pimpl->get_height(); }
double VideoPlayer::get_frame_duration() const { return pimpl->get_frame_duration(); }

} // namespace lcs::graphics

#endif