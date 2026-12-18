#include "report.hpp"

#include <keel/base/platform.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/params/mapping.hpp>
#include <keel/params/spec.hpp>
#include <keel/params/table.hpp>
#include <keel/processor/instance.hpp>
#include <keel/processor/spec.hpp>
#include <keel/render/host_simulator.hpp>
#include <keel/render/registry.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#if KEEL_OS_WINDOWS
#include <windows.h>
#include <dbghelp.h>
#endif

namespace keel::tools {
namespace {

std::string jsonEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    for (const char c : text) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                out += buffer;
            } else {
                out += c;
            }
        }
    }
    return out;
}

std::string quoted(std::string_view text) {
    return "\"" + jsonEscape(text) + "\"";
}

const char* kindName(params::MappingKind kind) {
    switch (kind) {
    case params::MappingKind::Linear:
        return "linear";
    case params::MappingKind::Log:
        return "log";
    case params::MappingKind::Skew:
        return "skew";
    case params::MappingKind::Discrete:
        return "discrete";
    case params::MappingKind::Bool:
        return "bool";
    case params::MappingKind::Enum:
        return "enum";
    }
    return "?";
}

std::vector<const char*> flagNames(std::uint32_t flags) {
    std::vector<const char*> names;
    if (flags & params::Automatable) names.push_back("automatable");
    if (flags & params::Hidden) names.push_back("hidden");
    if (flags & params::Modulatable) names.push_back("modulatable");
    if (flags & params::RequiresReprepare) names.push_back("requires-reprepare");
    if (flags & params::BypassParameter) names.push_back("bypass");
    if (flags & params::HostModulatable) names.push_back("host-modulatable");
    if (flags & params::PerNote) names.push_back("per-note");
    if (flags & params::ModulatePlain) names.push_back("modulate-plain");
    return names;
}

std::string categoriesJson(std::uint32_t categories) {
    static constexpr const char* kNames[] = {"instrument", "audio-effect", "note-effect", "analyzer", "synthesizer", "sampler",
                                             "drum", "filter", "distortion", "delay", "reverb", "dynamics", "equalizer",
                                             "modulation", "utility", "mixing", "mastering", "spatial", "granular", "spectral"};
    std::string out;
    for (std::size_t i = 0; i < std::size(kNames); ++i) {
        if ((categories & (1u << i)) != 0u) {
            out += out.empty() ? "" : ", ";
            out += quoted(kNames[i]);
        }
    }
    return out;
}

unsigned noteInputCount(const processor::Spec& spec) {
    unsigned count = 0;
    for (const processor::NotePortSpec& port : spec.notePorts) {
        count += port.direction == processor::BusDirection::Input ? 1u : 0u;
    }
    return count;
}

std::string joined(const std::vector<const char*>& names, const char* separator) {
    std::string out;
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i != 0) {
            out += separator;
        }
        out += names[i];
    }
    return out;
}

std::string number(double value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%.9g", value);
    return buffer;
}

// Mapping bounds, defaults and statistics are floats; printing them is the one place they widen.
std::string number(float value) { return number(static_cast<double>(value)); }

/// The unit a parameter is shown in: a physical parameter's symbol (spec.hpp, `Spec::physicalUnit`),
/// otherwise its display unit.
const char* displayUnit(const params::Spec& p) {
    return params::isPhysical(p) ? params::physicalUnitSymbol(p.physicalUnit) : p.unit;
}

bool stepped(params::MappingKind kind) {
    return kind == params::MappingKind::Discrete || kind == params::MappingKind::Bool || kind == params::MappingKind::Enum;
}

std::string labelsJson(const params::Spec& spec) {
    std::string out = "[";
    if (spec.enumLabels != nullptr && spec.mapping.kind == params::MappingKind::Enum) {
        for (int i = 0; i < spec.mapping.steps; ++i) {
            if (i != 0) {
                out += ", ";
            }
            out += quoted(spec.enumLabels[i] != nullptr ? spec.enumLabels[i] : "");
        }
    }
    return out + "]";
}

