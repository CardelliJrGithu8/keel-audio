#include <keel/testing/test.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace keel::testing {

namespace {

TestCase* gHead = nullptr;

} // namespace

void registerTest(TestCase& testCase) noexcept {
    testCase.next = gHead;
    gHead = &testCase;
}

// A failure goes to stderr, which is unbuffered, while what the test printed before it may still sit in
// stdout's buffer (a pipe, as under ctest, is fully buffered): flush it first, so that a merged log shows
// a test's own account of what happened above the check it explains.
bool Context::check(bool ok, const char* expression, const char* file, int line) noexcept {
    if (ok) {
        pass();
        return true;
    }
    ++failures_;
    if (silent_) { // a fault injection is asserting that this fires; the test reports, not the check
        caught_ += expression;
        caught_ += '\n';
        return false;
    }
    std::fflush(stdout);
    std::fprintf(stderr, "    %s(%d): check failed: %s\n", file, line, expression);
    return false;
}

void Context::fail(std::string_view message, const char* file, int line) noexcept {
    ++failures_;
    if (silent_) {
        caught_.append(message);
        caught_ += '\n';
        return;
    }
    std::fflush(stdout);
    std::fprintf(stderr, "    %s(%d): %.*s\n", file, line, static_cast<int>(message.size()), message.data());
}

void Context::skip(std::string_view reason) noexcept {
    skipped_ = true;
    if (silent_) {
        return;
    }
    std::fprintf(stdout, "    skipped: %.*s\n", static_cast<int>(reason.size()), reason.data());
}

int runAll(int argc, char** argv) {
    const char* filter = nullptr;
    bool list = false;
    bool quiet = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--filter") == 0 && i + 1 < argc) {
            filter = argv[++i];
        } else if (std::strcmp(argv[i], "--list") == 0) {
            list = true;
        } else if (std::strcmp(argv[i], "--quiet") == 0) {
            quiet = true;
        } else if (std::strcmp(argv[i], "--help") == 0) {
            std::printf("usage: %s [--filter <substring>] [--list] [--quiet]\n", argv[0]);
            return 0;
        }
    }

    std::vector<TestCase*> tests;
    for (TestCase* test = gHead; test != nullptr; test = test->next) {
        tests.push_back(test);
    }
    std::sort(tests.begin(), tests.end(),
              [](const TestCase* a, const TestCase* b) { return std::strcmp(a->name, b->name) < 0; });

    if (list) {
        for (const TestCase* test : tests) {
            std::printf("%s\n", test->name);
        }
        return 0;
    }

    uint32_t passed = 0;
    uint32_t failed = 0;
    uint32_t skipped = 0;
    for (TestCase* test : tests) {
        if (filter != nullptr && std::strstr(test->name, filter) == nullptr) {
            continue;
        }
        if (!quiet) {
            std::printf("[ run  ] %s\n", test->name);
            std::fflush(stdout);
        }
        Context ctx;
        test->function(ctx);
        if (ctx.failures() > 0) {
            ++failed;
            std::printf("[ FAIL ] %s (%u failed, %u passed)\n", test->name, ctx.failures(), ctx.passes());
        } else if (ctx.skipped()) {
            ++skipped;
            if (!quiet) {
                std::printf("[ skip ] %s\n", test->name);
            }
        } else {
            ++passed;
            if (!quiet) {
                std::printf("[  ok  ] %s (%u checks)\n", test->name, ctx.passes());
            }
        }
        std::fflush(stdout);
    }

    std::printf("%u passed, %u failed, %u skipped\n", passed, failed, skipped);
    if (passed + failed + skipped == 0) {
        // A run in which nothing ran has not passed. A --filter no name contains - a typing error in
        // a command, a test renamed under a script that still asks for the old name - and an
        // executable no test was compiled into both used to end "0 passed, 0 failed" and exit 0, which
        // a gate, or a planted fault waiting to see a test fail, reads as green (2026-11-11).
        std::fflush(stdout);
        if (filter != nullptr) {
            std::fprintf(stderr, "no test ran: no name contains \"%s\"\n", filter);
        } else {
            std::fprintf(stderr, "no test ran: none is registered in this executable\n");
        }
        return 2;
    }
    return failed == 0 ? 0 : 1;
}

} // namespace keel::testing
