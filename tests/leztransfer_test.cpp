// LEZ 0.4 public transfer: BIP-340, per-nonce keys and the signed transaction,
// against vectors printed by the real lee crate (logos-execution-zone v0.4.1,
// /workspace/lgxwin/lezsrc/v0.4.1/tools/w8vec). Test keys only.
// Build and run:
//   g++ -std=c++17 -O1 -I src tests/leztransfer_test.cpp src/LezTransfer.cpp src/LezKeys.cpp -o /tmp/leztransfer_test && /tmp/leztransfer_test
#include "LezTransfer.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace lezkeys;
static int fails = 0;
static void check(bool ok, const char* what) { std::printf("%s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) ++fails; }
static std::vector<uint8_t> bytes(const std::string& h) {
    std::vector<uint8_t> b;
    for (size_t i = 0; i + 1 < h.size(); i += 2) b.push_back((uint8_t)std::stoi(h.substr(i, 2), nullptr, 16));
    return b;
}
static Bytes32 b32(const std::string& h) { Bytes32 b{}; auto v = bytes(h); std::memcpy(b.data(), v.data(), 32); return b; }
template <class T> static std::string hx(const T& v) { return hex(v.data(), v.size()); }

struct Bip { const char* sk; const char* pk; const char* aux; const char* msg; const char* sig; };

int main() {
    // BIP-340 official vectors 0-3 (also lee's bip340_test_vectors.rs).
    const Bip bip[] = {
        {"0000000000000000000000000000000000000000000000000000000000000003", "F9308A019258C31049344F85F89D5229B531C845836F99B08601F113BCE036F9",
         "0000000000000000000000000000000000000000000000000000000000000000", "0000000000000000000000000000000000000000000000000000000000000000",
         "E907831F80848D1069A5371B402410364BDF1C5F8307B0084C55F1CE2DCA821525F66A4A85EA8B71E482A74F382D2CE5EBEEE8FDB2172F477DF4900D310536C0"},
        {"B7E151628AED2A6ABF7158809CF4F3C762E7160F38B4DA56A784D9045190CFEF", "DFF1D77F2A671C5F36183726DB2341BE58FEAE1DA2DECED843240F7B502BA659",
         "0000000000000000000000000000000000000000000000000000000000000001", "243F6A8885A308D313198A2E03707344A4093822299F31D0082EFA98EC4E6C89",
         "6896BD60EEAE296DB48A229FF71DFE071BDE413E6D43F917DC8DCF8C78DE33418906D11AC976ABCCB20B091292BFF4EA897EFCB639EA871CFA95F6DE339E4B0A"},
        {"C90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74020BBEA63B14E5C9", "DD308AFEC5777E13121FA72B9CC1B7CC0139715309B086C960E18FD969774EB8",
         "C87AA53824B4D7AE2EB035A2B5BBBCCC080E76CDC6D1692C4B0B62D798E6D906", "7E2D58D8B3BCDF1ABADEC7829054F90DDA9805AAB56C77333024B9D0A508B75C",
         "5831AAEED7B44BB74E5EAB94BA9D4294C49BCF2A60728D8B4C200F50DD313C1BAB745879A5AD954A72C45A91C3A51D3C7ADEA98D82F8481E0E1E03674A6F3FB7"},
        {"0B432B2677937381AEF05BB02A66ECD012773062CF3FA2549E44F58ED2401710", "25D1DFF95105F5253C4022F628A996AD3A0D95FBF21D468A1B33F8C160D8F517",
         "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF", "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF",
         "7EB0509757E246F19449885651611CB965ECC1A187DD51B64FDA1EDC9637D5EC97582B9CB13DB3933705B32BA982AF5AF25FD78881EBB32771FC5922EFC66EA3"},
    };
    int i = 0;
    for (const Bip& v : bip) {
        const Bytes32 sk = b32(v.sk);
        std::array<uint8_t, 64> sig{};
        const bool ok = schnorrSign(sk, b32(v.msg), b32(v.aux), &sig);
        std::string want = v.sig; for (auto& c : want) c = (char)std::tolower(c);
        std::string wantPk = v.pk; for (auto& c : wantPk) c = (char)std::tolower(c);
        const std::string label = "bip340 vector " + std::to_string(i++);
        check(ok && hx(sig) == want, (label + " signature").c_str());
        check(hx(xOnlyPublicKeyCt(sk)) == wantPk && hx(xOnlyPublicKey(sk)) == wantPk, (label + " public key").c_str());
        check(schnorrVerify(b32(v.pk), b32(v.msg), sig), (label + " verifies").c_str());
        sig[10] ^= 1;
        check(!schnorrVerify(b32(v.pk), b32(v.msg), sig), (label + " tampered fails").c_str());
    }

    // lee signing_keys.rs known answers (PublicAccountSecret [7; 32]).
    Bytes32 seven; seven.fill(7);
    check(hx(keySeed(seven, 0)) == "68256777fe99e612069c47cf884d5d3ca225b6caa113df93d847859c99cf5ab1", "key_seed nonce 0");
    check(hx(keySeed(seven, 1)) == "5994302e299bf9e059ce56b00574b1224032a9aa669243a8e1a8ba100eca0c43", "key_seed nonce 1");
    check(hx(xOnlyPublicKeyCt(keygen(keySeed(seven, 0)))) == "c633dbb2522dd340094b469d8a4b2acb067731140e2e4880978269116aa05d8c", "signing key nonce 0");
    check(hx(xOnlyPublicKeyCt(keygen(keySeed(seven, 1)))) == "c0ed4b72427094127108dc89df6134b26db2ff3646308e57e064de64d24db8aa", "signing key nonce 1");
    // schnorr.rs keygen known answers.
    Bytes32 z{}; z.fill(0);
    check(hx(keygen(z)) == "554da361d5c4a3f0b746dac9126015694d84a058fb4e12ab4e4eea32810f96fa", "keygen seed 0 sk");
    Bytes32 one; one.fill(1);
    check(hx(xOnlyPublicKeyCt(keygen(one))) == "8ca5e88efbcd3a65f175a58ea99d5ac84dce30286b373e6008e0fb3f442dcb85", "keygen seed 1 pk");

    // Basecamp's account with raw key 11..11 (w8vec vectors).
    Bytes32 raw; raw.fill(0x11);
    check(hx(xOnlyPublicKey(raw)) == "4f355bdcb7cc0af728ef3cceb9615d90684bb5b2ca5f859ab0f0b704075871aa", "initial pk is the raw key's");
    check(hx(leztx::commitmentAt(raw, 0)) == "8b03a224aa4e3cccca4ba1c9539c6847c9726e5bf7d69176e41cd869bc45bad3", "commitment nonce 0");
    check(hx(leztx::commitmentAt(raw, 1)) == "ce52b8e2fbad133e6428fe99e4d7fab97ed9d4ced11b2ae59ce8607e5965d356", "commitment nonce 1 (wallet derivation)");
    check(hx(leztx::commitmentAt(raw, 2)) == "77762f6ba7a8ba11fb3d02c4544a40b729b55ecb0c371878fee39abbc951da5b", "commitment nonce 2");
    check(hx(leztx::commitmentAt(raw, 7)) == "dbd422fc3a848740dbb63357f0df9f658b16049ac07ee88cba6e6acc2d1b4d38", "commitment nonce 7");
    const Bytes32 sender = accountIdV04(xOnlyPublicKey(raw));
    check(base58(sender.data(), 32) == "5fFk8V89fcAdGnWtzxHv71KmZ6FNAx3UBCjzjLBJ1EfL", "sender id");
    const Bytes32 zone = b32("52a0e23142834d7fd34215a14622015982d3c0b2e5c0252a74addf9bb6671bcb");

    leztx::Transfer t;
    t.sender = sender;
    t.recipient.fill(0x22);
    t.amount = 1234567;
    t.nonce = 0;
    t.gasLimit = 20000;
    t.tip = 0;
    t.maxFee = 999999;
    check(hx(leztx::messageBytes(t)) == "020000002222222222222222222222222222222222222222222222222222222222222222000000000000000000000000000000000000000000000000000000000000000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c29300000000000000000000000000000000000000000000000000000000000000000101000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c2930000000000000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c29300000000000000000000000000000000000000000000000000000000000000003100000000222222222222222222222222222222222222222222222222222222222222222287d6120000000000000000000000000001000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c2930000000000000000000000000000000001453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c293204e00000000000000000000000000003f420f0000000000000000000000000000000000", "n0 message bytes");
    check(hx(leztx::messageHash(t)) == "9fc571869da793c494c299272188e550cfea56ed56d906fda40c87f49f0b8bfa", "n0 message hash");
    check(hx(leztx::messageWithKeys(t, zone, leztx::commitmentAt(raw, 1))) == "2bfe843b9a24829067efb26ac58e1ee26aa7a8ded9ccdb79e1e339810268016e", "n0 message with keys");
    leztx::Signed s;
    std::string err;
    Bytes32 aux{};
    check(leztx::sign(t, raw, zone, aux, &s, &err), "n0 signs");
    check(hx(s.wire) == "00020000002222222222222222222222222222222222222222222222222222222222222222000000000000000000000000000000000000000000000000000000000000000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c29300000000000000000000000000000000000000000000000000000000000000000101000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c2930000000000000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c29300000000000000000000000000000000000000000000000000000000000000003100000000222222222222222222222222222222222222222222222222222222222222222287d6120000000000000000000000000001000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c2930000000000000000000000000000000001453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c293204e00000000000000000000000000003f420f00000000000000000000000000000000000100000081000000008b03a224aa4e3cccca4ba1c9539c6847c9726e5bf7d69176e41cd869bc45bad3790aa4666246d1d94de67d5d520b31ea861ddd179f9c3cf70221a87737f5bc5b20be499aa197ef2e0f8dc769b573a751a4eabb7cf0c73c8c6bb6c9ada5dadb0d4f355bdcb7cc0af728ef3cceb9615d90684bb5b2ca5f859ab0f0b704075871aa00ce52b8e2fbad133e6428fe99e4d7fab97ed9d4ced11b2ae59ce8607e5965d356", "n0 wire bytes (aux 0) equal lee's");
    check(hx(s.txHash) == "9a8c26a83f3e4b8d51168e62f0aa5eb72ed377ea5b5f740e97de0dd330f79e9a", "n0 tx hash");
    check(s.wire.size() == leztx::signedWireBytes(t), "n0 signed size known before signing");

    leztx::Transfer t1 = t;
    t1.nonce = 1;
    Bytes32 ev; ev.fill(0x33);
    t1.recipientKeyCommitment = ev;
    check(hx(leztx::messageBytes(t1)) == "020000002222222222222222222222222222222222222222222222222222222222222222000000000000000000000000000000000000000000000000000000000000000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c29300000000000000000000000000000000000000000000000000000000000000000101000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c2930000000000000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c29300000000000000000000000000000000000000000000000000000000000000003100000000222222222222222222222222222222222222222222222222222222222222222287d6120000000000000000000000000001000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c2930100000000000000000000000000000001453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c293204e00000000000000000000000000003f420f000000000000000000000000000100000000003333333333333333333333333333333333333333333333333333333333333333", "n1 + evidence message bytes");
    check(hx(leztx::messageHash(t1)) == "d6bc4e7a79e65283d69cf6ec272bf19e1fd5fdbbadd6e8519ecf56d20bed8f08", "n1 + evidence hash");
    check(leztx::sign(t1, raw, zone, aux, &s, &err), "n1 signs");
    check(hx(s.wire) == "00020000002222222222222222222222222222222222222222222222222222222222222222000000000000000000000000000000000000000000000000000000000000000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c29300000000000000000000000000000000000000000000000000000000000000000101000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c2930000000000000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c29300000000000000000000000000000000000000000000000000000000000000003100000000222222222222222222222222222222222222222222222222222222222222222287d6120000000000000000000000000001000000453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c2930100000000000000000000000000000001453b7d35729871b91e032ae0abae89bc11ddd2703eeabd688f391f02bae7c293204e00000000000000000000000000003f420f00000000000000000000000000010000000000333333333333333333333333333333333333333333333333333333333333333301000000600000003308d458013001b7f6f7c8ee1b11df676f211989323503eafe09c418aa995b9db84d77650cb8cf76c078633aa21010b9d13d4fcbeb480c99efc507aeacc27d4e2f9aad0b83a82846ba7927ab7cd4457b21a562e68cac5a72814313a858666b960077762f6ba7a8ba11fb3d02c4544a40b729b55ecb0c371878fee39abbc951da5b", "n1 wire bytes equal lee's");
    check(hx(s.txHash) == "091149b19218d1c659e1d2b9c6e7bacf1833f8b92e6d19f2679edee1db693ff6", "n1 tx hash");

    // Refusals.
    leztx::Transfer bad = t;
    bad.sender.fill(0x44);
    check(!leztx::sign(bad, raw, zone, aux, &s, &err), "nonce 0: a key that is not the sender's is refused");
    leztx::Transfer self = t;
    self.recipient = self.sender;
    check(!leztx::sign(self, raw, zone, aux, &s, &err), "self transfer refused");
    // Actor order when the recipient sorts after the sender.
    leztx::Transfer hi = t; hi.recipient.fill(0xee);
    auto m = leztx::messageBytes(hi);
    check(std::memcmp(m.data() + 4, sender.data(), 32) == 0 && m[4 + 64] == 1, "actors ordered by account id");

    // Fees (testnet: base_fee_stor 8 -> 9,10,11,12,13 over 5 full blocks).
    check(leztx::storFeeCeiling(8) == 13, "storage fee ceiling from 8");
    check(leztx::storFeeCeiling(100) == 100 + 12 + 14 + 15 + 17 + 19, "storage fee ceiling from 100");
    check(leztx::toString(leztx::feeFor(0, 450, 0, 8, 8)) == "3600", "fee for 450 bytes at 8");
    leztx::u128 v;
    check(leztx::parseU128("340282366920938463463374607431768211455", &v) && leztx::toString(v) == "340282366920938463463374607431768211455", "u128 max round-trips");
    check(!leztx::parseU128("340282366920938463463374607431768211456", &v), "u128 overflow refused");
    check(!leztx::parseU128("12a", &v) && !leztx::parseU128("", &v) && !leztx::parseU128("-1", &v), "non-digits refused");

    // Recipient parsing.
    Bytes32 id{};
    const std::string sid = base58(sender.data(), 32);
    check(leztx::parseAccountId(sid, &id) && id == sender, "bare id");
    check(leztx::parseAccountId("Public/" + sid, &id) && id == sender, "Public/<id>");
    check(leztx::parseAccountId("  " + sid + "\n", &id) && id == sender, "spaces trimmed");
    check(!leztx::parseAccountId("Private/" + sid, &id), "Private/ refused");
    check(!leztx::parseAccountId(sid.substr(0, 40), &id), "short id refused");
    check(!leztx::parseAccountId(sid + "1", &id), "long id refused");
    check(!leztx::parseAccountId("0" + sid.substr(1), &id), "non-base58 refused");
    Bytes32 lead{}; lead[0] = 0; lead[1] = 5; lead[31] = 9;
    check(leztx::parseAccountId(base58(lead.data(), 32), &id) && id == lead, "id with a leading zero byte");
    check(leztx::parseAccountId("11111111111111111111111111111111", &id) && id == Bytes32{}, "all-zero id (32 ones)");
    check(!leztx::parseAccountId("1" + sid, &id), "non-canonical (extra leading 1) refused");
    // Initial keys.
    Bytes32 c{};
    const Bytes32 pk0 = xOnlyPublicKey(raw);
    check(leztx::parseInitialKey(hex(pk0.data(), 32), &c) && c == keyCommitment(pk0), "64-hex public key -> commitment");
    check(leztx::parseInitialKey("00" + hex(keyCommitment(pk0).data(), 32), &c) && c == keyCommitment(pk0), "66-hex initial key");
    check(accountIdFromCommitment(c) == sender, "initial key gives the account id");
    check(!leztx::parseInitialKey("01" + hex(keyCommitment(pk0).data(), 32), &c), "unknown key type refused");
    check(!leztx::parseInitialKey(std::string(64, 'f'), &c), "not a curve point refused");
    check(!leztx::parseInitialKey("abc", &c), "garbage refused");

    std::printf(fails ? "\n%d FAILED\n" : "\nALL PASS\n", fails);
    return fails ? 1 : 0;
}