void printText(const processor::Spec& spec, const params::Table& table) {
    std::printf("%s (%s) by %s, version %u.%u.%u, %u parameters, control interval %u\n", spec.name, spec.id, spec.vendor,
                spec.version.major, spec.version.minor, spec.version.patch, table.size(), spec.controlInterval);
    std::printf("%-28s %-22s %-6s %-8s %12s %12s %6s %12s  %s\n", "id", "name", "unit", "kind", "min", "max", "steps", "default", "flags");
    for (const params::Spec& p : table.descriptors()) {
        std::printf("%-28s %-22s %-6s %-8s %12s %12s %6d %12s  %s%s%s%s\n", p.id.text, p.name, displayUnit(p), kindName(p.mapping.kind),
                    number(p.mapping.min).c_str(), number(p.mapping.max).c_str(), p.mapping.steps, number(p.defaultPlain).c_str(),
                    joined(flagNames(p.flags), ",").c_str(), p.mapping.kind == params::MappingKind::Enum ? " labels " : "",
                    p.mapping.kind == params::MappingKind::Enum ? labelsJson(p).c_str() : "",
                    params::isPhysical(p) ? (std::string(" device range, ") + params::physicalUnitName(p.physicalUnit)).c_str() : "");
    }
}

void printMarkdown(const processor::Spec& spec, const params::Table& table) {
    std::printf("# %s parameters\n\n`%s`, %s, version %u.%u.%u, control interval %u frames.\n\n", spec.name, spec.id, spec.vendor,
                spec.version.major, spec.version.minor, spec.version.patch, spec.controlInterval);
    std::puts("| id | name | group | unit | kind | min | max | steps | default | flags |");
    std::puts("|---|---|---|---|---|---|---|---|---|---|");
    for (const params::Spec& p : table.descriptors()) {
        std::string def = number(p.defaultPlain);
        if (p.mapping.kind == params::MappingKind::Enum && p.enumLabels != nullptr) {
            const int index = std::clamp(static_cast<int>(p.defaultPlain + 0.5f), 0, p.mapping.steps - 1);
            def = std::string(p.enumLabels[index] != nullptr ? p.enumLabels[index] : "") + " (" + number(p.defaultPlain) + ")";
        }
        std::printf("| `%s` | %s | %s | %s | %s | %s | %s | %d | %s | %s%s |\n", p.id.text, p.name, table.groupName(p.group), displayUnit(p),
                    kindName(p.mapping.kind), number(p.mapping.min).c_str(), number(p.mapping.max).c_str(), p.mapping.steps,
                    def.c_str(), joined(flagNames(p.flags), ", ").c_str(),
                    params::isPhysical(p) ? (std::string(", device range (") + params::physicalUnitName(p.physicalUnit) + ")").c_str() : "");
    }
}

