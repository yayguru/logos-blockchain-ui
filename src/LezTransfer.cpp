#include "LezTransfer.h"

#include <cstring>

namespace leztx {
namespace {

void putU32(std::vector<uint8_t>& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back((uint8_t)(v >> (8 * i))); }
void putU64(std::vector<uint8_t>& b, uint64_t v) { for (int i = 0; i < 8; ++i) b.push_back((uint8_t)(v >> (8 * i))); }
void putU128(std::vector<uint8_t>& b, u128 v) { for (int i = 0; i < 16; ++i) b.push_back((uint8_t)(v >> (8 * i))); }
void put32(std::vector<uint8_t>& b, const Bytes32& v) { b.insert(b.end(), v.begin(), v.end()); }
const Bytes32 kNative{}; // NATIVE_TOKEN_PROGRAM_ID = [0; 32]

Bytes32 padded(const char* tag) {
    Bytes32 p{};
    std::memcpy(p.data(), tag, std::strlen(tag));
    return p;
}

} // namespace

std::array<uint8_t, 33> keyState(const Bytes32& commitment) {
    std::array<uint8_t, 33> k{};
    k[0] = 0; // KeyType::Schnorr
    std::memcpy(k.data() + 1, commitment.data(), 32);
    return k;
}

std::vector<uint8_t> messageBytes(const Transfer& t) {
    std::vector<uint8_t> b;
    // public_context.actors: BTreeMap<Actor, Authority>, ordered by (account_id, program).
    putU32(b, 2);
    const bool senderFirst = t.sender < t.recipient;
    const Bytes32& a = senderFirst ? t.sender : t.recipient;
    const Bytes32& c = senderFirst ? t.recipient : t.sender;
    put32(b, a); put32(b, kNative); b.push_back(senderFirst ? 1 : 0);
    put32(b, c); put32(b, kNative); b.push_back(senderFirst ? 0 : 1);
    // authorized_accounts: {sender}
    putU32(b, 1); put32(b, t.sender);
    putU32(b, 0); // promotions
    putU32(b, 0); // private_signers
    // execution.root: to = (sender, native), message = borsh(native_token::Message::Transfer)
    put32(b, t.sender); put32(b, kNative);
    putU32(b, 1 + 32 + 16);
    b.push_back(0); // Transfer
    put32(b, t.recipient);
    putU128(b, t.amount);
    // nonces
    putU32(b, 1); put32(b, t.sender); putU128(b, t.nonce);
    // fee: Some(FeeDeclaration)
    b.push_back(1);
    put32(b, t.sender); putU64(b, t.gasLimit); putU64(b, t.tip); putU128(b, t.maxFee);
    // admission_evidence
    if (t.recipientKeyCommitment) {
        putU32(b, 1);
        b.push_back(0); // PublicAccountEvidence::Key
        const auto k = keyState(*t.recipientKeyCommitment);
        b.insert(b.end(), k.begin(), k.end());
    } else {
        putU32(b, 0);
    }
    return b;
}

Bytes32 messageHash(const Transfer& t) {
    const Bytes32 prefix = padded("/LEE/v0.3/Message/Public/");
    std::vector<uint8_t> all(prefix.begin(), prefix.end());
    const auto m = messageBytes(t);
    all.insert(all.end(), m.begin(), m.end());
    return lezkeys::sha256(all.data(), all.size());
}

Bytes32 messageWithKeys(const Transfer& t, const Bytes32& zone, const Bytes32& nextCommitment) {
    const Bytes32 prefix = padded("/LEE/v0.4/KeyedMessage/Public/");
    const Bytes32 h = messageHash(t);
    const auto k = keyState(nextCommitment);
    std::vector<uint8_t> all(prefix.begin(), prefix.end());
    all.insert(all.end(), zone.begin(), zone.end());
    all.insert(all.end(), h.begin(), h.end());
    all.insert(all.end(), k.begin(), k.end());
    return lezkeys::sha256(all.data(), all.size());
}

uint64_t signedWireBytes(const Transfer& t) {
    const uint64_t auth = (t.nonce == 0 ? 33 : 0) + 96;
    // tag + message + entries(u32) + auth_data(u32 + bytes) + next(33)
    return 1 + messageBytes(t).size() + 4 + 4 + auth + 33;
}

Bytes32 commitmentAt(const Bytes32& rawSecret, u128 nonce) {
    Bytes32 sk = lezkeys::signingKeyAt(rawSecret, nonce);
    const Bytes32 pk = lezkeys::xOnlyPublicKeyCt(sk);
    sk.fill(0);
    return lezkeys::keyCommitment(pk);
}

bool sign(const Transfer& t, const Bytes32& rawSecret, const Bytes32& zone, const Bytes32& aux, Signed* out,
          std::string* error) {
    auto fail = [&](const char* why) { if (error) *error = why; return false; };
    if (!lezkeys::isValidSecret(rawSecret))
        return fail("invalid account key");
    if (t.sender == t.recipient)
        return fail("sender and recipient are the same account");
    Bytes32 sk = lezkeys::signingKeyAt(rawSecret, t.nonce);
    const Bytes32 pk = lezkeys::xOnlyPublicKeyCt(sk);
    const Bytes32 current = lezkeys::keyCommitment(pk);
    if (t.nonce == 0 && lezkeys::accountIdFromCommitment(current) != t.sender) {
        sk.fill(0);
        return fail("the key does not belong to the sender account");
    }
    const Bytes32 next = commitmentAt(rawSecret, t.nonce + 1);
    const Bytes32 mwk = messageWithKeys(t, zone, next);
    std::array<uint8_t, 64> sig{};
    const bool ok = lezkeys::schnorrSign(sk, mwk, aux, &sig);
    sk.fill(0);
    if (!ok)
        return fail("signing failed");

    std::vector<uint8_t> w;
    w.push_back(0); // LeeTransaction::Public
    const auto m = messageBytes(t);
    w.insert(w.end(), m.begin(), m.end());
    putU32(w, 1); // one witness entry
    std::vector<uint8_t> auth;
    if (t.nonce == 0) {
        const auto k = keyState(current);
        auth.insert(auth.end(), k.begin(), k.end());
    }
    auth.insert(auth.end(), sig.begin(), sig.end());
    auth.insert(auth.end(), pk.begin(), pk.end());
    putU32(w, (uint32_t)auth.size());
    w.insert(w.end(), auth.begin(), auth.end());
    const auto nk = keyState(next);
    w.insert(w.end(), nk.begin(), nk.end());
    if (w.size() != signedWireBytes(t))
        return fail("internal size mismatch");
    out->wire = std::move(w);
    out->txHash = lezkeys::sha256(out->wire.data() + 1, out->wire.size() - 1);
    out->currentCommitment = current;
    out->nextCommitment = next;
    return true;
}

uint64_t nextBaseFeeUp(uint64_t baseFee, uint64_t target, uint64_t damping, uint64_t hi) {
    // gas_used = 2 * target (a full block): deviation = target.
    u128 delta = ((u128)baseFee * target) / ((u128)target * damping);
    if (delta < 1) delta = 1;
    const u128 r = (u128)baseFee + delta;
    return r > hi ? hi : (uint64_t)r;
}

uint64_t storFeeCeiling(uint64_t baseFeeStor, int blocks) {
    const uint64_t target = 500000, damping = 8;
    const uint64_t hi = UINT64_MAX / (2 * target);
    uint64_t f = baseFeeStor;
    for (int i = 0; i < blocks; ++i)
        f = nextBaseFeeUp(f, target, damping, hi);
    return f;
}

u128 feeFor(uint64_t gasExec, uint64_t gasStor, uint64_t tip, uint64_t baseExec, uint64_t baseStor) {
    return (u128)gasExec * baseExec + (u128)gasStor * baseStor + tip;
}

namespace {
bool decodeB58(const std::string& s, std::vector<uint8_t>* out) {
    static const char* al = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
    std::vector<uint8_t> num; // big-endian
    for (char ch : s) {
        const char* p = std::strchr(al, ch);
        if (!p || ch == 0)
            return false;
        unsigned carry = (unsigned)(p - al);
        for (auto it = num.rbegin(); it != num.rend(); ++it) {
            carry += (unsigned)*it * 58;
            *it = (uint8_t)carry;
            carry >>= 8;
        }
        while (carry) { num.insert(num.begin(), (uint8_t)carry); carry >>= 8; }
    }
    size_t zeros = 0;
    while (zeros < s.size() && s[zeros] == '1') ++zeros;
    out->assign(zeros, 0);
    out->insert(out->end(), num.begin(), num.end());
    return true;
}
int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
bool fromHex(const std::string& s, std::vector<uint8_t>* out) {
    if (s.size() % 2) return false;
    out->clear();
    for (size_t i = 0; i < s.size(); i += 2) {
        const int a = hexVal(s[i]), b = hexVal(s[i + 1]);
        if (a < 0 || b < 0) return false;
        out->push_back((uint8_t)(a * 16 + b));
    }
    return true;
}
} // namespace

bool parseAccountId(const std::string& text, Bytes32* out) {
    std::string t = text;
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t' || t.back() == '\n' || t.back() == '\r')) t.pop_back();
    size_t b = 0;
    while (b < t.size() && (t[b] == ' ' || t[b] == '\t' || t[b] == '\n' || t[b] == '\r')) ++b;
    t = t.substr(b);
    if (t.rfind("Public/", 0) == 0)
        t = t.substr(7);
    if (t.empty() || t.size() > 44)
        return false;
    std::vector<uint8_t> raw;
    if (!decodeB58(t, &raw) || raw.size() != 32)
        return false;
    if (lezkeys::base58(raw.data(), raw.size()) != t)
        return false;
    std::memcpy(out->data(), raw.data(), 32);
    return true;
}

bool parseInitialKey(const std::string& text, Bytes32* commitment) {
    std::string t;
    for (char c : text) if (c != ' ' && c != '\t' && c != '\n' && c != '\r') t.push_back(c);
    if (t.rfind("0x", 0) == 0 || t.rfind("0X", 0) == 0) t = t.substr(2);
    std::vector<uint8_t> raw;
    if (!fromHex(t, &raw))
        return false;
    if (raw.size() == 33 && raw[0] == 0) { // SigningKeyState { Schnorr, commitment }
        std::memcpy(commitment->data(), raw.data() + 1, 32);
        return true;
    }
    if (raw.size() == 32) {
        Bytes32 pk{};
        std::memcpy(pk.data(), raw.data(), 32);
        if (!lezkeys::isValidXOnly(pk))
            return false;
        *commitment = lezkeys::keyCommitment(pk);
        return true;
    }
    return false;
}

bool parseU128(const std::string& s, u128* out) {
    if (s.empty() || s.size() > 39)
        return false;
    u128 v = 0;
    const u128 max = ~(u128)0;
    for (char ch : s) {
        if (ch < '0' || ch > '9')
            return false;
        const unsigned d = (unsigned)(ch - '0');
        if (v > (max - d) / 10)
            return false;
        v = v * 10 + d;
    }
    *out = v;
    return true;
}

std::string toString(u128 v) {
    if (v == 0)
        return "0";
    std::string s;
    while (v) { s.insert(s.begin(), (char)('0' + (int)(v % 10))); v /= 10; }
    return s;
}

} // namespace leztx
