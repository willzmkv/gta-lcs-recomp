#include "game/execution_data.h"

#include <cstdio>

using namespace lcs::game::execution;

static int g_failed = 0;
static void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++g_failed;
    }
}
template <class T> static void put(std::string& s, T v) { s.append(reinterpret_cast<const char*>(&v), sizeof(v)); }
static void name(std::string& s, const char* n) {
    std::string f(n);
    f.resize(24, '\0');
    s += f;
}

int main() {
    // one animation, the root (type 4) and the neck (type 3), two keys each: 0 and 0.5 s, a quarter turn about z
    std::string ifp = "ANP3";
    put<uint32_t>(ifp, 0);
    name(ifp, "test");
    put<uint32_t>(ifp, 1);
    name(ifp, "knife_p1");
    for (uint32_t v : {2u, 0u, 1u}) put(ifp, v);
    name(ifp, "Root");
    for (uint32_t v : {4u, 2u, 0u}) put(ifp, v);
    for (int16_t v : {0, 0, 0, 4096, 0, 0, 0, 0, 0, 0, 0, 4096, 30, 0, 0, -1024}) put(ifp, v);
    name(ifp, "Neck");
    for (uint32_t v : {3u, 2u, 4u}) put(ifp, v);
    for (int16_t v : {0, 0, 0, 4096, 0, 0, 0, 2896, 2896, 30}) put(ifp, v);
    Animations a;
    check(read_ifp(ifp, a) && a.size() == 1, "ifp");
    Key k;
    check(a["knife_p1"].sample(0, 0.25f, k) && std::fabs(k.z + 0.5f) < 1e-4f, "root height halfway");
    check(a["knife_p1"].sample(4, 9.0f, k) && std::fabs(basis_of(k.turn).right.y - 1.0f) < 1e-3f, "held at the end, a quarter turn");
    check(!a["knife_p1"].sample(99, 0, k), "a bone it has not");
    Animations cut;
    check(!read_ifp(ifp.substr(0, ifp.size() - 3), cut) && !read_ifp("nope", cut), "cut or other files");

    std::string root = "MHR1";
    put<uint32_t>(root, 1);
    name(root, "knife_p1");
    put<uint32_t>(root, 2);
    put(root, 30.0f);
    for (float v : {0.0f, 0.0f, 1.0f, 2.0f}) put(root, v);
    check(read_root(root, a) && std::fabs(a["knife_p1"].root_at(1.0f / 60.0f).y - 1.0f) < 1e-4f, "root between two frames");
    check(a["knife_p1"].root_at(5.0f).x == 1.0f, "root held at the end");

    const Arm arm = reach({0, 0, 0}, {0, 0, -0.3f}, {0, 0.25f, -0.3f}, {0.1f, 0.3f, -0.2f});
    check(lcs::game::gore::length(arm.hand - Vec{0.1f, 0.3f, -0.2f}) < 1e-4f && std::fabs(lcs::game::gore::length(arm.elbow) - 0.3f) < 1e-4f &&
              std::fabs(lcs::game::gore::length(arm.hand - arm.elbow) - 0.25f) < 1e-4f, "the hand gets there, the arm keeps its length");
    check(lcs::game::gore::length(reach({0, 0, 0}, {0, 0, -0.3f}, {0, 0.25f, -0.3f}, {0, 5, 0}).hand) < 0.55f, "not beyond the arm");
    check(lcs::game::gore::length(turn_onto({0, 0, 1}, {0, 0, 1}, {0, 1, 0}) - Vec{0, 1, 0}) < 1e-5f, "turned");

    std::string hands = "MHH4";
    for (int i = 0; i < 40; ++i) put(hands, 0.1f);
    put<uint32_t>(hands, 1);
    name(hands, "knife_p1");
    put<uint32_t>(hands, 1);
    put(hands, 30.0f);
    for (int i = 0; i < 33; ++i) put(hands, static_cast<float>(i));
    check(read_hands(hands, a) && a["knife_p1"].holds.size() == 1 && a["knife_p1"].holds[0].weight[1] == 24 &&
              a["knife_p1"].holds[0].hand[0].z == 23 && !read_hands(hands.substr(0, 200), cut), "hands");

    const Basis b = basis_of({0.5f, 0.5f, 0.5f, 0.5f});
    const Vec v{1, 2, 3};
    check(lcs::game::gore::length(b.in(b.out(v)) - v) < 1e-5f, "in and out of a bone's space");

    Ini ini = read_ini("; x\r\n[Knife]\r\nL1Player=knife_p1\r\nL1Blood=1.23 2.00\r\n");
    check(text_of(ini["knife"], "l1player") == "knife_p1" && numbers_of(text_of(ini["knife"], "l1blood")).size() == 2, "ini");
    const auto bursts = bursts_of("0.57 a 24 blood 1 2 3 0 0 1; 0.6 v 5 foam 1 2 3 0 0 1; 0.63 v 5 blood -0.052 0 0 0 1 0");
    check(bursts.size() == 2 && bursts[0].attacker && bursts[0].bone == 24 && !bursts[1].attacker && bursts[1].at.x < 0, "bursts");

    std::string wav = "RIFF";
    put<uint32_t>(wav, 0);
    wav += "WAVEfmt ";
    put<uint32_t>(wav, 16);
    put<uint16_t>(wav, 1), put<uint16_t>(wav, 1), put<uint32_t>(wav, 44100), put<uint32_t>(wav, 88200), put<uint16_t>(wav, 2), put<uint16_t>(wav, 16);
    wav += "data";
    put<uint32_t>(wav, 400); // longer than the file
    put<int16_t>(wav, 7);
    std::vector<int16_t> samples;
    uint32_t rate = 0;
    check(read_wav(wav, samples, rate) && samples.size() == 1 && samples[0] == 7 && rate == 44100, "wav");
    if (!g_failed) std::printf("ok\n");
    return g_failed != 0;
}
