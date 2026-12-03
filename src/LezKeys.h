#pragma once

#include <array>
#include <cstdint>
#include <string>

// LEZ public-account keys, the way the LEZ wallet makes them (logos-execution-
// zone lee/state_machine/src/signature): a random secp256k1 secret key, its
// BIP-340 x-only public key, and
//   LEZ 0.3: AccountId = SHA-256("/LEE/v0.3/AccountId/Public/" padded to 32 bytes || x)
//   LEZ 0.4: see accountIdV04() below (key commitment, two hashes)
// shown in base58.
// The secret key is importable into the official wallet with
//   wallet account import public --private-key <hex>
//
// Self-contained (no OpenSSL / libsecp256k1 in the Windows build). Key
// generation happens once, locally, with a plain affine double-and-add.
// windows.8 adds BIP-340 signing for the LEZ public send: it uses a Montgomery
// ladder (the same point operations for every scalar) and wipes secrets after
// use, but the affine field arithmetic and inversion are NOT constant-time.
// That is acceptable for a testnet wallet signing a handful of transfers on
// the user's own machine; it is not a hardened signer.
namespace lezkeys {

using Bytes32 = std::array<uint8_t, 32>;

// false if `secret` is 0 or >= the curve order.
bool isValidSecret(const Bytes32& secret);
// x-only public key of `secret` (must be valid).
Bytes32 xOnlyPublicKey(const Bytes32& secret);
// true if `xonly` is the x coordinate of a curve point (x < p and x^3 + 7 is a
// square mod p): what LEZ's PublicKey::try_new (k256 schnorr VerifyingKey)
// accepts. A deposit naming any other 32 bytes is skipped by the sequencer.
bool isValidXOnly(const Bytes32& xonly);
// ---- LEZ 0.4 (final: logos-execution-zone v0.4.0 / v0.4.1, live testnet) ----
// Schnorr key commitment: SHA-256("/LEE/v0.3/KeyCommitment/Schnorr/" || x).
Bytes32 keyCommitment(const Bytes32& xonly);
// AccountId of the account whose initial key has `commitment`:
//   SHA-256("/LEE/v0.3/AccountId/Public/" + 5 zero bytes
//           || SHA-256("/LEE/v0.3/AccountId/Public/Schn/" || commitment))
// (AccountId::for_initial_key; official unit-test vector: commitment [7;32]
// -> N2k68narJVM21VGmt8V6nM5o9E38ASXxAwvLZzt7XjE).
Bytes32 accountIdFromCommitment(const Bytes32& commitment);
// Account id of an x-only public key on LEZ 0.4.
Bytes32 accountIdV04(const Bytes32& xonly);
// LEZ 0.4 bridge deposit metadata for a public account: borsh of
// DepositMetadata { DepositRecipient::Identified(PublicAccountEvidence::Key(
//     SigningKeyState { key_type: Schnorr, key_commitment })) }
//   = 0x01 0x00 0x00 || key_commitment (35 bytes).
std::array<uint8_t, 35> depositMetadataV04(const Bytes32& xonly);
// The same 35 bytes from a key commitment alone. A 0.4 deposit already on L1
// carries the commitment, so a later deposit to that account can reuse it
// without the public key (equal to depositMetadataV04(pk) when
// commitment == keyCommitment(pk)).
std::array<uint8_t, 35> depositMetadataFromCommitment(const Bytes32& commitment);
// Reads a 35-byte 0.4 public-account deposit metadata (01 00 00 || commitment).
// false for any other form (34-byte rc, 0.3 bare id, private recipients...).
bool commitmentFromDepositMetadata(const uint8_t* data, size_t len, Bytes32* commitment);
// Deposit metadata that credits `accountId`, built from a commitment seen on
// L1. false, and *out untouched, unless accountIdFromCommitment(commitment)
// equals accountId exactly: a deposit is never built for an account it would
// not credit.
bool depositMetadataForAccount(const Bytes32& accountId, const Bytes32& commitment,
                               std::array<uint8_t, 35>* out);
// ---- Older forms ----
// Release candidates v0.4.0-rc1..rc3 took 0x01 0x00 || pk (34 bytes); the final
// 0.4 sequencer rejects it and the tokens stay locked in the channel. Kept only
// for tests and for recognising old deposits.
std::array<uint8_t, 34> depositMetadata(const Bytes32& xonly);
// LEZ 0.3 account id: SHA-256("/LEE/v0.3/AccountId/Public/" padded to 32 || x).
Bytes32 accountIdFromPublicKey(const Bytes32& xonly);
std::string base58(const uint8_t* data, size_t len);
std::string hex(const uint8_t* data, size_t len);

// ---- windows.8: signing (LEZ 0.4 public transfer) ----
Bytes32 sha256(const uint8_t* data, size_t len);
// BIP-340 Schnorr signature of a 32-byte message (k256 sign_prehash_with_aux_rand,
// as lee Signature::new does). false if the key is invalid; the signature is
// verified before it is returned.
bool schnorrSign(const Bytes32& secret, const Bytes32& msg, const Bytes32& aux, std::array<uint8_t, 64>* sig);
bool schnorrVerify(const Bytes32& xonly, const Bytes32& msg, const std::array<uint8_t, 64>& sig);
// lee signing_keys.rs: key_seed = SHA-256("/LEE/v0.3/KeySeed/" padded to 32 ||
// secret || key type byte (0, Schnorr) || nonce as little-endian u128), and
// Schnorr keygen = the first valid SHA-256("/LEE/v0.3/KeyGen/Schnorr/" padded
// || seed || counter byte).
Bytes32 keySeed(const Bytes32& secret, unsigned __int128 nonce);
Bytes32 keygen(const Bytes32& seed);
// The key Basecamp's LEZ account signs with at `nonce`. lez_account.json's
// private_key IS the account's initial (nonce 0) key: its x-only public key
// gives the account id. Every later key (nonce >= 1) follows the LEZ wallet's
// derivation from those same 32 bytes: keygen(keySeed(private_key, nonce)).
// Each signed transaction commits to the next one, so this must never change.
Bytes32 signingKeyAt(const Bytes32& rawSecret, unsigned __int128 nonce);
// xOnlyPublicKey through the ladder above (for signing keys).
Bytes32 xOnlyPublicKeyCt(const Bytes32& secret);

} // namespace lezkeys
