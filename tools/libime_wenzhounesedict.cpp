/*
 * SPDX-FileCopyrightText: 2017~2017 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "libime/wenzhounese/wenzhounesedictionary.h"
#include "libime/wenzhounese/wenzhouneseencoder.h"
#include <cstring>
#include <fstream>
#include <getopt.h>
#include <iostream>

void usage(const char *argv0) {
    std::cout
        << "Usage: " << argv0 << " [-d] <source> <dest>" << std::endl
        << "       " << argv0
        << " -c <chars.txt> -p <phrases.txt> [-e <explicit.txt>] <dest>"
        << std::endl
        << "-d: Dump binary to text" << std::endl
        << "-c: Character-to-syllable table for layered dictionary" << std::endl
        << "-p: Phrase table for layered dictionary" << std::endl
        << "-e: Optional explicit-reading phrase table for layered dictionary"
        << std::endl
        << "-h: Show this help" << std::endl;
}

int main(int argc, char *argv[]) {

    bool dump = false;
    const char *charsFile = nullptr;
    const char *phrasesFile = nullptr;
    const char *explicitFile = nullptr;
    int c;
    while ((c = getopt(argc, argv, "dhc:p:e:")) != -1) {
        switch (c) {
        case 'd':
            dump = true;
            break;
        case 'c':
            charsFile = optarg;
            break;
        case 'p':
            phrasesFile = optarg;
            break;
        case 'e':
            explicitFile = optarg;
            break;
        case 'h':
            usage(argv[0]);
            return 0;
        default:
            usage(argv[0]);
            return 1;
        }
    }

    using namespace libime;
    using namespace libime::wenzhounese;
    WenzhouneseDictionary dict;

    const char *destPath = nullptr;
    if (charsFile || phrasesFile || explicitFile) {
        if (dump || !charsFile || !phrasesFile || optind + 1 != argc) {
            usage(argv[0]);
            return 1;
        }
        dict.loadLayered(WenzhouneseDictionary::SystemDict, charsFile,
                         phrasesFile, explicitFile);
        destPath = argv[optind];
    } else {
        if (optind + 2 != argc) {
            usage(argv[0]);
            return 1;
        }
        dict.load(WenzhouneseDictionary::SystemDict, argv[optind],
                  dump ? WenzhouneseDictFormat::Binary
                       : WenzhouneseDictFormat::Text);
        destPath = argv[optind + 1];
    }

    std::ofstream fout;
    std::ostream *out;
    if (strcmp(destPath, "-") == 0) {
        out = &std::cout;
    } else {
        fout.open(destPath, std::ios::out | std::ios::binary);
        out = &fout;
    }
    dict.save(WenzhouneseDictionary::SystemDict, *out,
              dump ? WenzhouneseDictFormat::Text
                   : WenzhouneseDictFormat::Binary);
    return 0;
}
