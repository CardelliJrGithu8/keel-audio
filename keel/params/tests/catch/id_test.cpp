#include <keel/params/id.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/base/rt_guard.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Contract under test: id.h. The hash is a frozen algorithm (changing it re-points every
// automation lane in every saved host session - see the schema note in the header), the text is
// the identity of record, and comparison resolves a 32-bit collision by comparing text.

namespace params = keel::params;
using keel::testing::RealtimeProbe;

namespace {

struct SilentViolations {
    SilentViolations()
    {
        keel::testing::RealtimeProbe::reset();
    }
    ~SilentViolations()
    {
        keel::testing::RealtimeProbe::reset();
    }
};

/// A few thousand ids shaped like real parameter names, for the collision sweep.
[[nodiscard]] std::vector<std::string> generateVocabulary()
{
    const char* const modules[] = {"granular", "fx",     "mod",    "spectral", "analysis",
                                   "voice",    "master", "filter", "env",      "lfo"};
    const char* const leaves[] = {"gain",    "pan",     "density", "rate",   "shape",  "depth",
                                  "mix",     "feedback", "cutoff",  "reso",  "attack", "decay",
                                  "sustain", "release", "spread",  "jitter", "phase",  "sync",
                                  "amount",  "offset"};
    std::vector<std::string> words;
    words.reserve(sizeof(modules) / sizeof(modules[0]) * 32 * sizeof(leaves) / sizeof(leaves[0]));
    for (const char* module : modules) {
        for (int slot = 0; slot < 32; ++slot) {
            for (const char* leaf : leaves) {
                words.push_back(std::string(module) + ".stream" + std::to_string(slot) + "." + leaf);
            }
        }
    }
    return words;
}

}  // namespace

// ------------------------------------------------------------------------------------------
// The hash is computed at compile time and its value is frozen. These are the published FNV-1a
// 32-bit test vectors; if one of them ever fails, the change is a schema change (id.h).
// ------------------------------------------------------------------------------------------

static_assert(params::kIdHashSeed == 2166136261u);
static_assert(params::kIdHashPrime == 16777619u);
static_assert(params::hashIdText("") == 0x811c9dc5u);
static_assert(params::hashIdText("a") == 0xe40c292cu);
static_assert(params::hashIdText("b") == 0xe70c2de5u);
static_assert(params::hashIdText("foobar") == 0xbf9cf968u);
static_assert(params::hashIdText(std::string_view("foobar")) == 0xbf9cf968u);
static_assert(params::hashIdText(static_cast<const char*>(nullptr)) == params::kIdHashSeed);

// Id::of is consteval: the whole object, hash included, exists before the program runs.
inline constexpr params::Id kGain = params::Id::of("granular.gain");
inline constexpr params::Id kPan = params::Id::of("granular.pan");

static_assert(kGain.hash == 0xb7322006u);
static_assert(kGain.text[0] == 'g');
static_assert(kGain.length() == 13);
static_assert(!kGain.empty());
static_assert(params::Id{}.empty());
static_assert(kGain == params::Id::of("granular.gain"));
static_assert(kGain != kPan);
static_assert(kGain == params::Id::fromText("granular.gain"));
static_assert(params::Id::of("a") < params::Id::of("b"));  // hash order: 0xe40c292c < 0xe70c2de5
static_assert(params::Id::of("granular.gain").view() == std::string_view("granular.gain"));

TEST_CASE("Id hashes are stable and independent of how the text is spelled")
{
    // Two distinct pointers with equal contents are the same id.
    const std::string built = std::string("granular.") + "gain";
    const params::Id runtimeId = params::Id::fromText(built.c_str());
    REQUIRE(runtimeId.text != kGain.text);
    REQUIRE(runtimeId.hash == kGain.hash);
    REQUIRE(runtimeId == kGain);
    REQUIRE(params::hashIdText(std::string_view(built)) == kGain.hash);

    // A default id is the empty string, and null text is treated as empty.
    REQUIRE(params::Id{}.hash == params::kIdHashSeed);
    REQUIRE(params::Id::fromText(nullptr).hash == params::kIdHashSeed);
    REQUIRE(params::Id::fromText(nullptr).empty());
    REQUIRE(params::Id::fromText(nullptr).view().empty());
}

TEST_CASE("Id comparison resolves a hash collision by comparing text")
{
    // Fabricate the hazard the layout must catch: equal hashes, different text.
    params::Id first = params::Id::of("granular.gain");
    params::Id second = params::Id::of("granular.pan");
    second.hash = first.hash;

    REQUIRE(first.hash == second.hash);
    REQUIRE_FALSE(first == second);
    REQUIRE(first != second);
    // The order falls back to the text when the hashes tie, so the pair still orders totally.
    REQUIRE(((first < second) != (second < first)));
}

