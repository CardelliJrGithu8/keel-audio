#pragma once

// Keel test harness: registration, checks and a runner. Non-realtime only.
//
//   KEEL_TEST(identifier) { KEEL_CHECK(x == 1); KEEL_REQUIRE(ptr != nullptr); }
//   KEEL_CHECK_EQ(a, b), KEEL_CHECK_NEAR(a, b, tolerance), KEEL_FAIL("message"), KEEL_SKIP("reason")
//
// Tests are registered during static initialisation and run by keel::testing::runAll (see
// main/test_main.cpp). Checks inside a registered realtime scope must not fail, because failure
// reporting formats text (allocates); structure tests so that checks run after leaving the scope.

#include <cmath>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>

namespace keel::testing {

class Context;
using TestFunction = void (*)(Context& ctx);

struct TestCase {
    const char* name;
    const char* file;
    int line;
    TestFunction function;
    TestCase* next;
};

void registerTest(TestCase& testCase) noexcept;

struct Registrar {
    explicit Registrar(TestCase& testCase) noexcept { registerTest(testCase); }
};

template <class T>
std::string describe(const T& value) {
    if constexpr (std::is_same_v<T, bool>) {
        return value ? "true" : "false";
    } else if constexpr (std::is_arithmetic_v<T>) {
        return std::format("{}", value);
    } else if constexpr (std::is_enum_v<T>) {
        return std::format("{}", static_cast<std::underlying_type_t<T>>(value));
    } else if constexpr (std::is_null_pointer_v<T>) {
        return "nullptr";
    } else if constexpr (std::is_convertible_v<const T&, std::string_view>) {
        return std::string(std::string_view(value));
    } else if constexpr (std::is_pointer_v<T>) {
        return std::format("{}", static_cast<const void*>(value));
    } else {
        return "<value>";
    }
}

class Context {
public:
    /// Tag for a context that counts without printing: `Context probe{Context::kSilent};`
    ///
    /// **For fault injection, which is otherwise done by hand and thrown away.** A check whose
    /// failing path has never run is a decoration with a green tick, and the only proof that it can
    /// fail is to break the thing it watches and see it move. Done at the keyboard, that proof lives
    /// for one afternoon in one session's memory; run against a silent context, the broken subject
    /// stays in the suite and the proof runs on every leg of every gate forever after.
    ///
    /// The silence is the point: a test that asserts `probe.failures() > 0` is passing when the
    /// check fires, and a gate log that carried its failure text would be a log where a green run
    /// prints "check failed". So this context reports nothing, and the test speaks for it.
    struct Silent {};
    static constexpr Silent kSilent{};

    Context() noexcept = default;
    explicit Context(Silent) noexcept : silent_(true) {}

    bool check(bool ok, const char* expression, const char* file, int line) noexcept;

    template <class A, class B>
    bool checkEq(const A& left, const B& right, const char* leftText, const char* rightText, const char* file,
                 int line) {
        const bool ok = (left == right);
        if (ok) {
            pass();
        } else {
            fail(std::format("{} == {}  [left: {}, right: {}]", leftText, rightText, describe(left),
                             describe(right)),
                 file, line);
        }
        return ok;
    }

    template <class A, class B, class T>
    bool checkNear(A left, B right, T tolerance, const char* leftText, const char* rightText, const char* file,
                   int line) {
        const double l = static_cast<double>(left);
        const double r = static_cast<double>(right);
        const bool ok = std::fabs(l - r) <= static_cast<double>(tolerance);
        if (ok) {
            pass();
        } else {
            fail(std::format("{} ~= {}  [left: {}, right: {}, tolerance: {}]", leftText, rightText, l, r,
                             static_cast<double>(tolerance)),
                 file, line);
        }
        return ok;
    }

    void pass() noexcept { ++passes_; }
    void fail(std::string_view message, const char* file, int line) noexcept;
    void skip(std::string_view reason) noexcept;

    [[nodiscard]] uint32_t failures() const noexcept { return failures_; }
    [[nodiscard]] uint32_t passes() const noexcept { return passes_; }
    [[nodiscard]] bool skipped() const noexcept { return skipped_; }
    [[nodiscard]] bool silent() const noexcept { return silent_; }
    /// Everything a SILENT context caught, one message per line (empty otherwise).
    ///
    /// A fault injection that asserts only `failures() > 0` passes when the wrong check fires: break
    /// a unit's floor, watch the rise check fail for an unrelated reason, and the test goes green on
    /// a defect it never detected. So the injected defect is matched against the text of the check
    /// that caught it, which is the difference between "something failed" and "the thing I broke is
    /// what failed".
    [[nodiscard]] const std::string& caught() const noexcept { return caught_; }

private:
    uint32_t passes_ = 0;
    uint32_t failures_ = 0;
    bool skipped_ = false;
    bool silent_ = false;
    std::string caught_;
};

/// Runs every registered test. Arguments: --filter <substring>, --list, --quiet.
int runAll(int argc, char** argv);

} // namespace keel::testing

#define KEEL_TEST(identifier)                                                                                \
    static void keelTestFunction_##identifier(::keel::testing::Context& ctx);                                \
    static ::keel::testing::TestCase keelTestCase_##identifier{#identifier, __FILE__, __LINE__,             \
                                                                &keelTestFunction_##identifier, nullptr};    \
    static ::keel::testing::Registrar keelTestRegistrar_##identifier{keelTestCase_##identifier};             \
    static void keelTestFunction_##identifier([[maybe_unused]] ::keel::testing::Context& ctx)

/// Like KEEL_TEST but expands its argument first, so the identifier may come from another macro.
#define KEEL_TEST_EXPANDED(identifier) KEEL_TEST(identifier)

#define KEEL_CHECK(expression) static_cast<void>(ctx.check(static_cast<bool>(expression), #expression, __FILE__, __LINE__))
#define KEEL_CHECK_FALSE(expression)                                                                         \
    static_cast<void>(ctx.check(!static_cast<bool>(expression), "!(" #expression ")", __FILE__, __LINE__))

#define KEEL_REQUIRE(expression)                                                                             \
    do {                                                                                                     \
        if (!ctx.check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)) {                    \
            return;                                                                                          \
        }                                                                                                    \
    } while (false)

#define KEEL_CHECK_EQ(left, right) static_cast<void>(ctx.checkEq((left), (right), #left, #right, __FILE__, __LINE__))

#define KEEL_REQUIRE_EQ(left, right)                                                                         \
    do {                                                                                                     \
        if (!ctx.checkEq((left), (right), #left, #right, __FILE__, __LINE__)) {                              \
            return;                                                                                          \
        }                                                                                                    \
    } while (false)

#define KEEL_CHECK_NEAR(left, right, tolerance)                                                              \
    static_cast<void>(ctx.checkNear((left), (right), (tolerance), #left, #right, __FILE__, __LINE__))

#define KEEL_FAIL(message) ctx.fail((message), __FILE__, __LINE__)

#define KEEL_SKIP(reason)                                                                                    \
    do {                                                                                                     \
        ctx.skip(reason);                                                                                    \
        return;                                                                                              \
    } while (false)
