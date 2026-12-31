#include "router/arc.hpp"
#include <mutex>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <utility>

namespace router
{
namespace
{

// Minimal SHA-256 (public-domain style implementation from the spec).
struct Sha256
{
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

    static uint32_t rotr(uint32_t x, int n)
    {
        return (x >> n) | (x << (32 - n));
    }

    void block(const unsigned char* p)
    {
        static const uint32_t K[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
            0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
            0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
            0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
            0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
            0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
            0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
            0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
        {
            w[i] = (uint32_t(p[i * 4]) << 24) |
                   (uint32_t(p[i * 4 + 1]) << 16) |
                   (uint32_t(p[i * 4 + 2]) << 8) |
                   uint32_t(p[i * 4 + 3]);
        }
        for (int i = 16; i < 64; i++)
        {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^
                          (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^
                          (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = h[0];
        uint32_t b = h[1];
        uint32_t c = h[2];
        uint32_t d = h[3];
        uint32_t e = h[4];
        uint32_t f = h[5];
        uint32_t g = h[6];
        uint32_t hh = h[7];
        for (int i = 0; i < 64; i++)
        {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + mj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }
};

std::string lower(std::string s)
{
    for (auto& c : s)
    {
        c = static_cast<char>(
            std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

} // namespace

ArcStore::~ArcStore()
{
}

std::string sha256Hex(const std::string& data)
{
    Sha256 s;
    std::vector<unsigned char> msg(data.begin(), data.end());
    uint64_t bits = uint64_t(msg.size()) * 8;
    msg.push_back(0x80);
    while (msg.size() % 64 != 56)
    {
        msg.push_back(0);
    }
    for (int i = 7; i >= 0; i--)
    {
        msg.push_back(
            static_cast<unsigned char>(bits >> (i * 8)));
    }
    for (size_t i = 0; i < msg.size(); i += 64)
    {
        s.block(msg.data() + i);
    }

    const char* hex = "0123456789abcdef";
    std::string out;
    for (uint32_t v : s.h)
    {
        for (int i = 7; i >= 0; i--)
        {
            out += hex[(v >> (i * 4)) & 0xf];
        }
    }
    return out;
}

bool looksSecret(const std::string& body)
{
    std::string b = lower(body);
    static const char* pats[] = {"private key", "api_key=", "api-key=",
                                 "password=",   "secret=",  "bearer "};
    for (const auto* p : pats)
    {
        if (b.find(p) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

PutResult MemoryArcStore::put(std::string title, std::string body,
                              std::string source_key)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (looksSecret(body))
    {
        return {false, 0, "secret_rejected"};
    }
    std::string digest = sha256Hex(body);
    if (!source_key.empty())
    {
        for (const auto& e : entries_)
        {
            if (e.source_key == source_key)
            {
                if (e.sha256 == digest)
                {
                    return {true, e.id, ""}; // retry
                }
                return {false, 0, "source_key_collision"};
            }
        }
    }

    ArcEntry e;
    e.id = next_id_++;
    e.source_key = std::move(source_key);
    e.title = std::move(title);
    e.body = std::move(body);
    e.sha256 = digest;
    entries_.push_back(e);
    return {true, e.id, ""};
}

std::optional<ArcEntry> MemoryArcStore::get(uint64_t id) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& e : entries_)
    {
        if (e.id == id)
        {
            if (sha256Hex(e.body) != e.sha256)
            {
                return std::nullopt;
            }
            return e;
        }
    }
    return std::nullopt;
}

std::vector<uint64_t> MemoryArcStore::search(const std::string& query,
                                             size_t limit) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    // Scan fallback. SQLite FTS5 trigram replaces this when available;
    // exact substring semantics must not change.
    std::string q = lower(query);
    std::vector<std::pair<size_t, uint64_t>> hits;
    for (const auto& e : entries_)
    {
        std::string b = lower(e.title + "\n" + e.body);
        size_t count = 0;
        size_t pos = 0;
        while ((pos = b.find(q, pos)) != std::string::npos)
        {
            count++;
            pos += q.size() ? q.size() : 1;
        }
        if (count != 0)
        {
            hits.push_back({count, e.id});
        }
    }
    std::sort(hits.rbegin(), hits.rend());

    std::vector<uint64_t> out;
    for (const auto& h : hits)
    {
        if (out.size() >= limit)
        {
            break;
        }
        out.push_back(h.second);
    }
    return out;
}

size_t MemoryArcStore::size() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

std::string citation(const ArcEntry& e, size_t preview_chars)
{
    std::string head = e.body.substr(0, preview_chars);
    for (auto& c : head)
    {
        if (c == '\n')
        {
            c = ' ';
        }
    }
    return "[ARC arc:" + std::to_string(e.id) + " " + e.title + " | " +
           head + (e.body.size() > preview_chars ? "..." : "") + "]";
}

std::vector<std::pair<size_t, std::string>> grepLines(const ArcEntry& e,
                                                      const std::string& q)
{
    std::vector<std::pair<size_t, std::string>> out;
    size_t start = 0;
    size_t line_no = 1;
    std::string lq = lower(q);
    while (start <= e.body.size())
    {
        size_t nl = e.body.find('\n', start);
        std::string line = e.body.substr(
            start, nl == std::string::npos ? std::string::npos : nl - start);
        if (lower(line).find(lq) != std::string::npos)
        {
            out.push_back({line_no, line});
        }
        if (nl == std::string::npos)
        {
            break;
        }
        start = nl + 1;
        line_no++;
    }
    return out;
}

std::optional<std::string> recallRange(const ArcEntry& e, size_t begin,
                                       size_t end)
{
    if (begin > end || end > e.body.size())
    {
        return std::nullopt;
    }
    if (sha256Hex(e.body) != e.sha256)
    {
        return std::nullopt;
    }
    return e.body.substr(begin, end - begin);
}

} // namespace router
