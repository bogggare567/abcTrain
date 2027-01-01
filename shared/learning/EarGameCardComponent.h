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

class EarGameCardComponent : public juce::Component,
                             private juce::Timer
{
public:
    struct Strings
    {
        juce::String questionTitle = "Match the target by ear";
        juce::String questionSub = "Listen to Reference, then compare with yours on the knob";
        juce::String mySetting = "My setting";
        juce::String otherPhrase = "New phrase";
        juce::String evaluate = "Check my setting";
        juce::String hintTuning = "Compare on the same phrase, then press Check when it matches.";
        juce::String passedTitle = "Spot on - within tolerance";
        juce::String missedTitle = "Not yet - hear the difference";
        juce::String answerLine = "Target: {{target}} - your answer: {{mine}}";
        juce::String whySmartReview = "Smart review: your accuracy on this skill is {{pct}}%";
        juce::String ladderRuleHint = "{{need}} right in a row narrow the band · a miss widens it";
        juce::String recordLine = "Your record here: step {{best}} · now step {{level}}";
        juce::String streakBlock = "Streak {{s}} of {{n}}";
        juce::String stepBlock = "Step {{n}} of {{max}}";
        juce::String bestBlock = "Best {{b}}";

        juce::String reference = "Reference";
        juce::String again = "Try again";
        juce::String next = "Next";
        juce::String newRecord = "New record";
        juce::String levelLine = "Step {{n}} · within {{tol}}";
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
        tuneSlider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        tuneSlider.setRotaryParameters (juce::MathConstants<float>::pi * 1.2f,
                                        juce::MathConstants<float>::pi * 2.8f, true);
        tuneSlider.textFromValueFunction = [this] (double v) { return formatValue ((float) v); };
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
        refreshCachedTexts();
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
        refreshCachedTexts();
        refreshButtons();
        resized();
        repaint();
    }

    int numSkills() const noexcept { return session.numModules(); }
    int currentSkillIndex() const noexcept { return session.moduleIndex(); }
    const EarSession& sessionState() const noexcept { return session; }

    EarSound::Source currentAuditionSource() const noexcept { return soundState.source; }
    bool statusDotLit() const noexcept { return EarSound::dotLit (soundState.source); }
    bool soundLoopPlaying() const noexcept { return bedBufferLive; }

    float currentKnobParameterValue() const
    {
        const auto* check = currentCheck();
        return check != nullptr ? rawParamValue (check->parameterID) : 0.0f;
    }

    juce::String skillLabelAt (int index) const
    {
        const auto* def = session.moduleAt (index);
        if (def == nullptr)
            return {};

        return tr ("mod." + def->id + ".name", def->name);
    }

    bool listenButtonsFitForAudit() const
    {
        for (const auto* b : { &listenRefButton, &listenMineButton, &otherSoundButton })
        {
            if (b->getWidth() <= 0 || b->getButtonText().isEmpty())
                return false;

            const auto font = AbcTrainFonts::body (15.0f, "Medium");
            const auto textW = juce::GlyphArrangement::getStringWidth (font, b->getButtonText());
            const auto fitRectW = (float) b->getWidth() - 42.0f;
            const auto byRule = (float) b->getWidth() - 24.0f;

            if (textW > fitRectW + 0.5f || textW > byRule + 0.5f)
                return false;
        }

        return true;
    }

    void prepareInitialQuestion()
    {
        leaveAndCleanUp();
        session.beginQuestion (progress);
        bedSeed = 100 + (++bedCounter * 37) % 9000;
        userTouchedKnob = false;
        bindKnobToCurrentModule();
        refreshCachedTexts();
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
        userTouchedKnob = false;
        bindKnobToCurrentModule();
        refreshCachedTexts();
        refreshButtons();
        resized();
        repaint();
    }

    void leaveAndCleanUp()
    {
        cachedReviewIdx = -2;
        stopTimer();
        flashAmount = 0.0f;

        if (clearOverride != nullptr)
            clearOverride();

        practiceSource.clearOverrideBuffer();
        bedBufferLive = false;
        restoreParameters();

        soundState.resetStopped();
        demoApplied = false;
        userTouchedKnob = false;
        refreshCachedTexts();
        refreshButtons();
    }

    void submitCurrentAnswer()
    {
        const auto* def = session.current();
        if (def == nullptr || session.isFeedback())
            return;

        ensureParametersSaved();
        const auto knobBefore = currentKnobParameterValue();

        if (! demoApplied)
        {
            applyBaseDemoStep();
            setParamValue (def->check.parameterID, knobBefore);
            demoApplied = true;
        }

        const auto answerNow = rawParamValue (def->check.parameterID);
        session.evaluate (progress, answerNow);

        const auto plan = EarSound::planSubmit (answerNow, session.targetValue());
        setParamValue (def->check.parameterID, plan.knobValueAfter);

        applyAuditionSource (EarSound::Source::referenceTarget);

        flashAmount = 1.0f;
        startTimerHz (60);
        refreshCachedTexts();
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
        session.beginQuestion (progress);
        bedSeed = 100 + (++bedCounter * 53) % 9000;
        userTouchedKnob = false;

        applyAuditionSource (EarSound::Source::knobNow);
        setParamValue (def->check.parameterID, EarSession::neutralValueFor (def->check));

        flashAmount = 0.0f;
        stopTimer();
        refreshCachedTexts();
        refreshButtons();
        resized();
        repaint();
    }

    void retryQuestion()
    {
        const auto* def = session.current();
        if (def == nullptr)
            return;

        cachedReviewIdx = -2;
        session.retrySameTarget (progress);
        setParamValue (def->check.parameterID, EarSession::neutralValueFor (def->check));
        applyAuditionSource (EarSound::Source::knobNow);

        flashAmount = 0.0f;
        stopTimer();
        refreshCachedTexts();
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
        else
        {
            const auto inside = target + 0.45f * (band.getEnd() - target);
            if (TrainingModule::passesAtLevel (check, target, inside, level))
                chosen = inside;
        }

        chosen = juce::jlimit (check.minTarget, check.maxTarget, chosen);
        setParamValue (check.parameterID, chosen);
        submitCurrentAnswer();
    }

    void paint (juce::Graphics& g) override
    {
        const auto& theme = AbcTrainTheme::current();
        const auto& rCard = mainCardRect.toFloat();
        const auto radius = isCompactCard() ? 12.0f : 14.0f;
        const auto compact = isCompactCard();
        const bool fb = session.isFeedback();

        g.setColour (theme.panelBackground);
        g.fillRoundedRectangle (rCard, radius);
        g.setColour (theme.outline);
        g.drawRoundedRectangle (rCard.reduced (0.5f), radius, 1.0f);

        const auto topAccent = fb ? (session.lastPassedResult() ? theme.positive : theme.negative) : cardAccent;
        g.setColour (topAccent);
        g.fillRoundedRectangle (juce::Rectangle<float> (rCard.getX() + 22.0f, rCard.getY(), 92.0f, 4.0f), 2.0f);

        // Material meta dot and pill.
        const auto dotCentre = juce::Point<float> ((float) skillDotRect.getCentreX(), (float) skillDotRect.getCentreY());
        g.setColour (cardAccent);
        g.fillEllipse (juce::Rectangle<float> ((float) skillDotRect.getWidth(), (float) skillDotRect.getHeight()).withCentre (dotCentre));

        g.setColour (theme.text);
        g.setFont (AbcTrainLookAndFeel::labelFont());
        AbcTrainLookAndFeel::fitText (g, cachedBedName, skillMetaRect.toFloat(), juce::Justification::centredLeft, false);

        g.setColour (theme.widgetBackground);
        g.fillRoundedRectangle (pillRect.toFloat(), (float) pillRect.getHeight() * 0.5f);
        g.setColour (theme.outline);
        g.drawRoundedRectangle (pillRect.toFloat().reduced (0.5f), (float) pillRect.getHeight() * 0.5f, 1.0f);

        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (compact ? 12.5f : 13.5f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, cachedPill, pillRect.reduced (10, 0).toFloat(), juce::Justification::centred, false);

        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (compact ? 17.5f : 22.0f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, cachedTitle, titleRect.toFloat(), juce::Justification::centredLeft, false);

        g.setColour (fb ? theme.textBright : theme.text);
        g.setFont (AbcTrainFonts::body (compact ? 12.5f : 14.0f, fb ? "Medium" : "Regular"));
        AbcTrainLookAndFeel::fitText (g, cachedSub, subRect.toFloat(), juce::Justification::centredLeft, false);

        // Left scene panel: skill name, why, big live knob value and blind-safe ruler.
        g.setColour (theme.widgetBackground);
        g.fillRoundedRectangle (scenePanelRect.toFloat(), 12.0f);
        g.setColour (theme.outline);
        g.drawRoundedRectangle (scenePanelRect.toFloat().reduced (0.5f), 12.0f, 1.0f);

        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (compact ? 14.0f : 15.5f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, cachedSkillName, skillTitleRect.toFloat(), juce::Justification::centredLeft, false);

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (12.0f, "Regular"));
        AbcTrainLookAndFeel::fitLines (g, cachedWhy, whyRect, juce::Justification::topLeft, whyMaxLines);

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (12.5f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, cachedValueLabel, valueLabelRect.toFloat(), juce::Justification::centredLeft, false);

        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (compact ? 22.0f : 28.0f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, cachedBigValue, bigValueRect.toFloat(), juce::Justification::centredLeft, false);

        paintRuler (g);

        // Status of real sound source below the knob.
        if (EarSound::dotLit (soundState.source))
        {
            g.setColour (cardAccent);
            g.fillEllipse (statusDotRect.toFloat());
        }
        else
        {
            g.setColour (theme.textDim);
            g.drawEllipse (statusDotRect.toFloat(), 1.5f);
        }

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (12.5f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, cachedStatus, statusTextRect.toFloat(), juce::Justification::centredLeft, false);

        // Feedback / hint panel with real inner padding (16 px horizontal, 10 px vertical).
        const auto bandColour = fb ? (session.lastPassedResult() ? theme.positive : theme.negative) : cardAccent;
        g.setColour (fb ? mixSolid (theme.panelBackground, bandColour, 0.14f)
                        : mixSolid (theme.panelBackground, cardAccent, 0.06f));
        g.fillRoundedRectangle (hintPanelRect.toFloat(), 10.0f);
        g.setColour (fb ? bandColour.withAlpha (0.75f) : theme.outline);
        g.drawRoundedRectangle (hintPanelRect.toFloat().reduced (0.5f), 10.0f, 1.0f);

        if (flashAmount > 0.0f)
        {
            g.setColour (bandColour.withAlpha (0.10f * flashAmount));
            g.fillRoundedRectangle (hintPanelRect.toFloat(), 10.0f);
        }

        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (compact ? 12.5f : 14.0f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, cachedLine1, feedbackLine1Rect.toFloat(), juce::Justification::centredLeft, false);

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (compact ? 12.0f : 13.0f, "Regular"));
        AbcTrainLookAndFeel::fitText (g, cachedLine2, feedbackLine2Rect.toFloat(), juce::Justification::centredLeft, false);

        paintLadder (g);
    }

    void paintOverChildren (juce::Graphics& g) override
    {
        // Target arc and tick live on the ring ONLY after grading; knob angle itself is the user's answer.
        if (! session.isFeedback())
            return;

        const auto* check = currentCheck();
        if (check == nullptr || tuneSlider.getWidth() <= 0)
            return;

        const auto sb = tuneSlider.getBounds().toFloat();
        const auto centre = sb.getCentre();
        const auto r = (juce::jmin (sb.getWidth(), sb.getHeight()) - 8.0f) * 0.46f;
        const auto target = session.targetValue();
        const auto lvl = session.level();
        const auto band = TrainingModule::acceptRange (*check, target, lvl);
        const auto rp = tuneSlider.getRotaryParameters();

        const auto propOf = [this] (float v)
        {
            return juce::jlimit (0.0f, 1.0f, (float) tuneSlider.valueToProportionOfLength ((double) v));
        };

        const auto p0 = propOf (band.getStart());
        const auto p1 = propOf (band.getEnd());
        const auto radArc = r + 7.0f;

        if (p1 >= p0)
        {
            juce::Path arc;
            constexpr int steps = 40;
            for (int i = 0; i <= steps; ++i)
            {
                const auto p = p0 + (p1 - p0) * ((float) i / (float) steps);
                const auto a = rp.startAngleRadians + p * (rp.endAngleRadians - rp.startAngleRadians);
                const auto pt = centre.getPointOnCircumference (radArc, a);
                if (i == 0) arc.startNewSubPath (pt);
                else        arc.lineTo (pt);
            }

            const auto& theme = AbcTrainTheme::current();
            g.setColour (theme.positive);
            g.strokePath (arc, juce::PathStrokeType (3.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }

        const auto pTarget = propOf (target);
        const auto ta = rp.startAngleRadians + pTarget * (rp.endAngleRadians - rp.startAngleRadians);
        const auto outerPt = centre.getPointOnCircumference (r + 11.5f, ta);
        const auto innerPt = centre.getPointOnCircumference (r + 1.5f, ta);
        const auto& theme = AbcTrainTheme::current();

        const auto coreInk = theme.mode == AbcTrainTheme::Mode::dark ? theme.bandInk : AbcTrainTheme::dark().textBright;
        g.setColour (theme.textBright);
        g.drawLine (juce::Line<float> (innerPt, outerPt), 5.0f);
        g.setColour (coreInk);
        g.drawLine (juce::Line<float> (innerPt, outerPt), 2.4f);
    }

    void resized() override
    {
        using JRect = juce::Rectangle<int>;
        const int h = getHeight();
        const bool compact = isCompactCard();
        const int p = compact ? 10 : 20;
        const int ladderH = compact ? 42 : 54;
        const int ladderGap = compact ? 6 : 10;

        JRect all (0, 0, juce::jmax (0, getWidth()), juce::jmax (0, h));
        ladderRect = all.withTrimmedTop (juce::jmax (0, all.getHeight() - ladderH));
        mainCardRect = all.withHeight (juce::jmax (0, all.getHeight() - ladderH - ladderGap));

        auto inner = mainCardRect.reduced (p, p);
        const auto removeGap = [&inner] (int amount) { inner.removeFromTop (amount); };

        auto metaRow = inner.removeFromTop (compact ? 20 : 26);
        const auto pillW = juce::jmin (280, juce::jmax (150, metaRow.getWidth() * 36 / 100));
        const auto pw = juce::jmin (pillW, metaRow.getWidth() / 2);
        pillRect = metaRow.removeFromRight (pw).withSizeKeepingCentre (pw, juce::jmax (14, metaRow.getHeight() - 2));
        metaRow.removeFromRight (8);
        skillDotRect = metaRow.removeFromLeft (12).withSizeKeepingCentre (8, 8);
        metaRow.removeFromLeft (6);
        skillMetaRect = metaRow;
        removeGap (compact ? 3 : 6);

        titleRect = inner.removeFromTop (compact ? 24 : 32);
        removeGap (compact ? 2 : 4);
        subRect = inner.removeFromTop (compact ? 18 : 22);
        removeGap (compact ? 6 : 10);

        const auto listenRow = inner.removeFromTop (compact ? 36 : 46);
        const auto listenGap = compact ? 10 : 12;
        const auto lw = juce::jmax (20, (listenRow.getWidth() - 2 * listenGap) / 3);
        listenRefButton.setBounds (listenRow.getX(), listenRow.getY(), lw, listenRow.getHeight());
        listenMineButton.setBounds (listenRow.getX() + lw + listenGap, listenRow.getY(), lw, listenRow.getHeight());
        otherSoundButton.setBounds (listenRow.getX() + 2 * (lw + listenGap), listenRow.getY(),
                                    juce::jmax (20, listenRow.getRight() - (listenRow.getX() + 2 * (lw + listenGap))),
                                    listenRow.getHeight());
        removeGap (compact ? 6 : 10);

        auto actionRow = inner.removeFromBottom (compact ? 36 : 46);
        inner.removeFromBottom (compact ? 7 : 10);
        hintPanelRect = inner.removeFromBottom (compact ? 60 : 64);
        auto fbInner = hintPanelRect.reduced (16, 10);
        feedbackLine1Rect = fbInner.removeFromTop (fbInner.getHeight() / 2);
        feedbackLine2Rect = fbInner;
        feedbackFlashRect = hintPanelRect;

        inner.removeFromBottom (compact ? 6 : 10);

        auto knobArea = inner;
        const int knobColW = juce::jmin (juce::jmax (160, knobArea.getWidth() / 2),
                                         juce::jmin (320, juce::jmax (180, knobArea.getWidth() * 36 / 100)));
        auto knobCol = knobArea.removeFromRight (juce::jmin (knobColW, knobArea.getWidth()));
        knobArea.removeFromRight (juce::jmin (12, knobArea.getWidth()));
        scenePanelRect = knobArea;

        // Knob column.
        statusRect = knobCol.removeFromBottom (20);
        knobCol.removeFromBottom (4);
        statusDotRect = JRect (statusRect.getX(), statusRect.getCentreY() - 4, 8, 8);
        statusTextRect = statusRect.withTrimmedLeft (16);

        const int sliderSide = juce::jmin (juce::jmax (0, knobCol.getWidth()),
                                           juce::jmin (juce::jmax (0, knobCol.getHeight()), compact ? 124 : 156));
        knobSquareRect = knobCol.withSizeKeepingCentre (sliderSide, sliderSide);
        tuneSlider.setBounds (knobSquareRect);

        // Left scene panel rows.
        auto spInner = scenePanelRect.reduced (compact ? 12 : 16, compact ? 8 : 14);
        const int skillH = compact ? 20 : 24;
        const int whyH = compact ? 32 : 44;
        const int valueH = compact ? 30 : 40;
        const int rulerH = compact ? 34 : 46;
        const int g1 = compact ? 2 : 4;
        const int g2 = compact ? 4 : 8;
        const int g3 = compact ? 6 : 10;
        const int blockH = skillH + g1 + whyH + g2 + valueH + g3 + rulerH;
        int y = spInner.getY() + juce::jmax (0, (spInner.getHeight() - blockH) / 2);

        skillTitleRect = JRect (spInner.getX(), y, spInner.getWidth(), skillH);
        y += skillH + g1;
        whyRect = JRect (spInner.getX(), y, spInner.getWidth(), whyH);
        whyMaxLines = compact ? 2 : 3;
        y += whyH + g2;

        const int valueLabelW = spInner.getWidth() * 38 / 100;
        valueLabelRect = JRect (spInner.getX(), y, valueLabelW, valueH);
        bigValueRect = JRect (spInner.getX() + valueLabelW + 8, y,
                              juce::jmax (0, spInner.getWidth() - valueLabelW - 8), valueH);
        y += valueH + g3;

        rulerBoxRect = JRect (spInner.getX(), y, spInner.getWidth(), rulerH);
        const int trackBandH = 16;
        const int barW = juce::jmax (0, rulerBoxRect.getWidth() - 14);
        rulerBarRect = JRect (rulerBoxRect.getX() + 7, rulerBoxRect.getY() + trackBandH / 2 - 3, barW, 6);
        const int labelY = rulerBoxRect.getY() + trackBandH + 3;
        const int labelH = juce::jmax (12, rulerH - trackBandH - 3);
        const int loW = rulerBoxRect.getWidth() * 38 / 100;
        rulerLoLabelRect = JRect (rulerBoxRect.getX(), labelY, loW, labelH);
        rulerHiLabelRect = JRect (rulerBoxRect.getRight() - loW, labelY, loW, labelH);

        // Bottom two separated ladder groups.
        auto lad = ladderRect.reduced (14, 0);
        const int streakGroupW = juce::jmin (230, lad.getWidth() * 30 / 100);
        auto streakGroup = lad.removeFromLeft (streakGroupW);
        ladderDividerRect = JRect (lad.getX() + 7, ladderRect.getY() + 9, 1, juce::jmax (0, ladderRect.getHeight() - 18));
        lad.removeFromLeft (16);
        auto stepGroup = lad;

        const int line1H = compact ? 16 : 18;
        const int row2H = compact ? 12 : 14;
        const int ladderContentH = line1H + 3 + row2H;
        const int ly = ladderRect.getY() + juce::jmax (2, (ladderH - ladderContentH) / 2);

        streakLabelRect = JRect (streakGroup.getX(), ly, streakGroup.getWidth(), line1H);
        streakDotsRect = JRect (streakGroup.getX(), ly + line1H + 3, streakGroup.getWidth(), row2H);

        const int stepLabelW = stepGroup.getWidth() * 55 / 100;
        stepLabelRect = JRect (stepGroup.getX(), ly, stepLabelW, line1H);
        bestLabelRect = JRect (stepGroup.getX() + stepLabelW + 8, ly,
                               juce::jmax (0, stepGroup.getWidth() - stepLabelW - 8), line1H);
        stepBarsRect = JRect (stepGroup.getX(), ly + line1H + 3, stepGroup.getWidth(), row2H);

        const auto actGap = compact ? 10 : 12;
        const auto aw = juce::jmax (20, (actionRow.getWidth() - actGap) / 2);
        actionAButton.setBounds (actionRow.getX(), actionRow.getY(), aw, actionRow.getHeight());
        actionBButton.setBounds (actionRow.getX() + aw + actGap, actionRow.getY(),
                                 juce::jmax (20, actionRow.getRight() - (actionRow.getX() + aw + actGap)),
                                 actionRow.getHeight());
    }

private:
    struct CardButton : public juce::TextButton
    {
        enum class Style { quiet, activeSoft, primary };
        Style style = Style::quiet;
        juce::Colour accentColour { juce::Colours::steelblue };
        bool playGlyph = false;

        void paintButton (juce::Graphics& g, bool highlighted, bool down) override
        {
            const auto& theme = AbcTrainTheme::current();
            auto area = getLocalBounds().toFloat().reduced (1.0f);
            const auto radius = juce::jmin (10.0f, area.getHeight() * 0.3f);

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

                case Style::primary:
                    fill = accentColour.brighter (highlighted ? 0.06f : 0.0f).darker (down ? 0.10f : 0.0f);
                    border = fill;
                    break;
            }

            g.setColour (fill);
            g.fillRoundedRectangle (area, radius);
            g.setColour (border);
            g.drawRoundedRectangle (area.reduced (0.5f), radius, borderWidth);

            const auto ink = style == Style::primary ? AbcTrainLookAndFeel::labelColourOn (fill) : theme.textBright;
            g.setColour (ink);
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
        repaint (hintPanelRect);
    }

    const TrainingModule::Check* currentCheck() const noexcept
    {
        const auto* def = session.current();
        return def != nullptr ? &def->check : nullptr;
    }

    juce::String tr (const juce::String& key, const juce::String& fallback) const
    {
        if (translateText == nullptr)
            return fallback;

        const auto s = translateText (key, fallback);
        return s.isEmpty() ? fallback : s;
    }

    juce::String currentSkillTitle() const
    {
        const auto* def = session.current();
        return def != nullptr ? tr ("mod." + def->id + ".name", def->name) : juce::String();
    }

    juce::String bedMaterialName (TrainingModule::Bed bed) const
    {
        const char* key = "ear.bed.drumLoop";
        const char* fallback = "Drum loop";

        switch (bed)
        {
            case TrainingModule::Bed::pinkNoise:  key = "ear.bed.pinkNoise";  fallback = "Pink noise"; break;
            case TrainingModule::Bed::drumLoop:   key = "ear.bed.drumLoop";   fallback = "Drum loop"; break;
            case TrainingModule::Bed::singleHit:  key = "ear.bed.singleHit";  fallback = "Single hit"; break;
            case TrainingModule::Bed::brightHit:  key = "ear.bed.brightHit";  fallback = "Bright hit"; break;
            case TrainingModule::Bed::bassNote:   key = "ear.bed.bassNote";   fallback = "Bass note"; break;
            case TrainingModule::Bed::chord:      key = "ear.bed.chord";      fallback = "Chord"; break;
            case TrainingModule::Bed::vocal:      key = "ear.bed.vocal";      fallback = "Vocal"; break;
        }

        return tr (key, fallback);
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

        const auto translated = tr ("unit." + bare, juce::String());
        return translated.isNotEmpty() ? " " + translated : check.unitSuffix;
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

    juce::String buildPassLine2 (const ModuleProgress::Outcome& out) const
    {
        if (out.newBest)
            return strings.newRecord + " · " + formatValue (session.targetValue());

        if (out.steppedUp)
        {
            const auto base = tr ("module.steppedUp", juce::String());
            if (base.isNotEmpty())
                return base.replace ("{{from}}", juce::String (session.levelBefore()))
                           .replace ("{{to}}", juce::String (out.after.level));
        }

        const auto remain = juce::jmax (1, ModuleProgress::stepUpAfter - out.after.stepRun);
        const auto toNext = tr ("module.toNextStep", juce::String());
        return toNext.replace ("{{n}}", juce::String (remain));
    }

    void refreshCachedTexts()
    {
        cachedTitle = session.isFeedback() ? (session.lastPassedResult() ? strings.passedTitle : strings.missedTitle)
                                           : strings.questionTitle;

        const auto* def = session.current();
        const auto* check = currentCheck();
        cachedSkillName = currentSkillTitle();
        cachedBedName = def != nullptr ? bedMaterialName (def->check.bed) : juce::String();
        cachedWhy = def != nullptr ? tr ("mod." + def->id + ".why", def->why) : juce::String();
        cachedValueLabel = strings.mySetting;
        cachedStatus = tr (EarSound::statusKey (soundState.source), strings.mySetting);

        if (session.current() != nullptr && check != nullptr)
        {
            cachedProgressState = progress.get (session.progressKey());
        }
        else
        {
            cachedProgressState = ModuleProgress::State {};
        }

        if (check != nullptr)
        {
            const auto lvl = session.isFeedback() ? cachedProgressState.level : session.level();
            cachedPill = strings.levelLine.replace ("{{n}}", juce::String (lvl))
                                          .replace ("{{tol}}", formatTolerance (*check, lvl));

            if (session.isFeedback())
            {
                cachedSub = strings.answerLine.replace ("{{target}}", formatValue (session.targetValue()))
                                              .replace ("{{mine}}", formatValue (session.answerValue()));
                cachedLine1 = strings.errorLine.replace ("{{err}}", formatError (*check, session.targetValue(),
                                                                                 session.answerValue(), session.level()))
                                               .replace ("{{tol}}", formatTolerance (*check, session.level()));
            }
            else
            {
                cachedSub = strings.questionSub;
                cachedLine1 = strings.hintTuning;
            }

            cachedBigValue = formatValue (currentKnobParameterValue());
            cachedEndLo = formatValue (check->minTarget);
            cachedEndHi = formatValue (check->maxTarget);
            refreshTurnLineCache();
        }
        else
        {
            cachedPill = {};
            cachedSub = {};
            cachedLine1 = {};
            cachedLine2 = {};
            cachedBigValue = {};
            cachedEndLo = {};
            cachedEndHi = {};
        }

        const auto st = cachedProgressState;
        cachedStreakLabel = strings.streakBlock.replace ("{{s}}", juce::String (st.stepRun))
                                               .replace ("{{n}}", juce::String (ModuleProgress::stepUpAfter));
        cachedStepLabel = strings.stepBlock.replace ("{{n}}", juce::String (st.level))
                                           .replace ("{{max}}", juce::String (ModuleProgress::maxLevel));
        cachedBestLabel = strings.bestBlock.replace ("{{b}}", juce::String (st.bestLevel));
    }

    void refreshTurnLineCache()
    {
        const auto* check = currentCheck();
        if (check == nullptr)
        {
            cachedLine2 = {};
            return;
        }

        const auto st = progress.get (session.progressKey());
        if (! session.isFeedback())
        {
            if (st.bestLevel > st.level)
                cachedLine2 = strings.recordLine.replace ("{{best}}", juce::String (st.bestLevel))
                                                .replace ("{{level}}", juce::String (st.level));
            else
            {
                if (cachedReviewIdx == -2)
                {
                    const auto pick = EarProgress::recommend (session, progress);
                    cachedReviewIdx = pick.reason == EarProgress::Reason::reviewMisses ? pick.index : -1;
                }

                if (cachedReviewIdx == session.moduleIndex() && st.attempts > 0)
                    cachedLine2 = strings.whySmartReview.replace ("{{pct}}",
                                                                   juce::String (EarProgress::accuracyPercent (st.passes, st.attempts)));
                else
                    cachedLine2 = strings.ladderRuleHint.replace ("{{need}}", juce::String (ModuleProgress::stepUpAfter));
            }
            return;
        }

        const auto knobNow = currentKnobParameterValue();
        lastHintKnobValue = knobNow;
        const auto lvl = session.level();

        if (session.lastPassedResult()
            && EarSound::turnDirection (*check, session.targetValue(), knobNow, lvl) == EarSound::TurnDir::none)
        {
            cachedLine2 = buildPassLine2 (session.outcome());
            return;
        }

        const char* key = EarSound::turnHintKey (*check, session.targetValue(), knobNow, lvl);
        cachedLine2 = tr (key, strings.questionTitle);
    }

    void paintRuler (juce::Graphics& g)
    {
        const auto& theme = AbcTrainTheme::current();
        const auto* check = currentCheck();
        if (check == nullptr || rulerBarRect.getWidth() <= 2)
            return;

        g.setColour (theme.displayBackground);
        g.fillRoundedRectangle (rulerBarRect.toFloat(), 3.0f);
        g.setColour (theme.outline);
        g.drawRoundedRectangle (rulerBarRect.toFloat().reduced (0.5f), 3.0f, 1.0f);

        const float bx = (float) rulerBarRect.getX();
        const float bw = (float) rulerBarRect.getWidth();
        const float cy = (float) rulerBarRect.getCentreY();
        const float knobPos = EarSound::scalePosition (*check, currentKnobParameterValue());

        if (session.isFeedback())
        {
            // Reveal only in feedback: tolerance band and target marker appear here and nowhere in question.
            const auto band = TrainingModule::acceptRange (*check, session.targetValue(), session.level());
            const auto b0 = EarSound::scalePosition (*check, band.getStart());
            const auto b1 = EarSound::scalePosition (*check, band.getEnd());
            const auto bandX0 = bx + juce::jmin (b0, b1) * bw;
            const auto bandW = std::abs (b1 - b0) * bw;

            if (bandW > 0.5f)
            {
                g.setColour (mixSolid (theme.displayBackground, theme.positive, 0.55f));
                g.fillRect (juce::Rectangle<float> (bandX0, (float) rulerBarRect.getY() + 0.5f, bandW,
                                                   (float) rulerBarRect.getHeight() - 1.0f));
            }

            const float targetX = bx + EarSound::scalePosition (*check, session.targetValue()) * bw;
            juce::Path diamond;
            diamond.startNewSubPath (targetX, cy - 7.0f);
            diamond.lineTo (targetX + 6.0f, cy);
            diamond.lineTo (targetX, cy + 7.0f);
            diamond.lineTo (targetX - 6.0f, cy);
            diamond.closeSubPath();
            g.setColour (theme.textBright);
            g.fillPath (diamond);
        }

        // User's knob marker is always the user's knob value, never targetValue.
        const float knobX = bx + knobPos * bw;
        g.setColour (theme.textBright);
        g.fillEllipse (juce::Rectangle<float> (13.0f, 13.0f).withCentre ({ knobX, cy }));
        g.setColour (cardAccent);
        g.fillEllipse (juce::Rectangle<float> (8.6f, 8.6f).withCentre ({ knobX, cy }));

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (11.5f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, cachedEndLo, rulerLoLabelRect.toFloat(), juce::Justification::centredLeft, false);
        AbcTrainLookAndFeel::fitText (g, cachedEndHi, rulerHiLabelRect.toFloat(), juce::Justification::centredRight, false);
    }

    void paintLadder (juce::Graphics& g)
    {
        const auto& theme = AbcTrainTheme::current();
        const auto& r = ladderRect.toFloat();

        g.setColour (theme.panelBackground);
        g.fillRoundedRectangle (r, 10.0f);
        g.setColour (theme.outline);
        g.drawRoundedRectangle (r.reduced (0.5f), 10.0f, 1.0f);

        g.setColour (theme.divider);
        g.fillRect (ladderDividerRect.toFloat());

        const auto st = cachedProgressState;

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (12.5f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, cachedStreakLabel, streakLabelRect.toFloat(), juce::Justification::centredLeft, false);

        const float dotRadius = streakDotsRect.getHeight() >= 13 ? 5.5f : 4.8f;
        const float dotSpacing = dotRadius * 2.0f + 8.0f;
        for (int i = 0; i < ModuleProgress::stepUpAfter; ++i)
        {
            const float cx = (float) streakDotsRect.getX() + dotRadius + (float) i * dotSpacing;
            const float cy = (float) streakDotsRect.getCentreY();
            const auto dotR = juce::Rectangle<float> (dotRadius * 2.0f, dotRadius * 2.0f).withCentre ({ cx, cy });

            if (i < st.stepRun)
            {
                g.setColour (cardAccent);
                g.fillEllipse (dotR);
            }
            else
            {
                g.setColour (theme.displayBackground);
                g.fillEllipse (dotR);
                g.setColour (i == st.stepRun ? cardAccent : theme.outline);
                g.drawEllipse (dotR.reduced (0.6f), i == st.stepRun ? 1.5f : 1.0f);
            }
        }

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (12.5f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, cachedStepLabel, stepLabelRect.toFloat(), juce::Justification::centredLeft, false);
        AbcTrainLookAndFeel::fitText (g, cachedBestLabel, bestLabelRect.toFloat(), juce::Justification::centredRight, false);

        const auto barsZone = stepBarsRect.toFloat();
        const float barGap = 4.0f;
        const float barW = juce::jmax (3.0f, (barsZone.getWidth() - 9.0f * barGap) / 10.0f);

        for (int i = 0; i < ModuleProgress::maxLevel; ++i)
        {
            const float x = barsZone.getX() + (float) i * (barW + barGap);
            const bool isCurrent = (i == st.level - 1);
            const bool isPassed = (i < st.level - 1);
            const float h = isCurrent ? barsZone.getHeight() : juce::jmax (4.0f, barsZone.getHeight() - 4.0f);
            const float y = barsZone.getCentreY() - h * 0.5f;
            const auto box = juce::Rectangle<float> (x, y, barW, h);

            if (isCurrent)
            {
                g.setColour (cardAccent);
                g.fillRoundedRectangle (box, 3.0f);
                g.setColour (theme.textBright);
                g.drawRoundedRectangle (box.reduced (0.8f), 3.0f, 1.5f);
            }
            else if (isPassed)
            {
                g.setColour (mixSolid (theme.displayBackground, cardAccent, 0.70f));
                g.fillRoundedRectangle (box, 3.0f);
            }
            else
            {
                g.setColour (theme.displayBackground);
                g.fillRoundedRectangle (box, 3.0f);
                g.setColour (theme.outline);
                g.drawRoundedRectangle (box.reduced (0.5f), 3.0f, 1.0f);
            }
        }
    }

    void refreshButtons()
    {
        listenRefButton.setButtonText (strings.reference);
        listenMineButton.setButtonText (strings.mySetting);
        otherSoundButton.setButtonText (strings.otherPhrase);
        actionAButton.setButtonText (strings.again);
        actionBButton.setButtonText (session.isFeedback() ? strings.next : strings.evaluate);

        const auto hl = EarSound::highlightedButton (soundState.source);
        listenRefButton.style = hl == EarSound::Highlight::reference ? CardButton::Style::activeSoft : CardButton::Style::quiet;
        listenMineButton.style = hl == EarSound::Highlight::mine ? CardButton::Style::activeSoft : CardButton::Style::quiet;
        otherSoundButton.style = hl == EarSound::Highlight::otherPhrase ? CardButton::Style::activeSoft : CardButton::Style::quiet;

        actionAButton.style = CardButton::Style::quiet;
        actionBButton.style = CardButton::Style::primary;

        for (auto* b : { &listenRefButton, &listenMineButton, &otherSoundButton, &actionAButton, &actionBButton })
            b->repaint();
    }

    void refreshSliderColours()
    {
        const auto& theme = AbcTrainTheme::current();
        tuneSlider.setColour (juce::Slider::textBoxTextColourId, theme.textBright);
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

        tuneSlider.textFromValueFunction = [this] (double v) { return formatValue ((float) v); };
        tuneSlider.valueFromTextFunction = [] (const juce::String& text)
        {
            return text.replace (",", ".").retainCharacters ("-0123456789.").getDoubleValue();
        };
        tuneSlider.onDragStart = [this] { onKnobDragStart(); };
        tuneSlider.onValueChange = [this] { onKnobValueChanged(); };
        tuneSlider.updateText();
        refreshSliderColours();
    }

    void onKnobDragStart()
    {
        userTouchedKnob = true;
        ensureParametersSaved();
        applyAuditionSource (EarSound::Source::knobNow);
    }

    void onKnobValueChanged()
    {
        cachedBigValue = formatValue (currentKnobParameterValue());
        repaint (bigValueRect.expanded (3, 2));

        if (session.isFeedback())
        {
            const auto nowKnob = currentKnobParameterValue();
            if (std::abs (nowKnob - lastHintKnobValue) > 1.0e-4f)
            {
                refreshTurnLineCache();
                repaint (hintPanelRect);
            }
        }

        if (! scenePanelRect.isEmpty())
            repaint (rulerBoxRect);
    }

    void applyAuditionSource (EarSound::Source next)
    {
        const auto action = soundState.apply (next);
        executeAuditionAction (action);
        refreshCachedTexts();
        refreshButtons();
    }

    void executeAuditionAction (const EarSound::Action& action)
    {
        const auto* def = session.current();
        if (def == nullptr)
            return;

        if (action.stopBed)
        {
            if (clearOverride != nullptr)
                clearOverride();
            practiceSource.clearOverrideBuffer();
            bedBufferLive = false;
            soundState.bedPlaying = false;
            return;
        }

        if (action.ensureBed)
            ensureInteractiveRound();

        if (action.publishNewPhrase)
        {
            bedSeed = 100 + (++bedCounter * 29) % 90000;
            publishBed (bedSeed);
        }

        if (action.clearParamOverride)
        {
            if (clearOverride != nullptr)
                clearOverride();
        }
        else if (action.overrideToTarget)
        {
            if (setOverride != nullptr)
                setOverride (def->check.parameterID, session.targetValue());
        }
        else if (action.overrideToAnswer)
        {
            if (setOverride != nullptr)
                setOverride (def->check.parameterID, session.answerValue());
        }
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
        bedBufferLive = true;
        soundState.bedPlaying = true;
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

        if (! bedBufferLive)
            publishBed (bedSeed);
    }

    void prepareRoundForImmediatePlay()
    {
        ensureParametersSaved();
        applyBaseDemoStep();
        demoApplied = true;
        setParamValue (session.current()->check.parameterID,
                       EarSession::neutralValueFor (session.current()->check));
        publishBed (bedSeed);
        userTouchedKnob = false;
    }

    void auditionReference()
    {
        if (session.current() == nullptr)
            return;

        applyAuditionSource (EarSound::Source::referenceTarget);
        repaint();
    }

    void auditionMine()
    {
        if (session.current() == nullptr)
            return;

        applyAuditionSource (session.isFeedback() ? EarSound::Source::submittedAnswer : EarSound::Source::knobNow);
        repaint();
    }

    void playAnotherPhrase()
    {
        if (session.current() == nullptr)
            return;

        applyAuditionSource (EarSound::Source::phrase);
        repaint();
    }

    juce::AudioProcessorValueTreeState& apvts;
    ModuleProgress& progress;
    PracticeAudioSource& practiceSource;
    std::function<void (const juce::String&, float)> setOverride;
    std::function<void()> clearOverride;

    EarSession session;
    EarSound::State soundState;
    Strings strings;
    juce::Colour cardAccent { juce::Colours::steelblue };
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> tuneAttachment;
    juce::String boundParamId;

    CardButton listenRefButton, listenMineButton, otherSoundButton, actionAButton, actionBButton;
    juce::Slider tuneSlider { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };

    juce::Rectangle<int> mainCardRect, ladderRect, pillRect, skillDotRect, skillMetaRect;
    juce::Rectangle<int> titleRect, subRect, hintPanelRect, feedbackLine1Rect, feedbackLine2Rect, feedbackFlashRect;
    juce::Rectangle<int> scenePanelRect, skillTitleRect, whyRect, valueLabelRect, bigValueRect, rulerBoxRect, rulerBarRect;
    juce::Rectangle<int> rulerLoLabelRect, rulerHiLabelRect, knobSquareRect, statusRect, statusDotRect, statusTextRect;
    juce::Rectangle<int> ladderDividerRect, streakLabelRect, streakDotsRect, stepLabelRect, bestLabelRect, stepBarsRect;
    int whyMaxLines = 2;

    juce::String cachedTitle, cachedSub, cachedPill, cachedSkillName, cachedWhy, cachedValueLabel, cachedBigValue, cachedBedName;
    juce::String cachedStatus, cachedLine1, cachedLine2, cachedStreakLabel, cachedStepLabel, cachedBestLabel;
    juce::String cachedEndLo, cachedEndHi;
    ModuleProgress::State cachedProgressState {};
    float lastHintKnobValue = -1.0e9f;

    std::vector<std::pair<juce::String, float>> savedParameters;
    bool sessionParamsSaved = false;
    bool demoApplied = false;
    bool bedBufferLive = false;
    bool userTouchedKnob = false;
    double bedSampleRate = 44100.0;
    int bedSeed = 1234;
    int bedCounter = 0;
    float flashAmount = 0.0f;
    mutable int cachedReviewIdx = -2;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EarGameCardComponent)
};
