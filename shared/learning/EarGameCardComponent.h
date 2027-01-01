#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include "shared/learning/EarSession.h"
#include "shared/learning/TrainingModule.h"
#include "shared/learning/PracticeAudioSource.h"
#include "shared/ui/AbcTrainFonts.h"
#include "shared/ui/AbcTrainLookAndFeel.h"
#include "shared/ui/AbcTrainTheme.h"
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

// One rounded exercise card for the "Ear" mode of a Learner editor.
//
// Reuses the plugin's own knob through APVTS and the processor's hidden check
// override (services.setCheckOverride / clearCheckOverride) and the module's
// synthesized bed through PracticeAudioSource::publishOverrideBuffer. No DSP
// and no processBlock code. Layout rects are computed once in resized(); paint()
// only draws into stored rects via fitText / fitLines.
class EarGameCardComponent : public juce::Component,
                             private juce::Timer
{
public:
    struct Strings
    {
        juce::String questionTitle = "Match the target by ear";
        juce::String questionSub = "Listen to Reference, then compare with yours on the knob";
        juce::String mySetting = "My setting";
        juce::String otherSound = "New phrase";
        juce::String evaluate = "Check my setting";
        juce::String hintTuning = "Compare on the same phrase, then press Check when it matches.";
        juce::String passedTitle = "Spot on - within tolerance";
        juce::String missedTitle = "Not yet - hear the difference";
        juce::String answerLine = "Target: {{target}} - your answer: {{mine}}";
        juce::String hintGoLower = "Target is lower - turn left";
        juce::String hintGoHigher = "Target is higher - turn right";
        juce::String streakLine = "Streak {{streak}}/{{need}} - step {{level}} - best {{best}}";
        juce::String whySmartReview = "Smart review: your accuracy on this skill is {{pct}}%";
        juce::String ladderRuleHint = "{{need}} right in a row narrow the band · a miss widens it";
        juce::String recordLine = "Your record here: step {{best}} · now step {{level}}";

        juce::String reference = "Reference";
        juce::String again = "Try again";
        juce::String next = "Next";
        juce::String newRecord = "New record";
        juce::String turnKnob = "Turn the knob";
        juce::String levelLine = "Step {{n}} - within {{tol}}";
        juce::String errorLine = "Off by {{err}}. The band was {{tol}}.";
        juce::String unitOct = "oct";
        juce::String unitKHz = "kHz";
        juce::String decimal = ".";
    };

    std::function<juce::String (const juce::String& key, const juce::String& fallback)> translateText;

    EarGameCardComponent (juce::AudioProcessorValueTreeState& apvtsToUse,
                          ModuleProgress& progressToUse,
                          PracticeAudioSource& sourceToUse,
                          std::function<void (const juce::String&, float)> setOverrideFn,
                          std::function<void()> clearOverrideFn)
        : apvts (apvtsToUse), progress (progressToUse), practiceSource (sourceToUse),
          setOverride (std::move (setOverrideFn)), clearOverride (std::move (clearOverrideFn))
    {
        listenRefButton.style = CardButton::Style::activeSoft;
        listenMineButton.style = CardButton::Style::activeSoft;
        otherSoundButton.style = CardButton::Style::quiet;
        actionAButton.style = CardButton::Style::quiet;

        listenRefButton.playGlyph = true;
        listenMineButton.playGlyph = true;
        otherSoundButton.playGlyph = false;

        listenRefButton.setComponentID ("ear-listen-reference");
        listenMineButton.setComponentID ("ear-listen-mine");
        otherSoundButton.setComponentID ("ear-listen-other");
        actionAButton.setComponentID ("ear-action-retry");
        actionBButton.setComponentID ("ear-action-primary");
        tuneSlider.setComponentID ("ear-tune-knob");

        for (auto* b : { &listenRefButton, &listenMineButton, &otherSoundButton, &actionAButton, &actionBButton })
        {
            b->setClickingTogglesState (false);
            addAndMakeVisible (*b);
        }

        actionBButton.style = CardButton::Style::primary;

        tuneSlider.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        tuneSlider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 116, 20);
        tuneSlider.setRotaryParameters (juce::MathConstants<float>::pi * 1.2f,
                                        juce::MathConstants<float>::pi * 2.8f, true);
        addAndMakeVisible (tuneSlider);
        refreshSliderColours();

        listenRefButton.onClick = [this] { auditionReference(); };
        listenMineButton.onClick = [this] { auditionMine(); };
        otherSoundButton.onClick = [this] { playAnotherPhrase(); };
        actionAButton.onClick = [this] { retryQuestion(); };
        actionBButton.onClick = [this] { primaryAction(); };
    }

    ~EarGameCardComponent() override
    {
        stopTimer();
        leaveAndCleanUp();
        tuneAttachment.reset();
    }

    void setStrings (Strings newStrings)
    {
        strings = std::move (newStrings);
        refreshButtons();
        tuneSlider.updateText();
        resized();
        repaint();
    }

    void setAccentColour (juce::Colour newAccent)
    {
        cardAccent = newAccent;
        for (auto* b : { &listenRefButton, &listenMineButton, &otherSoundButton, &actionAButton, &actionBButton })
            b->accentColour = newAccent;
        refreshSliderColours();
        repaint();
    }

    void setBedSampleRate (double newRate)
    {
        bedSampleRate = newRate > 1000.0 ? newRate : 44100.0;
    }

    void setFixedSeed (int seed)
    {
        session.setSeed (seed);
        bedSeed = seed % 997 + 11;
    }

    void setModules (const std::vector<TrainingModule::Definition>& definitions)
    {
        leaveAndCleanUp();
        cachedReviewIdx = -2;
        session.setModules (definitions);
        bindKnobToCurrentModule();
        refreshButtons();
        resized();
        repaint();
    }

    int numSkills() const noexcept { return session.numModules(); }
    int currentSkillIndex() const noexcept { return session.moduleIndex(); }
    const EarSession& sessionState() const noexcept { return session; }

    juce::String skillLabelAt (int index) const
    {
        const auto* def = session.moduleAt (index);
        if (def == nullptr)
            return {};

        return translateText != nullptr ? translateText ("mod." + def->id + ".name", def->name) : def->name;
    }

    // Draws the next target and resets the view to the question state without
    // touching the user's knob values and without starting audio.
    void prepareInitialQuestion()
    {
        leaveAndCleanUp();
        session.beginQuestion (progress);
        bedSeed = 100 + (++bedCounter * 37) % 9000;
        auditioningReference = false;
        bindKnobToCurrentModule();
        refreshButtons();
        resized();
        repaint();
    }

    void selectSkill (int index)
    {
        if (index < 0 || index >= session.numModules() || index == session.moduleIndex())
            return;

        leaveAndCleanUp();
        session.selectModule (index, progress);
        bedSeed = 100 + (++bedCounter * 37) % 9000;
        auditioningReference = false;
        bindKnobToCurrentModule();
        refreshButtons();
        resized();
        repaint();
    }

    // Message thread. Stops module audio and puts back every knob the user had.
    void leaveAndCleanUp()
    {
        cachedReviewIdx = -2;
        stopTimer();
        flashAmount = 0.0f;

        if (clearOverride != nullptr)
            clearOverride();

        practiceSource.clearOverrideBuffer();
        restoreParameters();

        bedPlaying = false;
        demoApplied = false;
        auditioningReference = false;
        refreshButtons();
    }

    void submitCurrentAnswer()
    {
        const auto* def = session.current();
        if (def == nullptr || session.isFeedback())
            return;

        ensureParametersSaved();
        const auto knobBefore = rawParamValue (def->check.parameterID);

        if (! demoApplied)
        {
            applyBaseDemoStep();
            setParamValue (def->check.parameterID, knobBefore);
            demoApplied = true;
        }

        const auto answerNow = rawParamValue (def->check.parameterID);
        session.evaluate (progress, answerNow);

        if (clearOverride != nullptr)
            clearOverride();

        // Reveal: knob moves to the hidden target, as in ModuleScreenComponent,
        // so with no override active the knob itself now plays the answer.
        applyingReveal = true;
        setParamValue (def->check.parameterID, session.targetValue());
        applyingReveal = false;

        auditioningReference = false;
        flashAmount = 1.0f;
        startTimerHz (60);
        refreshButtons();
        resized();
        repaint();
    }

    void advanceToNextRound()
    {
        const auto* def = session.current();
        if (def == nullptr)
            return;

        cachedReviewIdx = -2;

        if (clearOverride != nullptr)
            clearOverride();

        session.beginQuestion (progress);
        bedSeed = 100 + (++bedCounter * 53) % 9000;

        if (! session.isFeedback())
        {
            ensureInteractiveRound();
            setParamValue (def->check.parameterID, EarSession::neutralValueFor (def->check));
            if (bedPlaying)
                publishBed (bedSeed);
        }

        auditioningReference = false;
        flashAmount = 0.0f;
        refreshButtons();
        resized();
        repaint();
    }

    void retryQuestion()
    {
        const auto* def = session.current();
        if (def == nullptr)
            return;

        if (clearOverride != nullptr)
            clearOverride();

        ensureInteractiveRound();
        session.retrySameTarget (progress);
        setParamValue (def->check.parameterID, EarSession::neutralValueFor (def->check));
        auditioningReference = false;
        refreshButtons();
        resized();
        repaint();
    }

    void primaryAction()
    {
        if (session.isFeedback())
            advanceToNextRound();
        else
            submitCurrentAnswer();
    }

    // Real public flow for EditorSnapshots: run a deterministic round and
    // grade a deliberate near-miss (or pass) through submitCurrentAnswer().
    void answerForSnapshot (bool pass = false, int seed = 42)
    {
        if (session.current() == nullptr)
            return;

        setFixedSeed (seed);
        session.beginQuestion (progress);
        bindKnobToCurrentModule();
        prepareRoundForImmediatePlay();

        const auto& check = session.current()->check;
        const auto target = session.targetValue();
        const auto level = session.level();
        const auto band = TrainingModule::acceptRange (check, target, level);
        float chosen = target;

        if (! pass)
        {
            const auto span = juce::jmax (0.001f, check.maxTarget - check.minTarget);
            const auto bandWidth = juce::jmax (band.getLength(), span * 0.04f);
            const auto lowerCandidate = band.getStart() - 0.35f * bandWidth;
            chosen = lowerCandidate >= check.minTarget ? lowerCandidate : band.getEnd() + 0.35f * bandWidth;
        }

        chosen = juce::jlimit (check.minTarget, check.maxTarget, chosen);
        setParamValue (check.parameterID, chosen);
        auditioningReference = false;
        submitCurrentAnswer();
    }

    void paint (juce::Graphics& g) override
    {
        const auto& theme = AbcTrainTheme::current();
        const auto& rCard = mainCardRect.toFloat();
        const auto radius = isCompactCard() ? 12.0f : 14.0f;

        g.setColour (theme.panelBackground);
        g.fillRoundedRectangle (rCard, radius);
        g.setColour (theme.outline);
        g.drawRoundedRectangle (rCard.reduced (0.5f), radius, 1.0f);

        // Short family accent rule at the card's top-left, like the concept wireframes.
        const auto accentBar = juce::Rectangle<float> (rCard.getX() + 22.0f, rCard.getY(), 92.0f, 4.0f);
        g.setColour (session.isFeedback() && session.lastPassedResult() ? theme.positive : cardAccent);
        g.fillRoundedRectangle (accentBar, 2.0f);

        // Pill frame on the top right.
        g.setColour (theme.widgetBackground);
        g.fillRoundedRectangle (pillRect.toFloat(), (float) pillRect.getHeight() * 0.5f);
        g.setColour (theme.outline);
        g.drawRoundedRectangle (pillRect.toFloat().reduced (0.5f), (float) pillRect.getHeight() * 0.5f, 1.0f);

        // Skill dot and label.
        const auto dotCentre = juce::Point<float> ((float) skillDotRect.getCentreX(), (float) skillDotRect.getCentreY());
        g.setColour (cardAccent);
        g.fillEllipse (juce::Rectangle<float> (skillDotRect.toFloat().getWidth(),
                                              skillDotRect.toFloat().getHeight()).withCentre (dotCentre));

        g.setColour (theme.text);
        g.setFont (AbcTrainLookAndFeel::labelFont());
        AbcTrainLookAndFeel::fitText (g, currentSkillTitle(), skillMetaRect, juce::Justification::centredLeft, true);

        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (isCompactCard() ? 12.5f : 13.5f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, thresholdPillText(), pillRect.reduced (8, 0), juce::Justification::centred, false);

        // Question or verdict headline.
        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (isCompactCard() ? 19.0f : 23.0f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, headlineText(), titleRect, juce::Justification::centredLeft, false);

        // Subtitle: concise instruction in question, real target/answer values in feedback.
        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (isCompactCard() ? 13.0f : 14.5f, "Regular"));
        AbcTrainLookAndFeel::fitText (g, subtitleText(), subRect, juce::Justification::centredLeft, false);

        // Knob well.
        g.setColour (theme.widgetBackground);
        g.fillRoundedRectangle (knobWellRect.toFloat(), 10.0f);
        g.setColour (theme.outline);
        g.drawRoundedRectangle (knobWellRect.toFloat().reduced (0.5f), 10.0f, 1.0f);

        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (isCompactCard() ? 14.0f : 16.0f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, knobTitleText(), infoTitleRect, juce::Justification::centredLeft, false);

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (isCompactCard() ? 12.0f : 13.5f, "Regular"));
        AbcTrainLookAndFeel::fitLines (g, whyText(), infoWhyRect, juce::Justification::centredLeft,
                                       isCompactCard() ? 2 : 3);

        // Now-sounding line inside info column.
        const auto soundingDot = juce::Rectangle<float> ((float) statusDotRect.getX(), (float) statusDotRect.getY(),
                                                        (float) statusDotRect.getWidth(), (float) statusDotRect.getHeight());
        g.setColour (auditioningReference ? cardAccent : theme.positive);
        g.fillEllipse (soundingDot);

        g.setColour (theme.textBright);
        g.setFont (AbcTrainLookAndFeel::labelFont());
        AbcTrainLookAndFeel::fitText (g, soundingText(), statusTextRect, juce::Justification::centredLeft, false);

        // Hint / result lines (fixed two-row band, identical bounds in both phases).
        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (isCompactCard() ? 12.5f : 14.0f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, feedbackLine1(), feedbackLine1Rect, juce::Justification::centredLeft, false);

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (isCompactCard() ? 12.0f : 13.0f, "Regular"));
        AbcTrainLookAndFeel::fitText (g, feedbackLine2(), feedbackLine2Rect, juce::Justification::centredLeft, false);

        paintLadder (g);

        if (flashAmount > 0.0f)
        {
            const auto& themeNow = AbcTrainTheme::current();
            auto col = (session.lastPassedResult() ? themeNow.positive : themeNow.accent)
                           .withAlpha (0.10f * flashAmount);
            g.setColour (col);
            g.fillRoundedRectangle (feedbackFlashRect.toFloat(), 8.0f);
        }
    }

    void resized() override
    {
        using JRect = juce::Rectangle<int>;
        const int h = getHeight();
        const bool compact = isCompactCard();
        const int p = compact ? 14 : 22;
        const int ladderH = compact ? 56 : 72;
        const int ladderGap = compact ? 10 : 14;

        JRect all (0, 0, juce::jmax (0, getWidth()), juce::jmax (0, h));
        ladderRect = all.withTrimmedTop (all.getHeight() - ladderH);
        mainCardRect = all.withHeight (juce::jmax (0, all.getHeight() - ladderH - ladderGap));

        auto inner = mainCardRect.reduced (p, p);
        const auto removeGap = [&inner] (int amount) { inner.removeFromTop (amount); };

        auto metaRow = inner.removeFromTop (compact ? 24 : 30);
        const auto pillW = juce::jmin (260, juce::jmax (150, metaRow.getWidth() * 36 / 100));
        pillRect = metaRow.removeFromRight (juce::jmin (pillW, metaRow.getWidth() / 2))
                           .withSizeKeepingCentre (juce::jmin (pillW, metaRow.getWidth() / 2), metaRow.getHeight() - 2);
        metaRow.removeFromRight (10);
        skillDotRect = metaRow.removeFromLeft (12).withSizeKeepingCentre (8, 8);
        metaRow.removeFromLeft (4);
        skillMetaRect = metaRow;
        removeGap (compact ? 6 : 10);

        titleRect = inner.removeFromTop (compact ? 26 : 34);
        removeGap (compact ? 4 : 6);
        subRect = inner.removeFromTop (compact ? 20 : 26);
        removeGap (compact ? 10 : 14);

        const auto listenRow = inner.removeFromTop (compact ? 42 : 54);
        const auto listenGap = 12;
        const auto lw = juce::jmax (20, (listenRow.getWidth() - 2 * listenGap) / 3);
        listenRefButton.setBounds (listenRow.getX(), listenRow.getY(), lw, listenRow.getHeight());
        listenMineButton.setBounds (listenRow.getX() + lw + listenGap, listenRow.getY(), lw, listenRow.getHeight());
        otherSoundButton.setBounds (listenRow.getX() + 2 * (lw + listenGap), listenRow.getY(),
                                    juce::jmax (20, listenRow.getRight() - (listenRow.getX() + 2 * (lw + listenGap))),
                                    listenRow.getHeight());
        removeGap (compact ? 10 : 14);

        auto actionRow = inner.removeFromBottom (compact ? 40 : 50);
        inner.removeFromBottom (compact ? 10 : 12);
        auto hintBand = inner.removeFromBottom (compact ? 40 : 46);
        feedbackLine1Rect = hintBand.removeFromTop (hintBand.getHeight() / 2);
        feedbackLine2Rect = hintBand;
        feedbackFlashRect = feedbackLine1Rect.getUnion (feedbackLine2Rect).expanded (4, 2);

        inner.removeFromBottom (compact ? 10 : 14);
        knobWellRect = inner;

        auto kw = knobWellRect.reduced (compact ? 10 : 18, compact ? 6 : 12);
        const auto knobZoneW = juce::jmin (kw.getWidth() * 38 / 100,
                                           juce::jmin (230, juce::jmax (112, kw.getHeight() + 16)));
        const auto knobZone = kw.removeFromRight (knobZoneW);
        kw.removeFromRight (compact ? 10 : 18);

        const auto sliderSide = juce::jmin (knobZone.getWidth(), juce::jmin (knobZone.getHeight(), 200));
        tuneSlider.setBounds (knobZone.withSizeKeepingCentre (sliderSide, sliderSide));

        infoTitleRect = kw.removeFromTop (compact ? 22 : 26);
        statusRect = kw.removeFromBottom (compact ? 22 : 26);
        infoWhyRect = kw;
        statusDotRect = juce::Rectangle<int> (statusRect.getX(), statusRect.getCentreY() - 4, 8, 8);
        statusTextRect = statusRect.withTrimmedLeft (14);

        const auto actGap = 12;
        const auto aw = juce::jmax (20, (actionRow.getWidth() - actGap) / 2);
        actionAButton.setBounds (actionRow.getX(), actionRow.getY(), aw, actionRow.getHeight());
        actionBButton.setBounds (actionRow.getX() + aw + actGap, actionRow.getY(),
                                 juce::jmax (20, actionRow.getRight() - (actionRow.getX() + aw + actGap)),
                                 actionRow.getHeight());
    }

