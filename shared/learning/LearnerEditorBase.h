#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "shared/ui/AbcTrainLookAndFeel.h"
#include "shared/ui/AbcTrainTheme.h"
#include "shared/learning/ABCompare.h"
#include "shared/ui/AppIcons.h"
#include "shared/ui/GuideTooltip.h"
#include "shared/learning/ModuleProgress.h"
#include "shared/learning/ModuleScreenComponent.h"
#include "shared/learning/CompanionPanel.h"
#include "shared/learning/PracticeSourceSelector.h"
#include "shared/learning/EarGameCardComponent.h"
#include "shared/learning/EarLessonMapComponent.h"
#include "shared/ui/SegmentedChoice.h"
#include "shared/updates/UpdateWindow.h"
#include "shared/ui/WindowFit.h"
#include "shared/ui/ChipRow.h"
#include "shared/i18n/LocalisationManager.h"
#include <functional>
#include <memory>
#include <utility>
#include <vector>

// Everything the three Learner plugins have in common, once (ADR 037).
//
// The Comp and Verb editors were ~95% the same file - title row, theme,
// language, update flow, bypass veil, module panel, lesson overlays, site
// link - and every fix had to be made three times, which is how LearnerEQ
// ended up with a module panel that could not check anything and Comp and
// Verb with a violet one nobody chose. A subclass now supplies only what
// is actually its own: the analysis section (spectrum, waveform, meters),
// the controls under it, and its modules.
//
// Layout, top to bottom: the title row (icon, name, family, practice
// source, A/B, bypass, update, theme, modules), the analysis section which takes
// whatever height is left, the control section at a fixed height, and the
// site link. The module panel lives over the analysis section and never
// over the controls - you answer a check with the plugin's own knob.
class LearnerEditorBase : public juce::AudioProcessorEditor,
                          private juce::Timer
{
public:
    // What the base needs from a processor, without knowing its type.
    struct Services
    {
        juce::AudioProcessorValueTreeState& apvts;
        juce::String bypassParamId;
        juce::PropertiesFile& libraryProperties;     // practice source and module progress
        ReferenceAudioLibrary& practiceLibrary;
        PracticeAudioSource& practiceSource;
        std::function<void (const juce::String&, float)> setCheckOverride;
        std::function<void()> clearCheckOverride;
        std::function<void (const std::vector<std::pair<juce::String, float>>&)> setPracticeParams;
        std::function<void()> clearPracticeParams;
    };

    struct Identity
    {
        juce::String title;                // "ABC Learner Comp"
        AbcTrainTheme::Family family;
        AppIcons::Icon icon;
        juce::String controlsCaptionKey;   // i18n key for the control section
        juce::String versionPart;          // versions.json key ("learner-comp"): its own version, ADR 069
    };

    LearnerEditorBase (juce::AudioProcessor&, Services, Identity);
    ~LearnerEditorBase() override;

    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;

    // Inside the app's Studio (ADR 041) the app already says which plugin
    // this is, owns the theme and the update check, and has its own footer:
    // the title row goes, and the toolbar - material, A/B, bypass - is the
    // top of the page, as in docs/design/approved-2026-09.
    void setEmbedded (bool shouldBeEmbedded);
    bool isEmbedded() const noexcept { return embedded; }

    // "Ear" exercise card mode vs the classic "Instrument" view of the processor.
    // Inside Studio (embedded) the processor view stays primary.
    void setEarMode (bool shouldUseEarMode);
    bool isEarMode() const noexcept { return earMode && ! embedded; }

    // The teaching layer in a window of its own (CompanionPanel.h). The
    // modules button toggles it; it remembers whether it was open.
    void setCompanionOpen (bool shouldBeOpen);
    bool isCompanionOpen() const noexcept { return companionOpen; }

    // In the app the modules live in the lessons window, not in a window of
    // their own (Bogdan: two windows on top of the Studio was one too
    // many). The lessons window borrows the module screen and gives it
    // back; the plugin's own "Modules" button is hidden in the app.
    juce::Component* lendModulesToHost();
    void takeBackModulesFromHost();
    bool areModulesLentToHost() const noexcept { return modulesLentToHost; }

    // In the app's Studio the app knows the ears' week; a DAW does not.
    void setHearingProvider (std::function<CompanionHearing()> provider) { hearingProvider = std::move (provider); }

    // For tools/EditorSnapshots: the panel laid out as the window shows it,
    // without a window (the tools have no desktop to open one on).
    CompanionPanel& openCompanionForSnapshot();

    // For tools/EditorSnapshots.
    void openModuleShelfForSnapshot()                     { setEarMode (false); moduleScreen.openShelf(); moduleScreen.completeAnimation(); }
    void openModuleCheckForSnapshot (int index)           { setEarMode (false); moduleScreen.openCheckForSnapshot (index); }
    void openModuleResultForSnapshot (int index, bool ok) { setEarMode (false); moduleScreen.openResultForSnapshot (index, ok); }
    void earFeedbackForSnapshot()                         { setEarMode (true); earCard.setFixedSeed (42); earCard.answerForSnapshot (false, 42); }
    void earMapForSnapshot();
    void earPassForSnapshot();
    void earStreakForSnapshot();
    void earRecordForSnapshot();
    void preDelayVocalQuestionForSnapshot();
    void preDelayVocalPassForSnapshot();
    void preDelayVocalMissForSnapshot();

    bool lastPaintHadFullTitle() const noexcept { return ! titleShortenedInLastPaint; }
    bool earListenButtonsFitForAudit() const { return earCard.listenButtonsFitForAudit(); }

    void setEarMapOpen (bool shouldBeOpen);
    bool isEarMapOpen() const noexcept { return earMapOpen && isEarMode(); }

protected:
    // Called by the subclass at the end of its constructor, once its own
    // components exist: modules, then the overlays are added last so they
    // paint over everything, then the window size.
    void finishSetup (std::vector<TrainingModule::Definition> modules,
                      int width, int height);

    // Short windows (a laptop, ADR 038): the controls take their compact
    // metrics - smaller knobs, tighter rows - and the analysis section may
    // shrink below its preferred height. Subclasses read this in
    // controlsContentHeight() and layoutControls().
    bool isCompact() const noexcept { return getHeight() < designSize.y - 40; }
    int knobRowHeight() const noexcept { return isCompact() ? 104 : 132; }
    int presetRowHeight() const noexcept { return isCompact() ? 28 : 32; }
    int rowGap() const noexcept { return isCompact() ? 6 : 8; }

    // Heights the subclass needs; the analysis section gets at least its
    // own and everything left over.
    virtual int analysisContentHeight() const = 0;
    virtual int controlsContentHeight() const = 0;

    // Inner areas, already inset for the section caption.
    virtual void layoutAnalysis (juce::Rectangle<int>) = 0;
    virtual void layoutControls (juce::Rectangle<int>) = 0;

    // The left part of the toolbar row. By default the material chips
    // (what the plugin listens to); a subclass with a more useful first
    // choice - an instrument, a reverb type - puts its own there and may
    // still place the material chips (see materialChips) where it likes.
    virtual void layoutToolbar (juce::Rectangle<int> left) { placeMaterial (left); }

    // Puts the material choice in `area`: chips from the left when they
    // fit, the compact dropdown at the right when they do not.
    void placeMaterial (juce::Rectangle<int> area);

    // A subclass's own chip row first, then the material: both as chips
    // when they fit, otherwise the material as the dropdown at the right
    // and the subclass's chips in what is left.
    void placeWithMaterial (ChipRow& own, juce::Rectangle<int> area);

    // Height at the bottom of the control section that sits *outside* its
    // bordered panel - a "Start from" row under the knobs, say.
    virtual int controlsFooterHeight() const { return 0; }

    // The palette changed (or the editor just opened): push the accent
    // into whatever draws itself.
    virtual void themeChanged() {}

    // Shows/hides the subclass's instrument displays and knob rows when
    // switching between Instrument and Ear modes. Visibility only, never DSP.
    virtual void setInstrumentComponentsVisible (bool shouldShow);

    // 30 Hz, for meters and readouts.
    virtual void tick() {}

    // i18n with an English fallback, for the per-plugin text (knob names,
    // guide sentences, preset names, module content).
    juce::String t (const juce::String& key, const juce::String& fallback) const;

    // "," or "." as this language writes a decimal.
    juce::String decimalPoint() const;

    // A number the way this language writes it, with a unit key's text.
    juce::String formatNumber (double value, int decimals) const
    {
        return juce::String (value, decimals).replace (".", decimalPoint());
    }

    // "In  -12,3 dB": a peak readout in this language's decimals and units.
    juce::String peakText (const char* key, const char* fallback, float gain) const
    {
        return t (key, fallback) + "  " + formatNumber (juce::Decibels::gainToDecibels (gain, -60.0f), 1)
             + " " + t ("unit.dB", "dB");
    }

    void showGuide (const juce::String& text, int autoDismissMs = 0)
    {
        if (companionOpen)
            companion.setGuide (text);
        else
            guideTooltip.setText (text, autoDismissMs);
    }

    // A lesson component the subclass shows beside its analysis, which
    // moves into the companion window while that is open (Learner EQ's
    // instrument lesson). The subclass lays it out only while
    // lessonInCompanion() is false.
    virtual juce::Component* companionLesson() { return nullptr; }
    bool lessonInCompanion() const noexcept { return companionOpen && lessonLent; }

    // Declared first so it outlives every child (see AbcTrainLookAndFeel).
    AbcTrainLookAndFeel lookAndFeel;

    // The product-wide settings file - theme, language, text size - the
    // same one the trainer writes. The plugins used to read the language
    // from the practice-library file, where it never was.
    juce::PropertiesFile settingsFile;
    LocalisationManager localisation { settingsFile };

    Services services;
    Identity identity;
    juce::Colour accent;

    juce::Rectangle<int> analysisSection, controlSection;

    GuideTooltip guideTooltip;
    ModuleProgress moduleProgress;
    ModuleScreenComponent moduleScreen;

    ChipRow materialChips;
    void refreshMaterialChips();

private:
    void timerCallback() override;
    void applyTheme();
    void toggleTheme();
    void checkForUpdates();
    ModuleScreenComponent::Strings moduleStrings() const;

    // Names of the icon-only controls (the EQ's filter shapes) on hover.
    juce::TooltipWindow tooltipWindow { this, 500 };

    AppIconComponent pluginIcon;
    juce::TextButton bypassButton;
    juce::TextButton slotA { "A" }, slotB { "B" };
    ABCompare abCompare;
    void refreshSlots();
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> bypassAttachment;
    IconButton modulesButton { AppIcons::Icon::modules };
    IconButton updateButton { AppIcons::Icon::download };
    IconButton themeButton { AppIcons::Icon::sun };
    PracticeSourceSelector practiceSelector;
    SegmentedChoice modeSwitch;
    CompactSelector skillSelector;
    EarGameCardComponent earCard;
    EarLessonMapComponent earMap;
    earmapui::RoundedButton earMapButton;
    bool earMapOpen = false;
    bool earMode = true;

    void syncEarModeUi();
    void rebuildSkillSelectorItems();
    EarGameCardComponent::Strings earStrings() const;
    EarLessonMapComponent::Strings earMapStrings() const;
    void seedEarMapSampleProgress();
    void seedEarLadderPassesForSnapshot (int passes);
    bool titleShortenedInLastPaint = false;

    juce::HyperlinkButton soundkorbLink { "soundkorb.ru", juce::URL ("https://soundkorb.ru") };
    UpdateWindow updateWindow;

    juce::TextButton lessonsButton;

    CompanionPanel companion;
    std::unique_ptr<CompanionWindow> companionWindow;   // after moduleScreen: goes first
    std::function<CompanionHearing()> hearingProvider;
    bool companionOpen = false;
    bool lessonLent = false;
    bool modulesLentToHost = false;
    int tickCount = 0;
    double openedAtMs = 0.0;
    void lendToCompanion();
    void takeBackFromCompanion();
    void refreshCompanion();
    CompanionPanel::Strings companionStrings() const;

    bool embedded = false;
    bool setupFinished = false;

    float bypassVeil = 0.0f;
    juce::Point<int> designSize { 900, 830 };
    int familyLimit = 10000;

    // The page's gradient and grain, drawn once and kept as a picture -
    // redrawn from scratch it cost most of every frame on a phone
    // (AbcTrainLookAndFeel::PanelBackgroundCache).
    AbcTrainLookAndFeel::PanelBackgroundCache backgroundCache;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LearnerEditorBase)
};
