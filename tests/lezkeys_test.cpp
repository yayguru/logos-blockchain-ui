// Golden vectors for the LEZ 0.4 account id and deposit metadata.
// Build and run:  g++ -std=c++17 -O1 -I src tests/lezkeys_test.cpp src/LezKeys.cpp -o /tmp/lezkeys_test && /tmp/lezkeys_test
#include "LezKeys.h"
#include <cstdio>
#include <cstring>
#include <string>

using namespace lezkeys;
static int fails = 0;
static void check(bool ok, const char* what) { std::printf("%s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) ++fails; }
static Bytes32 fromHex(const std::string& h) {
    Bytes32 b{};
    for (size_t i = 0; i < 32; ++i) b[i] = (uint8_t)std::stoi(h.substr(2 * i, 2), nullptr, 16);
    return b;
}
static std::string b58(const Bytes32& b) { return base58(b.data(), b.size()); }

int main() {
    // Official LEZ unit test (account.rs an_initial_key_gives_its_account_id): key_commitment [7;32].
    Bytes32 seven; seven.fill(7);
    check(b58(accountIdFromCommitment(seven)) == "N2k68narJVM21VGmt8V6nM5o9E38ASXxAwvLZzt7XjE",
          "official vector: commitment [7;32] -> N2k68narJVM21VGmt8V6nM5o9E38ASXxAwvLZzt7XjE");

    // A real recipient found on L1 (35-byte deposit metadata 01 00 00 || commitment) whose derived
    // account holds a balance on the live LEZ testnet (2018621025 on 2026-12-02).
    const Bytes32 chainCommitment = fromHex("985ca91420008a7593569cf0643b0abd4766c34b4cd6a658698e2d1b94703595");
    check(b58(accountIdFromCommitment(chainCommitment)) == "GsuzcZu1BZ1Awx2VYZs6cpGxZE9oAty7GwZmNTc4iy8F",
          "on-chain recipient commitment -> credited account id");

    // The key behind the stuck rc-format deposit of 2026-12-02: the 0.3/rc-style id was E2Yco..., the real 0.4 id is 6Fupu...
    const Bytes32 pk = fromHex("10787a3b4b7c7e57603cc8e6e7c0f2e2b9fcf79ed5d3696f22aa662b5c5dea4f");
    check(b58(accountIdFromPublicKey(pk)) == "E2YcoK3wTWmHwjvPAcGMHa4CeibH9cGXcuieyLPn21sF", "legacy 0.3 id of that key");
    check(b58(keyCommitment(pk)) == b58(fromHex("7f68930b0ab3c582fc3e217e6c247d83258e0a08ca464f2bb20088efd1e30dbe")), "key commitment");
    check(b58(accountIdV04(pk)) == "6FupuBiSV3BpMAHdmzoTTnrWFK91iMasdmBHpP4aY9Gb", "0.4 id of that key");

    const auto m = depositMetadataV04(pk);
    check(m.size() == 35 && m[0] == 1 && m[1] == 0 && m[2] == 0, "metadata is 35 bytes, tags 01 00 00");
    check(hex(m.data() + 3, 32) == "7f68930b0ab3c582fc3e217e6c247d83258e0a08ca464f2bb20088efd1e30dbe", "metadata carries the commitment, not the key");
    check(depositMetadata(pk).size() == 34, "rc form stays 34 bytes (not used)");


    // ---- windows.6: crediting a third-party account from a commitment seen on L1 ----
    // Roundtrip: a pk's commitment gives the same account id as the pk itself.
    check(accountIdFromCommitment(keyCommitment(pk)) == accountIdV04(pk), "commitment -> account id == pk -> account id");
    // Metadata from the commitment alone equals metadata from the key.
    check(depositMetadataFromCommitment(keyCommitment(pk)) == depositMetadataV04(pk), "metadata from commitment == metadata from pk");
    // Parse back what a 35-byte deposit on L1 carries.
    {
        Bytes32 c{};
        check(commitmentFromDepositMetadata(m.data(), m.size(), &c) && c == keyCommitment(pk), "35-byte metadata -> commitment");
        const auto rc = depositMetadata(pk);
        Bytes32 c2{};
        check(!commitmentFromDepositMetadata(rc.data(), rc.size(), &c2), "34-byte rc form is not read as a commitment");
        auto bad = m; bad[2] = 1;
        check(!commitmentFromDepositMetadata(bad.data(), bad.size(), &c2), "other key type tag is not read as a commitment");
        const Bytes32 id03 = accountIdFromPublicKey(pk);
        check(!commitmentFromDepositMetadata(id03.data(), id03.size(), &c2), "0.3 bare account id is not read as a commitment");
    }
    // Resolve: the account id derived from the on-chain commitment matches exactly -> metadata.
    {
        std::array<uint8_t, 35> out{};
        const Bytes32 target = accountIdFromCommitment(chainCommitment);
        check(depositMetadataForAccount(target, chainCommitment, &out)
              && out == depositMetadataFromCommitment(chainCommitment)
              && hex(out.data(), 3) == "010000", "matching id -> 35-byte metadata 01 00 00 || commitment");
        // Mismatch: another account's commitment is rejected and out is untouched.
        std::array<uint8_t, 35> untouched{}; untouched.fill(0xAA);
        check(!depositMetadataForAccount(accountIdV04(pk), chainCommitment, &untouched) && untouched[0] == 0xAA,
              "commitment of a different account is rejected");
        // One flipped bit in the commitment no longer matches.
        Bytes32 flipped = chainCommitment; flipped[31] ^= 1;
        check(!depositMetadataForAccount(target, flipped, &out), "flipped commitment is rejected");
        // The 0.3-style id of a key is not its 0.4 account: never matched.
        check(!depositMetadataForAccount(accountIdFromPublicKey(pk), keyCommitment(pk), &out), "0.3 id never matches a 0.4 commitment");
    }
    // A third-party 0.4 deposit found on L1 by the laptop node (slot 4710397, 2026-12-03):
    // its commitment derives a funded LEZ account that is not ours.
    {
        const Bytes32 c = fromHex("c3b6b9fdc006ef7f069b42b876fdea0dd30acfbc5d004097bf8606bc05c25392");
        check(b58(accountIdFromCommitment(c)) == "7tMze4k9NfRgHEqoUhDrPKX8p2Lw7HYhZPYCZuCwQXTo", "L1 commitment -> third-party account id");
    }

    // secp256k1: secret 1 -> x of G.
    Bytes32 one{}; one[31] = 1;
    check(hex(xOnlyPublicKey(one).data(), 32) == "79be667ef9dcbbac55a06295ce870b07029bfcdb2dce28d959f2815b16f81798", "secret 1 -> G.x");
    std::printf("%s\n", fails ? "FAILED" : "ALL PASS");
    return fails ? 1 : 0;
}
