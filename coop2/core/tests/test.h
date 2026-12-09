#pragma once
#include <cstdio>
#include <vector>

namespace coop_test {
struct Case {
    const char* name;
    void (*fn)();
};
std::vector<Case>& registry();
extern int g_failures;
struct Reg {
    Reg(const char* n, void (*f)()) { registry().push_back({n, f}); }
};
}  // namespace coop_test

#define TEST(name)                                              \
    static void name();                                         \
    static coop_test::Reg reg_##name(#name, &name);             \
    static void name()

// Variadic so conditions may contain brace-init lists with commas.
#define CHECK(...)                                                                          \
    do {                                                                                    \
        if (!(__VA_ARGS__)) {                                                               \
            std::printf("  %s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #__VA_ARGS__);   \
            ++coop_test::g_failures;                                                        \
        }                                                                                   \
    } while (0)

#define CHECK_EQ(a, b) CHECK((a) == (b))