void printJson(const std::string& model, const processor::Spec& spec, const params::Table& table) {
    std::printf("{\n  \"model\": %s,\n  \"id\": %s,\n  \"name\": %s,\n  \"vendor\": %s,\n  \"url\": %s,\n  \"version\": \"%u.%u.%u\",\n"
                "  \"sdkVersion\": \"%d.%d.%d\",\n  \"guardCompiledIn\": %s,\n  \"controlInterval\": %u,\n  \"stateModule\": {\"id\": %s, \"version\": %u},\n"
                "  \"audioInputs\": %u,\n  \"audioOutputs\": %u,\n  \"notePorts\": %u,\n  \"categories\": [%s],\n  \"groups\": [",
                quoted(model).c_str(), quoted(spec.id).c_str(), quoted(spec.name).c_str(), quoted(spec.vendor).c_str(), quoted(spec.url).c_str(),
                spec.version.major, spec.version.minor, spec.version.patch,
                KEEL_VERSION_MAJOR, KEEL_VERSION_MINOR, KEEL_VERSION_PATCH,
                base::guard::isCompiledIn() ? "true" : "false", spec.controlInterval,
                quoted(spec.stateSchema.moduleId).c_str(), spec.stateSchema.version,
                spec.busCount(processor::BusDirection::Input), spec.busCount(processor::BusDirection::Output),
                noteInputCount(spec), categoriesJson(spec.categories).c_str());
    const std::span<const char* const> groups = table.groupNames();
    for (std::size_t g = 0; g < groups.size(); ++g) {
        std::printf("%s%s", g == 0 ? "" : ", ", quoted(groups[g]).c_str());
    }
    std::puts("],\n  \"controllerPages\": [");
    for (std::size_t i = 0; i < spec.controllerPages.size(); ++i) {
        const processor::ControllerPage& page = spec.controllerPages[i];
        std::printf("    {\"id\": %u, \"name\": %s, \"section\": %s, \"parameters\": [", page.id,
                    quoted(page.name).c_str(), quoted(page.section).c_str());
        for (std::size_t slot = 0; slot < page.parameters.size(); ++slot) {
            const params::Id id = page.parameters[slot];
            std::printf("%s%s", slot == 0 ? "" : ", ", id.empty() ? "null" : quoted(id.text).c_str());
        }
        std::printf("]}%s\n", i + 1 < spec.controllerPages.size() ? "," : "");
    }
    std::puts("  ],\n  \"parameters\": [");
    std::uint32_t index = 0;
    for (const params::Spec& p : table.descriptors()) {
        std::printf("    {\"index\": %u, \"id\": %s, \"name\": %s, \"shortName\": %s, \"unit\": %s, \"group\": %s, \"kind\": \"%s\", "
                    "\"min\": %s, \"max\": %s, \"steps\": %d, \"skew\": %s, \"default\": %s, \"physicalUnit\": \"%s\", "
                    "\"deviceRange\": %s, \"flags\": [",
                    index, quoted(p.id.text).c_str(), quoted(p.name).c_str(), quoted(p.shortName).c_str(), quoted(displayUnit(p)).c_str(),
                    quoted(table.groupName(p.group)).c_str(), kindName(p.mapping.kind), number(p.mapping.min).c_str(),
                    number(p.mapping.max).c_str(), p.mapping.steps, number(p.mapping.skew).c_str(), number(p.defaultPlain).c_str(),
                    params::physicalUnitName(p.physicalUnit), params::isPhysical(p) ? "true" : "false");
        const std::vector<const char*> flags = flagNames(p.flags);
        for (std::size_t f = 0; f < flags.size(); ++f) {
            std::printf("%s%s", f == 0 ? "" : ", ", quoted(flags[f]).c_str());
        }
        std::printf("], \"labels\": %s}%s\n", labelsJson(p).c_str(), index + 1 < table.size() ? "," : "");
        ++index;
    }
    std::puts("  ]\n}");
}

/// JSON Schema (2020-12) of the instance state document: the `parameters` object holds one
/// plain value per id, the module tree its layout version and the product's own fields.
void printSchema(const std::string& model, const processor::Spec& spec, const params::Table& table) {
    std::printf("{\n  \"$schema\": \"https://json-schema.org/draft/2020-12/schema\",\n  \"title\": %s,\n"
                "  \"description\": \"Instance state of %s (%s): the module tree a keel-preset stores under the product\",\n"
                "  \"type\": \"object\",\n  \"required\": [\"parameters\"],\n  \"properties\": {\n"
                "    \"parameters\": {\n      \"type\": \"object\",\n      \"properties\": {\n",
                quoted(std::string(spec.name) + " state").c_str(), spec.name, model.c_str());
    std::uint32_t index = 0;
    for (const params::Spec& p : table.descriptors()) {
        const double low = static_cast<double>(std::min(p.mapping.min, p.mapping.max));
        const double high = static_cast<double>(std::max(p.mapping.min, p.mapping.max));
        std::printf("        %s: {\"type\": \"number\", \"minimum\": %s, \"maximum\": %s, \"default\": %s, \"description\": %s",
                    quoted(p.id.text).c_str(), number(low).c_str(), number(high).c_str(), number(p.defaultPlain).c_str(),
                    quoted(std::string(p.name) + (displayUnit(p)[0] != '\0' ? std::string(" (") + displayUnit(p) + ")" : std::string()))
                        .c_str());
        if (params::isPhysical(p)) {
            // The bounds above are the device range: a preset outside them is refused, not clamped.
            std::printf(", \"x-keel-physicalUnit\": \"%s\", \"x-keel-unitSymbol\": %s, \"x-keel-deviceRange\": true, "
                        "\"x-keel-logarithmic\": %s",
                        params::physicalUnitName(p.physicalUnit), quoted(params::physicalUnitSymbol(p.physicalUnit)).c_str(),
                        p.mapping.kind == params::MappingKind::Log ? "true" : "false");
        }
        if (stepped(p.mapping.kind) && p.mapping.steps > 0 && p.mapping.steps <= 64) {
            std::printf(", \"enum\": [");
            for (int i = 0; i < p.mapping.steps; ++i) {
                const double value = p.mapping.steps > 1 ? static_cast<double>(p.mapping.min + (p.mapping.max - p.mapping.min) * static_cast<float>(i) / static_cast<float>(p.mapping.steps - 1)) : static_cast<double>(p.mapping.min);
                std::printf("%s%s", i == 0 ? "" : ", ", number(value).c_str());
            }
            std::printf("]");
            if (p.mapping.kind == params::MappingKind::Enum) {
                std::printf(", \"x-labels\": %s", labelsJson(p).c_str());
            }
        }
        std::printf("}%s\n", index + 1 < table.size() ? "," : "");
        ++index;
    }
    std::printf("      },\n      \"additionalProperties\": false\n    },\n    %s: {\n      \"type\": \"object\",\n"
                "      \"properties\": {\"version\": {\"const\": %u}},\n      \"additionalProperties\": true\n    }\n  }\n}\n",
                quoted(spec.stateSchema.moduleId).c_str(), spec.stateSchema.version);
}

