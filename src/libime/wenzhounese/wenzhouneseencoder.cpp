/*
 * SPDX-FileCopyrightText: 2017~2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */
#include "wenzhouneseencoder.h"
#include "wenzhounesedata.h"
#include <algorithm>
#include <array>
#include <boost/algorithm/string.hpp>
#include <boost/bimap.hpp>
#include <queue>
#include <unordered_map>

namespace libime {
namespace wenzhounese {

static const std::string emptyString;

template <typename L, typename R>
boost::bimap<L, R>
makeBimap(std::initializer_list<typename boost::bimap<L, R>::value_type> list) {
    return boost::bimap<L, R>(list.begin(), list.end());
}

static const auto initialMap = makeBimap<WenzhouneseInitial, std::string>({
    {WenzhouneseInitial::B, "b"},   {WenzhouneseInitial::P, "p"},
    {WenzhouneseInitial::BB, "bb"}, {WenzhouneseInitial::M, "m"},
    {WenzhouneseInitial::F, "f"},   {WenzhouneseInitial::V, "v"},
    {WenzhouneseInitial::D, "d"},   {WenzhouneseInitial::T, "t"},
    {WenzhouneseInitial::DD, "dd"}, {WenzhouneseInitial::N, "n"},
    {WenzhouneseInitial::L, "l"},   {WenzhouneseInitial::Z, "z"},
    {WenzhouneseInitial::C, "c"},   {WenzhouneseInitial::ZZ, "zz"},
    {WenzhouneseInitial::S, "s"},   {WenzhouneseInitial::SS, "ss"},
    {WenzhouneseInitial::J, "j"},   {WenzhouneseInitial::Q, "q"},
    {WenzhouneseInitial::JJ, "jj"}, {WenzhouneseInitial::NY, "ny"},
    {WenzhouneseInitial::X, "x"},   {WenzhouneseInitial::XX, "xx"},
    {WenzhouneseInitial::G, "g"},   {WenzhouneseInitial::K, "k"},
    {WenzhouneseInitial::GG, "gg"}, {WenzhouneseInitial::NG, "ng"},
    {WenzhouneseInitial::H, "h"},   {WenzhouneseInitial::HH, "hh"},
    {WenzhouneseInitial::U, "u"},   {WenzhouneseInitial::I, "i"},
    {WenzhouneseInitial::Y, "y"},   {WenzhouneseInitial::Zero, ""},
});

static const auto finalMap = makeBimap<WenzhouneseFinal, std::string>({
    {WenzhouneseFinal::A, "a"},       {WenzhouneseFinal::AE, "ae"},
    {WenzhouneseFinal::AI, "ai"},     {WenzhouneseFinal::ANG, "ang"},
    {WenzhouneseFinal::AU, "au"},     {WenzhouneseFinal::E, "e"},
    {WenzhouneseFinal::EE, "ee"},     {WenzhouneseFinal::EI, "ei"},
    {WenzhouneseFinal::ENG, "eng"},   {WenzhouneseFinal::EU, "eu"},
    {WenzhouneseFinal::I, "i"},       {WenzhouneseFinal::IA, "ia"},
    {WenzhouneseFinal::IAE, "iae"},   {WenzhouneseFinal::IAI, "iai"},
    {WenzhouneseFinal::IANG, "iang"}, {WenzhouneseFinal::IAU, "iau"},
    {WenzhouneseFinal::IEU, "ieu"},   {WenzhouneseFinal::II, "ii"},
    {WenzhouneseFinal::IONG, "iong"}, {WenzhouneseFinal::O, "o"},
    {WenzhouneseFinal::OE, "oe"},     {WenzhouneseFinal::OEV, "oev"},
    {WenzhouneseFinal::ONG, "ong"},   {WenzhouneseFinal::U, "u"},
    {WenzhouneseFinal::UIO, "uio"},   {WenzhouneseFinal::V, "v"},
    {WenzhouneseFinal::VIO, "vio"},   {WenzhouneseFinal::VO, "vo"},
    {WenzhouneseFinal::Zero, ""},
});

namespace {

constexpr size_t maxWenzhouneseLength = 6;

// Maps 2004 Shen romanization aliases (ie/ov/uo/w*) to canonical 2013
// syllables. Only non-overlapping aliases are registered.
const std::unordered_map<std::string, WenzhouneseSyllable> &
getSpelling2004Map() {
    static const auto aliasMap = []() {
        std::unordered_map<std::string, WenzhouneseSyllable> result;
        const auto &canonical = getWenzhouneseMap();
        for (const auto &entry : canonical) {
            if (entry.fuzzy()) {
                continue;
            }
            std::string alias = entry.wenzhounese();
            bool changed = false;
            if (entry.initial() == WenzhouneseInitial::V && !alias.empty() &&
                alias[0] == 'v') {
                alias[0] = 'w';
                changed = true;
            }
            if (entry.final() == WenzhouneseFinal::IAE && alias.size() >= 3 &&
                alias.compare(alias.size() - 3, 3, "iae") == 0) {
                alias.replace(alias.size() - 3, 3, "ie");
                changed = true;
            } else if (entry.final() == WenzhouneseFinal::OEV &&
                       alias.size() >= 3 &&
                       alias.compare(alias.size() - 3, 3, "oev") == 0) {
                alias.replace(alias.size() - 3, 3, "ov");
                changed = true;
            } else if (entry.final() == WenzhouneseFinal::UIO &&
                       alias.size() >= 3 &&
                       alias.compare(alias.size() - 3, 3, "uio") == 0) {
                alias.replace(alias.size() - 3, 3, "uo");
                changed = true;
            }
            if (changed && canonical.find(alias) == canonical.end()) {
                result.emplace(
                    std::move(alias),
                    WenzhouneseSyllable{entry.initial(), entry.final()});
            }
        }
        return result;
    }();
    return aliasMap;
}

struct SyllableTrieNode {
    std::array<int, 26> next;
    bool isCanonicalFull = false;
    bool is2004Full = false;
    bool isCanonicalInitial = false;
    bool is2004Initial = false;