private:
    struct CardButton : public juce::TextButton
    {
        enum class Style { quiet, activeSoft, primary, goodSoft, warnSoft };
        Style style = Style::quiet;
        juce::Colour accentColour { juce::Colours::steelblue };
        bool playGlyph = false;

        void paintButton (juce::Graphics& g, bool highlighted, bool down) override
        {
            const auto& theme = AbcTrainTheme::current();
            auto area = getLocalBounds().toFloat().reduced (1.0f);
            const auto radius = juce::jmin (12.0f, area.getHeight() * 0.3f);

            juce::Colour fill = theme.widgetBackground;
            juce::Colour border = theme.outline;
            float borderWidth = 1.0f;

            switch (style)
            {
                case Style::quiet:
                    if (down) fill = fill.darker (0.10f);
                    else if (highlighted) fill = fill.brighter (0.08f);
                    break;

                case Style::activeSoft:
                    fill = mixSolid (theme.widgetBackground, accentColour, 0.20f);
                    border = accentColour;
                    borderWidth = 1.8f;
                    break;

                case Style::goodSoft:
                    fill = mixSolid (theme.widgetBackground, theme.positive, 0.16f);
                    border = theme.positive;
                    borderWidth = 1.8f;
                    break;

                case Style::warnSoft:
                    fill = mixSolid (theme.widgetBackground, theme.accentWarm, 0.16f);
                    border = theme.accentWarm;
                    borderWidth = 1.8f;
                    break;

                case Style::primary:
                    fill = accentColour.brighter (highlighted ? 0.08f : 0.0f).darker (down ? 0.10f : 0.0f);
                    border = fill;
                    break;
            }

            g.setColour (fill);
            g.fillRoundedRectangle (area, radius);
            g.setColour (border);
            g.drawRoundedRectangle (area.reduced (0.5f), radius, borderWidth);

            const auto ink = style == Style::primary ? AbcTrainLookAndFeel::labelColourOn (fill) : theme.textBright;
            g.setFont (AbcTrainFonts::body (15.0f, "Medium"));

            if (playGlyph)
            {
                const auto cy = area.getCentreY();
                const auto x0 = area.getX() + 14.0f;
                juce::Path tri;
                tri.startNewSubPath (x0, cy - 5.5f);
                tri.lineTo (x0 + 9.0f, cy);
                tri.lineTo (x0, cy + 5.5f);
                tri.closeSubPath();
                g.setColour (ink);
                g.fillPath (tri);

                AbcTrainLookAndFeel::fitText (g, getButtonText(),
                                              juce::Rectangle<float> (x0 + 17.0f, area.getY() + 2.0f,
                                                                     area.getWidth() - 40.0f, area.getHeight() - 4.0f),
                                              juce::Justification::centredLeft, false);
            }
            else
            {
                g.setColour (ink);
                AbcTrainLookAndFeel::fitText (g, getButtonText(), area.reduced (8.0f, 2.0f),
                                              juce::Justification::centred, false);
            }
        }
    };

    static juce::Colour mixSolid (juce::Colour a, juce::Colour b, float t)
    {
        return a.interpolatedWith (b, t).withAlpha (1.0f);
    }

    bool isCompactCard() const noexcept { return getHeight() < 480; }

    void timerCallback() override
    {
        flashAmount = juce::jmax (0.0f, flashAmount - 0.12f);
        if (flashAmount <= 0.0f)
            stopTimer();
        repaint (feedbackFlashRect);
    }

    const TrainingModule::Check* currentCheck() const noexcept
    {
        const auto* def = session.current();
        return def != nullptr ? &def->check : nullptr;
    }

    juce::String currentSkillTitle() const
    {
        const auto* def = session.current();
        if (def == nullptr)
            return {};

        const auto key = "mod." + def->id + ".name";
        return translateText != nullptr ? translateText (key, def->name) : def->name;
    }

    juce::String number (float value, int decimals) const
    {
        auto s = decimals > 0 ? juce::String (value, decimals) : juce::String (juce::roundToInt (value));
        return strings.decimal == "." ? s : s.replace (".", strings.decimal);
    }

    juce::String unitSuffix (const TrainingModule::Check& check) const
    {
        const auto bare = check.unitSuffix.trim();
        if (bare.isEmpty() || bare == "%" || bare.startsWith (":"))
            return check.unitSuffix;

        if (translateText != nullptr)
        {
            const auto translated = translateText ("unit." + bare, juce::String());
            if (translated.isNotEmpty())
                return " " + translated;
        }

        return check.unitSuffix;
    }

    juce::String formatValue (float value) const
    {
        const auto* check = currentCheck();
        if (check == nullptr)
            return number (value, 1);

        if (check->unit == TrainingModule::Unit::choice)
        {
            const auto idx = juce::jlimit (0, (int) check->choiceLabels.size() - 1, juce::roundToInt (value));
            return check->choiceLabels.empty() ? number (value, 0) : check->choiceLabels[(size_t) idx];
        }

        const auto shown = value * check->displayScale;
        if (check->unitSuffix.trim() == "Hz" && shown >= 999.5f)
            return number (shown / 1000.0f, shown >= 9995.0f ? 1 : 2) + " " + strings.unitKHz;

        return number (shown, std::abs (shown) < 10.0f ? 1 : 0) + unitSuffix (*check);
    }

    juce::String formatTolerance (const TrainingModule::Check& check, int level) const
    {
        const auto r = TrainingModule::readout (check, 0.0f, 0.0f, level);
        const auto pm = juce::String::charToString (0x00b1);

        if (r.percent) return pm + number (r.tolerance, 0) + "%";
        if (r.octaves) return pm + number (r.tolerance, 2) + " " + strings.unitOct;
        return pm + number (r.tolerance, r.tolerance < 10.0f ? 1 : 0) + unitSuffix (check);
    }

    juce::String formatError (const TrainingModule::Check& check, float target, float answer, int level) const
    {
        const auto r = TrainingModule::readout (check, target, answer, level);
        const auto sign = r.signedError >= 0.0f ? juce::String ("+") : juce::String::charToString (0x2212);
        const auto mag = std::abs (r.signedError);

        if (r.percent) return sign + number (mag, 0) + "%";
        if (r.octaves) return sign + number (mag, 2) + " " + strings.unitOct;
        return sign + number (mag, mag < 10.0f ? 1 : 0) + unitSuffix (check);
    }

    juce::String thresholdPillText() const
    {
        const auto* check = currentCheck();
        if (check == nullptr)
            return {};

        const auto lvl = session.isFeedback() ? progress.get (session.progressKey()).level : session.level();
        return strings.levelLine.replace ("{{n}}", juce::String (lvl))
                                 .replace ("{{tol}}", formatTolerance (*check, lvl));
    }

    juce::String headlineText() const
    {
        if (! session.isFeedback())
            return strings.questionTitle;

        return session.lastPassedResult() ? strings.passedTitle : strings.missedTitle;
    }

    juce::String subtitleText() const
    {
        if (! session.isFeedback())
            return strings.questionSub;

        return strings.answerLine.replace ("{{target}}", formatValue (session.targetValue()))
                                  .replace ("{{mine}}", formatValue (session.answerValue()));
    }

    juce::String knobTitleText() const
    {
        const auto* check = currentCheck();
        if (check == nullptr)
            return {};

        const auto* def = session.current();
        const auto name = def != nullptr ? currentSkillTitle() : juce::String();
        const auto lvl = session.isFeedback() ? progress.get (session.progressKey()).level : session.level();
        juce::ignoreUnused (lvl);
        return name + " · " + strings.turnKnob;
    }

    juce::String whyText() const
    {
        const auto* def = session.current();
        if (def == nullptr)
            return {};

        return translateText != nullptr ? translateText ("mod." + def->id + ".why", def->why) : def->why;
    }

    juce::String soundingText() const
    {
        const auto* def = session.current();
        if (def == nullptr)
            return {};

        if (auditioningReference)
            return strings.reference;

        return strings.mySetting;
    }

    juce::String feedbackLine1() const
    {
        const auto* check = currentCheck();
        if (check == nullptr)
            return {};

        if (! session.isFeedback())
            return strings.hintTuning;

        return strings.errorLine.replace ("{{err}}", formatError (*check, session.targetValue(),
                                                                   session.answerValue(), session.level()))
                                 .replace ("{{tol}}", formatTolerance (*check, session.level()));
    }

    juce::String feedbackLine2() const
    {
        const auto* check = currentCheck();
        if (check == nullptr)
            return {};

        if (! session.isFeedback())
        {
            const auto st = progress.get (session.progressKey());
            if (st.bestLevel > st.level)
                return strings.recordLine.replace ("{{best}}", juce::String (st.bestLevel))
                                          .replace ("{{level}}", juce::String (st.level));

            if (cachedReviewIdx == -2)
            {
                const auto pick = EarProgress::recommend (session, progress);
                cachedReviewIdx = pick.reason == EarProgress::Reason::reviewMisses ? pick.index : -1;
            }

            if (cachedReviewIdx == session.moduleIndex() && st.attempts > 0)
                return strings.whySmartReview.replace ("{{pct}}",
                                                       juce::String (EarProgress::accuracyPercent (st.passes, st.attempts)));

            return strings.ladderRuleHint.replace ("{{need}}", juce::String (ModuleProgress::stepUpAfter));
        }

        const auto& out = session.outcome();
        if (out.newBest)
            return strings.newRecord + " · " + formatValue (session.targetValue());

        if (session.lastPassedResult())
        {
            if (out.steppedUp)
                return stringsForTransition (true, out.after.level);

            const auto remain = juce::jmax (1, ModuleProgress::stepUpAfter - out.after.stepRun);
            return tOrEmpty ("module.toNextStep").replace ("{{n}}", juce::String (remain));
        }

        if (out.steppedDown)
            return stringsForTransition (false, out.after.level);

        const auto r = TrainingModule::readout (*check, session.targetValue(), session.answerValue(), session.level());
        return r.signedError >= 0.0f ? strings.hintGoLower : strings.hintGoHigher;
    }

    juce::String stringsForTransition (bool up, int toLevel) const
    {
        const auto base = tOrEmpty (up ? "module.steppedUp" : "module.steppedDown");
        const auto fallback = juce::String (session.levelBefore()) + " -> " + juce::String (toLevel);
        return (base.isNotEmpty() ? base : fallback).replace ("{{from}}", juce::String (session.levelBefore()))
                                                 .replace ("{{to}}", juce::String (toLevel));
    }

    juce::String tOrEmpty (const juce::String& key) const
    {
        return translateText != nullptr ? translateText (key, juce::String()) : juce::String();
    }

    void paintLadder (juce::Graphics& g)
    {
        const auto& theme = AbcTrainTheme::current();
        const auto compact = isCompactCard();
        const auto& r = ladderRect.toFloat();

        g.setColour (theme.panelBackground);
        g.fillRoundedRectangle (r, 12.0f);
        g.setColour (theme.outline);
        g.drawRoundedRectangle (r.reduced (0.5f), 12.0f, 1.0f);

        auto inner = ladderRect.reduced (14, 0);
        const auto state = progress.get (session.progressKey());

        const auto counterW = 52;
        auto counterRect = inner.removeFromRight (counterW);
        inner.removeFromRight (12);

        const auto sq = compact ? 18 : 24;
        const auto sqGap = 6;
        const auto squaresW = 3 * sq + 2 * sqGap;
        const auto maxLeftTextW = juce::jmax (60, inner.getWidth() - squaresW - 16 - 160);
        const auto leftTextW = juce::jmin (compact ? 300 : 340, maxLeftTextW);

        auto textRect = inner.removeFromLeft (leftTextW);
        inner.removeFromLeft (12);

        // Three series squares.
        for (int i = 0; i < ModuleProgress::stepUpAfter; ++i)
        {
            const auto box = juce::Rectangle<int> (inner.getX() + i * (sq + sqGap),
                                                  inner.getCentreY() - sq / 2, sq, sq).toFloat();
            if (i < state.stepRun)
            {
                g.setColour (cardAccent);
                g.fillRoundedRectangle (box, 5.0f);
            }
            else
            {
                g.setColour (theme.displayBackground);
                g.fillRoundedRectangle (box, 5.0f);
                g.setColour (i == state.stepRun ? cardAccent : theme.outline);
                g.drawRoundedRectangle (box.reduced (0.75f), 5.0f, i == state.stepRun ? 1.5f : 1.0f);
            }
        }

        inner.removeFromLeft (squaresW + 16);
        const auto barsZone = inner.toFloat().reduced (0.0f, (float) (inner.getHeight() - (compact ? 12 : 14)) * 0.5f);
        const auto barGap = 4.0f;
        const auto barW = juce::jmax (4.0f, (barsZone.getWidth() - 9.0f * barGap) / 10.0f);

        for (int i = 0; i < 10; ++i)
        {
            const auto bx = barsZone.getX() + (float) i * (barW + barGap);
            const auto box = juce::Rectangle<float> (bx, barsZone.getY(), barW, barsZone.getHeight());
            if (i < state.level)
            {
                g.setColour (cardAccent);
                g.fillRoundedRectangle (box, 4.0f);
            }
            else
            {
                g.setColour (theme.displayBackground);
                g.fillRoundedRectangle (box, 4.0f);
            }
        }

        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (13.0f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, juce::String (state.level) + "/" + juce::String (ModuleProgress::maxLevel),
                                      counterRect, juce::Justification::centredRight, false);

        g.setColour (theme.text);
        g.setFont (AbcTrainLookAndFeel::labelFont());
        const auto line = strings.streakLine.replace ("{{streak}}", juce::String (state.stepRun))
                                           .replace ("{{need}}", juce::String (ModuleProgress::stepUpAfter))
                                           .replace ("{{level}}", juce::String (state.level))
                                           .replace ("{{best}}", juce::String (state.bestLevel));
        AbcTrainLookAndFeel::fitText (g, line, textRect, juce::Justification::centredLeft, false);
    }

    void refreshButtons()
    {
        listenRefButton.setButtonText (strings.reference);
        listenMineButton.setButtonText (strings.mySetting);
        otherSoundButton.setButtonText (strings.otherSound);
        actionAButton.setButtonText (strings.again);
        actionBButton.setButtonText (session.isFeedback() ? strings.next : strings.evaluate);

        const bool fb = session.isFeedback();
        if (! fb)
        {
            listenRefButton.style = auditioningReference ? CardButton::Style::activeSoft : CardButton::Style::quiet;
            listenMineButton.style = ! auditioningReference ? CardButton::Style::activeSoft : CardButton::Style::quiet;
        }
        else
        {
            // In feedback keep an explicit comparison selection visible once pressed.
            listenRefButton.style = auditioningReference ? CardButton::Style::goodSoft : CardButton::Style::quiet;
            listenMineButton.style = ! auditioningReference && overrideActiveForAnswer
                                         ? CardButton::Style::warnSoft : CardButton::Style::quiet;
        }

        otherSoundButton.style = CardButton::Style::quiet;
        actionAButton.style = CardButton::Style::quiet;
        actionBButton.style = CardButton::Style::primary;

        for (auto* b : { &listenRefButton, &listenMineButton, &otherSoundButton, &actionAButton, &actionBButton })
            b->repaint();
    }

    void refreshSliderColours()
    {
        const auto& theme = AbcTrainTheme::current();
        tuneSlider.setColour (juce::Slider::textBoxTextColourId, theme.textBright);
        tuneSlider.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        tuneSlider.setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
        tuneSlider.setColour (juce::Slider::rotarySliderFillColourId, cardAccent);
        tuneSlider.setColour (juce::Slider::rotarySliderOutlineColourId, theme.widgetBackground);
        tuneSlider.setColour (juce::Slider::thumbColourId, cardAccent);
    }

    float rawParamValue (const juce::String& id) const
    {
        if (auto* raw = apvts.getRawParameterValue (id))
            return raw->load();
        return 0.0f;
    }

    void setParamValue (const juce::String& id, float value)
    {
        if (auto* parameter = apvts.getParameter (id))
            parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
    }

    void bindKnobToCurrentModule()
    {
        const auto* def = session.current();
        if (def == nullptr)
            return;

        const auto paramId = def->check.parameterID;
        if (paramId != boundParamId || tuneAttachment == nullptr)
        {
            tuneAttachment.reset();
            tuneSlider.onDragStart = nullptr;
            tuneSlider.onValueChange = nullptr;
            boundParamId = paramId;

            if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (apvts.getParameter (paramId)))
            {
                const auto& range = ranged->getNormalisableRange();
                tuneSlider.setRange ((double) range.start, (double) range.end,
                                     range.interval > 0.0f ? (double) range.interval : 0.0);
            }

            tuneAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (apvts, paramId,
                                                                                                    tuneSlider);
        }

        // Always set after SliderAttachment so they are not replaced by its defaults.
        tuneSlider.textFromValueFunction = [this] (double v) { return formatValue ((float) v); };
        tuneSlider.valueFromTextFunction = [] (const juce::String& text)
        {
            return text.replace (",", ".").retainCharacters ("-0123456789.").getDoubleValue();
        };
        tuneSlider.onDragStart = [this] { onKnobDragStart(); };
        tuneSlider.updateText();
        refreshSliderColours();
    }

    void onKnobDragStart()
    {
        if (applyingReveal)
            return;

        userTouchedKnob = true;
        ensureParametersSaved();

        if (clearOverride != nullptr)
            clearOverride();

        auditioningReference = false;
        overrideActiveForAnswer = false;

        if (! bedPlaying)
        {
            publishBed (bedSeed);
            bedPlaying = true;
        }

        refreshButtons();
        repaint();
    }

    void saveParameters()
    {
        savedParameters.clear();
        for (auto* parameter : apvts.processor.getParameters())
            if (auto* withID = dynamic_cast<juce::AudioProcessorParameterWithID*> (parameter))
                savedParameters.push_back ({ withID->paramID, rawParamValue (withID->paramID) });
    }

    void ensureParametersSaved()
    {
        if (! sessionParamsSaved)
        {
            saveParameters();
            sessionParamsSaved = true;
        }
    }

    void restoreParameters()
    {
        for (const auto& saved : savedParameters)
            setParamValue (saved.first, saved.second);
        savedParameters.clear();
        sessionParamsSaved = false;
    }

    void applyBaseDemoStep()
    {
        const auto* def = session.current();
        if (def == nullptr || def->demoSteps.empty())
            return;

        for (const auto& target : def->demoSteps[0].targetParameters)
            setParamValue (target.first, target.second);
    }

    void publishBed (int seed)
    {
        const auto* def = session.current();
        if (def == nullptr)
            return;

        practiceSource.publishOverrideBuffer (
            LessonAudioBed::render (def->check.bed, bedSampleRate, seed));
    }

    void ensureInteractiveRound()
    {
        ensureParametersSaved();

        if (! demoApplied)
        {
            applyBaseDemoStep();
            demoApplied = true;
            if (! userTouchedKnob)
                if (const auto* check = currentCheck())
                    setParamValue (check->parameterID, EarSession::neutralValueFor (*check));
        }

        if (! bedPlaying)
        {
            publishBed (bedSeed);
            bedPlaying = true;
        }
    }

    void prepareRoundForImmediatePlay()
    {
        ensureParametersSaved();
        applyBaseDemoStep();
        demoApplied = true;
        setParamValue (session.current()->check.parameterID,
                       EarSession::neutralValueFor (session.current()->check));
        publishBed (bedSeed);
        bedPlaying = true;
        userTouchedKnob = false;
    }

    void auditionReference()
    {
        if (session.current() == nullptr)
            return;

        ensureInteractiveRound();
        auditioningReference = true;
        overrideActiveForAnswer = false;
        if (setOverride != nullptr)
            setOverride (session.current()->check.parameterID, session.targetValue());
        refreshButtons();
        repaint();
    }

    void auditionMine()
    {
        if (session.current() == nullptr)
            return;

        ensureInteractiveRound();
        auditioningReference = false;

        if (session.isFeedback())
        {
            overrideActiveForAnswer = true;
            if (setOverride != nullptr)
                setOverride (session.current()->check.parameterID, session.answerValue());
        }
        else
        {
            overrideActiveForAnswer = false;
            if (clearOverride != nullptr)
                clearOverride();
        }

        refreshButtons();
        repaint();
    }

    void playAnotherPhrase()
    {
        if (session.current() == nullptr)
            return;

        ensureInteractiveRound();
        bedSeed = 100 + (++bedCounter * 29) % 90000;
        publishBed (bedSeed);

        if (auditioningReference)
        {
            if (setOverride != nullptr)
                setOverride (session.current()->check.parameterID, session.targetValue());
        }
        else if (session.isFeedback() && overrideActiveForAnswer)
        {
            if (setOverride != nullptr)
                setOverride (session.current()->check.parameterID, session.answerValue());
        }
        else if (clearOverride != nullptr)
        {
            clearOverride();
        }

        refreshButtons();
        repaint();
    }

    juce::AudioProcessorValueTreeState& apvts;
    ModuleProgress& progress;
    PracticeAudioSource& practiceSource;
    std::function<void (const juce::String&, float)> setOverride;
    std::function<void()> clearOverride;

    EarSession session;
    Strings strings;
    juce::Colour cardAccent { juce::Colours::steelblue };
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> tuneAttachment;
    juce::String boundParamId;

    CardButton listenRefButton, listenMineButton, otherSoundButton, actionAButton, actionBButton;
    juce::Slider tuneSlider { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };

    juce::Rectangle<int> mainCardRect, ladderRect, pillRect, skillDotRect, skillMetaRect;
    juce::Rectangle<int> titleRect, subRect, knobWellRect, infoTitleRect, infoWhyRect, statusRect;
    juce::Rectangle<int> statusDotRect, statusTextRect, feedbackLine1Rect, feedbackLine2Rect, feedbackFlashRect;

    std::vector<std::pair<juce::String, float>> savedParameters;
    bool sessionParamsSaved = false;
    bool demoApplied = false;
    bool bedPlaying = false;
    bool userTouchedKnob = false;
    bool applyingReveal = false;
    bool auditioningReference = false;
    bool overrideActiveForAnswer = false;
    double bedSampleRate = 44100.0;
    int bedSeed = 1234;
    int bedCounter = 0;
    float flashAmount = 0.0f;
    mutable int cachedReviewIdx = -2;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EarGameCardComponent)
};
