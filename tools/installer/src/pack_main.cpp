// keel-pack: builds a product's Setup program from an installer spec (docs/INSTALLER.md §2).
//
//   keel-pack <installer spec.json>
//
// `keel package --installer` writes the spec and runs this; exit code 0 on success, 1 on failure, 2 for
// usage. Messages are UTF-8 on standard output and standard error.

#include "pack.hpp"

#include <cstdio>

int wmain(int argc, wchar_t** argv) {
    using namespace keel::installer;
    if (argc != 2) {
        std::fputs("usage: keel-pack <installer spec.json>\n", stderr);
        return 2;
    }
    PackSpec spec;
    if (const Outcome read = readSpec(argv[1], spec); !read.ok) {
        std::fprintf(stderr, "keel-pack: %s\n", narrow(read.message).c_str());
        return 1;
    }
    PackReport report;
    if (const Outcome packed = pack(spec, report); !packed.ok) {
        std::fprintf(stderr, "keel-pack: %s\n", narrow(packed.message).c_str());
        return 1;
    }
    std::printf("keel-pack: wrote %s (%u files, %llu bytes installed, %llu bytes of payload)\n", narrow(spec.output).c_str(), report.files,
                static_cast<unsigned long long>(report.installedBytes), static_cast<unsigned long long>(report.payloadBytes));
    return 0;
}
