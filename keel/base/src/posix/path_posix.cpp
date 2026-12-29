#include <keel/base/path.hpp>

namespace keel::base {

// A POSIX path is bytes; Keel's are UTF-8 by convention, which the file system passes through as given.

std::filesystem::path pathFromUtf8(std::string_view text) { return std::filesystem::path(std::string(text)); }

std::string utf8FromPath(const std::filesystem::path& path) { return path.native(); }

} // namespace keel::base
