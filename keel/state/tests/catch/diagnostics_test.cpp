// The diagnostics mechanism behind the rule in document 07 part C: "Unknown keys are ignored
// and reported through a diagnostics list, never fatal. Missing keys take defaults."

#include <keel/state/diagnostics.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

using keel::state::Blob;
using keel::state::Diagnostic;
using keel::state::DiagnosticKind;
using keel::state::Diagnostics;
using keel::state::emptyTree;
using keel::state::expectedValueType;
using keel::state::joinPath;
using keel::state::Reader;
using keel::state::toString;
using keel::state::Tree;
using keel::state::Value;
using keel::state::ValueType;

namespace {

Tree storedState()
{
    Tree tree;
    tree.set("gain", -6.0);
    tree.set("name", std::string("pad"));
    tree.set("voices", std::int64_t{8});
    tree.set("hugeVoices", std::int64_t{100000});
    tree.set("wrongType", std::string("not a number"));
    tree.set("unknownOne", std::int64_t{1});
    tree.set("unknownTwo", true);
    tree.child("sub").set("known", std::int64_t{1});
    tree.child("sub").set("unknownThree", std::int64_t{2});
    return tree;
}

}  // namespace

TEST_CASE("joinPath builds slash separated paths")
{
    REQUIRE(joinPath("", "a") == "a");
    REQUIRE(joinPath("a", "b") == "a/b");
    REQUIRE(joinPath("a/b", "c") == "a/b/c");
    REQUIRE(joinPath("a", "") == "a/");
}

TEST_CASE("DiagnosticKind has a stable name")
{
    REQUIRE(std::string(toString(DiagnosticKind::UnknownKey)) == "unknown-key");
    REQUIRE(std::string(toString(DiagnosticKind::MissingKey)) == "missing-key");
    REQUIRE(std::string(toString(DiagnosticKind::TypeMismatch)) == "type-mismatch");
    REQUIRE(std::string(toString(DiagnosticKind::OutOfRange)) == "out-of-range");
    REQUIRE(std::string(toString(DiagnosticKind::Note)) == "note");
}

TEST_CASE("expectedValueType maps each readable type")
{
    REQUIRE(expectedValueType<bool>() == ValueType::Bool);
    REQUIRE(expectedValueType<std::int64_t>() == ValueType::Int);
    REQUIRE(expectedValueType<std::uint8_t>() == ValueType::Int);
    REQUIRE(expectedValueType<double>() == ValueType::Double);
    REQUIRE(expectedValueType<float>() == ValueType::Double);
    REQUIRE(expectedValueType<std::string>() == ValueType::String);
    REQUIRE(expectedValueType<Blob>() == ValueType::Blob);
}

TEST_CASE("Diagnostics collects reports in order and counts them")
{
    Diagnostics diagnostics;
    REQUIRE(diagnostics.empty());
    REQUIRE_FALSE(diagnostics.truncated());

    diagnostics.unknownKey("a");
    diagnostics.missingKey("b");
    diagnostics.typeMismatch("c", ValueType::Int, ValueType::String);
    diagnostics.outOfRange("d");
    diagnostics.report(DiagnosticKind::Note, "e", "just so you know");

    REQUIRE(diagnostics.size() == 5);
    REQUIRE(diagnostics.entries().size() == 5);
    REQUIRE(diagnostics.entries()[0].kind == DiagnosticKind::UnknownKey);
    REQUIRE(diagnostics.entries()[0].path == "a");
    REQUIRE(diagnostics.entries()[4].detail == "just so you know");
    REQUIRE(diagnostics.count(DiagnosticKind::UnknownKey) == 1);
    REQUIRE(diagnostics.count(DiagnosticKind::Note) == 1);
    REQUIRE(diagnostics.contains(DiagnosticKind::MissingKey, "b"));
    REQUIRE_FALSE(diagnostics.contains(DiagnosticKind::MissingKey, "a"));

    // The type mismatch says what was wanted and what was there.
    REQUIRE(diagnostics.entries()[2].detail == "expected int, found string");

    diagnostics.clear();
    REQUIRE(diagnostics.empty());
    REQUIRE_FALSE(diagnostics.truncated());
}

TEST_CASE("Diagnostics caps its list so hostile input cannot grow it without bound")
{
    Diagnostics diagnostics;
    for (std::size_t i = 0; i < Diagnostics::kMaxEntries + 50; ++i) {
        diagnostics.unknownKey("key");
    }
    REQUIRE(diagnostics.size() == Diagnostics::kMaxEntries);
    REQUIRE(diagnostics.truncated());
}

