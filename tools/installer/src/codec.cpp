#include "codec.hpp"

#include "payload.hpp"

#include <algorithm>

#include <windows.h>

#include <bcrypt.h>
#include <compressapi.h>

namespace keel::installer {

Sha256::Sha256() noexcept {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
        return;
    }
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (!BCRYPT_SUCCESS(BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0))) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return;
    }
    algorithm_ = algorithm;
    hash_ = hash;
}

Sha256::~Sha256() {
    if (hash_ != nullptr) {
        BCryptDestroyHash(static_cast<BCRYPT_HASH_HANDLE>(hash_));
    }
    if (algorithm_ != nullptr) {
        BCryptCloseAlgorithmProvider(static_cast<BCRYPT_ALG_HANDLE>(algorithm_), 0);
    }
}

bool Sha256::update(std::span<const std::uint8_t> bytes) noexcept {
    if (hash_ == nullptr) {
        return false;
    }
    // BCryptHashData takes a ULONG length, so a large span goes in pieces.
    while (!bytes.empty()) {
        const std::size_t chunk = std::min<std::size_t>(bytes.size(), std::size_t{1} << 30);
        if (!BCRYPT_SUCCESS(BCryptHashData(static_cast<BCRYPT_HASH_HANDLE>(hash_), const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(chunk), 0))) {
            return false;
        }
        bytes = bytes.subspan(chunk);
    }
    return true;
}

bool Sha256::finish(Digest& digest) noexcept {
    return hash_ != nullptr &&
           BCRYPT_SUCCESS(BCryptFinishHash(static_cast<BCRYPT_HASH_HANDLE>(hash_), digest.data(), static_cast<ULONG>(digest.size()), 0));
}

bool sha256(std::span<const std::uint8_t> bytes, Digest& digest) noexcept {
    Sha256 hash;
    return hash.update(bytes) && hash.finish(digest);
}

Outcome compress(std::span<const std::uint8_t> input, std::vector<std::uint8_t>& output) {
    COMPRESSOR_HANDLE compressor = nullptr;
    if (!CreateCompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &compressor)) {
        return systemFailure(L"Could not start the compressor", GetLastError());
    }
    // The first call only reports how large the compressed data may be.
    SIZE_T bound = 0;
    static_cast<void>(Compress(compressor, input.data(), input.size(), nullptr, 0, &bound));
    const DWORD sizing = GetLastError();
    if (bound == 0) {
        CloseCompressor(compressor);
        return systemFailure(L"Could not size the compressed data", sizing);
    }
    output.resize(bound);
    SIZE_T written = 0;
    const BOOL done = Compress(compressor, input.data(), input.size(), output.data(), output.size(), &written);
    const DWORD error = GetLastError();
    CloseCompressor(compressor);
    if (!done) {
        return systemFailure(L"Could not compress", error);
    }
    output.resize(written);
    return Outcome::success();
}

Outcome decompress(std::span<const std::uint8_t> input, std::uint64_t size, std::vector<std::uint8_t>& output) {
    if (size > kMaximumFileSize) {
        return Outcome::failure(L"The installer's data is damaged. Download the installer again.");
    }
    DECOMPRESSOR_HANDLE decompressor = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &decompressor)) {
        return systemFailure(L"Could not start the decompressor", GetLastError());
    }
    output.resize(static_cast<std::size_t>(size));
    SIZE_T produced = 0;
    const BOOL done = Decompress(decompressor, input.data(), input.size(), output.data(), output.size(), &produced);
    const DWORD error = GetLastError();
    CloseDecompressor(decompressor);
    if (!done || produced != size) {
        return Outcome::failure(L"The installer's data is damaged. Download the installer again.", done ? 0 : error);
    }
    return Outcome::success();
}

} // namespace keel::installer
