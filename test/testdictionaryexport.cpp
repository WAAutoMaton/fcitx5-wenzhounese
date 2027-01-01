/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "libime/wenzhounese/wenzhounesedictionary.h"
#include "libime/wenzhounese/wenzhouneseencoder.h"
#include <fcitx-utils/log.h>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>

using libime::wenzhounese::WenzhouneseDictFormat;
using libime::wenzhounese::WenzhouneseDictionary;
using libime::wenzhounese::WenzhouneseEncoder;
using libime::wenzhounese::WenzhouneseFuzzyFlag;

using Entries = std::map<std::pair<std::string, std::string>, float>;

std::string saveText(WenzhouneseDictionary &dictionary, size_t index) {
    std::ostringstream output;
    dictionary.save(index, output, WenzhouneseDictFormat::Text);
    return output.str();
}

void checkEntries(const std::string &text, const Entries &expected) {
    std::istringstream input(text);
    Entries actual;
    std::string word;
    std::string spelling;
    float cost;
    while (input >> word >> spelling >> cost) {
        FCITX_ASSERT(
            actual.emplace(std::make_pair(word, spelling), cost).second);
    }
    FCITX_ASSERT(input.eof());
    FCITX_ASSERT(actual == expected);
}

void testLegacyFlatFormat() {
    // B initials and A finals both encode to the dictionary separator byte.
    const Entries expected = {
        {{"\u516b", "ba"}, 0.0f},
        {{"\u5df4", "ba"}, -0.5f},
        {{"\u767d", "bai"}, -1.25f},
        {{"\u62ff", "na"}, -2.5f},
        {{"\u554a", "a"}, -3.75f},
        {{"\u4f60", "niae"}, -4.0f},
        {{"\u4f60\u516b", "niae'ba"}, -5.5f},
        {{"\u62ff\u4f60", "na'niae"}, -6.25f},
        {{"\u516b\u62ff\u516b", "ba'na'ba"}, -7.0f},
        {{"ascii", "niae'ba'niae"}, -8.5f},
    };
    std::ostringstream source;
    for (const auto &[key, cost] : expected) {
        source << key.first << ' ' << key.second << ' ' << cost << '\n';
    }

    for (const auto index :
         {WenzhouneseDictionary::SystemDict, WenzhouneseDictionary::UserDict}) {
        WenzhouneseDictionary dictionary;
        std::istringstream input(source.str());
        dictionary.load(index, input, WenzhouneseDictFormat::Text);
        const auto text = saveText(dictionary, index);
        checkEntries(text, expected);

        std::stringstream binary(std::ios::in | std::ios::out |
                                 std::ios::binary);
        dictionary.save(index, binary, WenzhouneseDictFormat::Binary);
        WenzhouneseDictionary restored;
        restored.load(index, binary, WenzhouneseDictFormat::Binary);
        FCITX_ASSERT(saveText(restored, index) == text);

        std::istringstream exported(text);
        WenzhouneseDictionary reimported;
        reimported.load(index, exported, WenzhouneseDictFormat::Text);
        FCITX_ASSERT(saveText(reimported, index) == text);

        WenzhouneseDictionary added;
        for (const auto &[key, cost] : expected) {
            added.addWord(index, key.second, key.first, cost);
        }
        checkEntries(saveText(added, index), expected);
    }
}

void testLayeredFormatRoundTrip() {
    std::istringstream charsIn("\u6eab uang 0\n"
                               "\u6eab iv -0.5\n"
                               "\u5dde jeu 0\n"
                               "\u8a71 hho 0\n"
                               "\u4f55 gga 0\n"
                               "\u4e5c nyi 0\n");
    std::istringstream phrasesIn("\u6eab\u5dde 0.25\n"
                                 "\u6eab\u5dde\u8a71 0.5\n");
    std::istringstream explicitIn("\u4f55\u4e5c a'nyi 0.75\n");

    WenzhouneseDictionary dict;
    dict.loadLayered(WenzhouneseDictionary::SystemDict, charsIn, phrasesIn,
                     &explicitIn);
    const auto exportedText = saveText(dict, WenzhouneseDictionary::SystemDict);
    FCITX_ASSERT(exportedText.find("[chars]") != std::string::npos);
    FCITX_ASSERT(exportedText.find("[phrases]") != std::string::npos);
    FCITX_ASSERT(exportedText.find("[explicit]") != std::string::npos);

    // Binary round-trip.
    std::stringstream binary(std::ios::in | std::ios::out | std::ios::binary);
    dict.save(WenzhouneseDictionary::SystemDict, binary,
              WenzhouneseDictFormat::Binary);
    WenzhouneseDictionary restored;
    restored.load(WenzhouneseDictionary::SystemDict, binary,
                  WenzhouneseDictFormat::Binary);
    FCITX_ASSERT(saveText(restored, WenzhouneseDictionary::SystemDict) ==
                 exportedText);

    // Sectioned text round-trip.
    std::istringstream textIn(exportedText);
    WenzhouneseDictionary fromText;
    fromText.load(WenzhouneseDictionary::SystemDict, textIn,
                  WenzhouneseDictFormat::Text);
    FCITX_ASSERT(saveText(fromText, WenzhouneseDictionary::SystemDict) ==
                 exportedText);

    // Verify matchWords on layered phrase, polyphonic alternative, and explicit
    // override.
    std::set<std::string> matched;
    auto enc = WenzhouneseEncoder::encodeFullWenzhounese("uang'jeu'hho");
    restored.matchWords(
        enc.data(), enc.size(),
        [&matched](std::string_view, std::string_view hanzi, float cost) {
            matched.emplace(hanzi);
            FCITX_ASSERT(cost > 0.4f);
            return true;
        });
    FCITX_ASSERT(matched.count("\u6eab\u5dde\u8a71") == 1);

    matched.clear();
    auto explicitEnc = WenzhouneseEncoder::encodeFullWenzhounese("a'nyi");
    restored.matchWords(
        explicitEnc.data(), explicitEnc.size(),
        [&matched](std::string_view, std::string_view hanzi, float) {
            matched.emplace(hanzi);
            return true;
        });
    FCITX_ASSERT(matched.count("\u4f55\u4e5c") == 1);

    // Verify voiced fuzzy flag on layered prefix match ("uangjeuho" -> 溫州話).
    restored.setFlags(WenzhouneseFuzzyFlag::VoicedInitials);
    auto graph = WenzhouneseEncoder::parseUserWenzhounese(
        "uangjeuho", true, WenzhouneseFuzzyFlag::VoicedInitials);
    matched.clear();
    restored.matchPrefix(graph,
                         [&matched](const libime::SegmentGraphPath &,
                                    libime::WordNode &node, float,
                                    std::unique_ptr<libime::LatticeNodeData>) {
                             matched.emplace(node.word());
                             return true;
                         });
    FCITX_ASSERT(matched.count("\u6eab\u5dde\u8a71") == 1);
}

int main() {
    testLegacyFlatFormat();
    testLayeredFormatRoundTrip();
    return 0;
}
