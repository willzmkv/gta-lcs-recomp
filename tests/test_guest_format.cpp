#include "test_harness.h"
#include "cpu/guest_format.h"

#include <cstring>
#include <string>
#include <vector>

using lcs::cpu::Arm64VaList;

namespace {
// A va_list as the game leaves it: 8 integer registers, 8 vector registers (16 bytes each), then the stack.
struct GuestArgs {
    alignas(16) uint64_t gr[8] = {};
    alignas(16) uint64_t vr[16] = {};
    alignas(16) uint64_t stack[8] = {};
    int ints = 0, floats = 0, spilled = 0;

    GuestArgs& i(uint64_t v) {
        (ints < 8 ? gr[ints++] : stack[spilled++]) = v;
        return *this;
    }
    GuestArgs& s(const char* v) { return i(reinterpret_cast<uint64_t>(v)); }
    GuestArgs& f(double v) {
        uint64_t raw = 0;
        std::memcpy(&raw, &v, sizeof(raw));
        if (floats < 8) vr[2 * floats++] = raw;
        else stack[spilled++] = raw;
        return *this;
    }
    std::string text(const char* fmt, size_t cap = 256, int* length = nullptr) {
        Arm64VaList va{reinterpret_cast<uint8_t*>(stack), reinterpret_cast<uint8_t*>(gr + 8),
                       reinterpret_cast<uint8_t*>(vr + 16), -64, -128};
        std::vector<char> out(cap + 1, '#');
        const int n = lcs::cpu::format_guest(out.data(), cap, fmt, va);
        if (length) *length = n;
        EXPECT_EQ(out[cap], '#'); // nothing past the end
        return cap ? std::string(out.data()) : std::string();
    }
};
} // namespace

LCS_TEST(integers_and_floats_come_from_their_own_registers) {
    EXPECT_EQ(GuestArgs().i(7).f(1.5).s("abc").f(-0.25).text("%d %.2f %s %g"), std::string("7 1.50 abc -0.25"));
}

LCS_TEST(long_has_64_bits_and_int_32) {
    EXPECT_EQ(GuestArgs().i(0x1234567890ULL).text("%lx"), std::string("1234567890"));
    EXPECT_EQ(GuestArgs().i(0xffffffff00000005ULL).text("%d"), std::string("5"));
    EXPECT_EQ(GuestArgs().i(0xffffffffULL).i(0xffffffffULL).text("%d %u"), std::string("-1 4294967295"));
    EXPECT_EQ(GuestArgs().i(0x1ff).i(~0ULL).text("%hhu %lld"), std::string("255 -1"));
}

LCS_TEST(flags_width_and_precision) {
    EXPECT_EQ(GuestArgs().i(5).i(42).text("[%*d]"), std::string("[   42]"));
    EXPECT_EQ(GuestArgs().i(static_cast<uint64_t>(-5)).i(42).text("[%*d]"), std::string("[42   ]"));
    EXPECT_EQ(GuestArgs().i(3).s("abcdef").text("%.*s|"), std::string("abc|"));
    EXPECT_EQ(GuestArgs().i(9).f(2.0).text("%03d %+.1f %%"), std::string("009 +2.0 %"));
}

LCS_TEST(arguments_past_the_registers_come_from_the_stack) {
    GuestArgs a;
    for (uint64_t n = 1; n <= 10; ++n) a.i(n);
    EXPECT_EQ(a.text("%d %d %d %d %d %d %d %d %d %d"), std::string("1 2 3 4 5 6 7 8 9 10"));
}

LCS_TEST(text_is_cut_to_the_buffer_and_the_whole_length_returned) {
    int n = 0;
    EXPECT_EQ(GuestArgs().s("liberty city").text("%s!", 8, &n), std::string("liberty"));
    EXPECT_EQ(n, 13);
    GuestArgs().s("liberty").text("%s", 0, &n);
    EXPECT_EQ(n, 7);
}

LCS_TEST(null_text_and_broken_formats_are_harmless) {
    EXPECT_EQ(GuestArgs().i(0).text("%s"), std::string("(null)"));
    EXPECT_EQ(GuestArgs().text("50%"), std::string("50%"));
}

LCS_TEST(long_double_is_a_quad) {
    GuestArgs a;
    a.vr[0] = 0;
    a.vr[1] = 0x4000800000000000ULL; // 3.0
    EXPECT_EQ(a.text("%.1Lf"), std::string("3.0"));
}

int main() {
    return ::lcs::test::run_all();
}
