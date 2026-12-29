#include <keel/bench/resume.hpp>

namespace keel::bench {

// Not read on macOS or Linux yet: their resume records live in the unified log and the journal, and no
// session has run benchmarks there. The runner says "not read" rather than "no sleep".
Resume lastResume() { return {}; }

} // namespace keel::bench