    SyllableTrieNode() { next.fill(-1); }
};

class SyllableTrie {
public:
    SyllableTrie() {
        nodes_.emplace_back();
        for (const auto &entry : getWenzhouneseMap()) {
            if (!entry.fuzzy()) {
                insert(entry.wenzhounese()).isCanonicalFull = true;
            }
        }
        for (const auto &[alias, _] : getSpelling2004Map()) {
            insert(alias).is2004Full = true;
        }
        for (const auto &pair : initialMap.left) {
            if (!pair.second.empty()) {
                insert(pair.second).isCanonicalInitial = true;
            }
        }
        insert("w").is2004Initial = true;
    }

    void matchAt(std::string_view input, size_t pos,
                 WenzhouneseFuzzyFlags flags, std::vector<size_t> &fullLens,
                 std::vector<size_t> &initLens) const {
        fullLens.clear();
        initLens.clear();
        const bool allow2004 = flags.test(WenzhouneseFuzzyFlag::Spelling2004);
        int cur = 0;
        const size_t limit = std::min(input.size(), pos + maxWenzhouneseLength);
        for (size_t i = pos; i < limit; ++i) {
            const char ch = input[i];
            if (ch < 'a' || ch > 'z') {
                break;
            }
            const int nxt = nodes_[cur].next[static_cast<size_t>(ch - 'a')];
            if (nxt < 0) {
                break;
            }
            cur = nxt;
            const size_t len = i - pos + 1;
            const auto &node = nodes_[cur];
            if (node.isCanonicalFull || (allow2004 && node.is2004Full)) {
                fullLens.push_back(len);
            }
            if (node.isCanonicalInitial || (allow2004 && node.is2004Initial)) {
                initLens.push_back(len);
            }
        }
    }

private:
    SyllableTrieNode &insert(std::string_view str) {
        int cur = 0;
        for (char ch : str) {
            if (ch < 'a' || ch > 'z') {
                return nodes_[0];
            }
            const size_t idx = static_cast<size_t>(ch - 'a');
            if (nodes_[cur].next[idx] < 0) {
                nodes_[cur].next[idx] = static_cast<int>(nodes_.size());
                nodes_.emplace_back();
            }
            cur = nodes_[cur].next[idx];
        }
        return nodes_[cur];
    }

