// LEZ 0.4 deposit index: third-party recipients resolved from commitments on L1.
// Build and run:
//   g++ -std=c++17 -O1 -I src tests/lezindex_test.cpp src/LezDepositIndex.cpp src/LezKeys.cpp -o /tmp/lezindex_test && /tmp/lezindex_test
#include "LezDepositIndex.h"
#include <cstdio>
#include <string>

using namespace lezkeys;
static int fails = 0;
static void check(bool ok, const char* what) { std::printf("%s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) ++fails; }
static Bytes32 fromHex(const std::string& h) {
    Bytes32 b{};
    for (size_t i = 0; i < 32; ++i) b[i] = (uint8_t)std::stoi(h.substr(2 * i, 2), nullptr, 16);
    return b;
}

int main() {
    const Bytes32 cA = fromHex("c3b6b9fdc006ef7f069b42b876fdea0dd30acfbc5d004097bf8606bc05c25392"); // 7tMze… on the testnet
    const Bytes32 cB = fromHex("c3f49df744a7857be2a85e7b3b19664b29b5fb901f9686db3a6371be49d3602c"); // 8eHnb…
    const Bytes32 pk = fromHex("10787a3b4b7c7e57603cc8e6e7c0f2e2b9fcf79ed5d3696f22aa662b5c5dea4f");
    const auto mA = depositMetadataFromCommitment(cA);
    const auto mB = depositMetadataFromCommitment(cB);
    const auto rc = depositMetadata(pk);           // 34-byte rc form
    const Bytes32 id03 = accountIdFromPublicKey(pk); // 0.3 bare id (32 bytes)

    DepositIndex ix;
    uint64_t f = 0, t = 0;
    // Empty: newest chunk first.
    check(ix.nextRange(100000, 1000, 3000, true, &f, &t) && f == 97001 && t == 100000, "first slice is the newest chunk below the LIB");
    check(ix.addDeposit(99000, mA.data(), mA.size()), "35-byte deposit recorded");
    check(ix.addDeposit(98000, mA.data(), mA.size()), "second deposit to the same account recorded");
    check(!ix.addDeposit(98500, rc.data(), rc.size()), "34-byte rc deposit ignored");
    check(!ix.addDeposit(98600, id03.data(), id03.size()), "0.3 bare-id deposit ignored");
    check(ix.markScanned(f, t), "slice marked");
    check(ix.size() == 1 && ix.otherForms() == 2 && ix.v04Deposits() == 2, "one account, two other forms");

    const auto* e = ix.find(accountIdFromCommitment(cA));
    check(e && e->commitment == cA && e->slot == 99000 && e->deposits == 2, "account id -> commitment, newest slot kept");
    check(!ix.find(accountIdFromCommitment(cB)), "unknown account not found");
    check(!ix.find(accountIdV04(pk)), "an account never deposited to is not found");
    check(!ix.find(id03), "a 0.3 id is never found");

    // The metadata rebuilt from the found commitment is exactly what credits that id.
    std::array<uint8_t, 35> out{};
    check(e && depositMetadataForAccount(accountIdFromCommitment(cA), e->commitment, &out) && out == mA,
          "metadata rebuilt from the index equals the original deposit metadata");

    // Backward slices down to the floor, then nothing.
    check(ix.nextRange(100000, 1000, 3000, false, &f, &t) && f == 94001 && t == 97000, "next slice goes back");
    ix.addDeposit(95000, mB.data(), mB.size());
    ix.markScanned(f, t);
    check(ix.find(accountIdFromCommitment(cB)) != nullptr, "older deposit found after the back slice");
    // Forward when the LIB moved and forward is wanted.
    check(ix.nextRange(100500, 1000, 3000, true, &f, &t) && f == 100001 && t == 100500, "forward slice to the new LIB");
    check(ix.nextRange(100500, 1000, 3000, false, &f, &t) && t == 94000, "without forward, keep going back");
    // A detached range is refused (no holes in the covered range).
    check(!ix.markScanned(50000, 51000) && ix.from() == 94001, "detached range refused");
    // Clamp at the floor.
    DepositIndex near;
    near.markScanned(2000, 5000);
    check(near.nextRange(5000, 1000, 3000, false, &f, &t) && f == 1000 && t == 1999, "last slice clamps to the floor");
    near.markScanned(f, t);
    check(near.backComplete(1000) && !near.nextRange(5000, 1000, 3000, false, &f, &t), "complete back to the floor");

    // Newest first.
    const auto nw = ix.newest(5);
    check(nw.size() == 2 && nw[0].commitment == cA && nw[1].commitment == cB, "newest() orders by slot");

    // Persisted and reloaded; ids re-derived from commitments.
    DepositIndex back;
    check(back.deserialize(ix.serialize()), "serialize/deserialize");
    check(back.from() == ix.from() && back.to() == ix.to() && back.size() == 2
          && back.find(accountIdFromCommitment(cA)) && back.find(accountIdFromCommitment(cB)), "reloaded index answers the same");
    DepositIndex broken;
    check(!broken.deserialize("range 1 10 5 0 0\n") && !broken.hasRange(), "inverted range rejected");
    check(!broken.deserialize("range 1 1 5 0 0\nzz 1 1\n") && broken.empty(), "damaged line rejected");

    std::printf("%s\n", fails ? "FAILED" : "ALL PASS");
    return fails ? 1 : 0;
}
