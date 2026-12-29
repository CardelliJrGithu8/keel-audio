// No operating-system decoder behind audiofile on macOS and Linux yet (docs/AUDIO_FILES.md,
// "Compressed audio through the operating system"). macOS's would be ExtAudioFile, which comes with
// the Apple platforms' milestone (M11); Linux has no codec service of its own to ask. Every
// compressed container is Unsupported here, with that reason, and the rest of the reader is the same
// on every platform.

#include "../containers.hpp"

namespace keel::audiofile {

namespace {

constexpr const char* kNoSystemCodecs =
    "Keel reads MP3, AAC and WMA through the operating system's codecs on Windows only, so far";

} // namespace

base::Status checkSystemCodecs(const base::NonRealtime& /*nrt*/) {
    return base::baseError(base::BaseError::Unsupported, kNoSystemCodecs);
}

namespace detail {

base::Result<Info> inspectWithSystem(const base::NonRealtime& /*nrt*/, const char* /*path*/,
                                     Container /*container*/) {
    countSystemEntry();
    return base::baseError(base::BaseError::Unsupported, kNoSystemCodecs);
}

base::Result<Clip> decodeWithSystem(const base::NonRealtime& /*nrt*/, const char* /*path*/,
                                    Container /*container*/, const Limits& /*limits*/) {
    countSystemEntry();
    return base::baseError(base::BaseError::Unsupported, kNoSystemCodecs);
}

void replaceSystemCodecLibraries(const wchar_t* /*platform*/, const wchar_t* /*reader*/) noexcept {}

} // namespace detail

} // namespace keel::audiofile
