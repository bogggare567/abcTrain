#pragma once

#include "shared/learning/EarSession.h"
#include "shared/learning/PracticeParameterOverrides.h"
#include <cmath>
#include <functional>
#include <utility>
#include <vector>

// Non-GUI, APVTS-free core of the "Ear" tuning card.
//
// Every side effect on sound goes through explicit callbacks (setCheckOverride,
// setPracticeParams, publishBed...) supplied by the editor on the message thread.
// This header has NO reference to AudioProcessorValueTreeState, juce::Parameter,
// SliderAttachment or Component - so EarTrainerTests can drive the exact same
// production state transitions against real processors headlessly on macOS and
// Linux, and verify getStateInformation / APVTS values never change.
namespace earcore
{
    struct SoundHooks
    {
        std::function<void (const std::vector<std::pair<juce::String, float>>&)> setPracticeParams;
        std::function<void()> clearPracticeParams;
        std::function<void (const juce::String&, float)> setCheckOverride;
        std::function<void()> clearCheckOverride;
        std::function<void (TrainingModule::Bed, double, int)> publishBed;
        std::function<void()> clearBed;
        std::function<double()> liveSampleRate;
        std::function<float (float)> setWidgetKnobSilently;   // snaps widget + returns widget value
    };

    // References to the round state owned by the caller (UI card or headless test).
    struct StateRefs
    {
        EarSession& session;
        EarSound::State& soundState;
        float& sessionKnobValue;
        bool& practiceBaseApplied;
        bool& bedBufferLive;
        double& lastRenderedBedSampleRate;
        int& bedSeed;
        int& bedCounter;
    };

    // Base room/compressor/EQ parameters for practice, applied ONLY into the
    // non-parametric practiceOverrides layer. check.parameterID is excluded
    // (supplied by the single check override of knob/target/answer instead).
    //
    // Safety guards inside this RAM layer (never in the project's APVTS):
    //  - bypass = 0 always so training sound is audible even if project bypassed;
    //  - Comp: scListen = 0 and scSource = scSelf (0) so Listen / External / Kick
    //    sidechain routing of the user's channel never steals the training sound;
    //  - Verb: routing = insert (0) ONLY for verb.dryWet (parameterID "dryWet"),
    //    because on a project's "send" routing Dry/Wet is ignored by targetLevels
    //    and the exercise would compare identical sounds. Other Verb skills keep
    //    the user's working room routing (no forced routing override).
    inline std::vector<std::pair<juce::String, float>> buildPracticeBase (const TrainingModule::Definition& def,
                                                                          EarPracticeFamily family)
    {
        std::vector<std::pair<juce::String, float>> list;
        const auto checkId = def.check.parameterID;

        if (! def.demoSteps.empty())
        {
            for (const auto& pair : def.demoSteps[0].targetParameters)
            {
                if (pair.first == checkId || pair.first == "bypass" || pair.first == "scListen"
                    || pair.first == "scSource" || pair.first == "routing")
                    continue;

                list.push_back (pair);
            }
        }

        list.push_back ({ "bypass", 0.0f });

        if (family == EarPracticeFamily::comp)
        {
            list.push_back ({ "scListen", 0.0f });
            list.push_back ({ "scSource", 0.0f });   // LearnerCompProcessor::scSelf
        }

        if (family == EarPracticeFamily::verb && checkId == "dryWet")
            list.push_back ({ "routing", 0.0f });    // LearnerVerbProcessor::insert

        return list;
    }

    inline double sampleRateFor (double liveSr, double fallbackSr) noexcept
    {
        if (liveSr > 1000.0) return liveSr;
        if (fallbackSr > 1000.0) return fallbackSr;
        return 44100.0;
    }

    inline float knobValueForSource (EarSound::Source source, float sessionKnobValue,
                                     float target, float answer) noexcept
    {
        switch (source)
        {
            case EarSound::Source::referenceTarget: return target;
            case EarSound::Source::submittedAnswer: return answer;
            case EarSound::Source::knobNow:
            case EarSound::Source::phrase:
            case EarSound::Source::none:            return sessionKnobValue;
        }
        return sessionKnobValue;
    }

    inline void applyPracticeBaseIfNeeded (StateRefs r, EarPracticeFamily family, const SoundHooks& h)
    {
        const auto* def = r.session.current();
        if (def == nullptr || r.practiceBaseApplied)
            return;

        if (h.setPracticeParams != nullptr)
            h.setPracticeParams (buildPracticeBase (*def, family));

        r.practiceBaseApplied = true;
    }