    std::vector<SyllableTrieNode> nodes_;
};

const SyllableTrie &getSyllableTrie() {
    static const SyllableTrie trie;
    return trie;
}

WenzhouneseInitial voicedCounterpart(WenzhouneseInitial initial) {
    switch (initial) {
    case WenzhouneseInitial::B:
        return WenzhouneseInitial::BB;
    case WenzhouneseInitial::D:
        return WenzhouneseInitial::DD;
    case WenzhouneseInitial::G:
        return WenzhouneseInitial::GG;
    case WenzhouneseInitial::J:
        return WenzhouneseInitial::JJ;
    case WenzhouneseInitial::Z:
        return WenzhouneseInitial::ZZ;
    case WenzhouneseInitial::S:
        return WenzhouneseInitial::SS;
    case WenzhouneseInitial::X:
        return WenzhouneseInitial::XX;
    case WenzhouneseInitial::H:
        return WenzhouneseInitial::HH;
    default:
        return WenzhouneseInitial::Invalid;
    }
}

void addMatchedSyllable(MatchedWenzhouneseSyllables &syls,
                        WenzhouneseInitial initial, WenzhouneseFinal final,
                        bool fuzzy) {
    auto iter =
        std::find_if(syls.begin(), syls.end(),
                     [initial](const auto &p) { return p.first == initial; });
    if (iter == syls.end()) {
        syls.emplace_back(std::piecewise_construct,
                          std::forward_as_tuple(initial),
                          std::forward_as_tuple());
        iter = std::prev(syls.end());
    }
    auto &finals = iter->second;
    auto fIter =
        std::find_if(finals.begin(), finals.end(),
                     [final](const auto &p) { return p.first == final; });
    if (fIter == finals.end()) {
        finals.emplace_back(final, fuzzy);
    } else if (!fuzzy) {
        fIter->second = false;
    }
}

void addWithFuzzy(MatchedWenzhouneseSyllables &syls, WenzhouneseSyllable syl,
                  WenzhouneseFuzzyFlags flags, bool baseFuzzy = false) {
    addMatchedSyllable(syls, syl.initial(), syl.final(), baseFuzzy);
    if (flags.test(WenzhouneseFuzzyFlag::VoicedInitials)) {
        auto voiced = voicedCounterpart(syl.initial());
        if (voiced != WenzhouneseInitial::Invalid &&
            (syl.final() == WenzhouneseFinal::Invalid ||
             WenzhouneseEncoder::isValidInitialFinal(voiced, syl.final()))) {
            addMatchedSyllable(syls, voiced, syl.final(), true);
        }
    }
}

} // namespace

std::string WenzhouneseSyllable::toString() const {
    return WenzhouneseEncoder::initialToString(initial_) +
           WenzhouneseEncoder::finalToString(final_);
}

SegmentGraph WenzhouneseEncoder::parseUserWenzhounese(
    std::string userWenzhounese, bool inner, WenzhouneseFuzzyFlags flags) {
    SegmentGraph result(std::move(userWenzhounese));
    const auto &wenzhounese = result.data();
    const auto &trie = getSyllableTrie();
    std::priority_queue<size_t, std::vector<size_t>, std::greater<size_t>> q;
    std::vector<size_t> fullLens;
    std::vector<size_t> initLens;
    std::vector<size_t> nextFullLens;
    std::vector<size_t> nextInitLens;
    q.push(0);

    while (!q.empty()) {
        size_t top;
        do {
            top = q.top();
            q.pop();
        } while (!q.empty() && q.top() == top);
        if (top >= wenzhounese.size()) {
            continue;
        }
        if (wenzhounese[top] == '\'') {
            size_t next = top;
            while (next < wenzhounese.size() && wenzhounese[next] == '\'') {
                ++next;
            }
            result.addNext(top, next);
            if (next < wenzhounese.size()) {
                q.push(next);
            }
            continue;
        }

        trie.matchAt(wenzhounese, top, flags, fullLens, initLens);

        if (!inner) {
            size_t step = 1;
            if (!fullLens.empty()) {
                step = fullLens.back();
            } else if (!initLens.empty()) {
                step = initLens.back();
            }
            result.addNext(top, top + step);
            q.push(top + step);
            continue;
        }

        bool addedAny = false;
        auto pushEdge = [&](size_t len) {
            result.addNext(top, top + len);
            q.push(top + len);
            addedAny = true;
        };

        // Add all valid full-syllable segmentations from this position so the
        // language model resolves internal and cross-syllable ambiguities
        // (e.g. bang vs ba'ng, banga vs ba'nga, bboe vs bbo'e).
        for (size_t len : fullLens) {
            pushEdge(len);
        }

        // Handle initial-only abbreviations (e.g. "nyh", "bb", "b'a").
        if (fullLens.empty()) {
            if (!initLens.empty()) {
                const size_t longestInit = initLens.back();
                pushEdge(longestInit);
                // If a 2-letter initial (e.g. "ny") also has a 1-letter prefix
                // initial ("n") and the remaining suffix starts a valid
                // syllable, allow the 1-letter split as well.
                if (initLens.size() > 1 && longestInit == 2 &&
                    top + 1 < wenzhounese.size()) {
                    trie.matchAt(wenzhounese, top + 1, flags, nextFullLens,
                                 nextInitLens);
                    if (!nextFullLens.empty()) {
                        pushEdge(initLens.front());
                    }
                }
            }
        } else {
            // Also allow an initial-only edge when it ends at input end or
            // before an explicit apostrophe separator (e.g. "n'he" or trailing
            // "bb").
            for (size_t len : initLens) {
                if (std::find(fullLens.begin(), fullLens.end(), len) !=
                    fullLens.end()) {
                    continue;
                }
                const size_t nextPos = top + len;
                if (nextPos == wenzhounese.size() ||
                    wenzhounese[nextPos] == '\'') {
                    pushEdge(len);
                }
            }
        }

        if (!addedAny) {
            pushEdge(1);
        }
    }
    return result;
}

std::vector<char>
WenzhouneseEncoder::encodeOneUserWenzhounese(std::string wenzhounese) {
    if (wenzhounese.empty()) {
        return {};
    }
    auto graph = parseUserWenzhounese(std::move(wenzhounese), false);
    std::vector<char> result;
    const SegmentGraphNode *node = &graph.start(), *prev = nullptr;
    while (node->nextSize()) {
        prev = node;
        node = &node->nexts().front();
        auto seg = graph.segment(*prev, *node);
        if (seg.empty() || seg[0] == '\'') {
            continue;
        }
        auto syls = stringToSyllables(seg);
        if (syls.empty()) {
            return {};
        }
        result.push_back(static_cast<char>(syls[0].first));
        result.push_back(static_cast<char>(syls[0].second[0].first));
    }
    return result;
}

bool WenzhouneseEncoder::isValidUserWenzhounese(const char *data, size_t size) {
    if (size % 2 != 0) {
        return false;
    }

    for (size_t i = 0; i < size / 2; i++) {
        if (!WenzhouneseEncoder::isValidInitial(data[i * 2])) {
            return false;
        }
    }
    return true;
}

std::string WenzhouneseEncoder::decodeFullWenzhounese(const char *data,
                                                      size_t size) {
    if (size % 2 != 0) {
        throw std::invalid_argument("invalid wenzhounese key");
    }
    std::string result;
    for (size_t i = 0, e = size / 2; i < e; i++) {
        if (i) {
            result += '\'';
        }
        result += initialToString(static_cast<WenzhouneseInitial>(data[i * 2]));
        result += finalToString(static_cast<WenzhouneseFinal>(data[i * 2 + 1]));
    }
    return result;
}

const std::string &
WenzhouneseEncoder::initialToString(WenzhouneseInitial initial) {
    const static std::vector<std::string> s = []() {
        std::vector<std::string> s;
        s.resize(lastInitial - firstInitial + 1);
        for (char c = firstInitial; c <= lastInitial; c++) {
            auto iter =
                initialMap.left.find(static_cast<WenzhouneseInitial>(c));
            s[c - firstInitial] = iter->second;
        }
        return s;
    }();
    auto c = static_cast<char>(initial);
    if (c >= firstInitial && c <= lastInitial) {
        return s[c - firstInitial];
    }
    return emptyString;
}

WenzhouneseInitial WenzhouneseEncoder::stringToInitial(const std::string &str) {
    auto iter = initialMap.right.find(str);
    if (iter != initialMap.right.end()) {
        return iter->second;
    }
    return WenzhouneseInitial::Invalid;
}

const std::string &WenzhouneseEncoder::finalToString(WenzhouneseFinal final) {
    const static std::vector<std::string> s = []() {
        std::vector<std::string> s;
        s.resize(lastFinal - firstFinal + 1);
        for (char c = firstFinal; c <= lastFinal; c++) {
            auto iter = finalMap.left.find(static_cast<WenzhouneseFinal>(c));
            s[c - firstFinal] = iter->second;
        }
        return s;
    }();
    auto c = static_cast<char>(final);
    if (c >= firstFinal && c <= lastFinal) {
        return s[c - firstFinal];
    }
    return emptyString;
}

WenzhouneseFinal WenzhouneseEncoder::stringToFinal(const std::string &str) {
    auto iter = finalMap.right.find(str);
    if (iter != finalMap.right.end()) {
        return iter->second;
    }
    return WenzhouneseFinal::Invalid;
}

bool WenzhouneseEncoder::isValidInitialFinal(WenzhouneseInitial initial,
                                             WenzhouneseFinal final) {
    if (initial != WenzhouneseInitial::Invalid &&
        final != WenzhouneseFinal::Invalid) {
        int16_t encode =
            ((static_cast<int16_t>(initial) -
              WenzhouneseEncoder::firstInitial) *
             (WenzhouneseEncoder::lastFinal - WenzhouneseEncoder::firstFinal +
              1)) +
            (static_cast<int16_t>(final) - WenzhouneseEncoder::firstFinal);
        const auto &a = getEncodedInitialFinal();
        return encode < static_cast<int>(a.size()) && a[encode];
    }
    return false;
}

MatchedWenzhouneseSyllables
WenzhouneseEncoder::stringToSyllables(std::string_view wenzhounese,
                                      WenzhouneseFuzzyFlags flags) {
    MatchedWenzhouneseSyllables result;
    const auto &map = getWenzhouneseMap();

    // Use an unspecified final for m/ng so these initials match standalone
    // Zero final first and any non-Zero final with a fuzzy penalty.
    if (wenzhounese != "m" && wenzhounese != "ng") {
        auto iterPair = map.equal_range(wenzhounese);
        for (const auto &item :
             boost::make_iterator_range(iterPair.first, iterPair.second)) {
            addWithFuzzy(result, {item.initial(), item.final()}, flags,
                         item.fuzzy());
        }
        if (flags.test(WenzhouneseFuzzyFlag::Spelling2004)) {
            const auto &map2004 = getSpelling2004Map();
            auto iter2004 = map2004.find(std::string{wenzhounese});
            if (iter2004 != map2004.end()) {
                addWithFuzzy(result, iter2004->second, flags, false);
            }
        }
    }

    auto iter = initialMap.right.find(std::string{wenzhounese});
    if (initialMap.right.end() != iter) {
        addWithFuzzy(result, {iter->second, WenzhouneseFinal::Invalid}, flags,
                     false);
    } else if (flags.test(WenzhouneseFuzzyFlag::Spelling2004) &&
               wenzhounese == "w") {
        addWithFuzzy(result, {WenzhouneseInitial::V, WenzhouneseFinal::Invalid},
                     flags, false);
    }

    if (result.empty()) {
        result.emplace_back(
            std::piecewise_construct,
            std::forward_as_tuple(WenzhouneseInitial::Invalid),
            std::forward_as_tuple(
                1, std::make_pair(WenzhouneseFinal::Invalid, false)));
    }

    return result;
}

std::vector<char>
WenzhouneseEncoder::encodeFullWenzhounese(std::string_view wenzhounese) {
    std::vector<std::string> syllables;
    boost::split(syllables, wenzhounese, boost::is_any_of("'"));
    std::vector<char> result;
    result.resize(syllables.size() * 2);
    int idx = 0;
    for (const auto &syllable : syllables) {
        auto &map = getWenzhouneseMap();
        auto iter = map.find(syllable);
        if (iter == map.end()) {
            throw std::invalid_argument("invalid full wenzhounese: " +
                                        std::string{wenzhounese});
        }
        result[idx++] = static_cast<char>(iter->initial());
        result[idx++] = static_cast<char>(iter->final());
    }

    return result;
}

} // namespace wenzhounese
} // namespace libime
