/*
 * SPDX-FileCopyrightText: 2018~2018 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */
#ifndef _LIBIME_WENZHOUNESE_WENZHOUNESEMATCHSTATE_P_H_
#define _LIBIME_WENZHOUNESE_WENZHOUNESEMATCHSTATE_P_H_

#include <boost/container_hash/hash.hpp>
#include <fcitx-utils/macros.h>
#include <libime/core/lattice.h>
#include <libime/core/lrucache.h>
#include <libime/wenzhounese/wenzhounesedictionary.h>
#include <libime/wenzhounese/wenzhounesematchstate.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace libime {

namespace wenzhounese {

struct LayeredDictData;

using WenzhouneseTriePosition = std::pair<uint64_t, size_t>;
using WenzhouneseTriePositions = std::vector<WenzhouneseTriePosition>;

// Active prefix state while traversing a layered dictionary's Hanzi word trie.
struct LayeredTriePosition {
    uint64_t wordPos = 0;
    float accCost = 0.0f;
    std::string word;
    std::string encodedWenzhounese;
};

using LayeredTriePositions = std::vector<LayeredTriePosition>;

// A cache entry for a matched word, its encoded Full Wenzhounese, and the
// adjustment cost.
struct WenzhouneseMatchResult {
    WenzhouneseMatchResult(std::string_view s, float value,
                           std::string_view encodedWenzhounese)
        : word_(s, InvalidWordIndex), value_(value),
          encodedWenzhounese_(encodedWenzhounese) {}
    WordNode word_;
    float value_;
    std::string encodedWenzhounese_;
};

// Matching result for a specific explicit WenzhouneseTrie or LayeredDictData.
struct MatchedWenzhouneseTrieNodes {
    MatchedWenzhouneseTrieNodes(const WenzhouneseTrie *trie, size_t size)
        : trie_(trie), size_(size) {}
    MatchedWenzhouneseTrieNodes(const LayeredDictData *layered, size_t size)
        : layered_(layered), size_(size) {}
    FCITX_INLINE_DEFINE_DEFAULT_DTOR_COPY_AND_MOVE(MatchedWenzhouneseTrieNodes)

    const void *cacheKey() const {
        return layered_ ? static_cast<const void *>(layered_)
                        : static_cast<const void *>(trie_);
    }

    const WenzhouneseTrie *trie_ = nullptr;
    const LayeredDictData *layered_ = nullptr;
    WenzhouneseTriePositions triePositions_;
    LayeredTriePositions layeredPositions_;
    std::vector<WenzhouneseMatchResult> layeredMatches_;

    // Size of syllables.
    size_t size_ = 0;
};

// Class to store current SegmentGraphPath leading to this match and the match
// result.
struct MatchedWenzhounesePath {
    MatchedWenzhounesePath(const WenzhouneseTrie *trie, size_t size,
                           SegmentGraphPath path)
        : result_(std::make_shared<MatchedWenzhouneseTrieNodes>(trie, size)),
          path_(std::move(path)) {}

    MatchedWenzhounesePath(const LayeredDictData *layered, size_t size,
                           SegmentGraphPath path)
        : result_(std::make_shared<MatchedWenzhouneseTrieNodes>(layered, size)),
          path_(std::move(path)) {}

    MatchedWenzhounesePath(std::shared_ptr<MatchedWenzhouneseTrieNodes> result,
                           SegmentGraphPath path)
        : result_(std::move(result)), path_(std::move(path)) {}

    FCITX_INLINE_DEFINE_DEFAULT_DTOR_COPY_AND_MOVE(MatchedWenzhounesePath)

    auto &triePositions() { return result_->triePositions_; }
    const auto &triePositions() const { return result_->triePositions_; }
    auto &layeredPositions() { return result_->layeredPositions_; }
    const auto &layeredPositions() const { return result_->layeredPositions_; }
    auto &layeredMatches() { return result_->layeredMatches_; }
    const auto &layeredMatches() const { return result_->layeredMatches_; }
    const WenzhouneseTrie *trie() const { return result_->trie_; }
    const LayeredDictData *layered() const { return result_->layered_; }
    const void *cacheKey() const { return result_->cacheKey(); }

    // Size of syllables. Not necessarily equal to size of path_, because there
    // may be separators.
    auto size() const { return result_->size_; }

    std::shared_ptr<MatchedWenzhouneseTrieNodes> result_;
    SegmentGraphPath path_;
};

// This needs to stay in sync with WenzhouneseSegmentGraphPathHasher.
class WenzhouneseStringHasher {
public:
    size_t operator()(const std::string &s) const {
        boost::hash<char> hasher;

        size_t seed = 0;
        for (char c : s) {
            boost::hash_combine(seed, hasher(c));
        }
        return seed;
    }
};

// A list of all search paths.
typedef std::vector<MatchedWenzhounesePath> MatchedWenzhounesePaths;

// Map from SegmentGraphNode to Search Paths.
typedef std::unordered_map<const SegmentGraphNode *, MatchedWenzhounesePaths>
    NodeToMatchedWenzhounesePathsMap;

// A cache for all tries/layered dicts from a wenzhounese path string to its
// matched nodes.
typedef std::unordered_map<
    const void *,
    LRUCache<std::string, std::shared_ptr<MatchedWenzhouneseTrieNodes>,
             WenzhouneseStringHasher>>
    WenzhouneseTrieNodeCache;

// A cache for WenzhouneseMatchResult.
typedef std::unordered_map<
    const void *, LRUCache<std::string, std::vector<WenzhouneseMatchResult>,
                           WenzhouneseStringHasher>>
    WenzhouneseMatchResultCache;

class WenzhouneseMatchStatePrivate {
public:
    WenzhouneseMatchStatePrivate(WenzhouneseContext *context)
        : context_(context) {}

    WenzhouneseContext *context_;
    NodeToMatchedWenzhounesePathsMap matchedPaths_;
    WenzhouneseTrieNodeCache nodeCacheMap_;
    WenzhouneseMatchResultCache matchCacheMap_;
};

} // namespace wenzhounese
} // namespace libime

#endif // _LIBIME_WENZHOUNESE_WENZHOUNESEMATCHSTATE_P_H_
