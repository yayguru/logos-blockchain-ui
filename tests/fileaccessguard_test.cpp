// Unit tests for FileAccessGuard: path confinement, symlink/UNC rejection,
// cache target validation, and opaque file handle enforcement.
// Build and run:
//   g++ -std=c++17 -Wall -Wextra -Werror -O1 -I src tests/fileaccessguard_test.cpp src/FileAccessGuard.cpp -o /tmp/fileaccessguard_test && /tmp/fileaccessguard_test
#include "FileAccessGuard.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace fileguard;

static int g_fails = 0;

static void check(bool ok, const char* what)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        ++g_fails;
    }
}

static void writeBytes(const fs::path& p, const std::vector<uint8_t>& data)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    f.close();
}

static std::vector<uint8_t> makePng()
{
    return {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
}

static std::vector<uint8_t> makeJpeg()
{
    return {0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 0x01};
}

static std::vector<uint8_t> makeGif()
{
    return {'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0, 0, 0};
}

static std::vector<uint8_t> makeWebp()
{
    return {'R', 'I', 'F', 'F', 0x1a, 0x00, 0x00, 0x00, 'W', 'E', 'B', 'P', 'V', 'P', '8', ' '};
}

int main()
{
    const fs::path base = fs::temp_directory_path() / "fileaccessguard_test_sandbox";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base / "allowed" / "sub");
    fs::create_directories(base / "outside");
    fs::create_directories(base / "module");
    fs::create_directories(base / "module-evil");

    const fs::path pngPath = base / "allowed" / "photo.png";
    const fs::path jpgPath = base / "allowed" / "sub" / "pic.jpg";
    const fs::path gifPath = base / "allowed" / "anim.gif";
    const fs::path webpPath = base / "allowed" / "modern.webp";
    const fs::path txtPath = base / "allowed" / "secret.txt";
    const fs::path outsidePng = base / "outside" / "private.png";

    writeBytes(pngPath, makePng());
    writeBytes(jpgPath, makeJpeg());
    writeBytes(gifPath, makeGif());
    writeBytes(webpPath, makeWebp());
    writeBytes(txtPath, {'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd'});
    writeBytes(outsidePng, makePng());

    // 1. Windows UNC, device paths, and file://host/... rejection
    check(isUnsafeNetworkOrDevicePath("\\\\server\\share\\img.png"), "reject UNC \\\\server\\share");
    check(isUnsafeNetworkOrDevicePath("//server/share/img.png"), "reject UNC //server/share");
    check(isUnsafeNetworkOrDevicePath("\\\\?\\UNC\\server\\share\\img.png"), "reject \\\\?\\UNC\\ path");
    check(isUnsafeNetworkOrDevicePath("//?/UNC/server/share/img.png"), "reject //?/UNC/ path");
    check(isUnsafeNetworkOrDevicePath("\\\\.\\pipe\\test"), "reject \\\\.\\ device path");
    check(isUnsafeNetworkOrDevicePath("\\\\?\\C:\\Users\\a.png"), "reject \\\\?\\ extended path");
    check(isUnsafeNetworkOrDevicePath("file://server/share/img.png"), "reject file://host/share URL");
    check(isUnsafeNetworkOrDevicePath("file://localhost/etc/passwd"), "reject file://localhost URL");
    check(isUnsafeNetworkOrDevicePath("file:////server/share/img.png"), "reject file:////server URL");
    check(!isUnsafeNetworkOrDevicePath("file:///tmp/photo.png"), "allow file:///path URL (empty host)");
    check(!isUnsafeNetworkOrDevicePath("file:///C:/Users/alice/photo.png"), "allow Windows file:///C:/ URL");

    check(normalizeLocalPath("\\\\server\\share\\img.png").empty(), "normalizeLocalPath blocks UNC");
    check(normalizeLocalPath("//server/share/img.png").empty(), "normalizeLocalPath blocks //server");
    check(normalizeLocalPath("\\\\?\\UNC\\server\\share\\img.png").empty(), "normalizeLocalPath blocks \\\\?\\UNC");
    check(normalizeLocalPath("file://evil.example/share/img.png").empty(), "normalizeLocalPath blocks file://host");
    check(normalizeLocalPath("file:///C:/Users/alice/my%20pic.png") == "C:/Users/alice/my pic.png",
          "normalizeLocalPath decodes valid Windows file:/// URL");
    check(normalizeLocalPath("file://" + pngPath.u8string()) == pngPath.generic_string() ||
              normalizeLocalPath("file:///" + pngPath.u8string().substr(1)) == pngPath.generic_string(),
          "normalizeLocalPath decodes valid POSIX file:/// URL");

    // 2. Relative traversal segment rejection
    check(hasParentTraversalSegment("../secret.png"), "detect leading .. segment");
    check(hasParentTraversalSegment("a/../../secret.png"), "detect embedded .. segment");
    check(hasParentTraversalSegment("a\\..\\b.png"), "detect Windows backslash .. segment");
    check(!hasParentTraversalSegment("/tmp/a..b/photo..png"), "do not false-positive on .. inside filenames");

    {
        std::string canon, err;
        const std::string traversalPath = (base / "allowed" / ".." / "outside" / "private.png").u8string();
        check(!validateLocalRegularFile(traversalPath, &canon, &err),
              "validateLocalRegularFile rejects relative traversal segments");
        check(!validateLocalRegularFile("\\\\server\\share\\img.png", &canon, &err),
              "validateLocalRegularFile rejects UNC path");
        check(!validateLocalRegularFile("file://server/share/img.png", &canon, &err),
              "validateLocalRegularFile rejects file://host/share URL");
        check(!validateLocalRegularFile((base / "allowed").u8string(), &canon, &err),
              "validateLocalRegularFile rejects directory");
    }

    // 3. Symlink rejection (direct symlink and dangling symlink)
    const fs::path directLink = base / "allowed" / "link_to_outside.png";
    const fs::path danglingLink = base / "allowed" / "dangling.png";
    fs::create_symlink(outsidePng, directLink);
    fs::create_symlink(base / "outside" / "nonexistent.png", danglingLink);
    {
        std::string canon, err;
        check(!validateLocalRegularFile(directLink.u8string(), &canon, &err),
              "validateLocalRegularFile rejects direct symlink");
        check(!validateLocalRegularFile(danglingLink.u8string(), &canon, &err),
              "validateLocalRegularFile rejects dangling symlink");
    }

    // 4. Positive tests for valid user-selected PNG, JPEG, GIF, and WebP files + opaque handle enforcement
    {
        ApprovedFileRegistry reg(std::chrono::seconds(60));
        const auto t0 = ApprovedFileRegistry::Clock::now();

        struct Case {
            const char* label;
            fs::path path;
            const char* expectedKind;
            const char* expectedName;
        };
        const Case cases[] = {
            {"PNG", pngPath, "png", "photo.png"},
            {"JPEG", jpgPath, "jpeg", "pic.jpg"},
            {"GIF", gifPath, "gif", "anim.gif"},
            {"WebP", webpPath, "webp", "modern.webp"},
        };

        for (const auto& tc : cases) {
            std::string handle, name, err;
            const bool issued = reg.issueHandle(tc.path.u8string(), &handle, &name, &err, t0);
            check(issued && handle.size() == 32 && name == tc.expectedName,
                  (std::string("issueHandle succeeds for valid ") + tc.label).c_str());

            std::string resolvedCanon, resolvedName;
            const bool resolved = reg.resolveHandle(handle, &resolvedCanon, &resolvedName, &err, t0);
            check(resolved && resolvedCanon == fs::canonical(tc.path).u8string() && resolvedName == tc.expectedName,
                  (std::string("resolveHandle returns canonical path for ") + tc.label).c_str());

            std::ifstream f(resolvedCanon, std::ios::binary);
            uint8_t head[16] = {};
            f.read(reinterpret_cast<char*>(head), sizeof(head));
            const std::string kind = detectImageKind(head, static_cast<size_t>(f.gcount()));
            check(kind == tc.expectedKind && isAllowedInscriptionImageKind(kind),
                  (std::string("detectImageKind identifies ") + tc.label).c_str());
        }

        // Unapproved raw paths must NEVER resolve as handles
        std::string outCanon, outName, outErr;
        check(!reg.resolveHandle(pngPath.u8string(), &outCanon, &outName, &outErr, t0),
              "resolveHandle rejects unapproved raw local path");
        check(!reg.resolveHandle("file://" + pngPath.u8string(), &outCanon, &outName, &outErr, t0),
              "resolveHandle rejects file:// URL");
        check(!reg.resolveHandle("\\\\server\\share\\photo.png", &outCanon, &outName, &outErr, t0),
              "resolveHandle rejects UNC path");
        check(!reg.resolveHandle("0123456789abcdef0123456789abcdef", &outCanon, &outName, &outErr, t0),
              "resolveHandle rejects unknown 32-hex handle");

        // Handle release prevents replay
        std::string h1, n1, e1;
        check(reg.issueHandle(pngPath.u8string(), &h1, &n1, &e1, t0), "issue handle for release test");
        reg.releaseHandle(h1);
        check(!reg.resolveHandle(h1, &outCanon, &outName, &outErr, t0),
              "released handle cannot be replayed");

        // Handle TTL expiration prevents replay
        std::string h2, n2, e2;
        check(reg.issueHandle(jpgPath.u8string(), &h2, &n2, &e2, t0), "issue handle for TTL test");
        check(reg.resolveHandle(h2, &outCanon, &outName, &outErr, t0 + std::chrono::seconds(30)),
              "handle valid before TTL");
        check(!reg.resolveHandle(h2, &outCanon, &outName, &outErr, t0 + std::chrono::seconds(61)),
              "handle rejected after TTL expiration");

        // Post-issuance symlink swap is caught on resolveHandle
        const fs::path swapPath = base / "allowed" / "swappable.png";
        writeBytes(swapPath, makePng());
        std::string hSwap, nSwap, eSwap;
        check(reg.issueHandle(swapPath.u8string(), &hSwap, &nSwap, &eSwap, t0), "issue handle before swap");
        fs::remove(swapPath);
        fs::create_symlink(outsidePng, swapPath);
        check(!reg.resolveHandle(hSwap, &outCanon, &outName, &outErr, t0),
              "resolveHandle rejects file swapped with symlink after issuance");
        fs::remove(swapPath);

        // clearAll invalidates all remaining handles
        reg.clearAll();
        check(reg.size() == 0, "clearAll removes all handles");
    }

    // 5. Fallback allowlisted-directory registration
    {
        ApprovedFileRegistry reg;
        const std::vector<std::string> allowedDirs = {(base / "allowed").u8string()};
        std::string handle, name, err;

        check(reg.issueHandleFromAllowedDirs(pngPath.u8string(), allowedDirs, &handle, &name, &err),
              "fallback allows valid PNG inside allowed dir");
        check(!reg.issueHandleFromAllowedDirs(outsidePng.u8string(), allowedDirs, &handle, &name, &err),
              "fallback rejects valid PNG outside allowed dir");
        check(!reg.issueHandleFromAllowedDirs(txtPath.u8string(), allowedDirs, &handle, &name, &err),
              "fallback rejects non-image file inside allowed dir");
        check(!reg.issueHandleFromAllowedDirs(directLink.u8string(), allowedDirs, &handle, &name, &err),
              "fallback rejects symlink inside allowed dir");
        check(!reg.issueHandleFromAllowedDirs(
                  (base / "allowed" / ".." / "outside" / "private.png").u8string(), allowedDirs, &handle, &name, &err),
              "fallback rejects traversal escaping allowed dir");
        check(!reg.issueHandleFromAllowedDirs("\\\\server\\share\\a.png", allowedDirs, &handle, &name, &err),
              "fallback rejects UNC path");

        // Symlinked subdirectory inside allowed dir pointing outside
        const fs::path linkSub = base / "allowed" / "escaped_dir";
        fs::create_symlink(base / "outside", linkSub);
        check(!reg.issueHandleFromAllowedDirs((linkSub / "private.png").u8string(), allowedDirs, &handle, &name, &err),
              "fallback rejects file reached through symlinked parent dir escaping allowlist");
    }

    // 6. Cache target confinement tests
    {
        const std::string hash = "0123456789abcdef0123456789abcdef";
        std::string cacheDir, target, err;

        check(validateCacheTarget((base / "module").u8string(), "png", hash, &cacheDir, &target, &err),
              "validateCacheTarget accepts valid PNG target in module/image-cache");
        check(validateCacheTarget((base / "module").u8string(), "jpeg", hash, &cacheDir, &target, &err) &&
                  target.size() >= 4 && target.substr(target.size() - 4) == ".jpg",
              "validateCacheTarget maps jpeg to .jpg");
        check(!validateCacheTarget((base / "module").u8string(), "../evil", hash, &cacheDir, &target, &err),
              "validateCacheTarget rejects traversal in kind");
        check(!validateCacheTarget((base / "module").u8string(), "png", "not-a-valid-hash", &cacheDir, &target, &err),
              "validateCacheTarget rejects invalid hash");

        // Prefix collision check
        check(!isPathStrictlyInsideDir(fs::canonical(base / "module-evil"), fs::canonical(base / "module")),
              "isPathStrictlyInsideDir rejects sibling prefix collision");

        // Dangling symlink at target file inside image-cache
        const std::string hash2 = "abcdef0123456789abcdef0123456789";
        const fs::path evilTargetLink = fs::canonical(base / "module") / "image-cache" / (hash2 + ".png");
        fs::create_symlink(base / "outside" / "pwned.png", evilTargetLink);
        check(!validateCacheTarget((base / "module").u8string(), "png", hash2, &cacheDir, &target, &err),
              "validateCacheTarget rejects symlinked target file inside image-cache");
        fs::remove(evilTargetLink);

        // Symlinked image-cache directory
        const fs::path modSym = base / "module_sym";
        fs::create_directories(modSym);
        fs::create_symlink(base / "outside", modSym / "image-cache");
        check(!validateCacheTarget(modSym.u8string(), "png", hash, &cacheDir, &target, &err),
              "validateCacheTarget rejects symlinked image-cache directory");
    }

    fs::remove_all(base, ec);
    std::printf("%s\n", g_fails ? "FAILED" : "ALL PASS");
    return g_fails ? 1 : 0;
}
