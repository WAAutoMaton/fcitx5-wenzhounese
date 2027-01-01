/*
 * SPDX-FileCopyrightText: 2018~2018 CSSlayer <wengxt@gmail.com>
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 */
#ifndef _LIBIME_WENZHOUNESE_ENGINE_ENGINE_H_
#define _LIBIME_WENZHOUNESE_ENGINE_ENGINE_H_

#include <fcitx-config/configuration.h>
#include <fcitx-config/enum.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-utils/i18n.h>
#include <fcitx-utils/misc.h>
#include <fcitx/action.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addonmanager.h>
#include <fcitx/inputcontextproperty.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/instance.h>
#include <fcitx/text.h>
#include <libime/core/prediction.h>
#include <libime/wenzhounese/wenzhouneseime.h>
#include <memory>
#include <utility>

namespace fcitx {

enum class PreeditMode { No, ComposingPinyin, CommitPreview };

FCITX_CONFIG_ENUM_NAME_WITH_I18N(PreeditMode, N_("Do not show"),
                                 N_("Composing pinyin"), N_("Commit preview"))

FCITX_CONFIGURATION(
    WenzhouneseEngineConfig,
    Option<int, IntConstrain> pageSize{this, "PageSize", "Page size", 5,
                                       IntConstrain(3, 10)};
    OptionWithAnnotation<PreeditMode, PreeditModeI18NAnnotation> preeditMode{
        this, "PreeditMode", _("Preedit Mode"),
        isAndroid() ? PreeditMode::No : PreeditMode::ComposingPinyin};
    Option<bool> preeditCursorPositionAtBeginning{
        this, "PreeditCursorPositionAtBeginning",
        _("Fix embedded preedit cursor at the beginning of the preedit"),
        !isAndroid() && !isApple() && !isEmscripten()};
    Option<int, IntConstrain> predictionSize{
        this, "PredictionSize", "Prediction Size", 10, IntConstrain(3, 20)};
    Option<bool> predictionEnabled{this, "Prediction", "Enable Prediction ",
                                   false};
    KeyListOption prevPage{
        this,
        "PrevPage",
        "Prev Page",
        {Key(FcitxKey_minus), Key(FcitxKey_Up)},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess})};
    KeyListOption nextPage{
        this,
        "NextPage",
        "Next Page",
        {Key(FcitxKey_equal), Key(FcitxKey_Down)},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess})};
    KeyListOption prevCandidate{
        this,
        "PrevCandidate",
        "Prev Candidate",
        {Key("Shift+Tab")},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess})};
    KeyListOption nextCandidate{
        this,
        "NextCandidate",
        "Next Candidate",
        {Key("Tab")},
        KeyListConstrain({KeyConstrainFlag::AllowModifierLess})};
    Option<int, IntConstrain> nbest{this, "Number of sentence",
                                    "Number of Sentence", 2,
                                    IntConstrain(1, 3)};
    Option<bool> inner{this, "InnerSegment",
                       "Use Inner Segment Wenzhounese Settings", true};
    Option<bool> compatibleSpelling2004{
        this, "CompatibleSpelling2004",
        _("Accept 2004 Shen romanization aliases (ie/ov/uo/w)"), true};
    Option<bool> fuzzyVoicedInitials{
        this, "FuzzyVoicedInitials",
        _("Fuzzy match voiced initials with unvoiced keys (bb->b, dd->d, ...)"),
        false};);

class WenzhouneseState;
class EventSourceTime;
class CandidateList;

class WenzhouneseEngine final : public InputMethodEngine {
public:
    WenzhouneseEngine(Instance *instance);
    ~WenzhouneseEngine();
    Instance *instance() { return instance_; }
    void activate(const InputMethodEntry &entry,
                  InputContextEvent &event) override;
    void deactivate(const InputMethodEntry &entry,
                    InputContextEvent &event) override;
    void keyEvent(const InputMethodEntry &entry, KeyEvent &keyEvent) override;
    void reloadConfig() override;
    void reset(const InputMethodEntry &entry,
               InputContextEvent &event) override;
    void doReset(InputContext *ic);
    void save() override;
    auto &factory() { return factory_; }

    const Configuration *getConfig() const override { return &config_; }
    void setConfig(const RawConfig &config) override {
        config_.load(config, true);
        safeSaveAsIni(config_, "conf/wenzhounese.conf");
        populateConfig();
    }
    void populateConfig();

    libime::wenzhounese::WenzhouneseIME *ime() { return ime_.get(); }

    void initPredict(InputContext *ic);
    void updatePredict(InputContext *ic);
    std::unique_ptr<CandidateList>
    predictCandidateList(const std::vector<std::string> &words);
    std::pair<Text, Text> preedit(InputContext *inputContext) const;
    void updateUI(InputContext *inputContext);

private:
    Instance *instance_;
    WenzhouneseEngineConfig config_;
    std::unique_ptr<libime::wenzhounese::WenzhouneseIME> ime_;
    KeyList selectionKeys_;
    FactoryFor<WenzhouneseState> factory_;
    SimpleAction predictionAction_;
    libime::Prediction prediction_;

    FCITX_ADDON_DEPENDENCY_LOADER(quickphrase, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(chttrans, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(fullwidth, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(punctuation, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(notifications, instance_->addonManager());
    FCITX_ADDON_DEPENDENCY_LOADER(spell, instance_->addonManager());
};

class WenzhouneseEngineFactory : public AddonFactory {
public:
    AddonInstance *create(AddonManager *manager) override {
        registerDomain("fcitx5-wenzhounese", FCITX_INSTALL_LOCALEDIR);
        return new WenzhouneseEngine(manager->instance());
    }
};
} // namespace fcitx

#endif // _LIBIME_WENZHOUNESE_ENGINE_ENGINE_H_
