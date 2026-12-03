#include "LezDepositIndex.h"

#include <algorithm>
#include <sstream>

namespace lezkeys {

void DepositIndex::clear()
{
    m_byId.clear();
    m_hasRange = false;
    m_from = m_to = 0;
    m_otherForms = m_v04Deposits = 0;
}

bool DepositIndex::addDeposit(uint64_t slot, const uint8_t* metadata, size_t len)
{
    Bytes32 c{};
    if (!commitmentFromDepositMetadata(metadata, len, &c)) {
        ++m_otherForms;
        return false;
    }
    ++m_v04Deposits;
    const Bytes32 id = accountIdFromCommitment(c);
    Entry& e = m_byId[id];
    if (e.deposits == 0 || slot >= e.slot) {
        e.accountId = id;
        e.commitment = c;
        e.slot = std::max(e.slot, slot);
    }
    ++e.deposits;
    return true;
}

bool DepositIndex::markScanned(uint64_t from, uint64_t to)
{
    if (from > to)
        return false;
    if (!m_hasRange) {
        m_hasRange = true;
        m_from = from;
        m_to = to;
        return true;
    }
    // Detached (a gap between it and the covered range): not recorded.
    if (to + 1 < m_from || from > m_to + 1)
        return false;
    m_from = std::min(m_from, from);
    m_to = std::max(m_to, to);
    return true;
}

bool DepositIndex::nextRange(uint64_t lib, uint64_t floor, uint64_t chunk, bool forward,
                             uint64_t* from, uint64_t* to) const
{
    if (chunk == 0 || lib == 0 || lib < floor)
        return false;
    if (!m_hasRange) {
        *to = lib;
        *from = (lib - floor + 1 > chunk) ? lib - chunk + 1 : floor;
        return true;
    }
    if (forward && m_to < lib) {
        *from = m_to + 1;
        *to = (lib - m_to > chunk) ? m_to + chunk : lib;
        return true;
    }
    if (m_from > floor) {
        *to = m_from - 1;
        *from = (*to - floor + 1 > chunk) ? *to - chunk + 1 : floor;
        return true;
    }
    return false;
}

const DepositIndex::Entry* DepositIndex::find(const Bytes32& accountId) const
{
    const auto it = m_byId.find(accountId);
    if (it == m_byId.end())
        return nullptr;
    // Never trust the map key alone: the commitment must derive this id.
    if (accountIdFromCommitment(it->second.commitment) != accountId)
        return nullptr;
    return &it->second;
}

std::vector<DepositIndex::Entry> DepositIndex::newest(size_t n) const
{
    std::vector<Entry> all;
    all.reserve(m_byId.size());
    for (const auto& kv : m_byId)
        all.push_back(kv.second);
    std::sort(all.begin(), all.end(), [](const Entry& a, const Entry& b) { return a.slot > b.slot; });
    if (all.size() > n)
        all.resize(n);
    return all;
}

std::string DepositIndex::serialize() const
{
    std::ostringstream o;
    o << "range " << (m_hasRange ? 1 : 0) << ' ' << m_from << ' ' << m_to << ' '
      << m_otherForms << ' ' << m_v04Deposits << '\n';
    for (const auto& kv : m_byId)
        o << hex(kv.second.commitment.data(), 32) << ' ' << kv.second.slot << ' ' << kv.second.deposits << '\n';
    return o.str();
}

static bool parseHex32(const std::string& h, Bytes32* out)
{
    if (h.size() != 64)
        return false;
    for (size_t i = 0; i < 32; ++i) {
        int v = 0;
        for (int k = 0; k < 2; ++k) {
            const char c = h[2 * i + k];
            int d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return false;
            v = v * 16 + d;
        }
        (*out)[i] = static_cast<uint8_t>(v);
    }
    return true;
}

bool DepositIndex::deserialize(const std::string& text)
{
    clear();
    std::istringstream in(text);
    std::string word;
    int has = 0;
    if (!(in >> word) || word != "range" || !(in >> has >> m_from >> m_to >> m_otherForms >> m_v04Deposits)
        || (has && m_from > m_to)) {
        clear();
        return false;
    }
    m_hasRange = has != 0;
    std::string h;
    uint64_t slot = 0;
    uint32_t n = 0;
    while (in >> h >> slot >> n) {
        Bytes32 c{};
        if (!parseHex32(h, &c)) {
            clear();
            return false;
        }
        Entry e;
        e.commitment = c;
        e.accountId = accountIdFromCommitment(c);
        e.slot = slot;
        e.deposits = n;
        m_byId[e.accountId] = e;
    }
    return true;
}

} // namespace lezkeys