TEST_CASE("Id ordering is a strict total order")
{
    const params::Id ids[] = {params::Id::of("alpha"), params::Id::of("beta"), params::Id::of("gamma"),
                             params::Id::of("delta"), params::Id::of("")};
    for (const params::Id& a : ids) {
        REQUIRE_FALSE(a < a);
        for (const params::Id& b : ids) {
            REQUIRE(((a < b) + (b < a) + static_cast<int>(a == b)) == 1);
            for (const params::Id& c : ids) {
                if (a < b && b < c) {
                    REQUIRE(a < c);
                }
            }
        }
    }
}

TEST_CASE("Id text comparison is bounded at kMaxIdTextLength")
{
    // Within the limit the comparison is exact, terminator included: an id of exactly
    // kMaxIdTextLength characters is still distinguished from a longer one sharing its prefix.
    const std::string atLimit(params::kMaxIdTextLength, 'x');
    const std::string oneLonger = atLimit + "A";
    params::Id fitting = params::Id::fromText(atLimit.c_str());
    params::Id overlong = params::Id::fromText(oneLonger.c_str());
    REQUIRE(fitting.hash != overlong.hash);  // the hash itself covers the whole text
    overlong.hash = fitting.hash;            // force the tie the comparison must break on text
    REQUIRE_FALSE(fitting == overlong);
    REQUIRE(fitting.length() == params::kMaxIdTextLength);
    REQUIRE(overlong.length() == params::kMaxIdTextLength + 1);

    // Past the bound the comparison gives up: two ids that both exceed the limit and agree over
    // their first kMaxIdTextLength + 1 characters compare equal. isValid(Spec) rejects
    // such an id, so a built layout can never contain the ambiguity.
    const std::string prefix(params::kMaxIdTextLength + 1, 'x');
    const std::string textA = prefix + "A";  // named: Id keeps the pointer, not the characters
    const std::string textB = prefix + "B";
    params::Id longA = params::Id::fromText(textA.c_str());
    params::Id longB = params::Id::fromText(textB.c_str());
    REQUIRE(longA.hash != longB.hash);
    longA.hash = longB.hash;
    REQUIRE(longA == longB);

    const std::string shortText = "short";
    REQUIRE(params::Id::fromText(shortText.c_str()).length() == shortText.size());
}

TEST_CASE("Id hashes are collision free across a large generated vocabulary")
{
    const std::vector<std::string> words = generateVocabulary();
    REQUIRE(words.size() >= 4000);

    std::vector<std::uint32_t> hashes;
    hashes.reserve(words.size());
    for (const std::string& word : words) {
        hashes.push_back(params::hashIdText(std::string_view(word)));
    }
    std::sort(hashes.begin(), hashes.end());
    const auto duplicate = std::adjacent_find(hashes.begin(), hashes.end());
    if (duplicate != hashes.end()) {
        // Report the colliding texts rather than just the count.
        std::vector<std::string> colliding;
        for (const std::string& word : words) {
            if (params::hashIdText(std::string_view(word)) == *duplicate) {
                colliding.push_back(word);
            }
        }
        INFO("collision on hash " << *duplicate << " between " << colliding.front() << " and "
                                  << colliding.back());
        FAIL("32-bit id hash collision in the generated vocabulary");
    }
    REQUIRE(duplicate == hashes.end());
}

TEST_CASE("Id works as a key in ordered and unordered containers")
{
    std::map<params::Id, int> ordered;
    std::unordered_map<params::Id, int> unordered;
    const params::Id ids[] = {params::Id::of("one"), params::Id::of("two"), params::Id::of("three")};
    for (int i = 0; i < 3; ++i) {
        ordered[ids[i]] = i;
        unordered[ids[i]] = i;
    }
    REQUIRE(ordered.size() == 3);
    REQUIRE(unordered.size() == 3);
    for (int i = 0; i < 3; ++i) {
        REQUIRE(ordered.at(ids[i]) == i);
        REQUIRE(unordered.at(ids[i]) == i);
        REQUIRE(std::hash<params::Id>{}(ids[i]) == static_cast<std::size_t>(ids[i].hash));
    }
    // Re-inserting an equal id built from different storage replaces rather than adds.
    const std::string same = "two";
    ordered[params::Id::fromText(same.c_str())] = 99;
    REQUIRE(ordered.size() == 3);
    REQUIRE(ordered.at(params::Id::of("two")) == 99);
}

TEST_CASE("Id comparison allocates nothing on the audio thread")
{
    SilentViolations silent;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }

    const params::Id ids[] = {params::Id::of("granular.gain"), params::Id::of("granular.pan"),
                             params::Id::of("fx.delay.time"), params::Id::of("fx.delay.feedback")};
    int matches = 0;
    std::uint32_t hashAccumulator = 0;
    {
        keel::testing::RealtimeProbe scope;
        for (const params::Id& a : ids) {
            hashAccumulator ^= a.hash;
            for (const params::Id& b : ids) {
                if (a == b) {
                    ++matches;
                }
                if (a < b) {
                    ++matches;
                }
            }
        }
    }
    REQUIRE(keel::testing::RealtimeProbe::violations() == 0);
    REQUIRE(matches > 0);
    REQUIRE(hashAccumulator != 0u);
}
