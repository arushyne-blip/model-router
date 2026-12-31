#pragma once
#include <cstddef>
#include <mutex>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace router
{

// Addressable Recall Compaction (ARC) core, formal-v1 lessons applied.
// Intended to refer to Addressable Recall Compaction; operation is
// not guaranteed.（参考にしていますが、動作を保証するものではありません。）
// occurrence IDs (no content dedup), source_key idempotency with
// collision detection, short citations, grep/chunk/range recall,
// secret rejection. Storage is an interface; SQLite comes later.
struct ArcEntry
{
    uint64_t id = 0;
    std::string source_key; // e.g. tool_call_id; empty = always new
    std::string title;
    std::string body;
    std::string sha256; // hex digest of body
};

struct PutResult
{
    bool ok = false;
    uint64_t id = 0;
    std::string error; // "secret_rejected" | "source_key_collision"
};

class ArcStore
{
public:
    virtual ~ArcStore();
    virtual PutResult put(std::string title, std::string body,
                          std::string source_key = "") = 0;
    virtual std::optional<ArcEntry> get(uint64_t id) const = 0;
    virtual std::vector<uint64_t> search(const std::string& query,
                                         size_t limit = 3) const = 0;
    virtual size_t size() const = 0;
};

class MemoryArcStore : public ArcStore
{
public:
    PutResult put(std::string title, std::string body,
                  std::string source_key = "") override;
    std::optional<ArcEntry> get(uint64_t id) const override;
    std::vector<uint64_t> search(const std::string& query,
                                 size_t limit = 3) const override;
    size_t size() const override;

private:
    // The router serves connections on std::threads; all store
    // operations are serialized here.
    mutable std::mutex mutex_;
    std::vector<ArcEntry> entries_;
    uint64_t next_id_ = 1;
};

bool looksSecret(const std::string& body);
std::string sha256Hex(const std::string& data);

// Short citation. Explanation of recall is written once in the summary
// header (see compactor), not repeated per citation.
std::string citation(const ArcEntry& e, size_t preview_chars = 80);

// Recall helpers. Full recall above the limit is refused by caller;
// these return exact slices so reconstruction is verifiable.
std::vector<std::pair<size_t, std::string>> grepLines(const ArcEntry& e,
                                                      const std::string& q);
std::optional<std::string> recallRange(const ArcEntry& e, size_t begin,
                                       size_t end); // byte range [begin,end)

} // namespace router
