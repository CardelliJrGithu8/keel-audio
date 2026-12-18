#include <keel/bench/resume.hpp>

#include <cstddef>
#include <cstdint>

namespace keel::bench {
namespace {

/// Reads exactly `count` decimal digits at `at`, advancing it; -1 when any is not a digit.
std::int64_t digits(std::string_view text, std::size_t& at, std::size_t count) noexcept {
    std::int64_t value = 0;
    for (std::size_t i = 0; i < count; ++i, ++at) {
        if (at >= text.size() || text[at] < '0' || text[at] > '9') {
            return -1;
        }
        value = value * 10 + (text[at] - '0');
    }
    return value;
}

bool expect(std::string_view text, std::size_t& at, char c) noexcept {
    if (at >= text.size() || text[at] != c) {
        return false;
    }
    ++at;
    return true;
}

/// Days from 1970-01-01 to a proleptic Gregorian date. The year is counted from March, so that the
/// leap day ends it: within a 400-year era of 146097 days, a year has 365 days plus one every fourth
/// and not every hundredth, and a day's place in its March-based year follows from the month by the
/// month lengths 31, 30, 31, 30, 31, 31, 30, 31, 30, 31, 31, 28/29, whose running sums are
/// (153 m + 2) / 5 for m counted from March. 719468 days lie from 0000-03-01 to 1970-01-01.
std::int64_t daysFromCivil(std::int64_t year, std::int64_t month, std::int64_t day) noexcept {
    const std::int64_t y = year - (month <= 2 ? 1 : 0);
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const std::int64_t yearOfEra = y - era * 400;
    const std::int64_t monthFromMarch = month > 2 ? month - 3 : month + 9;
    const std::int64_t dayOfYear = (153 * monthFromMarch + 2) / 5 + day - 1;
    const std::int64_t dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    return era * 146097 + dayOfEra - 719468;
}

/// The text of the first element whose Name attribute is `name`, quoted either way: what follows
/// `name'>` or `name">` up to the next '<'.
std::string_view dataNamed(std::string_view xml, std::string_view name) noexcept {
    for (std::size_t at = xml.find(name); at != std::string_view::npos; at = xml.find(name, at + 1)) {
        const std::size_t after = at + name.size();
        const bool quotedBefore = at > 0 && (xml[at - 1] == '\'' || xml[at - 1] == '"');
        if (!quotedBefore || after + 1 >= xml.size() || (xml[after] != '\'' && xml[after] != '"') || xml[after + 1] != '>') {
            continue; // "SleepTime" inside "SleepTimeX", or a name in some other position
        }
        const std::size_t begin = after + 2;
        const std::size_t end = xml.find('<', begin);
        return end == std::string_view::npos ? std::string_view{} : xml.substr(begin, end - begin);
    }
    return {};
}

} // namespace

double utcSecondsFromIso(std::string_view text) noexcept {
    std::size_t at = 0;
    const std::int64_t year = digits(text, at, 4);
    if (year < 0 || !expect(text, at, '-')) {
        return -1.0;
    }
    const std::int64_t month = digits(text, at, 2);
    if (month < 1 || month > 12 || !expect(text, at, '-')) {
        return -1.0;
    }
    const std::int64_t day = digits(text, at, 2);
    if (day < 1 || day > 31 || !expect(text, at, 'T')) {
        return -1.0;
    }
    const std::int64_t hour = digits(text, at, 2);
    if (hour < 0 || hour > 23 || !expect(text, at, ':')) {
        return -1.0;
    }
    const std::int64_t minute = digits(text, at, 2);
    if (minute < 0 || minute > 59 || !expect(text, at, ':')) {
        return -1.0;
    }
    const std::int64_t second = digits(text, at, 2);
    if (second < 0 || second > 60) {
        return -1.0;
    }
    double fraction = 0.0;
    if (at < text.size() && text[at] == '.') {
        ++at;
        double scale = 0.1;
        const std::size_t first = at;
        for (; at < text.size() && text[at] >= '0' && text[at] <= '9'; ++at, scale *= 0.1) {
            fraction += scale * (text[at] - '0');
        }
        if (at == first) {
            return -1.0;
        }
    }
    if (!expect(text, at, 'Z') || at != text.size()) {
        return -1.0;
    }
    const std::int64_t days = daysFromCivil(year, month, day);
    return static_cast<double>(((days * 24 + hour) * 60 + minute) * 60 + second) + fraction;
}

Resume resumeFromEventXml(std::string_view xml, double nowUtcSeconds) noexcept {
    const double slept = utcSecondsFromIso(dataNamed(xml, "SleepTime"));
    const double woke = utcSecondsFromIso(dataNamed(xml, "WakeTime"));
    Resume resume;
    if (slept < 0.0 || woke < 0.0 || woke < slept) {
        return resume;
    }
    resume.known = true;
    resume.sleptSeconds = woke - slept;
    resume.secondsAgo = nowUtcSeconds - woke;
    return resume;
}

} // namespace keel::bench
