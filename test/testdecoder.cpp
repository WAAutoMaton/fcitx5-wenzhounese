/*
 * SPDX-FileCopyrightText: 2018~2018 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */
#include "libime/core/languagemodel.h"
#include "libime/wenzhounese/wenzhounesedecoder.h"
#include "libime/wenzhounese/wenzhounesedictionary.h"
#include "libime/wenzhounese/wenzhouneseencoder.h"
#include "testdir.h"
#include <algorithm>
#include <fcitx-utils/log.h>
#include <limits>
#include <string>
#include <vector>

using namespace libime;
using namespace libime::wenzhounese;

std::vector<std::string> decodeNBest(
    WenzhouneseDictionary &dict, Decoder &decoder, const char *wenzhounese,
    WenzhouneseFuzzyFlags flags = WenzhouneseFuzzyFlag::None, int nbest = 1) {
    dict.setFlags(flags);
    auto graph =
        WenzhouneseEncoder::parseUserWenzhounese(wenzhounese, true, flags);
    Lattice lattice;
    decoder.decode(lattice, graph, nbest, decoder.model()->nullState(),
                   std::numeric_limits<float>::max(),
                   -std::numeric_limits<float>::max(), Decoder::beamSizeDefault,
                   Decoder::frameSizeDefault, nullptr);
    FCITX_ASSERT(lattice.sentenceSize() > 0) << wenzhounese;
    std::vector<std::string> results;
    for (size_t i = 0, e = lattice.sentenceSize(); i < e; i++) {
        auto &sentence = lattice.sentence(i);
        std::cout << wenzhounese << " [" << i << "]: ";
        for (auto &p : sentence.sentence()) {
            std::cout << p->word() << " ";
        }
        std::cout << sentence.score() << std::endl;
        results.push_back(sentence.toString());
    }
    return results;
}

std::string decodeTop(WenzhouneseDictionary &dict, Decoder &decoder,
                      const char *wenzhounese,
                      WenzhouneseFuzzyFlags flags = WenzhouneseFuzzyFlag::None,
                      int nbest = 1) {
    return decodeNBest(dict, decoder, wenzhounese, flags, nbest)[0];
}

int main() {
    WenzhouneseDictionary dict;
    dict.load(WenzhouneseDictionary::SystemDict,
              WENZHOUNESE_BINARY_DIR "/data/wenzhounese.dict",
              WenzhouneseDictFormat::Binary);
    LanguageModel model(WENZHOUNESE_BINARY_DIR "/data/wenzhounese.lm");
    WenzhouneseDecoder decoder(&dict, &model);

    FCITX_ASSERT(decodeTop(dict, decoder, "nyihe") == "\u4f60\u597d");
    FCITX_ASSERT(decodeTop(dict, decoder, "uangjeu") == "\u6eab\u5dde");
    FCITX_ASSERT(decodeTop(dict, decoder, "uangjeuhho") ==
                 "\u6eab\u5dde\u8a71");
    FCITX_ASSERT(decodeTop(dict, decoder, "nglee") == "\u6211\u5008");
    FCITX_ASSERT(decodeTop(dict, decoder, "gganyi") == "\u4f55\u4e5c");
    auto anyiCandidates =
        decodeNBest(dict, decoder, "anyi", WenzhouneseFuzzyFlag::None, 4);
    FCITX_ASSERT(std::find(anyiCandidates.begin(), anyiCandidates.end(),
                           "\u4f55\u4e5c") != anyiCandidates.end());
    FCITX_ASSERT(decodeTop(dict, decoder, "qaiva") == "\u5403\u98ef");
    FCITX_ASSERT(decodeTop(dict, decoder, "vang") != "vang");

    // 2004 spelling compatibility: "wang" -> "vang", "wu" -> "vu".
    FCITX_ASSERT(
        decodeTop(dict, decoder, "wang", WenzhouneseFuzzyFlag::Spelling2004) ==
        decodeTop(dict, decoder, "vang"));

    // Voiced initial fuzzy matching: "uangjeuho" -> "溫州話".
    FCITX_ASSERT(decodeTop(dict, decoder, "uangjeuho",
                           WenzhouneseFuzzyFlag::VoicedInitials) ==
                 "\u6eab\u5dde\u8a71");

    return 0;
}
