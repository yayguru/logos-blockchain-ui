#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

// Security guard for local file inspection, preview caching, and backend-mediated
// image selection. Pure C++17 (no Qt headers) so it can be unit-tested directly
// alongside LezKeys / LezDepositIndex / LezTransfer.
namespace fileguard {

// Returns true if `path` contains NUL bytes, Windows UNC/device prefixes
// (\\server\share, //server/share, \\?\UNC\, //?/UNC/, \\?\, \\.\), or a
// file:// URL with a non-empty host (e.g. file://server/share/img.png).
bool isUnsafeNetworkOrDevicePath(const std::string& path);

// Returns true if `path` contains a ".." parent-directory traversal segment.
bool hasParentTraversalSegment(const std::string& path);

// Normalizes a local filesystem path or file:/// URL into a forward-slash local
// path. Rejects UNC paths, Windows extended/device prefixes, and file:// URLs
// with non-empty hosts by returning an empty string.
std::string normalizeLocalPath(const std::string& pathInput);

// Validates that `rawPath` refers to an existing, regular, non-symlink local
// file (not a UNC/remote/device path, not a directory/FIFO/socket).
// On success returns true and writes the canonical path to `canonicalOut`.
bool validateLocalRegularFile(const std::string& rawPath,
                              std::string* canonicalOut,
                              std::string* errorOut);

// Returns true iff `candidateCanonical` is strictly inside `baseDirCanonical`
// (both must be canonical paths). Prevents prefix-matching bypasses such as
// `/tmp/image-cache-evil` matching `/tmp/image-cache`.
bool isPathStrictlyInsideDir(const std::filesystem::path& candidateCanonical,
                             const std::filesystem::path& baseDirCanonical);

// Detects image type from leading magic bytes:
// returns "png", "jpeg", "gif", "webp", "bmp", or "" if unrecognized.
std::string detectImageKind(const uint8_t* data, size_t len);

// Returns true for image formats allowed in the inscription picker
// ("png", "jpeg", "gif", "webp").
bool isAllowedInscriptionImageKind(const std::string& kind);

// Validates and prepares a cache target inside `<moduleDir>/image-cache`.
// Checks that:
//  - `kind` is an allowed cacheable image kind ("png", "jpeg", "gif", "webp", "bmp")
//  - `hashHex32` is exactly 32 lowercase hex characters
//  - `moduleDir` resolves to an existing canonical directory
//  - `<moduleDir>/image-cache` is not a symlink and resolves strictly inside `moduleDir`
//  - target file path is not a symlink (even if dangling) and stays inside `image-cache`
bool validateCacheTarget(const std::string& moduleDir,
                         const std::string& kind,
                         const std::string& hashHex32,
                         std::string* canonicalCacheDirOut,
                         std::string* targetPathOut,
                         std::string* errorOut);

// Registry of opaque handles issued for backend-approved local files.
// QML holds only the opaque handle and display filename; raw filesystem paths
// are never accepted back from QML in inspectFile or channelInscribe.
class ApprovedFileRegistry
{
public:
    using Clock = std::chrono::steady_clock;

    static constexpr size_t kMaxHandles = 16;
    static constexpr std::chrono::seconds kDefaultTtl{1800}; // 30 minutes
    static constexpr uint64_t kMaxImageBytes = 2ULL * 1024ULL * 1024ULL;

    explicit ApprovedFileRegistry(std::chrono::seconds ttl = kDefaultTtl);

    // Validates `rawPath` (selected via backend native file picker) and issues
    // an opaque handle mapped to its canonical local file path.
    bool issueHandle(const std::string& rawPath,
                     std::string* handleOut,
                     std::string* displayNameOut,
                     std::string* errorOut,
                     Clock::time_point now = Clock::now());

    // Fallback registration for headless environments where no backend native
    // dialog is available. Strictly confines `rawPath` to regular, non-symlink
    // image files inside one of `allowedDirs`, rejecting traversal segments,
    // UNC/remote paths, symlinks, and non-image payloads.
    bool issueHandleFromAllowedDirs(const std::string& rawPath,
                                    const std::vector<std::string>& allowedDirs,
                                    std::string* handleOut,
                                    std::string* displayNameOut,
                                    std::string* errorOut,
                                    Clock::time_point now = Clock::now());

    // Resolves a previously issued, non-expired opaque handle to its canonical
    // path and display filename. Re-validates the file on disk (still exists,
    // regular file, not a symlink, canonical path unchanged).
    // Always rejects raw paths and unknown/expired handles.
    bool resolveHandle(const std::string& handle,
                       std::string* canonicalPathOut,
                       std::string* displayNameOut,
                       std::string* errorOut,
                       Clock::time_point now = Clock::now());

    // Releases a specific handle (no-op if not present).
    void releaseHandle(const std::string& handle);

    // Releases all issued handles.
    void clearAll();

    // Removes handles whose TTL has elapsed.
    void purgeExpired(Clock::time_point now = Clock::now());

    size_t size() const { return m_entries.size(); }

private:
    struct Entry {
        std::string canonicalPath;
        std::string displayName;
        Clock::time_point issuedAt;
    };

    std::string generateHandle() const;
    void evictIfFull();

    std::chrono::seconds m_ttl;
    std::unordered_map<std::string, Entry> m_entries;
};

} // namespace fileguard
