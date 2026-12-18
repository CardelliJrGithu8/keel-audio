// Function-effects canary (docs/REALTIME_SAFETY.md L2, RS-7; docs/TESTING.md).
//
// This file is never compiled into anything. The test keel_function_effects_canary runs clang-cl over
// it with the flags keel_target_defaults gives every Keel target, plus -Xclang -verify, which passes
// only when every `expected-error` below is reported on its own line and nothing else is. So the
// test fails if the static realtime layer goes quiet: -Wfunction-effects dropped from
// cmake/keel_options.cmake, KEEL_RT expanding to nothing, or a Clang that stops diagnosing one of
// these shapes. It also fails if a row marked accepted starts to be diagnosed.
//
// Every row uses Keel's own macros (KEEL_RT, KEEL_RT_UNSAFE_BEGIN/END), never the raw attribute,
// so emptying the macro is caught. The expected texts are clang-cl 22.1.8's wording, the only
// version run here; the test is registered only for clang-cl 22 or later (tests/CMakeLists.txt).
// The std::function rows match a substring, because the callee they name is the standard
// library's internal type and differs between libraries and releases.

#include <keel/base/platform.hpp>
#include <keel/rt/mailbox.hpp>

#include <functional>

void opaque();
struct OpaqueDtor {
    int v = 0;
    ~OpaqueDtor();
};

// 1. A direct call to a function with no effect attribute.
void directCall() noexcept KEEL_RT { opaque(); } // expected-error {{must not call non-'nonblocking' function 'opaque'}}

// 2. An override written without KEEL_RT inherits its base's: its body is checked.
struct RtBase {
    virtual void run() noexcept KEEL_RT = 0;
    virtual ~RtBase() = default;
};
struct QuietOverride final : RtBase {
    void run() noexcept override { opaque(); } // expected-error {{must not call non-'nonblocking' function 'opaque'}}
};

// 3. A call through a virtual function that is not annotated.
struct PlainBase {
    virtual void go() noexcept = 0;
    virtual ~PlainBase() = default;
};
void viaVirtual(PlainBase& p) noexcept KEEL_RT { p.go(); } // expected-error {{must not call non-'nonblocking' function 'PlainBase::go'}}

// 4. Converting a plain function to an annotated pointer type, even outside realtime code.
void plainFunction() noexcept;
using RtPointer = void (*)() noexcept KEEL_RT;
RtPointer launder() noexcept { return plainFunction; } // expected-error {{attribute 'nonblocking' should not be added via type conversion}}

// 5. A call through a plain function pointer.
void viaPointer(void (*f)() noexcept) noexcept KEEL_RT { f(); } // expected-error {{must not call non-'nonblocking' function 'f'}}

// 6. std::function: its call operator and its destructor.
float erasedCall(const std::function<float(float)>& f) noexcept KEEL_RT { return f(1.0f); } // expected-error {{must not call non-'nonblocking'}}
float erasedHeld(float s) noexcept KEEL_RT { std::function<float(float)> f; return s; } // expected-error {{must not call non-'nonblocking'}}

// 7. Implicit destructor calls: at the end of a scope, and of a temporary.
int scopeEnd() noexcept KEEL_RT { OpaqueDtor o; return o.v; } // expected-error {{must not call non-'nonblocking' destructor 'OpaqueDtor::~OpaqueDtor'}}
int temporary() noexcept KEEL_RT { return OpaqueDtor{}.v; } // expected-error {{must not call non-'nonblocking' destructor 'OpaqueDtor::~OpaqueDtor'}}

// 8. A static local, even a constexpr one.
int staticLocal() noexcept KEEL_RT { static constexpr int t[2] = {1, 2}; return t[1]; } // expected-error {{must not have static local variables}}

// 9. thread_local: a global, and a local, which is also a static local.
thread_local int gPerThread = 0;
int threadGlobal() noexcept KEEL_RT { return gPerThread; } // expected-error {{must not use thread-local variables}}
int threadLocal() noexcept KEEL_RT { thread_local int x = 0; return ++x; } // expected-error {{must not have static local variables}} expected-error {{must not use thread-local variables}}

// 10. A definition carrying KEEL_RT without noexcept (RS-7; -Wperf-constraint-implies-noexcept).
void missingNoexcept() KEEL_RT {} // expected-error {{function with 'nonblocking' attribute should be declared noexcept}}

// Accepted: a callable whose annotated type is deduced keeps its attribute.
inline int leaf(int x) noexcept KEEL_RT { return x; }
template <class F>
int callWith(F f) noexcept {
    return f(1);
}
int deduced() noexcept KEEL_RT { return callWith(leaf) + callWith(&leaf); }

// Accepted: a call inside a sanctioned exemption.
void sanctioned() noexcept KEEL_RT {
    KEEL_RT_UNSAFE_BEGIN
    opaque();
    KEEL_RT_UNSAFE_END
}

// Accepted: the Mailbox, from both ends, in realtime code. Its compare-exchange is the single-order form
// (Codex's 270aa6f2): the two-order form, through MSVC's library, consults a table that this analysis
// rejects, so a change back to it would make this row an error.
int mailboxBothEnds(keel::rt::Mailbox<int>& box) noexcept KEEL_RT {
    box.publish(7);
    int value = 0;
    return box.read(value) ? value : 0;
}
