/*
 * SPDX-FileCopyrightText: 2018~2018 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */

#include "wenzhounesedictionary.h"
#include "libime/core/datrie.h"
#include "libime/core/lattice.h"
#include "libime/core/lrucache.h"
#include "utils_p.h"
#include "wenzhounesedecoder_p.h"
#include "wenzhouneseencoder.h"
#include "wenzhounesematchstate_p.h"
#include "zstdfilter.h"
#include <algorithm>
#include <boost/algorithm/string.hpp>
#include <boost/container_hash/hash.hpp>
#include <boost/iostreams/filtering_streambuf.hpp>
#include <boost/ptr_container/ptr_vector.hpp>
#include <boost/unordered_map.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <istream>
#include <limits>
#include <queue>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace libime {
namespace wenzhounese {

static const float fuzzyCost = std::log10(0.5f);
static const float invalidWenzhouneseCost = -100.0f;
static const char wenzhouneseHanziSep = '\x01';

static constexpr uint32_t wenzhouneseBinaryFormatMagic = 0x000fc733;
static constexpr uint32_t wenzhouneseBinaryFormatVersion2 = 0x2;
static constexpr uint32_t wenzhouneseBinaryFormatVersion = 0x3;

static constexpr size_t numInitials = static_cast<size_t>(
    WenzhouneseEncoder::lastInitial - WenzhouneseEncoder::firstInitial + 1);
static constexpr size_t numFinals = static_cast<size_t>(
    WenzhouneseEncoder::lastFinal - WenzhouneseEncoder::firstFinal + 1);
static constexpr size_t maxLayeredPositions = 512;

struct CharEntry {
    std::string hanzi;
    float cost = 0.0f;
};

struct LayeredDictData {
    std::vector<std::vector<CharEntry>> syllableChars;
    WenzhouneseTrie wordTrie;

    LayeredDictData() : syllableChars(numInitials * numFinals) {}

    static size_t slotIndex(char initial, char final) {
        return static_cast<size_t>(initial - WenzhouneseEncoder::firstInitial) *
                   numFinals +
               static_cast<size_t>(final - WenzhouneseEncoder::firstFinal);
    }

    static bool isValidSlot(char initial, char final) {
        return WenzhouneseEncoder::isValidInitial(initial) &&
               WenzhouneseEncoder::isValidFinal(final);
    }

    void addChar(char initial, char final, std::string hanzi, float cost) {
        if (!isValidSlot(initial, final) || hanzi.empty()) {
            return;
        }
        auto &bucket = syllableChars[slotIndex(initial, final)];
        for (auto &existing : bucket) {
            if (existing.hanzi == hanzi) {
                if (cost > existing.cost) {
                    existing.cost = cost;
                }
                return;
            }
        }
        bucket.push_back(CharEntry{std::move(hanzi), cost});
    }

    bool empty() const {
        if (!wordTrie.empty()) {
            return false;
        }
        for (const auto &bucket : syllableChars) {
            if (!bucket.empty()) {
                return false;
            }
        }
        return true;
    }
};

struct CandidateChar {
    const std::string *hanzi = nullptr;
    char initial = 0;
    char final = 0;
    float cost = 0.0f;
};

static std::vector<CandidateChar>
expandSyllablesToChars(const LayeredDictData &layered,
                       const MatchedWenzhouneseSyllables &syls) {
    std::vector<CandidateChar> result;
    std::unordered_map<std::string_view, size_t> seen;

    auto appendBucket = [&](char initial, char final, float extraCost) {
        if (!LayeredDictData::isValidSlot(initial, final)) {
            return;
        }
        const auto &bucket =
            layered.syllableChars[LayeredDictData::slotIndex(initial, final)];
        for (const auto &entry : bucket) {
            const float totalCost = entry.cost + extraCost;
            auto [iter, inserted] = seen.emplace(entry.hanzi, result.size());
            if (inserted) {
                result.push_back(
                    CandidateChar{&entry.hanzi, initial, final, totalCost});
            } else if (totalCost > result[iter->second].cost) {
                result[iter->second] =
                    CandidateChar{&entry.hanzi, initial, final, totalCost};
            }
        }
    };

    for (const auto &syl : syls) {
        const auto initialEnum = syl.first;
        const char initial = static_cast<char>(initialEnum);
        if (!WenzhouneseEncoder::isValidInitial(initial)) {
            continue;
        }
        const auto &finals = syl.second;
        if (finals.empty()) {
            continue;
        }
        if (finals.size() > 1 || finals[0].first != WenzhouneseFinal::Invalid) {
            for (const auto &[finalEnum, isFuzzy] : finals) {
                if (finalEnum == WenzhouneseFinal::Invalid) {
                    continue;
                }
                const float extra = isFuzzy ? fuzzyCost : 0.0f;
                appendBucket(initial, static_cast<char>(finalEnum), extra);
            }
        } else {
            const bool initFuzzy = finals[0].second;
            const int fuzzyFactor = WenzhouneseEncoder::isValidInitialFinal(
                                        initialEnum, WenzhouneseFinal::Zero)
                                        ? 10
                                        : 1;
            for (char test = WenzhouneseEncoder::firstFinal;
                 test <= WenzhouneseEncoder::lastFinal; test++) {
                const auto curFinal = static_cast<WenzhouneseFinal>(test);
                if (WenzhouneseEncoder::isValidInitialFinal(initialEnum,
                                                            curFinal)) {
                    const int penalty =
                        (curFinal == WenzhouneseFinal::Zero ? 0 : fuzzyFactor) +
                        (initFuzzy ? 1 : 0);
                    appendBucket(initial, test,
                                 static_cast<float>(penalty) * fuzzyCost);
                }
            }
        }
    }
    return result;
}

struct WenzhouneseSegmentGraphPathHasher {
    WenzhouneseSegmentGraphPathHasher(const SegmentGraph &graph)
        : graph_(graph) {}

    // Generate a "|" separated raw wenzhounese string from given path, skipping
    // all separators.
    std::string pathToSyllables(const SegmentGraphPath &path) const {
        std::string result;
        result.reserve(path.size() + path.back()->index() -
                       path.front()->index() + 1);
        const auto &data = graph_.data();
        auto iter = path.begin();
        while (iter + 1 < path.end()) {
            auto begin = (*iter)->index();
            auto end = (*std::next(iter))->index();
            iter++;
            if (data[begin] == '\'') {
                continue;
            }
            while (begin < end) {
                result.push_back(data[begin]);
                begin++;
            }
            result.push_back('|');
        }
        return result;
    }

