#pragma once

// printf formatting for the Android game's own calls. The host's snprintf cannot take them as they are: on
// AArch64 the floating point arguments travel in other registers than the integers, and `long` has 64 bits
// (32 on Windows). Each argument is read with the size its conversion asks for.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <string>

namespace lcs::cpu {

// The AAPCS64 va_list, as the game builds it.
struct Arm64VaList {
    uint8_t* stack;
    uint8_t* gr_top;
    uint8_t* vr_top;
    int32_t gr_offs;
    int32_t vr_offs;

    uint64_t next_int() {
        const uint8_t* from = nullptr;
        if (gr_offs < 0 && gr_top) {
            from = gr_top + gr_offs;
            gr_offs += 8;
        } else if (stack) {
            from = stack;
            stack += 8;
        }
        uint64_t v = 0;
        if (from) std::memcpy(&v, from, sizeof(v));
        return v;
    }
    double next_double() {
        const uint8_t* from = nullptr;
        if (vr_offs < 0 && vr_top) {
            from = vr_top + vr_offs;
            vr_offs += 16;
        } else if (stack) {
            from = stack;
            stack += 8;
        }
        double v = 0.0;
        if (from) std::memcpy(&v, from, sizeof(v));
        return v;
    }
    // `long double` is an IEEE quad there: rounded down to a double, which is all a printed number needs.
    double next_long_double() {
        const uint8_t* from = nullptr;
        if (vr_offs < 0 && vr_top) {
            from = vr_top + vr_offs;
            vr_offs += 16;
        } else if (stack) {
            from = stack = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(stack) + 15) & ~uintptr_t(15));
            stack += 16;
        }
        uint64_t q[2] = {0, 0};
        if (from) std::memcpy(q, from, sizeof(q));
        const int exp = static_cast<int>((q[1] >> 48) & 0x7fff);
        const uint64_t frac = ((q[1] & 0xffffffffffffULL) << 4) | (q[0] >> 60); // its top 52 bits
        double v = 0.0;
        if (exp == 0x7fff) v = frac ? std::nan("") : HUGE_VAL;
        else if (exp != 0) v = std::ldexp(1.0 + std::ldexp(static_cast<double>(frac), -52), exp - 16383);
        return (q[1] >> 63) ? -v : v;
    }
};

// Formats like C99 vsnprintf: writes at most cap bytes (the ending zero included) and returns the length of
// the whole text. Args needs next_int(), next_double() and next_long_double().
template <typename Args>
int format_guest(char* out, size_t cap, const char* fmt, Args& args) {
    size_t len = 0;
    const auto put = [&](const char* s, size_t n) {
        if (out && len + 1 < cap) std::memcpy(out + len, s, std::min(n, cap - 1 - len));
        len += n;
    };
    const auto put_number = [&](const std::string& spec, int width, int precision, auto value) {
        char small[128];
        const int n = precision >= 0 ? std::snprintf(small, sizeof(small), spec.c_str(), width, precision, value)
                                     : std::snprintf(small, sizeof(small), spec.c_str(), width, value);
        if (n < 0) return;
        if (static_cast<size_t>(n) < sizeof(small)) return put(small, static_cast<size_t>(n));
        std::string big(static_cast<size_t>(n) + 1, '\0');
        if (precision >= 0) std::snprintf(big.data(), big.size(), spec.c_str(), width, precision, value);
        else std::snprintf(big.data(), big.size(), spec.c_str(), width, value);
        put(big.data(), static_cast<size_t>(n));
    };

    for (const char* p = fmt; p && *p;) {
        if (*p != '%') {
            const char* end = std::strchr(p, '%');
            const size_t n = end ? static_cast<size_t>(end - p) : std::strlen(p);
            put(p, n);
            p += n;
            continue;
        }
        const char* const start = p++;
        std::string flags;
        while (*p && std::strchr("-+ #0", *p)) flags += *p++;
        constexpr int kMax = 1 << 16; // a wider field than any real one: a corrupted format
        int width = 0, precision = -1;
        if (*p == '*') {
            width = static_cast<int32_t>(args.next_int());
            if (width < 0) {
                flags += '-';
                width = width > -kMax ? -width : kMax;
            }
            ++p;
        } else {
            while (*p >= '0' && *p <= '9') width = std::min(width * 10 + (*p++ - '0'), kMax);
        }
        width = std::min(width, kMax);
        if (*p == '.') {
            ++p;
            precision = 0;
            if (*p == '*') {
                precision = static_cast<int32_t>(args.next_int());
                ++p;
            } else {
                while (*p >= '0' && *p <= '9') precision = std::min(precision * 10 + (*p++ - '0'), kMax);
            }
            precision = precision < 0 ? -1 : std::min(precision, kMax);
        }
        int bytes = 4;
        bool quad = false;
        for (;; ++p) {
            if (*p == 'h') bytes = bytes == 2 ? 1 : 2;
            else if (*p == 'l' || *p == 'j' || *p == 'z' || *p == 't' || *p == 'q') bytes = 8;
            else if (*p == 'L') quad = true;
            else break;
        }
        const char conv = *p;
        if (!conv) { // the text ends inside a conversion
            put(start, static_cast<size_t>(p - start));
            break;
        }
        ++p;
        const std::string head = "%" + flags + (precision >= 0 ? "*.*" : "*");
        switch (conv) {
            case '%':
                put("%", 1);
                break;
            case 'd':
            case 'i': {
                uint64_t raw = args.next_int();
                const int64_t v = bytes == 8   ? static_cast<int64_t>(raw)
                                  : bytes == 4 ? static_cast<int32_t>(raw)
                                  : bytes == 2 ? static_cast<int16_t>(raw)
                                               : static_cast<int8_t>(raw);
                put_number(head + "lld", width, precision, static_cast<long long>(v));
                break;
            }
            case 'u':
            case 'x':
            case 'X':
            case 'o': {
                const uint64_t raw = args.next_int();
                const uint64_t v = bytes == 8 ? raw : raw & ((1ULL << (bytes * 8)) - 1);
                put_number(head + "ll" + conv, width, precision, static_cast<unsigned long long>(v));
                break;
            }
            case 'p': {
                char hex[24];
                std::snprintf(hex, sizeof(hex), "0x%llx", static_cast<unsigned long long>(args.next_int()));
                put_number("%" + flags + "*s", width, -1, static_cast<const char*>(hex));
                break;
            }
            case 'c':
                put_number("%" + flags + "*c", width, -1, static_cast<int>(static_cast<unsigned char>(args.next_int())));
                break;
            case 's': {
                const char* s = reinterpret_cast<const char*>(args.next_int());
                put_number(head + "s", width, precision, s ? s : "(null)");
                break;
            }
            case 'f':
            case 'F':
            case 'e':
            case 'E':
            case 'g':
            case 'G':
            case 'a':
            case 'A':
                put_number(head + conv, width, precision, quad ? args.next_long_double() : args.next_double());
                break;
            case 'n':
                args.next_int(); // never written to
                break;
            default: // not a conversion: as it is
                put(start, static_cast<size_t>(p - start));
                break;
        }
    }
    if (out && cap > 0) out[std::min(len, cap - 1)] = '\0';
    return static_cast<int>(len);
}

} // namespace lcs::cpu
