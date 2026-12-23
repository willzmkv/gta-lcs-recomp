// The mobile game still writes down the player's crimes, but cAudioManager::ServicePoliceRadio is an empty function and
// nothing plays the reports, so the police dispatcher is never heard. This file does that part, in the game's sound or,
// with pad.ds_speaker = 2, on the DualSense's speaker.
//
// Most of the dispatcher's words are missing from NonPedBank.RAW, which is the same file on Android and on iPad: every
// district, every vehicle, every colour and the crimes themselves have a length of zero, and the game's own report
// builders (SetupCrimeReport, SetupSuspectLastSeenReport) still look for the districts of Vice City. The words that
// are there make three whole sentences, and those are what the dispatcher says:
//   a new crime:               "We've got a - suspect - in - north - east"
//   now and then, on foot:     "Suspect - last seen - on foot"
//   now and then, in a vehicle: "Suspect - last seen - in - south - west"
#include "game/lcs_police_radio.h"

#include "audio/audio_system.h"
#include "cpu/dynarmic_core.h"
#include "cpu/elf_loader.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace lcs::game {
namespace {

// cAudioManager
constexpr uint64_t kSamplesOff = 0x4d64;  // uint32_t[60], a ring of sample numbers (scripts still fill it)
constexpr uint64_t kCountOff = 0x4e54;    // uint8_t: waiting; then the write and the read positions
constexpr uint64_t kReadOff = 0x4e56;
constexpr uint32_t kRing = 60;
struct Crime {                            // the reported crimes, at 0x4e58
    int32_t type;                         // 0 = free
    float x, y, z, w;
    uint16_t age, pad;
};
static_assert(sizeof(Crime) == 0x18);
constexpr uint64_t kCrimesOff = 0x4e58;
constexpr int kCrimes = 10;
constexpr uint64_t kPedPositionOff = 0x40;
constexpr uint64_t kPedWantedLevelOff = 0x948;

enum Word : uint32_t {
    kCentral = 0x60, kEast = 0xa3, kIn = 0xcc, kNorth = 0xe5, kLastSeen = 0xf6, kCrackle = 0xf8, kOnFoot = 0xf9,
    kSuspect = 0xfa, kSouth = 0x11b, kWest = 0x136, kWeveGotA = 0x137,
};
constexpr std::array kSpoken = {kCentral, kEast, kIn, kNorth, kLastSeen, kOnFoot, kSuspect, kSouth, kWest, kWeveGotA};

constexpr uint32_t kRate = 44100;
constexpr float kTick = 1.0f / 30.0f;  // the audio manager's step on the PS2

struct SampleInfo { int32_t offset, bytes, rate, loop; };

struct Radio {
    uint64_t manager = 0, table = 0, bank = 0;
    uint64_t age_crimes = 0, find_player = 0, find_vehicle = 0;
    bool was_playing = false;
    float time = 0.0f;
    int next_last_seen = 300;  // ticks, as in the original
};
Radio g;

const SampleInfo* sample_info(uint32_t sample) {
    const auto* info = reinterpret_cast<const SampleInfo*>(g.table) + sample;
    return info->bytes > 2 && info->rate > 0 && info->offset >= 0 ? info : nullptr;
}

// A sample at the output's rate.
void append(std::vector<float>& out, uint32_t sample) {
    const SampleInfo* info = sample_info(sample);
    if (!info) return;
    const auto* pcm = reinterpret_cast<const int16_t*>(*reinterpret_cast<const uint64_t*>(g.bank) +
                                                       static_cast<uint32_t>(info->offset));
    const size_t length = static_cast<size_t>(info->bytes) / 2;
    const double step = static_cast<double>(info->rate) / kRate;
    for (double at = 0.0; at < static_cast<double>(length - 1); at += step) {
        const size_t k = static_cast<size_t>(at);
        out.push_back(static_cast<float>(pcm[k] + (pcm[k + 1] - pcm[k]) * (at - static_cast<double>(k))));
    }
}

// The words between two bursts of radio noise, with the noise under them (volume 10 of 127, as in
// cAudioManager::DoPoliceRadioCrackle).
void say(const std::vector<uint32_t>& words) {
    std::vector<float> noise, out;
    append(noise, kCrackle);
    append(out, kCrackle);
    const size_t begin = out.size();
    for (const uint32_t w : words) append(out, w);
    for (size_t i = begin; i < out.size() && !noise.empty(); ++i) out[i] += noise[(i - begin) % noise.size()] * (10.0f / 127.0f);
    append(out, kCrackle);

    std::vector<int16_t> pcm(out.size());
    std::transform(out.begin(), out.end(), pcm.begin(),
                   [](float v) { return static_cast<int16_t>(std::clamp(v, -32768.0f, 32767.0f)); });
    lcs::audio::queue_radio_voice(pcm.data(), pcm.size());

    if (std::getenv("LCS_DIAG_POLICE_RADIO")) {
        std::cout << "[PoliceRadio]";
        for (const uint32_t w : words) std::cout << " " << w;
        std::cout << " = " << static_cast<double>(pcm.size()) / kRate << " s\n" << std::flush;
        if (std::FILE* f = std::fopen("scratch/police_radio.raw", "ab")) {
            std::fwrite(pcm.data(), 2, pcm.size(), f);
            std::fclose(f);
        }
    }
}

// Where in its island: the outer quarters are north, south, east and west (the rule of SetupCrimeReport for a district).
void add_place(std::vector<uint32_t>& words, float x, float y) {
    struct Island { float x0, y0, x1, y1; };  // IND_ZON, COM_ZON and SUB_ZON of the game's map
    static constexpr Island kPortland{617.0f, -1330.0f, 1903.0f, 434.0f};
    static constexpr Island kStaunton{-265.0f, -1720.0f, 616.0f, 367.0f};
    static constexpr Island kShoreside{-1645.0f, -1351.0f, -267.0f, 1206.0f};
    const Island& i = x > 616.0f ? kPortland : x > -266.0f ? kStaunton : kShoreside;
    const float u = (x - i.x0) / (i.x1 - i.x0), v = (y - i.y0) / (i.y1 - i.y0);
    const size_t before = words.size();
    if (v > 0.75f) words.push_back(kNorth);
    else if (v < 0.25f) words.push_back(kSouth);
    if (u > 0.75f) words.push_back(kEast);
    else if (u < 0.25f) words.push_back(kWest);
    if (words.size() == before) words.push_back(kCentral);
}

// What a mission script asked for (PlaySuspectLastSeen): the words that exist.
void say_script_words() {
    auto& count = *reinterpret_cast<uint8_t*>(g.manager + kCountOff);
    auto& read = *reinterpret_cast<uint8_t*>(g.manager + kReadOff);
    std::vector<uint32_t> words;
    for (int left = std::min<int>(count, kRing); left > 0; --left) {
        const uint32_t w = reinterpret_cast<const uint32_t*>(g.manager + kSamplesOff)[read % kRing];
        read = static_cast<uint8_t>((read + 1) % kRing);
        if (std::find(kSpoken.begin(), kSpoken.end(), w) != kSpoken.end()) words.push_back(w);
    }
    count = 0;
    if (!words.empty()) say(words);
}

} // namespace

