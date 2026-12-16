#pragma once

#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace lcs::test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back({name, std::move(fn)});
    }
};

struct Failure {
    std::string message;
};

template <typename A, typename B>
inline void expect_eq(const A& actual, const B& expected, const char* expr_a, const char* expr_b, const char* file, int line) {
    if (!(actual == expected)) {
        std::ostringstream oss;
        oss << file << ":" << line << ": expected " << expr_a << " == " << expr_b
            << " (actual=" << actual << ", expected=" << expected << ")";
        throw Failure{oss.str()};
    }
}

inline void expect_true(bool cond, const char* expr, const char* file, int line) {
    if (!cond) {
        std::ostringstream oss;
        oss << file << ":" << line << ": expected true: " << expr;
        throw Failure{oss.str()};
    }
}

inline int run_all() {
    int passed = 0;
    int failed = 0;
    for (const auto& tc : registry()) {
        try {
            tc.fn();
            ++passed;
            std::cout << "[PASS] " << tc.name << "\n";
        } catch (const Failure& f) {
            ++failed;
            std::cerr << "[FAIL] " << tc.name << "\n  " << f.message << "\n";
        } catch (const std::exception& e) {
            ++failed;
            std::cerr << "[FAIL] " << tc.name << "\n  exception: " << e.what() << "\n";
        }
    }
    std::cout << "Summary: " << passed << " passed, " << failed << " failed.\n";
    return failed == 0 ? 0 : 1;
}

} // namespace lcs::test

#define LCS_TEST(name)                                                         \
    static void lcs_test_##name();                                             \
    static ::lcs::test::Registrar lcs_reg_##name(#name, lcs_test_##name);      \
    static void lcs_test_##name()

#define EXPECT_EQ(a, b) ::lcs::test::expect_eq((a), (b), #a, #b, __FILE__, __LINE__)
#define EXPECT_TRUE(c)  ::lcs::test::expect_true(static_cast<bool>(c), #c, __FILE__, __LINE__)
#define EXPECT_FALSE(c) ::lcs::test::expect_true(!static_cast<bool>(c), "!(" #c ")", __FILE__, __LINE__)
