#pragma once

#include "LezKeys.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

// windows.6: which LEZ 0.4 public accounts have been credited through the bridge
// channel, and with which key commitment.
//
// A LEZ 0.4 bridge deposit names its recipient by a 35-byte metadata
// 01 00 00 || key_commitment, and the account id is a hash of that commitment.
// Neither the key nor the commitment can be recovered from an account id, and
// the LEZ RPC does not answer them. But every earlier 0.4 deposit to an account
// put its commitment on L1 in clear, so reading the bridge deposits of final L1
// blocks gives account id -> commitment for every account credited that way,
// and a new deposit to that account can reuse the commitment.
//
// This is the index of those deposits over one contiguous range of slots
// [from, to] that has been read. It is filled newest-first in small slices (the
// backend reads one slice per asynchronous node call), extended forward as the
// LIB moves, and kept across runs. Qt-free so it can be unit tested.
namespace lezkeys {

class DepositIndex {
public:
    struct Entry {
        Bytes32 accountId{};
        Bytes32 commitment{};
        uint64_t slot = 0;   // newest deposit seen to this account
        uint32_t deposits = 0;
    };

    void clear();
    bool empty() const { return m_byId.empty(); }
    size_t size() const { return m_byId.size(); }

    // A deposit (op 18) to the bridge channel in a final block at `slot`.
    // Only the 35-byte 0.4 public-account form is recorded; anything else
    // (rc 34-byte, 0.3 bare id, private recipients) is counted and ignored.
    // true if the metadata was the 0.4 form.
    bool addDeposit(uint64_t slot, const uint8_t* metadata, size_t len);
    uint64_t otherForms() const { return m_otherForms; }
    uint64_t v04Deposits() const { return m_v04Deposits; }

    // [from, to] has been read. Ranges must touch or overlap the covered one
    // (nextRange only hands out adjacent ones); a detached range is ignored
    // and false is answered.
    bool markScanned(uint64_t from, uint64_t to);
    bool hasRange() const { return m_hasRange; }
    uint64_t from() const { return m_from; }
    uint64_t to() const { return m_to; }

    // The next slice to read, newest first: the most recent `chunk` slots up
    // to `lib` when nothing is read yet; then forward to `lib` when
    // `forward`; then backward down to `floor`. false when there is nothing to read.
    bool nextRange(uint64_t lib, uint64_t floor, uint64_t chunk, bool forward,
                   uint64_t* from, uint64_t* to) const;
    // Everything back to `floor` has been read (the forward edge may lag the LIB).
    bool backComplete(uint64_t floor) const { return m_hasRange && m_from <= floor; }

    // The commitment of `accountId`, verified: nullptr unless an indexed
    // commitment derives exactly this id.
    const Entry* find(const Bytes32& accountId) const;
    // Up to n entries, newest deposit first.
    std::vector<Entry> newest(size_t n) const;

    // One line per account: "<commitment hex> <slot> <deposits>", preceded by a
    // header "range <from> <to> <otherForms> <v04Deposits>". Account ids are
    // derived again on load, so a damaged line cannot name a wrong account.
    std::string serialize() const;
    bool deserialize(const std::string& text);

private:
    std::map<Bytes32, Entry> m_byId;
    bool m_hasRange = false;
    uint64_t m_from = 0;
    uint64_t m_to = 0;
    uint64_t m_otherForms = 0;
    uint64_t m_v04Deposits = 0;
};

} // namespace lezkeys
