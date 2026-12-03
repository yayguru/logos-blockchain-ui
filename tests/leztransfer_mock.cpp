// Prints C++-built LEZ transfers (random aux, test key 11..11) for the local
// validator in tests/leztransfer_mock.sh. Never contacts any network.
#include "LezTransfer.h"
#include <cstdio>
#include <cstring>
#include <random>
#include <string>

using namespace lezkeys;
static Bytes32 b32(const char* h) { Bytes32 b{}; for (int i = 0; i < 32; ++i) { unsigned x; std::sscanf(h + 2 * i, "%2x", &x); b[i] = (uint8_t)x; } return b; }

int main(int argc, char** argv) {
    if (argc < 4) { std::fprintf(stderr, "usage: mock <nonce> <amount> <recipient: hex32 | key:hexpk> [zone]\n"); return 2; }
    Bytes32 raw; raw.fill(0x11);
    leztx::Transfer t;
    t.sender = accountIdV04(xOnlyPublicKey(raw));
    leztx::parseU128(argv[1], &t.nonce);
    leztx::parseU128(argv[2], &t.amount);
    const std::string r = argv[3];
    if (r.rfind("key:", 0) == 0) {
        const Bytes32 commit = keyCommitment(b32(r.c_str() + 4));
        t.recipient = accountIdFromCommitment(commit);
        t.recipientKeyCommitment = commit;
    } else {
        t.recipient = b32(r.c_str());
    }
    const Bytes32 zone = b32(argc > 4 ? argv[4] : "52a0e23142834d7fd34215a14622015982d3c0b2e5c0252a74addf9bb6671bcb");
    t.gasLimit = 0;
    t.tip = 0;
    t.maxFee = leztx::feeFor(0, leztx::signedWireBytes(t), 0, 0, leztx::storFeeCeiling(8));
    std::random_device rd;
    Bytes32 aux; for (auto& b : aux) b = (uint8_t)rd();
    leztx::Signed s; std::string err;
    if (!leztx::sign(t, raw, zone, aux, &s, &err)) { std::fprintf(stderr, "sign failed: %s\n", err.c_str()); return 1; }
    std::printf("wire=%s\n", hex(s.wire.data(), s.wire.size()).c_str());
    std::printf("txhash=%s\n", hex(s.txHash.data(), 32).c_str());
    std::printf("current_key=00%s\n", hex(s.currentCommitment.data(), 32).c_str());
    std::printf("recipient=%s\n", base58(t.recipient.data(), 32).c_str());
    std::printf("bytes=%zu max_fee=%s\n", s.wire.size(), leztx::toString(t.maxFee).c_str());
    return 0;
}
