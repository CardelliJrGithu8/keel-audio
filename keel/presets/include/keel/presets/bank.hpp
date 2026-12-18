#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/presets/library.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// A preset bank (docs/PRESETS.md §4): every user preset of a product in one file, to back up, share
// or sell. Promoted on 2026-10-02 from High Wired Nerves, whose EXPORT BANK and IMPORT BANK wrote and
// read it (products/highwirednerves/plugin/src/bank.cpp on work/highwirednerves, 2026-09-25), so
// that every product's preset bar has them; the format is unchanged, and a bank either wrote reads
// in both.
//
// A bank is one pretty JSON document:
//     {"format": "keel-preset-bank", "version": 1, "productId": ..., "name": ..., "created": ...,
//      "presets": [{"name": ..., "preset": <a keel-preset envelope, as its file holds it>}, ...]}
// An import checks every preset through the preset decoder, refuses a bank or a preset made for
// another product, writes each preset into the user directory under its own name ("<name> (2)" when
// the name is taken by another file), skips a preset whose file is there already byte for byte, and
// never writes over a file. Threads: Control only; everything here allocates and touches files.

namespace keel::presets::bank {

inline constexpr std::string_view kFormat = "keel-preset-bank";
/// The newest version this build reads and the one it writes.
inline constexpr std::int64_t kVersion = 1;
/// Not kFileExtension: inside this namespace that name would hide the preset files' own.
inline constexpr std::string_view kExtension = ".keelbank";

/// What an export put in the bank.
struct Exported {
    std::size_t presets = 0; ///< user presets in the bank
    /// User presets left out because their file could not be read as a JSON preset; the rest are
    /// exported all the same, so one damaged file does not stand between a person and a backup.
    std::size_t skipped = 0;
    std::string problem; ///< why the first one was left out
};

/// A bank's text and what is in it.
struct Encoded {
    std::string text;
    Exported exported;
};

/// What an import did with each preset of a bank.
struct Imported {
    std::size_t added = 0;       ///< written into the user directory
    std::size_t alreadyHere = 0; ///< found there already, byte for byte
    std::size_t refused = 0;     ///< unreadable, made for another product, or not writable
    std::string problem;         ///< why the first one was refused
};

/// Every user preset of `library` as a bank named `bankName`. Errors: NotFound when there is no
/// user preset, Corrupt when there are some and none of them could be carried.
[[nodiscard]] base::Result<Encoded> encode(const base::NonRealtime& nrt, Library& library, std::string_view bankName);
/// encode() written to `path` (UTF-8). Errors: encode's, and the file's.
[[nodiscard]] base::Result<Exported> exportFile(const base::NonRealtime& nrt, Library& library, const char* path,
                                                std::string_view bankName);
/// Adds the presets of a bank's text to `library`'s user directory and rescans it. Errors: Corrupt
/// when the text is not a bank, VersionTooNew, InvalidArgument for another product's bank,
/// Unsupported without a user directory. A preset refused on its own is counted, not an error.
[[nodiscard]] base::Result<Imported> importText(const base::NonRealtime& nrt, Library& library, std::string_view text);
/// importText() of a file's contents. Errors: importText's, and the file's.
[[nodiscard]] base::Result<Imported> importFile(const base::NonRealtime& nrt, Library& library, const char* path);

/// "Exported 12 presets to <where>", with what was left out and why; no full stop.
[[nodiscard]] std::string describe(const Exported& exported, std::string_view where);
/// "Imported 12 presets, 2 already here, 1 refused: <why>"; no full stop.
[[nodiscard]] std::string describe(const Imported& imported);

} // namespace keel::presets::bank