    // Generate hash for path without allocating a string.
    size_t operator()(const SegmentGraphPath &path) const {
        if (path.size() <= 1) {
            return 0;
        }
        boost::hash<char> hasher;

        size_t seed = 0;
        const auto &data = graph_.data();
        auto iter = path.begin();
        while (iter + 1 < path.end()) {
            auto begin = (*iter)->index();
            auto end = (*std::next(iter))->index();
            iter++;
            if (data[begin] == '\'') {
                continue;
            }
            while (begin < end) {
                boost::hash_combine(seed, hasher(data[begin]));
                begin++;
            }
            boost::hash_combine(seed, hasher('|'));
        }
        return seed;
    }

    bool operator()(const SegmentGraphPath &path, const std::string &s) const {
        if (path.size() <= 1) {
            return false;
        }
        auto is = s.begin();
        const auto &data = graph_.data();
        auto iter = path.begin();
        while (iter + 1 < path.end() && is != s.end()) {
            auto begin = (*iter)->index();
            auto end = (*std::next(iter))->index();
            iter++;
            if (data[begin] == '\'') {
                continue;
            }
            while (begin < end && is != s.end()) {
                if (*is != data[begin]) {
                    return false;
                }
                is++;
                begin++;
            }
            if (begin != end) {
                return false;
            }

            if (is == s.end() || *is != '|') {
                return false;
            }
            is++;
        }
        return iter + 1 == path.end() && is == s.end();
    }

private:
    const SegmentGraph &graph_;
};

template <typename Cache>
auto findInCacheImpl(Cache &cache, const SegmentGraphPath &path,
                     const WenzhouneseSegmentGraphPathHasher &hasher, int)
    -> decltype(cache.find(path, hasher, hasher)) {
    return cache.find(path, hasher, hasher);
}

template <typename Cache>
auto findInCacheImpl(Cache &cache, const SegmentGraphPath &path,
                     const WenzhouneseSegmentGraphPathHasher &hasher, long) {
    return cache.find(hasher.pathToSyllables(path));
}

template <typename Cache>
auto findInCache(Cache &cache, const SegmentGraphPath &path,
                 const WenzhouneseSegmentGraphPathHasher &hasher) {
    return findInCacheImpl(cache, path, hasher, 0);
}

struct SegmentGraphNodeGreater {
    bool operator()(const SegmentGraphNode *lhs,
                    const SegmentGraphNode *rhs) const {
        return lhs->index() > rhs->index();
    }
};

// Check if the prev node is a separator. Separators are always in their own
// segment.
const SegmentGraphNode *prevIsSeparator(const SegmentGraph &graph,
                                        const SegmentGraphNode &node) {
    if (node.prevSize() == 1) {
        auto &prev = node.prevs().front();
        auto wenzhounese = graph.segment(prev, node);
        if (boost::starts_with(wenzhounese, "\'")) {
            return &prev;
        }
    }
    return nullptr;
}

class WenzhouneseMatchContext {
public:
    explicit WenzhouneseMatchContext(
        const SegmentGraph &graph, const GraphMatchCallback &callback,
        const std::unordered_set<const SegmentGraphNode *> &ignore,
        WenzhouneseMatchState *matchState)
        : graph_(graph), hasher_(graph), callback_(callback), ignore_(ignore),
          matchedPathsMap_(&matchState->d_func()->matchedPaths_),
          nodeCacheMap_(&matchState->d_func()->nodeCacheMap_),
          matchCacheMap_(&matchState->d_func()->matchCacheMap_) {}

    explicit WenzhouneseMatchContext(
        const SegmentGraph &graph, const GraphMatchCallback &callback,
        const std::unordered_set<const SegmentGraphNode *> &ignore,
        NodeToMatchedWenzhounesePathsMap &matchedPaths)
        : graph_(graph), hasher_(graph), callback_(callback), ignore_(ignore),
          matchedPathsMap_(&matchedPaths) {}

    ~WenzhouneseMatchContext() = default;
    WenzhouneseMatchContext(const WenzhouneseMatchContext &) = default;
    WenzhouneseMatchContext &
    operator=(const WenzhouneseMatchContext &) = delete;

    const SegmentGraph &graph_;
    WenzhouneseSegmentGraphPathHasher hasher_;

    const GraphMatchCallback &callback_;
    const std::unordered_set<const SegmentGraphNode *> &ignore_;
    NodeToMatchedWenzhounesePathsMap *matchedPathsMap_;
    WenzhouneseTrieNodeCache *nodeCacheMap_ = nullptr;
    WenzhouneseMatchResultCache *matchCacheMap_ = nullptr;
};

class WenzhouneseDictionaryPrivate : fcitx::QPtrHolder<WenzhouneseDictionary> {
public:
    WenzhouneseDictionaryPrivate(WenzhouneseDictionary *q)
        : fcitx::QPtrHolder<WenzhouneseDictionary>(q) {}

    void ensureLayeredSize(size_t idx) {
        if (layeredDicts_.size() <= idx) {
            layeredDicts_.resize(idx + 1);
        }
    }

    const LayeredDictData *layeredDict(size_t idx) const {
        if (idx < layeredDicts_.size()) {
            return layeredDicts_[idx].get();
        }
        return nullptr;
    }

    void addEmptyMatch(const WenzhouneseMatchContext &context,
                       const SegmentGraphNode &currentNode,
                       MatchedWenzhounesePaths &currentMatches) const;

    void findMatchesBetween(const WenzhouneseMatchContext &context,
                            const SegmentGraphNode &prevNode,
                            const SegmentGraphNode &currentNode,
                            MatchedWenzhounesePaths &currentMatches) const;

    bool matchWords(const WenzhouneseMatchContext &context,
                    const MatchedWenzhounesePaths &newPaths) const;
    bool matchWordsForOnePath(const WenzhouneseMatchContext &context,
                              const MatchedWenzhounesePath &path) const;

    void matchNode(const WenzhouneseMatchContext &context,
                   const SegmentGraphNode &currentNode) const;