    inline void publishBedNow (StateRefs r, double fallbackSr, const SoundHooks& h, int seedToPublish)
    {
        const auto* def = r.session.current();
        if (def == nullptr)
            return;

        const double live = h.liveSampleRate != nullptr ? h.liveSampleRate() : 0.0;
        const double sr = sampleRateFor (live, fallbackSr);

        if (h.publishBed != nullptr)
            h.publishBed (def->check.bed, sr, seedToPublish);

        r.bedBufferLive = true;
        r.soundState.bedPlaying = true;
        r.lastRenderedBedSampleRate = sr;
    }

    inline void ensureInteractiveRound (StateRefs r, double fallbackSr, EarPracticeFamily family, const SoundHooks& h)
    {
        applyPracticeBaseIfNeeded (r, family, h);

        if (! r.bedBufferLive)
            publishBedNow (r, fallbackSr, h, r.bedSeed);
    }

    // Pure neutral in check units (quantised to the check's draw step when set),
    // independent of the slider's currently bound range.
    inline float practiceNeutralValueFor (const TrainingModule::Check& check) noexcept
    {
        float v = EarSession::neutralValueFor (check);
        if (check.quantiseTo > 0.0f)
            v = std::round (v / check.quantiseTo) * check.quantiseTo;
        return juce::jlimit (check.minTarget, check.maxTarget, v);
    }

    inline void setNeutralKnob (StateRefs r, const SoundHooks& h)
    {
        const auto* def = r.session.current();
        if (def == nullptr)
            return;

        r.sessionKnobValue = practiceNeutralValueFor (def->check);

        // Notify widget for early visual sync only; never overwrite RAM knob with
        // a value clamped by a previous skill's slider range.
        if (h.setWidgetKnobSilently != nullptr)
            (void) h.setWidgetKnobSilently (r.sessionKnobValue);
    }

    // Stops practice sound and removes every temporary override of the session.
    // Touches neither session target/phase nor the project's parameters.
    inline void leaveAndCleanUp (StateRefs r, const SoundHooks& h)
    {
        if (h.clearCheckOverride != nullptr)
            h.clearCheckOverride();
        if (h.clearPracticeParams != nullptr)
            h.clearPracticeParams();
        if (h.clearBed != nullptr)
            h.clearBed();

        r.practiceBaseApplied = false;
        r.bedBufferLive = false;
        r.soundState.resetStopped();
    }

    inline void applyAuditionSource (StateRefs r, EarSound::Source next, double fallbackSr,
                                     EarPracticeFamily family, const SoundHooks& h)
    {
        const auto* def = r.session.current();
        if (def == nullptr)
            return;

        const auto action = r.soundState.apply (next);

        if (next == EarSound::Source::none || action.stopBed)
        {
            leaveAndCleanUp (r, h);
            return;
        }

        if (action.ensureBed)
            ensureInteractiveRound (r, fallbackSr, family, h);

        if (action.publishNewPhrase)
        {
            r.bedSeed = 100 + (++r.bedCounter * 29) % 90000;
            publishBedNow (r, fallbackSr, h, r.bedSeed);
        }

        // knobNow and phrase also go through setCheckOverride with the RAM knob
        // value: clearing override here would play the project's APVTS knob instead.
        const float v = knobValueForSource (next, r.sessionKnobValue, r.session.targetValue(),
                                            r.session.answerValue());
        if (h.setCheckOverride != nullptr)
            h.setCheckOverride (def->check.parameterID, v);
    }

    inline void prepareInitialQuestion (StateRefs r, ModuleProgress& progress, const SoundHooks& h)
    {
        leaveAndCleanUp (r, h);
        r.session.beginQuestion (progress);
        r.bedSeed = 100 + (++r.bedCounter * 37) % 9000;
        setNeutralKnob (r, h);
        r.soundState.resetStopped();
    }

    inline void selectSkill (StateRefs r, int index, ModuleProgress& progress, const SoundHooks& h)
    {
        if (index < 0 || index >= r.session.numModules() || index == r.session.moduleIndex())
            return;

        leaveAndCleanUp (r, h);
        r.session.selectModule (index, progress);
        r.bedSeed = 100 + (++r.bedCounter * 37) % 9000;
        setNeutralKnob (r, h);
    }

    inline void submitCurrentAnswer (StateRefs r, ModuleProgress& progress, double fallbackSr,
                                     EarPracticeFamily family, const SoundHooks& h)
    {
        const auto* def = r.session.current();
        if (def == nullptr || r.session.isFeedback())
            return;

        ensureInteractiveRound (r, fallbackSr, family, h);

        const float answerNow = r.sessionKnobValue;
        r.session.evaluate (progress, answerNow);
        applyAuditionSource (r, EarSound::Source::referenceTarget, fallbackSr, family, h);
    }

