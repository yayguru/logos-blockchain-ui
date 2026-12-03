#pragma once

// LEZ 0.4 public -> public native transfer, built the way the LEZ wallet's
// `wallet auth-transfer send --from Public/<own> --to Public/<id> --amount N`
// builds it (logos-execution-zone v0.4.1: lez/wallet NativeTokenTransfer ->
// send_public; lee public_transaction::{Message, WitnessSet}).
//
//   message  = TransactionMessage<PublicExecution> {
//     public_context { actors: { (sender, native)=Signer, (recipient, native)=None },
//                      authorized_accounts: {sender}, promotions: {}, private_signers: {} },
//     execution.root { to: (sender, native), message: borsh(Transfer { to, amount }) },
//     nonces: { sender: nonce }, fee: Some(FeeDeclaration { payer: sender, gas_limit, tip, max_fee }),
//     admission_evidence: [] or [Key(recipient's initial key)] }
//   hash     = SHA-256("/LEE/v0.3/Message/Public/" padded to 32 || borsh(message))
//   signed   = SHA-256("/LEE/v0.4/KeyedMessage/Public/" padded || zone || hash || borsh(next key))
//   witness  = [ { auth_data: [initial key (33 B) at nonce 0] || sig (64) || pk (32), next } ]
//   wire     = borsh(LeeTransaction::Public(tx)) = 0x00 || borsh(message) || borsh(witness)
//   tx hash  = SHA-256(borsh(PublicTransaction))   (what sendTransaction returns)
//
// Qt-free so it is unit-tested against vectors from the real lee crate.

#include "LezKeys.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace leztx {

using Bytes32 = lezkeys::Bytes32;
using u128 = unsigned __int128;

struct Transfer {
    Bytes32 sender{};
    Bytes32 recipient{};
    u128 amount = 0;
    u128 nonce = 0;           // the sender's current account nonce
    uint64_t gasLimit = 0;    // a native transfer runs no metered code: the wallet measures 0
    uint64_t tip = 0;
    u128 maxFee = 0;
    // The recipient's initial key commitment (PublicAccountEvidence::Key), for an
    // account that does not exist on chain yet. LEZ refuses (and still charges for)
    // a credit to an unknown account without it.
    std::optional<Bytes32> recipientKeyCommitment;
};

std::vector<uint8_t> messageBytes(const Transfer& t);
Bytes32 messageHash(const Transfer& t);
// 33-byte borsh SigningKeyState { Schnorr, commitment }.
std::array<uint8_t, 33> keyState(const Bytes32& commitment);
Bytes32 messageWithKeys(const Transfer& t, const Bytes32& zone, const Bytes32& nextCommitment);
// Exact size of the signed wire transaction (what storage gas is charged on).
uint64_t signedWireBytes(const Transfer& t);

struct Signed {
    std::vector<uint8_t> wire;  // borsh(LeeTransaction::Public)
    Bytes32 txHash{};
    Bytes32 currentCommitment{}; // key the chain must hold (or the id's initial key at nonce 0)
    Bytes32 nextCommitment{};
};
// Signs with the account's key for t.nonce (lezkeys::signingKeyAt). false if the
// key does not belong to t.sender at nonce 0, or signing fails. Nothing secret is
// kept in the result.
bool sign(const Transfer& t, const Bytes32& rawSecret, const Bytes32& zone, const Bytes32& aux, Signed* out,
          std::string* error);

// Commitment of the key the account signs with at `nonce`.
Bytes32 commitmentAt(const Bytes32& rawSecret, u128 nonce);

// Fee helpers (lez/programs/fee/core market.rs; wallet base_fee_ceilings).
uint64_t nextBaseFeeUp(uint64_t baseFee, uint64_t target, uint64_t damping, uint64_t hi);
// Storage base fee after `blocks` full blocks: the wallet's max_fee ceiling (5 blocks).
uint64_t storFeeCeiling(uint64_t baseFeeStor, int blocks = 5);
u128 feeFor(uint64_t gasExec, uint64_t gasStor, uint64_t tip, uint64_t baseExec, uint64_t baseStor);

// A LEZ account id: "Public/<base58>" or a bare base58 id of exactly 32 bytes,
// in canonical form (re-encodes to the same text). false otherwise.
bool parseAccountId(const std::string& text, Bytes32* out);
// A recipient's initial key: the 66-hex SigningKeyState `wallet account show`
// prints ("00" || commitment), or a 64-hex x-only public key. Answers the key
// commitment; false if neither (or not a curve point).
bool parseInitialKey(const std::string& text, Bytes32* commitment);

// Decimal u128 <-> text.
bool parseU128(const std::string& s, u128* out);
std::string toString(u128 v);

} // namespace leztx