TEST_CASE("Reader reads known keys and reports the ones it does not know")
{
    const Tree stored = storedState();
    Diagnostics diagnostics;
    Reader reader(stored, diagnostics);

    REQUIRE(reader.get<double>("gain", 0.0) == -6.0);
    REQUIRE(reader.get<std::string>("name", std::string()) == "pad");
    REQUIRE(reader.get<std::int64_t>("voices", 0) == 8);
    Reader sub = reader.child("sub");
    REQUIRE(sub.get<std::int64_t>("known", 0) == 1);
    sub.reportUnknownKeys();
    reader.markVisited("hugeVoices");
    reader.markVisited("wrongType");
    reader.reportUnknownKeys();

    REQUIRE(diagnostics.count(DiagnosticKind::UnknownKey) == 3);
    REQUIRE(diagnostics.contains(DiagnosticKind::UnknownKey, "unknownOne"));
    REQUIRE(diagnostics.contains(DiagnosticKind::UnknownKey, "unknownTwo"));
    REQUIRE(diagnostics.contains(DiagnosticKind::UnknownKey, "sub/unknownThree"));
    REQUIRE_FALSE(diagnostics.contains(DiagnosticKind::UnknownKey, "gain"));
    REQUIRE_FALSE(diagnostics.contains(DiagnosticKind::UnknownKey, "sub"));
}

TEST_CASE("Reader reports a missing key and returns the default")
{
    const Tree stored = storedState();
    Diagnostics diagnostics;
    Reader reader(stored, diagnostics);

    REQUIRE(reader.get<double>("absent", 0.25) == 0.25);
    REQUIRE(diagnostics.contains(DiagnosticKind::MissingKey, "absent"));

    // optional() takes the same default without a report.
    REQUIRE(reader.optional<double>("alsoAbsent", 0.5) == 0.5);
    REQUIRE(diagnostics.count(DiagnosticKind::MissingKey) == 1);
}

TEST_CASE("Reader reports a wrong type and an out of range integer")
{
    const Tree stored = storedState();
    Diagnostics diagnostics;
    Reader reader(stored, diagnostics);

    REQUIRE(reader.get<std::int64_t>("wrongType", -1) == -1);
    REQUIRE(diagnostics.contains(DiagnosticKind::TypeMismatch, "wrongType"));

    // optional() still reports a wrong type: silence is only for absence.
    REQUIRE(reader.optional<double>("name", 1.5) == 1.5);
    REQUIRE(diagnostics.contains(DiagnosticKind::TypeMismatch, "name"));

    REQUIRE(reader.get<std::uint8_t>("hugeVoices", std::uint8_t{3}) == std::uint8_t{3});
    REQUIRE(diagnostics.contains(DiagnosticKind::OutOfRange, "hugeVoices"));
    // A value that does fit reports nothing.
    REQUIRE(reader.get<std::uint8_t>("voices", std::uint8_t{3}) == std::uint8_t{8});
    REQUIRE(diagnostics.count(DiagnosticKind::OutOfRange) == 1);
}

TEST_CASE("Reader child reports an absent or mistyped child and keeps reading")
{
    Tree stored;
    stored.set("notATree", std::int64_t{1});
    Diagnostics diagnostics;
    Reader reader(stored, diagnostics);

    Reader missing = reader.child("absent");
    REQUIRE(missing.tree().empty());
    REQUIRE(missing.path() == "absent");
    REQUIRE(missing.get<std::int64_t>("anything", 5) == 5);
    REQUIRE(diagnostics.contains(DiagnosticKind::MissingKey, "absent"));
    REQUIRE(diagnostics.contains(DiagnosticKind::MissingKey, "absent/anything"));

    Reader mistyped = reader.child("notATree");
    REQUIRE(mistyped.tree().empty());
    REQUIRE(diagnostics.contains(DiagnosticKind::TypeMismatch, "notATree"));

    // optionalChild() is silent about absence.
    Diagnostics quiet;
    Reader quietReader(stored, quiet);
    Reader quietChild = quietReader.optionalChild("absent");
    REQUIRE(quietChild.tree().empty());
    REQUIRE(quiet.empty());

    // The mistyped key was visited, so it is not also reported as unknown.
    reader.reportUnknownKeys();
    REQUIRE_FALSE(diagnostics.contains(DiagnosticKind::UnknownKey, "notATree"));
}

TEST_CASE("Reader has and tree expose the underlying tree")
{
    const Tree stored = storedState();
    Diagnostics diagnostics;
    Reader reader(stored, diagnostics);
    REQUIRE(reader.has("gain"));
    REQUIRE_FALSE(reader.has("absent"));
    REQUIRE(reader.tree().size() == stored.size());
    REQUIRE(reader.path().empty());
    REQUIRE(&reader.diagnostics() == &diagnostics);
}

TEST_CASE("emptyTree is a shared empty tree")
{
    REQUIRE(emptyTree().empty());
    REQUIRE(&emptyTree() == &emptyTree());
}

TEST_CASE("a reader over an empty tree reports nothing as unknown")
{
    Diagnostics diagnostics;
    Reader reader(emptyTree(), diagnostics);
    reader.reportUnknownKeys();
    REQUIRE(diagnostics.empty());
}