// --- the trace ---------------------------------------------------------------------------------

constexpr std::uint32_t kMaxTrace = 256;
base::guard::Report gReports[kMaxTrace];
std::atomic<std::uint32_t> gTraceCount{0};
std::uint32_t gTraceLimit = 0;

void traceHandler(const base::guard::Report& report) noexcept KEEL_RT {
    const std::uint32_t index = gTraceCount.fetch_add(1, std::memory_order_acq_rel);
    if (index < gTraceLimit) {
        gReports[index] = report; // a plain copy into preallocated storage
    }
}

#if KEEL_OS_WINDOWS
struct Symbolizer {
    HANDLE process = GetCurrentProcess();
    bool ready = false;
    Symbolizer() {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
        ready = SymInitialize(process, nullptr, TRUE) != FALSE;
    }
    ~Symbolizer() {
        if (ready) {
            SymCleanup(process);
        }
    }
    std::string describe(void* address) const {
        char buffer[sizeof(SYMBOL_INFO) + 512];
        std::memset(buffer, 0, sizeof(buffer));
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 511;
        DWORD64 displacement = 0;
        std::string text;
        if (ready && SymFromAddr(process, reinterpret_cast<DWORD64>(address), &displacement, symbol) != FALSE) {
            text = std::string(symbol->Name) + "+0x" + std::to_string(static_cast<unsigned long long>(displacement));
        } else {
            char hex[32];
            std::snprintf(hex, sizeof(hex), "%p", address);
            text = hex;
        }
        IMAGEHLP_LINE64 line;
        std::memset(&line, 0, sizeof(line));
        line.SizeOfStruct = sizeof(line);
        DWORD lineDisplacement = 0;
        if (ready && SymGetLineFromAddr64(process, reinterpret_cast<DWORD64>(address), &lineDisplacement, &line) != FALSE) {
            text += " (" + std::string(line.FileName) + ":" + std::to_string(static_cast<unsigned long>(line.LineNumber)) + ")";
        }
        return text;
    }
};
#endif

} // namespace

int printParams(const std::string& model, ParamsFormat format) {
    render::registerBuiltinModels();
    base::NonRealtime nrt;
    render::RecordingHostLink link;
    std::unique_ptr<processor::Instance> instance = render::createInstance(model, nrt, link, {});
    if (instance == nullptr) {
        std::fprintf(stderr, "error: unknown model '%s' (use --list)\n", model.c_str());
        return 2;
    }
    const processor::Spec& spec = instance->spec();
    const params::Table& table = instance->parameters();
    switch (format) {
    case ParamsFormat::Text:
        printText(spec, table);
        break;
    case ParamsFormat::Json:
        printJson(model, spec, table);
        break;
    case ParamsFormat::Markdown:
        printMarkdown(spec, table);
        break;
    case ParamsFormat::Schema:
        printSchema(model, spec, table);
        break;
    }
    return 0;
}