    inline void advanceToNextRound (StateRefs r, ModuleProgress& progress, double fallbackSr,
                                    EarPracticeFamily family, const SoundHooks& h)
    {
        const auto* def = r.session.current();
        if (def == nullptr)
            return;

        r.session.beginQuestion (progress);
        r.bedSeed = 100 + (++r.bedCounter * 53) % 9000;
        setNeutralKnob (r, h);

        applyPracticeBaseIfNeeded (r, family, h);
        publishBedNow (r, fallbackSr, h, r.bedSeed);
        applyAuditionSource (r, EarSound::Source::knobNow, fallbackSr, family, h);
    }

    // First click of "Try again" runs entirely in RAM overrides + single check
    // override: zero APVTS writes (closes P0-1 at the root, not via snapshots).
    inline void retryQuestion (StateRefs r, ModuleProgress& progress, double fallbackSr,
                               EarPracticeFamily family, const SoundHooks& h)
    {
        const auto* def = r.session.current();
        if (def == nullptr)
            return;

        r.session.retrySameTarget (progress);
        setNeutralKnob (r, h);
        applyAuditionSource (r, EarSound::Source::knobNow, fallbackSr, family, h);
    }

    inline void knobDragStart (StateRefs r, double fallbackSr, EarPracticeFamily family, const SoundHooks& h)
    {
        applyAuditionSource (r, EarSound::Source::knobNow, fallbackSr, family, h);
    }

    inline void knobValueChanged (StateRefs r, float widgetValue, double fallbackSr,
                                  EarPracticeFamily family, const SoundHooks& h)
    {
        r.sessionKnobValue = widgetValue;

        const auto* def = r.session.current();
        if (def == nullptr)
            return;

        if (r.soundState.source == EarSound::Source::knobNow || r.soundState.source == EarSound::Source::phrase)
        {
            // Live "turn and hear your knob" without ever writing APVTS.
            if (h.setCheckOverride != nullptr)
                h.setCheckOverride (def->check.parameterID, r.sessionKnobValue);
        }
        else if (r.soundState.source == EarSound::Source::referenceTarget
                 || r.soundState.source == EarSound::Source::submittedAnswer)
        {
            applyAuditionSource (r, EarSound::Source::knobNow, fallbackSr, family, h);
        }
    }

    inline void answerForSnapshot (StateRefs r, bool pass, int seed, ModuleProgress& progress,
                                   double fallbackSr, EarPracticeFamily family, const SoundHooks& h)
    {
        const auto* def = r.session.current();
        if (def == nullptr)
            return;

        r.session.setSeed (seed);
        r.bedSeed = seed % 997 + 11;
        leaveAndCleanUp (r, h);
        r.session.beginQuestion (progress);
        setNeutralKnob (r, h);
        applyPracticeBaseIfNeeded (r, family, h);
        publishBedNow (r, fallbackSr, h, r.bedSeed);

        const auto& check = def->check;
        const auto target = r.session.targetValue();
        const auto level = r.session.level();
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

        // Snap widget first (range is already bound to this skill) and grade the
        // exact value the knob displays, so knob, answerLine and passErrorLine agree.
        float settled = h.setWidgetKnobSilently != nullptr ? h.setWidgetKnobSilently (chosen) : chosen;
        if (TrainingModule::passesAtLevel (check, target, settled, level) != pass)
            settled = pass ? target : juce::jlimit (check.minTarget, check.maxTarget,
                                                   band.getEnd () + 0.25f * band.getLength ());
        r.sessionKnobValue = settled;
        if (h.setWidgetKnobSilently != nullptr)
            (void) h.setWidgetKnobSilently (settled);

        submitCurrentAnswer (r, progress, fallbackSr, family, h);
    }

    // Called on the message thread (editor timer): if host sample rate changed
    // while a training loop is live, re-render the bed at the live SR (no audio
    // thread allocation; PracticeAudioSource resets phase to 0 for the new buffer).
    inline void syncHostSampleRate (StateRefs r, double liveSr, double fallbackSr, const SoundHooks& h)
    {
        if (! r.bedBufferLive || r.session.current() == nullptr || liveSr <= 1000.0)
            return;

        if (std::abs (liveSr - r.lastRenderedBedSampleRate) > 1.0)
            publishBedNow (r, fallbackSr, h, r.bedSeed);
    }
}