void tick_police_radio(const lcs::cpu::ElfImage& image_game, lcs::cpu::DynarmicCore& cpu, float dt, bool playing,
                       bool paused) {
    static const bool s_found = [&] {
        g.manager = image_game.find_symbol("AudioManager");
        g.table = image_game.find_symbol("gSampleDataTable");
        g.bank = image_game.find_symbol("gUberNonPedBank");
        g.age_crimes = image_game.find_symbol("_ZN13cAudioManager9AgeCrimesEv");
        g.find_player = image_game.find_symbol("_Z13FindPlayerPedv");
        g.find_vehicle = image_game.find_symbol("_Z17FindPlayerVehiclev");
        const bool ok = g.manager && g.table && g.bank && g.age_crimes && g.find_player && g.find_vehicle;
        if (!ok) std::cerr << "[PoliceRadio] Symbols not found: the police dispatcher stays silent.\n";
        return ok;
    }();
    if (!s_found) return;

    playing = playing && *reinterpret_cast<const uint8_t*>(g.manager) &&  // cAudioManager is initialised
              *reinterpret_cast<const uint64_t*>(g.bank);
    auto* crimes = reinterpret_cast<Crime*>(g.manager + kCrimesOff);
    if (playing != g.was_playing) {  // what is old by now is not said
        g.was_playing = playing;
        *reinterpret_cast<uint8_t*>(g.manager + kCountOff) = 0;
        for (int i = 0; i < kCrimes; ++i) crimes[i].type = 0;
        lcs::audio::clear_radio_voice();
    }
    lcs::audio::pause_radio_voice(paused);
    if (!playing || paused) return;

    static const char* s_diag = std::getenv("LCS_DIAG_POLICE_RADIO");
    static int s_ticks = 0;
    g.time = std::min(g.time + dt, 0.25f);
    for (; g.time >= kTick; g.time -= kTick) {
        cpu.call(g.age_crimes, {g.manager});  // forgets what waited for 30 s
        const uint64_t player = cpu.call(g.find_player, {});
        if (!player) continue;
        const float* pos = reinterpret_cast<const float*>(player + kPedPositionOff);
        if (s_diag && ++s_ticks % 240 == 0) {  // LCS_DIAG_POLICE_RADIO=n: the player commits crime n every 8 s
            static const uint64_t s_report = image_game.find_symbol("_ZN13cAudioManager11ReportCrimeE10eCrimeTypeRK7CVector");
            if (s_report) cpu.call(s_report, {g.manager, std::strtoull(s_diag, nullptr, 10), player + kPedPositionOff});
        }
        const bool wanted = *reinterpret_cast<const int32_t*>(player + kPedWantedLevelOff) > 0;
        if (wanted && g.next_last_seen > 0) --g.next_last_seen;
        if (lcs::audio::radio_voice_playing()) continue;

        if (Crime* c = std::find_if(crimes, crimes + kCrimes, [](const Crime& k) { return k.type != 0; }); c != crimes + kCrimes) {
            std::vector<uint32_t> words{kWeveGotA, kSuspect, kIn};
            add_place(words, c->x, c->y);
            c->type = 0;
            say(words);
        } else if (*reinterpret_cast<const uint8_t*>(g.manager + kCountOff)) {
            say_script_words();
        } else if (wanted && g.next_last_seen <= 0) {
            g.next_last_seen = 2000 + std::rand() % 1000;
            std::vector<uint32_t> words{kSuspect, kLastSeen};
            if (cpu.call(g.find_vehicle, {})) {
                words.push_back(kIn);
                add_place(words, pos[0], pos[1]);
            } else {
                words.push_back(kOnFoot);
            }
            say(words);
        }
    }
}

} // namespace lcs::game
