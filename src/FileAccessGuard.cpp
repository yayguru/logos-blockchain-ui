#include "FileAccessGuard.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <random>

namespace fileguard {

namespace fs = std::filesystem;

namespace {

std::string trimAscii(const std::string& s)
{
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

bool startsWithCaseInsensitive(const std::string& s, const char* prefix)
{
    const size_t n = std::strlen(prefix);
    if (s.size() < n) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        if (std::tolower(static_cast<unsigned char>(s[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

int hexVal(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

bool percentDecode(const std::string& in, std::string* out)
{
    std::string res;
    res.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%') {
            if (i + 2 >= in.size()) {
                return false;
            }
            const int hi = hexVal(in[i + 1]);
            const int lo = hexVal(in[i + 2]);
            if (hi < 0 || lo < 0) {
                return false;
            }
            const char decoded = static_cast<char>((hi << 4) | lo);
            if (decoded == '\0') {
                return false;
            }
            res.push_back(decoded);
            i += 2;
        } else {
            if (in[i] == '\0') {
                return false;
            }
            res.push_back(in[i]);
        }
    }
    *out = std::move(res);
    return true;
}

bool isWindowsDrivePath(const std::string& s)
{
    return s.size() >= 3 && std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':' &&
           (s[2] == '/' || s[2] == '\\');
}

bool isLowerHex32(const std::string& s)
{
    if (s.size() != 32) {
        return false;
    }
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

std::string normalizeForCompare(const std::string& p)
{
    std::string out = p;
    std::replace(out.begin(), out.end(), '\\', '/');
#ifdef _WIN32
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
#endif
    while (out.size() > 1 && out.back() == '/') {
        // Keep root "/" or Windows drive root "c:/"
        if (out.size() == 3 && std::isalpha(static_cast<unsigned char>(out[0])) && out[1] == ':') {
            break;
        }
        out.pop_back();
    }
    return out;
}

bool isAllowedCacheKind(const std::string& kind)
{
    return kind == "png" || kind == "jpeg" || kind == "gif" || kind == "webp" || kind == "bmp";
}

} // namespace

bool isUnsafeNetworkOrDevicePath(const std::string& path)
{
    if (path.find('\0') != std::string::npos) {
        return true;
    }
    const std::string trimmed = trimAscii(path);
    if (trimmed.empty()) {
        return false;
    }

    // Reject file:// URLs with a non-empty host (e.g. file://server/share/a.png
    // or file://localhost/etc/passwd). Only file:///... (empty host) is allowed.
    if (startsWithCaseInsensitive(trimmed, "file:")) {
        if (startsWithCaseInsensitive(trimmed, "file://")) {
            const std::string rest = trimmed.substr(7);
            // file:///... has empty host (rest starts with '/').
            // Any other char after "file://" is a host name (e.g. file://host/share).
            if (rest.empty() || rest[0] != '/') {
                return true;
            }
            // Also reject file:////server/share (decoded path starts with //).
            std::string decoded;
            if (!percentDecode(rest, &decoded)) {
                return true;
            }
            if (decoded.size() >= 2 && decoded[0] == '/' && decoded[1] == '/') {
                return true;
            }
            if (decoded.size() >= 2 && decoded[0] == '\\' && decoded[1] == '\\') {
                return true;
            }
        } else {
            // Non-standard file: form without // (e.g. file:\server\share)
            const std::string rest = trimmed.substr(5);
            if (rest.size() >= 2 &&
                ((rest[0] == '\\' && rest[1] == '\\') || (rest[0] == '/' && rest[1] == '/'))) {
                return true;
            }
        }
        return false;
    }

    // Reject Windows UNC paths (\\server\share, //server/share),
    // extended-length UNC (\\?\UNC\..., //?/UNC/...),
    // extended-length paths (\\?\...), and Windows device paths (\\.\...).
    if (trimmed.size() >= 2) {
        const char c0 = trimmed[0];
        const char c1 = trimmed[1];
        if ((c0 == '\\' && c1 == '\\') || (c0 == '/' && c1 == '/')) {
            return true;
        }
    }

    return false;
}

bool hasParentTraversalSegment(const std::string& path)
{
    const std::string trimmed = trimAscii(path);
    size_t i = 0;
    while (i < trimmed.size()) {
        while (i < trimmed.size() && (trimmed[i] == '/' || trimmed[i] == '\\')) {
            ++i;
        }
        const size_t start = i;
        while (i < trimmed.size() && trimmed[i] != '/' && trimmed[i] != '\\') {
            ++i;
        }
        if (i - start == 2 && trimmed[start] == '.' && trimmed[start + 1] == '.') {
            return true;
        }
    }
    return false;
}

std::string normalizeLocalPath(const std::string& pathInput)
{
    if (pathInput.find('\0') != std::string::npos) {
        return {};
    }
    const std::string trimmed = trimAscii(pathInput);
    if (trimmed.empty()) {
        return {};
    }
    if (isUnsafeNetworkOrDevicePath(trimmed)) {
        return {};
    }

    std::string out;
    if (startsWithCaseInsensitive(trimmed, "file://")) {
        // Already verified rest starts with '/' and has no host.
        std::string rest = trimmed.substr(7);
        // Strip query or fragment if any.
        const size_t qpos = rest.find_first_of("?#");
        if (qpos != std::string::npos) {
            rest = rest.substr(0, qpos);
        }
        if (!percentDecode(rest, &out)) {
            return {};
        }
        // Windows file:///C:/Users/... -> C:/Users/...
        if (out.size() >= 4 && out[0] == '/' && isWindowsDrivePath(out.substr(1))) {
            out = out.substr(1);
        }
    } else if (startsWithCaseInsensitive(trimmed, "file:")) {
        std::string rest = trimmed.substr(5);
        const size_t qpos = rest.find_first_of("?#");
        if (qpos != std::string::npos) {
            rest = rest.substr(0, qpos);
        }
        if (!percentDecode(rest, &out)) {
            return {};
        }
    } else {
        out = trimmed;
    }

    std::replace(out.begin(), out.end(), '\\', '/');

    // Re-check after decoding and separator normalization (e.g. encoded %5C%5Cserver).
    if (out.size() >= 2 && out[0] == '/' && out[1] == '/') {
        return {};
    }
    return out;
}

bool isPathStrictlyInsideDir(const fs::path& candidateCanonical,
                             const fs::path& baseDirCanonical)
{
    const std::string cand = normalizeForCompare(candidateCanonical.generic_string());
    const std::string base = normalizeForCompare(baseDirCanonical.generic_string());
    if (cand.empty() || base.empty() || cand.size() <= base.size()) {
        return false;
    }
    if (cand.compare(0, base.size(), base) != 0) {
        return false;
    }
    if (base.back() == '/') {
        return true;
    }
    return cand[base.size()] == '/';
}

bool validateLocalRegularFile(const std::string& rawPath,
                              std::string* canonicalOut,
                              std::string* errorOut)
{
    const auto fail = [&](const char* msg) {
        if (errorOut) {
            *errorOut = msg;
        }
        return false;
    };

    if (rawPath.empty() || trimAscii(rawPath).empty()) {
        return fail("File path is empty.");
    }
    if (isUnsafeNetworkOrDevicePath(rawPath)) {
        return fail("Remote, UNC, and device paths are not allowed.");
    }
    const std::string normalized = normalizeLocalPath(rawPath);
    if (normalized.empty()) {
        return fail("Invalid local file path.");
    }
    if (hasParentTraversalSegment(normalized)) {
        return fail("Relative path traversal is not allowed.");
    }

    const fs::path p = fs::u8path(normalized);
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(p, ec);
    if (ec || !fs::exists(st)) {
        return fail("File not found.");
    }
    if (fs::is_symlink(st)) {
        return fail("Symbolic links are not allowed.");
    }
    if (!fs::is_regular_file(st)) {
        return fail("Path is not a regular file.");
    }

    const fs::path canon = fs::canonical(p, ec);
    if (ec || canon.empty()) {
        return fail("Could not resolve canonical file path.");
    }
    const fs::file_status canonSt = fs::symlink_status(canon, ec);
    if (ec || fs::is_symlink(canonSt) || !fs::is_regular_file(canonSt)) {
        return fail("Canonical path is not a regular local file.");
    }

    const std::string canonStr = canon.u8string();
    if (isUnsafeNetworkOrDevicePath(canonStr)) {
        return fail("Resolved path is not a local file.");
    }

    if (canonicalOut) {
        *canonicalOut = canonStr;
    }
    return true;
}

std::string detectImageKind(const uint8_t* data, size_t len)
{
    if (!data || len == 0) {
        return {};
    }
    static constexpr uint8_t kPng[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (len >= 8 && std::memcmp(data, kPng, 8) == 0) {
        return "png";
    }
    if (len >= 3 && data[0] == 0xff && data[1] == 0xd8 && data[2] == 0xff) {
        return "jpeg";
    }
    if (len >= 6 &&
        (std::memcmp(data, "GIF87a", 6) == 0 || std::memcmp(data, "GIF89a", 6) == 0)) {
        return "gif";
    }
    if (len >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0) {
        return "webp";
    }
    if (len >= 2 && data[0] == 'B' && data[1] == 'M') {
        return "bmp";
    }
    return {};
}

bool isAllowedInscriptionImageKind(const std::string& kind)
{
    return kind == "png" || kind == "jpeg" || kind == "gif" || kind == "webp";
}

bool validateCacheTarget(const std::string& moduleDir,
                         const std::string& kind,
                         const std::string& hashHex32,
                         std::string* canonicalCacheDirOut,
                         std::string* targetPathOut,
                         std::string* errorOut)
{
    const auto fail = [&](const char* msg) {
        if (errorOut) {
            *errorOut = msg;
        }
        return false;
    };

    if (moduleDir.empty() || isUnsafeNetworkOrDevicePath(moduleDir)) {
        return fail("Invalid module directory.");
    }
    if (!isAllowedCacheKind(kind)) {
        return fail("Unsupported image kind for cache.");
    }
    if (!isLowerHex32(hashHex32)) {
        return fail("Invalid cache filename hash.");
    }

    std::error_code ec;
    const fs::path modPath = fs::u8path(moduleDir);
    const fs::path canonMod = fs::canonical(modPath, ec);
    if (ec || !fs::is_directory(canonMod, ec)) {
        return fail("Module directory does not exist.");
    }

    const fs::path cacheDir = canonMod / "image-cache";
    const fs::file_status cacheSt = fs::symlink_status(cacheDir, ec);
    if (!ec && fs::exists(cacheSt)) {
        if (fs::is_symlink(cacheSt) || !fs::is_directory(cacheSt)) {
            return fail("image-cache is a symlink or not a directory.");
        }
    } else if (!ec && cacheSt.type() == fs::file_type::symlink) {
        // Dangling symlink at image-cache
        return fail("image-cache is a symlink.");
    } else {
        fs::create_directories(cacheDir, ec);
        if (ec) {
            return fail("Could not create image-cache directory.");
        }
    }

    const fs::file_status postCacheSt = fs::symlink_status(cacheDir, ec);
    if (ec || fs::is_symlink(postCacheSt) || !fs::is_directory(postCacheSt)) {
        return fail("image-cache directory validation failed.");
    }

    const fs::path canonCache = fs::canonical(cacheDir, ec);
    if (ec || !isPathStrictlyInsideDir(canonCache, canonMod)) {
        return fail("image-cache escapes module directory.");
    }

    const std::string ext = (kind == "jpeg") ? "jpg" : kind;
    const fs::path target = canonCache / (hashHex32 + "." + ext);

    // Reject existing or dangling symlinks at target path.
    const fs::file_status targetSt = fs::symlink_status(target, ec);
    if (!ec && targetSt.type() != fs::file_type::not_found) {
        if (fs::is_symlink(targetSt) || !fs::is_regular_file(targetSt)) {
            return fail("Cache target is a symlink or not a regular file.");
        }
        const fs::path canonTarget = fs::canonical(target, ec);
        if (ec || !isPathStrictlyInsideDir(canonTarget, canonCache)) {
            return fail("Cache target escapes image-cache directory.");
        }
    }

    if (target.parent_path() != canonCache) {
        return fail("Cache target parent mismatch.");
    }

    if (canonicalCacheDirOut) {
        *canonicalCacheDirOut = canonCache.u8string();
    }
    if (targetPathOut) {
        *targetPathOut = target.u8string();
    }
    return true;
}

ApprovedFileRegistry::ApprovedFileRegistry(std::chrono::seconds ttl)
    : m_ttl(ttl)
{
}

std::string ApprovedFileRegistry::generateHandle() const
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::random_device rd;
    std::string handle;
    handle.reserve(32);
    for (int i = 0; i < 4; ++i) {
        uint32_t v = rd();
        for (int shift = 28; shift >= 0; shift -= 4) {
            handle.push_back(kHex[(v >> shift) & 0x0f]);
        }
    }
    return handle;
}

void ApprovedFileRegistry::purgeExpired(Clock::time_point now)
{
    for (auto it = m_entries.begin(); it != m_entries.end();) {
        if (now - it->second.issuedAt > m_ttl) {
            it = m_entries.erase(it);
        } else {
            ++it;
        }
    }
}

void ApprovedFileRegistry::evictIfFull()
{
    while (m_entries.size() >= kMaxHandles) {
        auto oldest = m_entries.begin();
        for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
            if (it->second.issuedAt < oldest->second.issuedAt) {
                oldest = it;
            }
        }
        m_entries.erase(oldest);
    }
}

bool ApprovedFileRegistry::issueHandle(const std::string& rawPath,
                                       std::string* handleOut,
                                       std::string* displayNameOut,
                                       std::string* errorOut,
                                       Clock::time_point now)
{
    purgeExpired(now);

    std::string canonical;
    if (!validateLocalRegularFile(rawPath, &canonical, errorOut)) {
        return false;
    }

    const std::string displayName = fs::u8path(canonical).filename().u8string();
    evictIfFull();

    std::string handle = generateHandle();
    while (m_entries.find(handle) != m_entries.end()) {
        handle = generateHandle();
    }

    m_entries.emplace(handle, Entry{canonical, displayName, now});
    if (handleOut) {
        *handleOut = handle;
    }
    if (displayNameOut) {
        *displayNameOut = displayName;
    }
    return true;
}

bool ApprovedFileRegistry::issueHandleFromAllowedDirs(const std::string& rawPath,
                                                      const std::vector<std::string>& allowedDirs,
                                                      std::string* handleOut,
                                                      std::string* displayNameOut,
                                                      std::string* errorOut,
                                                      Clock::time_point now)
{
    const auto failGeneric = [&]() {
        if (errorOut) {
            *errorOut = "File is not an approved local image.";
        }
        return false;
    };

    purgeExpired(now);

    std::string canonical;
    std::string unusedErr;
    if (!validateLocalRegularFile(rawPath, &canonical, &unusedErr)) {
        return failGeneric();
    }

    const fs::path canonPath = fs::u8path(canonical);
    bool insideAllowed = false;
    for (const std::string& dir : allowedDirs) {
        if (dir.empty() || isUnsafeNetworkOrDevicePath(dir)) {
            continue;
        }
        std::error_code ec;
        const fs::path canonDir = fs::canonical(fs::u8path(dir), ec);
        if (ec || !fs::is_directory(canonDir, ec)) {
            continue;
        }
        if (isPathStrictlyInsideDir(canonPath, canonDir)) {
            insideAllowed = true;
            break;
        }
    }
    if (!insideAllowed) {
        return failGeneric();
    }

    // Verify bounded size and valid image header before approving.
    std::error_code ec;
    const uint64_t fsize = fs::file_size(canonPath, ec);
    if (ec || fsize == 0 || fsize > kMaxImageBytes) {
        return failGeneric();
    }

    std::ifstream f(canonPath, std::ios::binary);
    if (!f.is_open()) {
        return failGeneric();
    }
    uint8_t head[16] = {};
    f.read(reinterpret_cast<char*>(head), sizeof(head));
    const auto n = static_cast<size_t>(f.gcount());
    const std::string kind = detectImageKind(head, n);
    if (!isAllowedInscriptionImageKind(kind)) {
        return failGeneric();
    }

    const std::string displayName = canonPath.filename().u8string();
    evictIfFull();

    std::string handle = generateHandle();
    while (m_entries.find(handle) != m_entries.end()) {
        handle = generateHandle();
    }

    m_entries.emplace(handle, Entry{canonical, displayName, now});
    if (handleOut) {
        *handleOut = handle;
    }
    if (displayNameOut) {
        *displayNameOut = displayName;
    }
    return true;
}

bool ApprovedFileRegistry::resolveHandle(const std::string& handle,
                                         std::string* canonicalPathOut,
                                         std::string* displayNameOut,
                                         std::string* errorOut,
                                         Clock::time_point now)
{
    const auto fail = [&](const char* msg) {
        if (errorOut) {
            *errorOut = msg;
        }
        return false;
    };

    purgeExpired(now);

    const std::string trimmed = trimAscii(handle);
    if (!isLowerHex32(trimmed)) {
        return fail("File not approved. Choose an image using the file picker.");
    }

    const auto it = m_entries.find(trimmed);
    if (it == m_entries.end()) {
        return fail("Selected image handle is invalid or expired. Please choose the image again.");
    }

    // Re-validate the file on disk in case it was swapped with a symlink or removed.
    std::string recheckedCanonical;
    std::string validateErr;
    if (!validateLocalRegularFile(it->second.canonicalPath, &recheckedCanonical, &validateErr) ||
        normalizeForCompare(recheckedCanonical) != normalizeForCompare(it->second.canonicalPath)) {
        m_entries.erase(it);
        return fail("Selected file is no longer a valid local file.");
    }

    if (canonicalPathOut) {
        *canonicalPathOut = it->second.canonicalPath;
    }
    if (displayNameOut) {
        *displayNameOut = it->second.displayName;
    }
    return true;
}

void ApprovedFileRegistry::releaseHandle(const std::string& handle)
{
    m_entries.erase(trimAscii(handle));
}

void ApprovedFileRegistry::clearAll()
{
    m_entries.clear();
}

} // namespace fileguard
