// Winziges Testgeruest: TEST(name) { CHECK(...); } und am Dateiende TEST_MAIN().
#pragma once

#include <cmath>
#include <cstdio>
#include <vector>

struct TestCase {
    const char* name;
    void (*run)();
};

inline std::vector<TestCase>& testCases() {
    static std::vector<TestCase> cases;
    return cases;
}
inline int testFailures = 0;

struct TestRegistrar {
    TestRegistrar(const char* name, void (*run)()) { testCases().push_back({name, run}); }
};

#define TEST(name)                                                                                                     \
    static void name();                                                                                                \
    static const TestRegistrar registrar_##name{#name, name};                                                          \
    static void name()

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            ++testFailures;                                                                                            \
            std::printf("    %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond);                                          \
        }                                                                                                              \
    } while (0)

#define CHECK_LE(a, b)                                                                                                 \
    do {                                                                                                               \
        const double va = (a), vb = (b);                                                                               \
        if (!(va <= vb)) {                                                                                             \
            ++testFailures;                                                                                            \
            std::printf("    %s:%d: %s <= %s: %g > %g\n", __FILE__, __LINE__, #a, #b, va, vb);                         \
        }                                                                                                              \
    } while (0)

#define CHECK_NEAR(a, b, tol) CHECK_LE(std::fabs(double(a) - double(b)), tol)

#define TEST_MAIN()                                                                                                    \
    int main() {                                                                                                       \
        for (const TestCase& t : testCases()) {                                                                        \
            const int before = testFailures;                                                                           \
            t.run();                                                                                                   \
            std::printf("[%s] %s\n", testFailures == before ? " ok " : "FAIL", t.name);                                \
        }                                                                                                              \
        return testFailures ? 1 : 0;                                                                                   \
    }