    std::vector<std::unique_ptr<LayeredDictData>> layeredDicts_;
    WenzhouneseFuzzyFlags flags_ = WenzhouneseFuzzyFlag::None;
};

void WenzhouneseDictionaryPrivate::addEmptyMatch(
    const WenzhouneseMatchContext &context, const SegmentGraphNode &currentNode,
    MatchedWenzhounesePaths &currentMatches) const {
    FCITX_Q();
    const SegmentGraph &graph = context.graph_;
    if (&currentNode != &graph.end() &&
        !boost::starts_with(
            graph.segment(currentNode.index(), currentNode.index() + 1),
            "\'")) {
        SegmentGraphPath vec;
        if (auto prev = prevIsSeparator(graph, currentNode)) {
            vec.push_back(prev);
        }

        vec.push_back(&currentNode);
        for (size_t i = 0; i < q->dictSize(); i++) {
            auto &trie = *q->trie(i);
            if (!trie.empty()) {
                currentMatches.emplace_back(&trie, 0, vec);
                currentMatches.back().triePositions().emplace_back(0, 0);
            }
            if (const auto *layered = layeredDict(i)) {
                currentMatches.emplace_back(layered, 0, vec);
                currentMatches.back().layeredPositions().emplace_back();
            }
        }
    }
}

WenzhouneseTriePositions
traverseAlongPathOneStepBySyllables(const MatchedWenzhounesePath &path,
                                    const MatchedWenzhouneseSyllables &syls) {
    WenzhouneseTriePositions positions;
    for (const auto &pr : path.triePositions()) {
        uint64_t _pos;
        size_t fuzzies;
        std::tie(_pos, fuzzies) = pr;
        for (const auto &syl : syls) {
            auto pos = _pos;
            auto initial = static_cast<char>(syl.first);
            auto result = path.trie()->traverse(&initial, 1, pos);
            if (WenzhouneseTrie::isNoPath(result)) {
                continue;
            }
            const auto &finals = syl.second;

            auto updateNext = [fuzzies, &path,
                               &positions](char final, int fuzzy, auto pos) {
                auto result = path.trie()->traverse(&final, 1, pos);

                if (!WenzhouneseTrie::isNoPath(result)) {
                    size_t newFuzzies = fuzzies + static_cast<size_t>(fuzzy);
                    positions.emplace_back(pos, newFuzzies);
                }
            };
            if (finals.size() > 1 ||
                finals[0].first != WenzhouneseFinal::Invalid) {
                for (const auto &final : finals) {
                    updateNext(static_cast<char>(final.first),
                               final.second ? 1 : 0, pos);
                }
            } else {
                const int initFuzzy = finals[0].second ? 1 : 0;
                // Prefer standalone syllables over initial-only matches.
                const int fuzzyFactor = WenzhouneseEncoder::isValidInitialFinal(
                                            syl.first, WenzhouneseFinal::Zero)
                                            ? 10
                                            : 1;
                for (char test = WenzhouneseEncoder::firstFinal;
                     test <= WenzhouneseEncoder::lastFinal; test++) {
                    auto curFinal = static_cast<WenzhouneseFinal>(test);
                    if (WenzhouneseEncoder::isValidInitialFinal(syl.first,
                                                                curFinal)) {
                        updateNext(test,
                                   (curFinal == WenzhouneseFinal::Zero
                                        ? 0
                                        : fuzzyFactor) +
                                       initFuzzy,
                                   pos);
                    }
                }
            }
        }
    }
    return positions;
}

static void traverseLayeredOneStep(const MatchedWenzhounesePath &path,
                                   const MatchedWenzhouneseSyllables &syls,
                                   MatchedWenzhouneseTrieNodes &out) {
    const LayeredDictData *layered = path.layered();
    if (!layered) {
        return;
    }
    const auto chars = expandSyllablesToChars(*layered, syls);
    if (chars.empty()) {
        return;
    }

    if (path.size() == 0) {
        // Length-1 step: emit every matching single character and seed the
        // Hanzi word trie for 2+ syllable phrases.
        out.layeredMatches_.reserve(chars.size());
        std::unordered_map<uint64_t, size_t> posIndex;
        for (const auto &ch : chars) {
            char encoded[2] = {ch.initial, ch.final};
            out.layeredMatches_.emplace_back(*ch.hanzi, ch.cost,
                                             std::string_view(encoded, 2));

            if (!layered->wordTrie.empty()) {
                uint64_t nextPos = 0;
                auto res = layered->wordTrie.traverse(
                    ch.hanzi->data(), ch.hanzi->size(), nextPos);
                if (!WenzhouneseTrie::isNoPath(res)) {
                    auto [it, inserted] =
                        posIndex.emplace(nextPos, out.layeredPositions_.size());
                    if (inserted) {
                        LayeredTriePosition state;
                        state.wordPos = nextPos;
                        state.accCost = ch.cost;
                        state.word = *ch.hanzi;
                        state.encodedWenzhounese.assign(encoded, 2);
                        out.layeredPositions_.push_back(std::move(state));
                    } else if (ch.cost >
                               out.layeredPositions_[it->second].accCost) {
                        auto &existing = out.layeredPositions_[it->second];
                        existing.accCost = ch.cost;
                        existing.encodedWenzhounese.assign(encoded, 2);
                    }
                }
            }
        }
        return;
    }

    if (layered->wordTrie.empty() || path.layeredPositions().empty()) {
        return;
    }

    std::unordered_map<uint64_t, size_t> posIndex;
    std::vector<std::pair<bool, float>> hasPhraseValue;
    for (const auto &prev : path.layeredPositions()) {
        for (const auto &ch : chars) {
            uint64_t nextPos = prev.wordPos;
            auto res = layered->wordTrie.traverse(ch.hanzi->data(),
                                                  ch.hanzi->size(), nextPos);
            if (WenzhouneseTrie::isNoPath(res)) {
                continue;
            }
            const float newCost = prev.accCost + ch.cost;
            const bool isWord = !WenzhouneseTrie::isNoValue(res);
            auto [it, inserted] =
                posIndex.emplace(nextPos, out.layeredPositions_.size());
            if (inserted) {
                LayeredTriePosition state;
                state.wordPos = nextPos;
                state.accCost = newCost;
                state.word.reserve(prev.word.size() + ch.hanzi->size());
                state.word = prev.word;
                state.word += *ch.hanzi;
                state.encodedWenzhounese.reserve(
                    prev.encodedWenzhounese.size() + 2);
                state.encodedWenzhounese = prev.encodedWenzhounese;
                state.encodedWenzhounese.push_back(ch.initial);
                state.encodedWenzhounese.push_back(ch.final);
                out.layeredPositions_.push_back(std::move(state));
                hasPhraseValue.emplace_back(isWord, isWord ? res : 0.0f);
            } else if (newCost > out.layeredPositions_[it->second].accCost) {
                auto &existing = out.layeredPositions_[it->second];
                existing.accCost = newCost;
                existing.encodedWenzhounese.reserve(
                    prev.encodedWenzhounese.size() + 2);
                existing.encodedWenzhounese = prev.encodedWenzhounese;
                existing.encodedWenzhounese.push_back(ch.initial);
                existing.encodedWenzhounese.push_back(ch.final);
            }
        }
    }

    for (size_t i = 0; i < out.layeredPositions_.size(); ++i) {
        if (hasPhraseValue[i].first) {
            const auto &st = out.layeredPositions_[i];
            out.layeredMatches_.emplace_back(
                st.word, hasPhraseValue[i].second + st.accCost,
                st.encodedWenzhounese);
        }
    }

    if (out.layeredPositions_.size() > maxLayeredPositions) {
        std::nth_element(
            out.layeredPositions_.begin(),
            out.layeredPositions_.begin() + maxLayeredPositions,
            out.layeredPositions_.end(),
            [](const LayeredTriePosition &lhs, const LayeredTriePosition &rhs) {
                return lhs.accCost > rhs.accCost;
            });
        out.layeredPositions_.resize(maxLayeredPositions);
    }
}

template <typename T>
void matchWordsOnTrie(const MatchedWenzhounesePath &path, const T &callback) {
    const char sep = wenzhouneseHanziSep;
    for (auto &pr : path.triePositions()) {
        uint64_t pos;
        size_t fuzzies;
        std::tie(pos, fuzzies) = pr;
        float extraCost = static_cast<float>(fuzzies) * fuzzyCost;
        auto result = path.trie()->traverse(&sep, 1, pos);
        if (WenzhouneseTrie::isNoPath(result)) {
            continue;
        }

        path.trie()->foreach(
            [&path, &callback, extraCost](WenzhouneseTrie::value_type value,
                                          size_t len, uint64_t pos) {
                std::string s;
                s.reserve(len + path.size() * 2 + 1);
                path.trie()->suffix(s, len + path.size() * 2 + 1, pos);
                std::string_view view(s);
                auto encodedWenzhounese = view.substr(0, path.size() * 2);
                auto hanzi = view.substr(path.size() * 2 + 1);
                callback(encodedWenzhounese, hanzi, value + extraCost);
                return true;
            },
            pos);
    }
}

bool WenzhouneseDictionaryPrivate::matchWordsForOnePath(
    const WenzhouneseMatchContext &context,
    const MatchedWenzhounesePath &path) const {
    bool matched = false;
    assert(path.path_.size() >= 2);
    const SegmentGraphNode &prevNode = *path.path_[path.path_.size() - 2];

    if (path.layered()) {
        for (auto &item : path.result_->layeredMatches_) {
            context.callback_(path.path_, item.word_, item.value_,
                              std::make_unique<WenzhouneseLatticeNodePrivate>(
                                  item.encodedWenzhounese_));
            if (path.size() == 1 &&
                path.path_[path.path_.size() - 2] == &prevNode) {
                matched = true;
            }
        }
        return matched;
    }

    if (context.matchCacheMap_) {
        auto &matchCache = (*context.matchCacheMap_)[path.cacheKey()];
        auto result = findInCache(matchCache, path.path_, context.hasher_);
        if (!result) {
            result =
                matchCache.insert(context.hasher_.pathToSyllables(path.path_));
            result->clear();

            auto &items = *result;
            matchWordsOnTrie(path, [&items](std::string_view encodedWenzhounese,
                                            std::string_view hanzi,
                                            float cost) {
                items.emplace_back(hanzi, cost, encodedWenzhounese);
            });
        }
        for (auto &item : *result) {
            context.callback_(path.path_, item.word_, item.value_,
                              std::make_unique<WenzhouneseLatticeNodePrivate>(
                                  item.encodedWenzhounese_));
            if (path.size() == 1 &&
                path.path_[path.path_.size() - 2] == &prevNode) {
                matched = true;
            }
        }
    } else {
        matchWordsOnTrie(path, [&matched, &path, &context,
                                &prevNode](std::string_view encodedWenzhounese,
                                           std::string_view hanzi, float cost) {
            WordNode word(hanzi, InvalidWordIndex);
            context.callback_(path.path_, word, cost,
                              std::make_unique<WenzhouneseLatticeNodePrivate>(
                                  encodedWenzhounese));
            if (path.size() == 1 &&
                path.path_[path.path_.size() - 2] == &prevNode) {
                matched = true;
            }
        });
    }

    return matched;
}

bool WenzhouneseDictionaryPrivate::matchWords(
    const WenzhouneseMatchContext &context,
    const MatchedWenzhounesePaths &newPaths) const {
    bool matched = false;
    for (const auto &path : newPaths) {
        matched |= matchWordsForOnePath(context, path);
    }

    return matched;
}

void WenzhouneseDictionaryPrivate::findMatchesBetween(
    const WenzhouneseMatchContext &context, const SegmentGraphNode &prevNode,
    const SegmentGraphNode &currentNode,
    MatchedWenzhounesePaths &currentMatches) const {
    const SegmentGraph &graph = context.graph_;
    auto &matchedPathsMap = *context.matchedPathsMap_;
    auto wenzhounese = graph.segment(prevNode, currentNode);
    // If predecessor is a separator, copy every existing match result over and
    // do not traverse on the trie.
    if (boost::starts_with(wenzhounese, "\'")) {
        const auto &prevMatches = matchedPathsMap[&prevNode];
        for (auto &match : prevMatches) {
            auto path = match.path_;
            path.push_back(&currentNode);
            currentMatches.emplace_back(match.result_, std::move(path));
        }
        if (&currentNode == &graph.end()) {
            WordNode word("", 0);
            context.callback_({&prevNode, &currentNode}, word, 0, nullptr);
        }
        return;
    }

    const auto syls =
        WenzhouneseEncoder::stringToSyllables(wenzhounese, flags_);
    const MatchedWenzhounesePaths &prevMatchedPaths =
        matchedPathsMap[&prevNode];
    MatchedWenzhounesePaths newPaths;
    for (auto &path : prevMatchedPaths) {
        auto segmentPath = path.path_;
        segmentPath.push_back(&currentNode);

        auto hasMatchOrContinuation = [](const MatchedWenzhouneseTrieNodes &r) {
            return !r.triePositions_.empty() || !r.layeredPositions_.empty() ||
                   !r.layeredMatches_.empty();
        };

        if (context.nodeCacheMap_) {
            auto &nodeCache = (*context.nodeCacheMap_)[path.cacheKey()];
            auto p = findInCache(nodeCache, segmentPath, context.hasher_);
            std::shared_ptr<MatchedWenzhouneseTrieNodes> result;
            if (!p) {
                if (path.layered()) {
                    result = std::make_shared<MatchedWenzhouneseTrieNodes>(
                        path.layered(), path.size() + 1);
                    traverseLayeredOneStep(path, syls, *result);
                } else {
                    result = std::make_shared<MatchedWenzhouneseTrieNodes>(
                        path.trie(), path.size() + 1);
                    result->triePositions_ =
                        traverseAlongPathOneStepBySyllables(path, syls);
                }
                nodeCache.insert(context.hasher_.pathToSyllables(segmentPath),
                                 result);
            } else {
                result = *p;
                assert(result->size_ == path.size() + 1);
            }

            if (hasMatchOrContinuation(*result)) {
                newPaths.emplace_back(result, segmentPath);
            }
        } else {
            if (path.layered()) {
                newPaths.emplace_back(path.layered(), path.size() + 1,
                                      segmentPath);
                traverseLayeredOneStep(path, syls, *newPaths.back().result_);
            } else {
                newPaths.emplace_back(path.trie(), path.size() + 1,
                                      segmentPath);
                newPaths.back().result_->triePositions_ =
                    traverseAlongPathOneStepBySyllables(path, syls);
            }
            if (!hasMatchOrContinuation(*newPaths.back().result_)) {
                newPaths.pop_back();
            }
        }
    }

    if (!context.ignore_.count(&currentNode)) {
        if (!matchWords(context, newPaths)) {
            SegmentGraphPath vec;
            vec.reserve(3);
            if (auto prevPrev = prevIsSeparator(context.graph_, prevNode)) {
                vec.push_back(prevPrev);
            }
            vec.push_back(&prevNode);
            vec.push_back(&currentNode);
            WordNode word(wenzhounese, InvalidWordIndex);
            context.callback_(vec, word, invalidWenzhouneseCost, nullptr);
        }
    }

    for (auto &path : newPaths) {
        if (!path.triePositions().empty() || !path.layeredPositions().empty()) {
            currentMatches.push_back(std::move(path));
        }
    }
}

void WenzhouneseDictionaryPrivate::matchNode(
    const WenzhouneseMatchContext &context,
    const SegmentGraphNode &currentNode) const {
    auto &matchedPathsMap = *context.matchedPathsMap_;
    if (matchedPathsMap.count(&currentNode)) {
        return;
    }
    auto &currentMatches = matchedPathsMap[&currentNode];
    addEmptyMatch(context, currentNode, currentMatches);

    for (auto &prevNode : currentNode.prevs()) {
        findMatchesBetween(context, prevNode, currentNode, currentMatches);
    }
}

void WenzhouneseDictionary::matchPrefixImpl(
    const SegmentGraph &graph, const GraphMatchCallback &callback,
    const std::unordered_set<const SegmentGraphNode *> &ignore,
    void *helper) const {
    FCITX_D();

    NodeToMatchedWenzhounesePathsMap localMatchedPaths;
    WenzhouneseMatchContext context =
        helper ? WenzhouneseMatchContext{graph, callback, ignore,
                                         static_cast<WenzhouneseMatchState *>(
                                             helper)}
               : WenzhouneseMatchContext{graph, callback, ignore,
                                         localMatchedPaths};

    using SegmentGraphNodeQueue =
        std::priority_queue<const SegmentGraphNode *,
                            std::vector<const SegmentGraphNode *>,
                            SegmentGraphNodeGreater>;
    SegmentGraphNodeQueue q;

    auto &start = graph.start();
    q.push(&start);

    while (!q.empty()) {
        auto currentNode = q.top();
        q.pop();

        for (auto &node : currentNode->nexts()) {
            q.push(&node);
        }

        d->matchNode(context, *currentNode);
    }
}

static void matchWordsOnLayered(const LayeredDictData &layered,
                                const char *data, size_t size,
                                const WenzhouneseMatchCallback &callback) {
    const size_t nSyls = size / 2;
    if (nSyls == 0) {
        return;
    }

    auto collectForPair = [&](char initial, char final) {
        std::vector<CandidateChar> chars;
        if (final != 0) {
            if (LayeredDictData::isValidSlot(initial, final)) {
                for (const auto &entry :
                     layered.syllableChars[LayeredDictData::slotIndex(initial,
                                                                      final)]) {
                    chars.push_back(CandidateChar{&entry.hanzi, initial, final,
                                                  entry.cost});
                }
            }
        } else {
            for (char test = WenzhouneseEncoder::firstFinal;
                 test <= WenzhouneseEncoder::lastFinal; test++) {
                if (WenzhouneseEncoder::isValidInitialFinal(
                        static_cast<WenzhouneseInitial>(initial),
                        static_cast<WenzhouneseFinal>(test))) {
                    for (const auto &entry :
                         layered.syllableChars[LayeredDictData::slotIndex(
                             initial, test)]) {
                        chars.push_back(CandidateChar{&entry.hanzi, initial,
                                                      test, entry.cost});
                    }
                }
            }
        }
        return chars;
    };

    if (nSyls == 1) {
        auto chars = collectForPair(data[0], data[1]);
        for (const auto &ch : chars) {
            char encoded[2] = {ch.initial, ch.final};
            if (!callback(std::string_view(encoded, 2), *ch.hanzi, ch.cost)) {
                return;
            }
        }
        return;
    }

    if (layered.wordTrie.empty()) {
        return;
    }

    std::vector<LayeredTriePosition> states(1);
    for (size_t s = 0; s < nSyls && !states.empty(); ++s) {
        auto chars = collectForPair(data[s * 2], data[s * 2 + 1]);
        std::vector<LayeredTriePosition> nextStates;
        for (const auto &prev : states) {
            for (const auto &ch : chars) {
                uint64_t nextPos = prev.wordPos;
                auto res = layered.wordTrie.traverse(ch.hanzi->data(),
                                                     ch.hanzi->size(), nextPos);
                if (WenzhouneseTrie::isNoPath(res)) {
                    continue;
                }
                if (s + 1 == nSyls) {
                    if (!WenzhouneseTrie::isNoValue(res)) {
                        std::string word = prev.word + *ch.hanzi;
                        std::string encoded = prev.encodedWenzhounese;
                        encoded.push_back(ch.initial);
                        encoded.push_back(ch.final);
                        if (!callback(encoded, word,
                                      res + prev.accCost + ch.cost)) {
                            return;
                        }
                    }
                } else {
                    LayeredTriePosition st;
                    st.wordPos = nextPos;
                    st.accCost = prev.accCost + ch.cost;
                    st.word = prev.word + *ch.hanzi;
                    st.encodedWenzhounese = prev.encodedWenzhounese;
                    st.encodedWenzhounese.push_back(ch.initial);
                    st.encodedWenzhounese.push_back(ch.final);
                    nextStates.push_back(std::move(st));
                }
            }
        }
        states = std::move(nextStates);
    }
}

void WenzhouneseDictionary::matchWords(
    const char *data, size_t size, WenzhouneseMatchCallback callback) const {
    FCITX_D();
    if (!WenzhouneseEncoder::isValidUserWenzhounese(data, size)) {
        return;
    }

    std::list<
        std::pair<const WenzhouneseTrie *, WenzhouneseTrie::position_type>>
        nodes;
    for (size_t i = 0; i < dictSize(); i++) {
        auto &trie = *this->trie(i);
        if (!trie.empty()) {
            nodes.emplace_back(&trie, 0);
        }
    }
    for (size_t i = 0; i <= size && nodes.size(); i++) {
        char current;
        if (i < size) {
            current = data[i];
        } else {
            current = wenzhouneseHanziSep;
        }
        decltype(nodes) extraNodes;
        auto iter = nodes.begin();
        while (iter != nodes.end()) {
            if (current != 0) {
                WenzhouneseTrie::value_type result;
                result = iter->first->traverse(&current, 1, iter->second);

                if (WenzhouneseTrie::isNoPath(result)) {
                    nodes.erase(iter++);
                } else {
                    iter++;
                }
            } else {
                bool changed = false;
                for (char test = WenzhouneseEncoder::firstFinal;
                     test <= WenzhouneseEncoder::lastFinal; test++) {
                    decltype(extraNodes)::value_type p = *iter;
                    auto result = p.first->traverse(&test, 1, p.second);
                    if (!WenzhouneseTrie::isNoPath(result)) {
                        extraNodes.push_back(p);
                        changed = true;
                    }
                }
                if (changed) {
                    *iter = extraNodes.back();
                    extraNodes.pop_back();
                    iter++;
                } else {
                    nodes.erase(iter++);
                }
            }
        }
        nodes.splice(nodes.end(), std::move(extraNodes));
    }

    for (auto &node : nodes) {
        node.first->foreach(
            [&node, &callback, size](WenzhouneseTrie::value_type value,
                                     size_t len, uint64_t pos) {
                std::string s;
                node.first->suffix(s, len + size + 1, pos);

                auto view = std::string_view(s);
                return callback(s.substr(0, size), view.substr(size + 1),
                                value);
            },
            node.second);
    }

    for (size_t i = 0; i < dictSize(); i++) {
        if (const auto *layered = d->layeredDict(i)) {
            matchWordsOnLayered(*layered, data, size, callback);
        }
    }
}

WenzhouneseDictionary::WenzhouneseDictionary()
    : d_ptr(std::make_unique<WenzhouneseDictionaryPrivate>(this)) {
    addEmptyDict();
    addEmptyDict();
    d_ptr->ensureLayeredSize(1);
}

WenzhouneseDictionary::~WenzhouneseDictionary() {}

void WenzhouneseDictionary::setFlags(WenzhouneseFuzzyFlags flags) {
    FCITX_D();
    if (d->flags_ != flags) {
        d->flags_ = flags;
        const size_t idx = SystemDict;
        emit<WenzhouneseDictionary::dictionaryChanged>(idx);
    }
}

WenzhouneseFuzzyFlags WenzhouneseDictionary::flags() const {
    FCITX_D();
    return d->flags_;
}

void WenzhouneseDictionary::load(size_t idx, const char *filename,
                                 WenzhouneseDictFormat format) {
    std::ifstream in(filename, std::ios::in | std::ios::binary);
    if (!in) {
        throw std::ios_base::failure("io fail");
    }
    load(idx, in, format);
}

void WenzhouneseDictionary::load(size_t idx, std::istream &in,
                                 WenzhouneseDictFormat format) {
    switch (format) {
    case WenzhouneseDictFormat::Text:
        loadText(idx, in);
        break;
    case WenzhouneseDictFormat::Binary:
        loadBinary(idx, in);
        break;
    default:
        throw std::invalid_argument("invalid format type");
    }
    emit<WenzhouneseDictionary::dictionaryChanged>(idx);
}

static void parseCharsStream(std::istream &in, LayeredDictData &layered) {
    std::string buf;
    auto isSpaceCheck = boost::is_any_of(" \n\t\r\v\f");
    while (std::getline(in, buf)) {
        boost::trim_if(buf, isSpaceCheck);
        if (buf.empty() || buf[0] == '#') {
            continue;
        }
        std::vector<std::string> tokens;
        boost::split(tokens, buf, isSpaceCheck, boost::token_compress_on);
        if (tokens.size() == 2 || tokens.size() == 3) {
            const std::string &hanzi = tokens[0];
            const std::string &syllable = tokens[1];
            const float cost =
                (tokens.size() == 3) ? std::stof(tokens[2]) : 0.0f;
            auto encoded = WenzhouneseEncoder::encodeFullWenzhounese(syllable);
            if (encoded.size() != 2) {
                throw std::invalid_argument("invalid single syllable: " +
                                            syllable);
            }
            layered.addChar(encoded[0], encoded[1], hanzi, cost);
        }
    }
}

static void parsePhrasesStream(std::istream &in, LayeredDictData &layered) {
    std::string buf;
    auto isSpaceCheck = boost::is_any_of(" \n\t\r\v\f");
    while (std::getline(in, buf)) {
        boost::trim_if(buf, isSpaceCheck);
        if (buf.empty() || buf[0] == '#') {
            continue;
        }
        std::vector<std::string> tokens;
        boost::split(tokens, buf, isSpaceCheck, boost::token_compress_on);
        if (tokens.size() == 1 || tokens.size() == 2) {
            const std::string &word = tokens[0];
            const float cost =
                (tokens.size() == 2) ? std::stof(tokens[1]) : 0.0f;
            layered.wordTrie.set(word.data(), word.size(), cost);
        }
    }
}

static void parseExplicitStream(std::istream &in, DATrie<float> &trie) {
    std::string buf;
    auto isSpaceCheck = boost::is_any_of(" \n\t\r\v\f");
    while (std::getline(in, buf)) {
        boost::trim_if(buf, isSpaceCheck);
        if (buf.empty() || buf[0] == '#') {
            continue;
        }
        std::vector<std::string> tokens;
        boost::split(tokens, buf, isSpaceCheck, boost::token_compress_on);
        if (tokens.size() == 2 || tokens.size() == 3) {
            const std::string &hanzi = tokens[0];
            std::string_view wenzhounese = tokens[1];
            const float prob =
                (tokens.size() == 3) ? std::stof(tokens[2]) : 0.0f;
            auto result =
                WenzhouneseEncoder::encodeFullWenzhounese(wenzhounese);
            result.push_back(wenzhouneseHanziSep);
            result.insert(result.end(), hanzi.begin(), hanzi.end());
            trie.set(result.data(), result.size(), prob);
        }
    }
}

void WenzhouneseDictionary::loadLayered(size_t idx, std::istream &charsIn,
                                        std::istream &phrasesIn,
                                        std::istream *explicitIn) {
    FCITX_D();
    auto layered = std::make_unique<LayeredDictData>();
    DATrie<float> explicitTrie;
    parseCharsStream(charsIn, *layered);
    parsePhrasesStream(phrasesIn, *layered);
    if (explicitIn) {
        parseExplicitStream(*explicitIn, explicitTrie);
    }

    d->ensureLayeredSize(idx);
    *mutableTrie(idx) = std::move(explicitTrie);
    d->layeredDicts_[idx] = layered->empty() ? nullptr : std::move(layered);
    emit<WenzhouneseDictionary::dictionaryChanged>(idx);
}

void WenzhouneseDictionary::loadLayered(size_t idx, const char *charsFilename,
                                        const char *phrasesFilename,
                                        const char *explicitFilename) {
    std::ifstream charsIn(charsFilename, std::ios::in | std::ios::binary);
    if (!charsIn) {
        throw std::ios_base::failure("io fail");
    }
    std::ifstream phrasesIn(phrasesFilename, std::ios::in | std::ios::binary);
    if (!phrasesIn) {
        throw std::ios_base::failure("io fail");
    }
    std::ifstream explicitIn;
    if (explicitFilename && explicitFilename[0] != '\0') {
        explicitIn.open(explicitFilename, std::ios::in | std::ios::binary);
        if (!explicitIn) {
            throw std::ios_base::failure("io fail");
        }
        loadLayered(idx, charsIn, phrasesIn, &explicitIn);
    } else {
        loadLayered(idx, charsIn, phrasesIn, nullptr);
    }
}

void WenzhouneseDictionary::loadText(size_t idx, std::istream &in) {
    FCITX_D();
    DATrie<float> trie;
    auto layered = std::make_unique<LayeredDictData>();

    enum class Section { Explicit, Chars, Phrases };
    Section section = Section::Explicit;
    bool sawLayeredSection = false;

    std::string buf;
    auto isSpaceCheck = boost::is_any_of(" \n\t\r\v\f");
    while (std::getline(in, buf)) {
        boost::trim_if(buf, isSpaceCheck);
        if (buf.empty()) {
            continue;
        }
        if (buf == "[chars]") {
            section = Section::Chars;
            sawLayeredSection = true;
            continue;
        }
        if (buf == "[phrases]") {
            section = Section::Phrases;
            sawLayeredSection = true;
            continue;
        }
        if (buf == "[explicit]") {
            section = Section::Explicit;
            sawLayeredSection = true;
            continue;
        }
        if (sawLayeredSection && buf[0] == '#') {
            continue;
        }

        std::vector<std::string> tokens;
        boost::split(tokens, buf, isSpaceCheck, boost::token_compress_on);
        if (section == Section::Chars) {
            if (tokens.size() == 2 || tokens.size() == 3) {
                auto encoded =
                    WenzhouneseEncoder::encodeFullWenzhounese(tokens[1]);
                if (encoded.size() != 2) {
                    throw std::invalid_argument("invalid single syllable: " +
                                                tokens[1]);
                }
                const float cost =
                    (tokens.size() == 3) ? std::stof(tokens[2]) : 0.0f;
                layered->addChar(encoded[0], encoded[1], tokens[0], cost);
            }
        } else if (section == Section::Phrases) {
            if (tokens.size() == 1 || tokens.size() == 2) {
                const float cost =
                    (tokens.size() == 2) ? std::stof(tokens[1]) : 0.0f;
                layered->wordTrie.set(tokens[0].data(), tokens[0].size(), cost);
            }
        } else {
            if (tokens.size() == 3) {
                const std::string &hanzi = tokens[0];
                std::string_view wenzhounese = tokens[1];
                float prob = std::stof(tokens[2]);
                auto result =
                    WenzhouneseEncoder::encodeFullWenzhounese(wenzhounese);
                result.push_back(wenzhouneseHanziSep);
                result.insert(result.end(), hanzi.begin(), hanzi.end());
                trie.set(result.data(), result.size(), prob);
            }
        }
    }

    d->ensureLayeredSize(idx);
    *mutableTrie(idx) = std::move(trie);
    d->layeredDicts_[idx] =
        (sawLayeredSection && !layered->empty()) ? std::move(layered) : nullptr;
}

static void saveLayeredPayload(const LayeredDictData &layered,
                               std::ostream &out) {
    uint32_t charCount = 0;
    for (const auto &bucket : layered.syllableChars) {
        charCount += static_cast<uint32_t>(bucket.size());
    }
    throw_if_io_fail(marshall(out, charCount));
    for (char initial = WenzhouneseEncoder::firstInitial;
         initial <= WenzhouneseEncoder::lastInitial; ++initial) {
        for (char final = WenzhouneseEncoder::firstFinal;
             final <= WenzhouneseEncoder::lastFinal; ++final) {
            const auto &bucket =
                layered
                    .syllableChars[LayeredDictData::slotIndex(initial, final)];
            for (const auto &entry : bucket) {
                if (entry.hanzi.size() > std::numeric_limits<uint16_t>::max()) {
                    throw std::invalid_argument("character entry too long");
                }
                const uint32_t header =
                    (static_cast<uint32_t>(static_cast<uint8_t>(initial))
                     << 24) |
                    (static_cast<uint32_t>(static_cast<uint8_t>(final)) << 16) |
                    static_cast<uint32_t>(entry.hanzi.size());
                throw_if_io_fail(marshall(out, header));
                throw_if_io_fail(marshall(out, entry.cost));
                throw_if_io_fail(out.write(
                    entry.hanzi.data(),
                    static_cast<std::streamsize>(entry.hanzi.size())));
            }
        }
    }
    const_cast<WenzhouneseTrie &>(layered.wordTrie).save(out);
}

static std::unique_ptr<LayeredDictData> loadLayeredPayload(std::istream &in) {
    auto layered = std::make_unique<LayeredDictData>();
    uint32_t charCount = 0;
    throw_if_io_fail(unmarshall(in, charCount));
    std::string hanzi;
    for (uint32_t i = 0; i < charCount; ++i) {
        uint32_t header = 0;
        float cost = 0.0f;
        throw_if_io_fail(unmarshall(in, header));
        throw_if_io_fail(unmarshall(in, cost));
        const uint8_t initByte = static_cast<uint8_t>((header >> 24) & 0xffu);
        const uint8_t finalByte = static_cast<uint8_t>((header >> 16) & 0xffu);
        const uint16_t len = static_cast<uint16_t>(header & 0xffffu);
        hanzi.resize(len);
        if (len > 0) {
            throw_if_io_fail(
                in.read(hanzi.data(), static_cast<std::streamsize>(len)));
        }
        layered->addChar(static_cast<char>(initByte),
                         static_cast<char>(finalByte), hanzi, cost);
    }
    layered->wordTrie.load(in);
    return layered;
}

void WenzhouneseDictionary::loadBinary(size_t idx, std::istream &in) {
    FCITX_D();
    DATrie<float> trie;
    std::unique_ptr<LayeredDictData> layered;
    uint32_t magic;
    uint32_t version;
    throw_if_io_fail(unmarshall(in, magic));
    if (magic != wenzhouneseBinaryFormatMagic) {
        throw std::invalid_argument("Invalid wenzhounese magic.");
    }
    throw_if_io_fail(unmarshall(in, version));
    switch (version) {
    case 0x1:
        trie.load(in);
        break;
    case wenzhouneseBinaryFormatVersion2: {
        boost::iostreams::filtering_istreambuf compressBuf;
        compressBuf.push(ZSTDDecompressor());
        compressBuf.push(in);
        std::istream compressIn(&compressBuf);

        trie.load(compressIn);
        compressIn.peek();
        if (compressIn.bad()) {
            throw std::invalid_argument("Failed to load dict data");
        }
        break;
    }
    case wenzhouneseBinaryFormatVersion: {
        boost::iostreams::filtering_istreambuf compressBuf;
        compressBuf.push(ZSTDDecompressor());
        compressBuf.push(in);
        std::istream compressIn(&compressBuf);

        trie.load(compressIn);
        uint32_t hasLayered = 0;
        throw_if_io_fail(unmarshall(compressIn, hasLayered));
        if (hasLayered) {
            layered = loadLayeredPayload(compressIn);
        }
        compressIn.peek();
        if (compressIn.bad()) {
            throw std::invalid_argument("Failed to load dict data");
        }
        break;
    }
    default:
        throw std::invalid_argument("Invalid wenzhounese version.");
    }
    d->ensureLayeredSize(idx);
    *mutableTrie(idx) = std::move(trie);
    d->layeredDicts_[idx] = std::move(layered);
}

void WenzhouneseDictionary::save(size_t idx, const char *filename,
                                 WenzhouneseDictFormat format) {
    std::ofstream fout(filename, std::ios::out | std::ios::binary);
    if (!fout) {
        throw std::ios_base::failure("io fail");
    }
    save(idx, fout, format);
}

void WenzhouneseDictionary::save(size_t idx, std::ostream &out,
                                 WenzhouneseDictFormat format) {
    FCITX_D();
    switch (format) {
    case WenzhouneseDictFormat::Text:
        saveText(idx, out);
        break;
    case WenzhouneseDictFormat::Binary: {
        throw_if_io_fail(marshall(out, wenzhouneseBinaryFormatMagic));
        throw_if_io_fail(marshall(out, wenzhouneseBinaryFormatVersion));
        boost::iostreams::filtering_streambuf<boost::iostreams::output>
            compressBuf;
        compressBuf.push(ZSTDCompressor());
        compressBuf.push(out);
        std::ostream compressOut(&compressBuf);
        mutableTrie(idx)->save(compressOut);
        const auto *layered = d->layeredDict(idx);
        const uint32_t hasLayered = (layered && !layered->empty()) ? 1u : 0u;
        throw_if_io_fail(marshall(compressOut, hasLayered));
        if (hasLayered) {
            saveLayeredPayload(*layered, compressOut);
        }
        break;
    }
    default:
        throw std::invalid_argument("invalid format type");
    }
}

void WenzhouneseDictionary::saveText(size_t idx, std::ostream &out) {
    FCITX_D();
    std::string buf;
    std::ios state(nullptr);
    state.copyfmt(out);

    const auto *layered = d->layeredDict(idx);
    const bool hasLayered = layered && !layered->empty();
    if (hasLayered) {
        out << "[chars]\n";
        for (char initial = WenzhouneseEncoder::firstInitial;
             initial <= WenzhouneseEncoder::lastInitial; ++initial) {
            for (char final = WenzhouneseEncoder::firstFinal;
                 final <= WenzhouneseEncoder::lastFinal; ++final) {
                const auto &bucket =
                    layered->syllableChars[LayeredDictData::slotIndex(initial,
                                                                      final)];
                if (bucket.empty()) {
                    continue;
                }
                char encoded[2] = {initial, final};
                const auto syllable =
                    WenzhouneseEncoder::decodeFullWenzhounese(encoded, 2);
                for (const auto &entry : bucket) {
                    out << entry.hanzi << " " << syllable << " "
                        << std::setprecision(16) << entry.cost << "\n";
                }
            }
        }
        out << "[phrases]\n";
        layered->wordTrie.foreach(
            [&layered, &buf, &out](float value, size_t len,
                                   WenzhouneseTrie::position_type pos) {
                layered->wordTrie.suffix(buf, len, pos);
                out << buf << " " << std::setprecision(16) << value << "\n";
                return true;
            });
        out << "[explicit]\n";
    }

    auto &trie = *this->trie(idx);
    trie.foreach([&trie, &buf, &out](float value, size_t _len,
                                     WenzhouneseTrie::position_type pos) {
        trie.suffix(buf, _len, pos);
        // Initial/final codes can contain the separator byte. Search backward
        // from the text word to find the boundary after the encoded syllables.
        auto sep = buf.rfind(wenzhouneseHanziSep);
        if (sep == std::string::npos) {
            return true;
        }
        std::string_view ref(buf);
        auto fullWenzhounese =
            WenzhouneseEncoder::decodeFullWenzhounese(ref.data(), sep);
        out << ref.substr(sep + 1) << " " << fullWenzhounese << " "
            << std::setprecision(16) << value << std::endl;
        return true;
    });
    out.copyfmt(state);
}

void WenzhouneseDictionary::addWord(size_t idx,
                                    std::string_view fullWenzhounese,
                                    std::string_view hanzi, float cost) {
    auto result = WenzhouneseEncoder::encodeFullWenzhounese(fullWenzhounese);
    result.push_back(wenzhouneseHanziSep);
    result.insert(result.end(), hanzi.begin(), hanzi.end());
    TrieDictionary::addWord(idx, std::string_view(result.data(), result.size()),
                            cost);
}
} // namespace wenzhounese
} // namespace libime
