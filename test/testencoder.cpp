/*
 * SPDX-FileCopyrightText: 2017~2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "libime/wenzhounese/wenzhounesedata.h"
#include "libime/wenzhounese/wenzhouneseencoder.h"
#include <algorithm>
#include <fcitx-utils/log.h>
#include <set>
#include <string>
#include <vector>

using namespace libime;
using namespace libime::wenzhounese;

std::set<std::string> collectPaths(const SegmentGraph &segs) {
    FCITX_ASSERT(segs.checkGraph());
    std::set<std::string> paths;
    auto callback = [&paths](const SegmentGraphBase &segs,
                             const std::vector<size_t> &path) {
        size_t s = 0;
        std::string line;
        for (auto e : path) {
            if (!line.empty()) {
                line += ' ';
            }
            line += segs.segment(s, e);
            s = e;
        }
        paths.insert(line);
        std::cout << line << std::endl;
        return true;
    };
    segs.dfs(callback);
    return paths;
}

int main() {
    std::unordered_set<std::string> seen;
    for (auto &p : getWenzhouneseMap()) {
        auto wenzhounese = p.wenzhounese();
        auto initial = p.initial();
        auto final = p.final();

        if (p.fuzzy()) {
            continue;
        }

        auto fullWenzhounese = WenzhouneseEncoder::initialToString(initial) +
                               WenzhouneseEncoder::finalToString(final);
        // make sure valid item is unique
        auto result = seen.insert(wenzhounese);
        FCITX_ASSERT(result.second);

        int16_t encode =
            ((static_cast<int16_t>(initial) -
              WenzhouneseEncoder::firstInitial) *
             (WenzhouneseEncoder::lastFinal - WenzhouneseEncoder::firstFinal +
              1)) +
            (static_cast<int16_t>(final) - WenzhouneseEncoder::firstFinal);
        FCITX_ASSERT(WenzhouneseEncoder::isValidInitialFinal(initial, final))
            << " " << encode;
        FCITX_ASSERT(fullWenzhounese == wenzhounese)
            << " " << fullWenzhounese << " " << wenzhounese;
    }

    collectPaths(WenzhouneseEncoder::parseUserWenzhounese("siaehho"));
    collectPaths(WenzhouneseEncoder::parseUserWenzhounese("ngng"));
    collectPaths(WenzhouneseEncoder::parseUserWenzhounese("nga"));
    collectPaths(WenzhouneseEncoder::parseUserWenzhounese("ngnga"));
    collectPaths(WenzhouneseEncoder::parseUserWenzhounese("nyihe"));
    collectPaths(WenzhouneseEncoder::parseUserWenzhounese("nyi'he"));
    collectPaths(WenzhouneseEncoder::parseUserWenzhounese("ivjeu"));
    collectPaths(WenzhouneseEncoder::parseUserWenzhounese("uangjeu"));

    // Verify full DAG segmentation handles internal and 2-char ng splits.
    auto bangPaths =
        collectPaths(WenzhouneseEncoder::parseUserWenzhounese("bang"));
    FCITX_ASSERT(bangPaths.count("bang") == 1);
    FCITX_ASSERT(bangPaths.count("ba ng") == 1);

    auto bangaPaths =
        collectPaths(WenzhouneseEncoder::parseUserWenzhounese("banga"));
    FCITX_ASSERT(bangaPaths.count("bang a") == 1);
    FCITX_ASSERT(bangaPaths.count("ba nga") == 1);

    auto bboePaths =
        collectPaths(WenzhouneseEncoder::parseUserWenzhounese("bboe"));
    FCITX_ASSERT(bboePaths.count("bboe") == 1);
    FCITX_ASSERT(bboePaths.count("bbo e") == 1);

    // Verify 2004 Shen romanization aliases.
    auto s2004 = WenzhouneseEncoder::stringToSyllables(
        "bbie", WenzhouneseFuzzyFlag::Spelling2004);
    FCITX_ASSERT(s2004.size() == 1);
    FCITX_ASSERT(s2004[0].first == WenzhouneseInitial::BB);
    FCITX_ASSERT(s2004[0].second[0].first == WenzhouneseFinal::IAE);
    FCITX_ASSERT(!s2004[0].second[0].second);

    auto w2004 = WenzhouneseEncoder::stringToSyllables(
        "wov", WenzhouneseFuzzyFlag::Spelling2004);
    FCITX_ASSERT(w2004.size() == 1);
    FCITX_ASSERT(w2004[0].first == WenzhouneseInitial::V);
    FCITX_ASSERT(w2004[0].second[0].first == WenzhouneseFinal::OEV);

    auto paths2004 = collectPaths(WenzhouneseEncoder::parseUserWenzhounese(
        "wangwu", true, WenzhouneseFuzzyFlag::Spelling2004));
    FCITX_ASSERT(paths2004.count("wang wu") == 1);

    // Verify voiced-initial fuzzy matching.
    auto voiced = WenzhouneseEncoder::stringToSyllables(
        "ba", WenzhouneseFuzzyFlag::VoicedInitials);
    FCITX_ASSERT(voiced.size() == 2);
    FCITX_ASSERT(voiced[0].first == WenzhouneseInitial::B);
    FCITX_ASSERT(!voiced[0].second[0].second);
    FCITX_ASSERT(voiced[1].first == WenzhouneseInitial::BB);
    FCITX_ASSERT(voiced[1].second[0].second);

    return 0;
}
