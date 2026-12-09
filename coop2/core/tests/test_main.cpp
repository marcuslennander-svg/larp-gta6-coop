// Minimal self-contained test runner (no external test framework to download).
#include "test.h"

#include <cstdio>

namespace coop_test {
std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}
int g_failures = 0;
}  // namespace coop_test

int main() {
    int failed_cases = 0;
    for (auto& c : coop_test::registry()) {
        int before = coop_test::g_failures;
        c.fn();
        bool ok = coop_test::g_failures == before;
        std::printf("%s %s\n", ok ? "ok  " : "FAIL", c.name);
        if (!ok) ++failed_cases;
    }
    std::printf("\n%zu tests, %d failed\n", coop_test::registry().size(), failed_cases);
    return failed_cases == 0 ? 0 : 1;
}