bool writeStatsJson(const std::string& path, const render::Scenario& scenario, const render::RenderResult& result, std::string& error) {
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        error = "cannot write " + path;
        return false;
    }
    const render::RenderStats& s = result.stats;
    const render::BlockStats& b = s.blocks;
    std::fprintf(file,
                 "{\n  \"model\": %s,\n  \"sampleRate\": %s,\n  \"maxFrames\": %u,\n  \"blockPlan\": %s,\n"
                 "  \"blocks\": {\"count\": %lld, \"smallest\": %u, \"largest\": %u, \"meanMicros\": %s, \"worstMicros\": %s, "
                 "\"worstIndex\": %lld, \"p50Micros\": %s, \"p90Micros\": %s, \"p99Micros\": %s},\n"
                 "  \"rtViolations\": %llu,\n  \"allocations\": %llu,\n  \"zeroLengthCalls\": %lld,\n  \"aliased\": %s,\n"
                 "  \"droppedAutomation\": %llu,\n  \"droppedEvents\": %llu,\n  \"peak\": %s,\n  \"rms\": %s,\n  \"dc\": %s,\n"
                 "  \"nonFiniteSamples\": %lld,\n  \"latency\": %u,\n  \"tail\": %u,\n  \"guardCompiledIn\": %s\n}\n",
                 quoted(scenario.model).c_str(), number(scenario.sampleRate).c_str(), scenario.maxFrames,
                 quoted(scenario.blocks.describe()).c_str(), static_cast<long long>(b.count), b.smallest, b.largest,
                 number(b.meanMicros).c_str(), number(b.worstMicros).c_str(), static_cast<long long>(b.worstIndex),
                 number(b.p50Micros).c_str(), number(b.p90Micros).c_str(), number(b.p99Micros).c_str(),
                 static_cast<unsigned long long>(s.rtViolations), static_cast<unsigned long long>(s.allocations),
                 static_cast<long long>(s.zeroLengthCalls), s.aliased ? "true" : "false",
                 static_cast<unsigned long long>(s.droppedAutomation), static_cast<unsigned long long>(s.droppedEvents),
                 number(s.peak).c_str(), number(s.rms).c_str(), number(s.dc).c_str(), static_cast<long long>(s.nonFiniteSamples),
                 s.latency, s.tail, base::guard::isCompiledIn() ? "true" : "false");
    std::fclose(file);
    return true;
}

void installTrace(std::uint32_t maxReports) {
    gTraceLimit = std::min(maxReports, kMaxTrace);
    gTraceCount.store(0, std::memory_order_release);
    base::guard::setHandler(&traceHandler);
}

std::uint32_t traceCount() {
    return gTraceCount.load(std::memory_order_acquire);
}

void printTrace() {
    const std::uint32_t total = traceCount();
    const std::uint32_t kept = std::min(total, gTraceLimit);
    std::printf("trace: %u realtime violation report(s)%s\n", total, base::guard::isCompiledIn() ? "" : " (guard not compiled in)");
    if (kept == 0) {
        return;
    }
#if KEEL_OS_WINDOWS
    Symbolizer symbolizer;
#endif
    std::vector<bool> printed(kept, false);
    for (std::uint32_t i = 0; i < kept; ++i) {
        if (printed[i]) {
            continue;
        }
        const base::guard::Report& report = gReports[i];
        std::uint32_t count = 1;
        for (std::uint32_t j = i + 1; j < kept; ++j) {
            const base::guard::Report& other = gReports[j];
            if (!printed[j] && other.kind == report.kind && other.frameCount == report.frameCount &&
                std::memcmp(other.frames, report.frames, sizeof(void*) * report.frameCount) == 0) {
                printed[j] = true;
                ++count;
            }
        }
        printed[i] = true;
        std::printf("  %s on thread %llu, %u time(s):\n", base::guard::violationName(report.kind),
                    static_cast<unsigned long long>(report.threadId), count);
        for (std::uint32_t f = 0; f < report.frameCount && f < base::guard::kMaxFrames; ++f) {
#if KEEL_OS_WINDOWS
            std::printf("    #%-2u %s\n", f, symbolizer.describe(report.frames[f]).c_str());
#else
            std::printf("    #%-2u %p\n", f, report.frames[f]);
#endif
        }
    }
    if (total > kept) {
        std::printf("  ... %u more report(s) not kept\n", total - kept);
    }
}

} // namespace keel::tools
