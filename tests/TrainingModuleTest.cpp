#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include "shared/learning/TrainingModule.h"
#include "shared/learning/ModuleProgress.h"
#include "shared/learning/EarSession.h"
#include "shared/learning/EarPracticeCore.h"
#include "shared/learning/PracticeAudioSource.h"
#include "shared/audio/LessonAudioBed.h"
#include "../LearnerComp/Source/PluginProcessor.h"
#include "../LearnerEQ/Source/PluginProcessor.h"
#include "../LearnerVerb/Source/PluginProcessor.h"
#include "../LearnerComp/Source/CompressorModules.h"
#include "../LearnerEQ/Source/EQModules.h"
#include "../LearnerVerb/Source/ReverbModules.h"
#include <map>
#include <vector>
#include <type_traits>
#include <atomic>

// The grading rules for a module's check, driven directly. Everything here
// is pure, so none of the message-loop concerns in docs/testing-strategy.md
// apply - and the thing worth protecting is exactly the thing a reading
// cannot confirm: that "within 35%" means the same slack at 3 ms and at
// 300 ms, and that it does not quietly mean something else at the top tier.

namespace ear_safety_test
{
    using ParamMap = std::map<juce::String, float>;

    inline juce::PropertiesFile::Options tempOptions (const char* tag)
    {
        juce::PropertiesFile::Options o;
        o.applicationName = "EarTrainerTests";
        o.filenameSuffix = "settings";
        o.folderName = juce::String ("EarTrainerTests_") + tag + "_"
                       + juce::String (juce::Random::getSystemRandom().nextInt (100000000));
        o.storageFormat = juce::PropertiesFile::storeAsXML;
        return o;
    }

    inline void removeTempFile (const juce::PropertiesFile::Options& o)
    {
        o.getDefaultFile().deleteFile();
        o.getDefaultFile().getParentDirectory().deleteRecursively();
    }

    inline void setHostParam (juce::AudioProcessorValueTreeState& apvts, const juce::String& id, float realValue)
    {
        if (auto* param = apvts.getParameter (id))
            param->setValueNotifyingHost (param->convertTo0to1 (realValue));
    }

    template <typename P>
    void setDistinctProjectValues (P& p)
    {
        auto& apvts = p.apvts;
        for (auto* param : apvts.processor.getParameters ())
            if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (param))
                param->setValueNotifyingHost (rp->convertTo0to1 ((float) rp->getNormalisableRange().convertFrom0to1 (0.73f)));

        if constexpr (std::is_same_v<P, LearnerCompProcessor>)
        {
            setHostParam (apvts, "threshold", -12.0f);
            setHostParam (apvts, "ratio", 2.0f);
            setHostParam (apvts, "makeup", 3.0f);
            setHostParam (apvts, "bypass", 1.0f);
            setHostParam (apvts, "scListen", 1.0f);
            setHostParam (apvts, "scSource", 2.0f);
        }
        else if constexpr (std::is_same_v<P, LearnerEQProcessor>)
        {
            setHostParam (apvts, LearnerEQProcessor::onParamId (0), 1.0f);
            setHostParam (apvts, LearnerEQProcessor::freqParamId (0), 777.0f);
            setHostParam (apvts, LearnerEQProcessor::gainParamId (0), 4.25f);
            setHostParam (apvts, LearnerEQProcessor::qParamId (0), 1.7f);
            setHostParam (apvts, LearnerEQProcessor::onParamId (1), 0.0f);
            setHostParam (apvts, LearnerEQProcessor::onParamId (2), 1.0f);
            setHostParam (apvts, LearnerEQProcessor::freqParamId (2), 3333.0f);
            setHostParam (apvts, LearnerEQProcessor::gainParamId (2), -5.5f);
            setHostParam (apvts, LearnerEQProcessor::bypassParamId, 1.0f);
        }
        else if constexpr (std::is_same_v<P, LearnerVerbProcessor>)
        {
            setHostParam (apvts, LearnerVerbProcessor::routingParamId, 1.0f);
            setHostParam (apvts, "dryWet", 0.0f);
            setHostParam (apvts, "decay", 3.7f);
            setHostParam (apvts, "preDelay", 77.0f);
            setHostParam (apvts, "type", 2.0f);
            setHostParam (apvts, "bypass", 1.0f);
        }
    }

    inline ParamMap readParams (juce::AudioProcessorValueTreeState& apvts)
    {
        ParamMap out;
        for (auto* p : apvts.processor.getParameters ())
            if (auto* withID = dynamic_cast<juce::AudioProcessorParameterWithID*> (p))
                if (auto* raw = apvts.getRawParameterValue (withID->paramID))
                    out[withID->paramID] = raw->load();
        return out;
    }

    inline juce::String firstParamDiff (const ParamMap& a, const ParamMap& b, const juce::String& ctx, float tol = 0.0f)
    {
        for (const auto& kv : a)
        {
            auto it = b.find (kv.first);
            if (it == b.end())
                return ctx + ": missing parameter " + kv.first;
            if (std::abs (it->second - kv.second) > tol)
                return ctx + ": parameter " + kv.first + " changed from " + juce::String (kv.second)
                       + " to " + juce::String (it->second);
        }
        return {};
    }

    inline juce::MemoryBlock stateBlock (juce::AudioProcessor& p)
    {
        juce::MemoryBlock b;
        p.getStateInformation (b);
        return b;
    }

    inline juce::String stateXml (juce::AudioProcessorValueTreeState& apvts)
    {
        auto xml = apvts.copyState().createXml();
        return xml != nullptr ? xml->toString() : juce::String();
    }

    struct Model
    {
        EarSession session;
        EarSound::State soundState;
        float sessionKnobValue = 0.0f;
        bool practiceBaseApplied = false;
        bool bedBufferLive = false;
        double lastRenderedBedSampleRate = 0.0;
        int bedSeed = 1234;
        int bedCounter = 0;

        earcore::StateRefs refs() noexcept
        {
            return { session, soundState, sessionKnobValue, practiceBaseApplied, bedBufferLive,
                     lastRenderedBedSampleRate, bedSeed, bedCounter };
        }
    };

    template <typename P>
    earcore::SoundHooks hooksFor (P& p)
    {
        earcore::SoundHooks h;
        h.setPracticeParams = [&p] (const std::vector<std::pair<juce::String, float>>& list)
        { p.setPracticeParameterOverrides (list); };
        h.clearPracticeParams = [&p] { p.clearPracticeParameterOverrides(); };
        h.setCheckOverride = [&p] (const juce::String& id, float v) { p.setCheckOverride (id, v); };
        h.clearCheckOverride = [&p] { p.clearCheckOverride(); };
        h.publishBed = [&p] (TrainingModule::Bed b, double sr, int seed)
        { p.getPracticeSource().publishOverrideBuffer (LessonAudioBed::render (b, sr, seed)); };
        h.clearBed = [&p] { p.getPracticeSource().clearOverrideBuffer(); };
        h.liveSampleRate = [&p] { return p.getSampleRate(); };
        h.setWidgetKnobSilently = [] (float v) { return v; };
        return h;
    }

    template <typename P>
    void renderCapture (P& p, juce::AudioBuffer<float>& out)
    {
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> last;
        const int numBlocks = 20;
        for (int b = 0; b < numBlocks; ++b)
        {
            juce::AudioBuffer<float> buf (2, 512);
            buf.clear();
            p.processBlock (buf, midi);
            if (b >= numBlocks / 2)
                last = buf;
        }
        out = last;
    }

    inline float maxDiff (const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
    {
        const int n = juce::jmin (a.getNumSamples(), b.getNumSamples());
        float m = 0.0f;
        for (int i = 0; i < n; ++i)
            m = juce::jmax (m, std::abs (a.getSample (0, i) - b.getSample (0, i)));
        return m;
    }

    template <typename P>
    void runSafetyCycleA (P& p, const std::vector<TrainingModule::Definition>& mods, ModuleProgress& progress,
                          EarPracticeFamily fam, const juce::String& label, juce::StringArray& errors)
    {
        setDistinctProjectValues (p);
        const auto beforeParams = readParams (p.apvts);
        const auto beforeBlock = stateBlock (p);
        const auto beforeXml = stateXml (p.apvts);
        auto hooks = hooksFor (p);
        Model m;
        m.session.setModules (mods);
        if (m.session.numModules() <= 0)
        {
            errors.add (label + " A: no Ear skills");
            return;
        }

        auto checkClean = [&] (const juce::String& stage)
        {
            const auto diff = firstParamDiff (beforeParams, readParams (p.apvts), label + " A (" + stage + ")");
            if (diff.isNotEmpty())
                errors.add (diff);
            if (stateXml (p.apvts) != beforeXml)
                errors.add (label + " A (" + stage + "): apvts.copyState XML changed");
        };

        earcore::prepareInitialQuestion (m.refs(), progress, hooks);
        checkClean ("open Ear");

        for (int round = 0; round < 10; ++round)
        {
            const auto* def = m.session.current();
            const auto& check = def->check;
            const float neutral = earcore::practiceNeutralValueFor (check);

            earcore::retryQuestion (m.refs(), progress, 44100.0, fam, hooks);
            if (std::abs (m.sessionKnobValue - neutral) > 1.0e-4f)
                errors.add (label + " A round " + juce::String (round) + ": retry knob is not neutral");
            checkClean ("retry " + juce::String (round));

            earcore::applyAuditionSource (m.refs(), EarSound::Source::referenceTarget, 44100.0, fam, hooks);
            if (std::abs (p.effectiveDspParameterValue (check.parameterID) - m.session.targetValue()) > 1.0e-3f)
                errors.add (label + " A: referenceTarget DSP read != target");
            checkClean ("reference");

            earcore::knobDragStart (m.refs(), 44100.0, fam, hooks);
            const float span = check.maxTarget - check.minTarget;
            float knobVal = check.minTarget + (0.11f + 0.077f * (float) (round % 10)) * span;
            if (TrainingModule::passesAtLevel (check, m.session.targetValue(), knobVal, m.session.level()))
                knobVal = check.minTarget + 0.91f * span;
            earcore::knobValueChanged (m.refs(), knobVal, 44100.0, fam, hooks);

            if (std::abs (m.sessionKnobValue - knobVal) > 1.0e-4f)
                errors.add (label + " A: sessionKnobValue did not follow knob turn");
            if (std::abs (p.effectiveDspParameterValue (check.parameterID) - m.sessionKnobValue) > 1.0e-3f)
                errors.add (label + " A: processor DSP read did not follow sessionKnobValue in knobNow");
            checkClean ("knob turn");

            if (fam == EarPracticeFamily::comp)
            {
                if (std::abs (p.effectiveDspParameterValue ("scListen")) > 1.0e-4f
                    || std::abs (p.effectiveDspParameterValue ("scSource")) > 1.0e-4f)
                    errors.add (label + " A: Comp scListen/scSource not isolated in practice layer");
            }
            if (std::abs (p.effectiveDspParameterValue ("bypass")) > 1.0e-4f)
                errors.add (label + " A: bypass not overridden to 0 in practice layer");

            const float answerGiven = m.sessionKnobValue;
            earcore::submitCurrentAnswer (m.refs(), progress, 44100.0, fam, hooks);
            if (! m.session.isFeedback() || std::abs (m.session.answerValue() - answerGiven) > 1.0e-4f)
                errors.add (label + " A: evaluate did not grade sessionKnobValue answer");
            if (std::abs (m.sessionKnobValue - answerGiven) > 1.0e-4f)
                errors.add (label + " A: knob RAM value jumped on submit");

            earcore::applyAuditionSource (m.refs(), EarSound::Source::submittedAnswer, 44100.0, fam, hooks);
            if (std::abs (p.effectiveDspParameterValue (check.parameterID) - m.session.answerValue()) > 1.0e-3f)
                errors.add (label + " A: submittedAnswer DSP read != answerValue");
            checkClean ("submittedAnswer");

            if (round % 3 == 1)
            {
                earcore::retryQuestion (m.refs(), progress, 44100.0, fam, hooks);
                if (m.session.isFeedback())
                    errors.add (label + " A: retry from feedback left feedback phase");
            }

            earcore::advanceToNextRound (m.refs(), progress, 44100.0, fam, hooks);
            if (m.session.isFeedback())
                errors.add (label + " A: advanceToNextRound left feedback phase");
            checkClean ("advanceToNextRound");

            earcore::leaveAndCleanUp (m.refs(), hooks);
            if (p.activePracticeOverrideCount() != 0)
                errors.add (label + " A: leaveAndCleanUp left practice overrides active");
            earcore::advanceToNextRound (m.refs(), progress, 44100.0, fam, hooks);
            checkClean ("advance after cleanup");
        }

        for (int s = 0; s < m.session.numModules(); ++s)
        {
            earcore::selectSkill (m.refs(), s, progress, hooks);
            const auto* def = m.session.current();
            earcore::applyAuditionSource (m.refs(), EarSound::Source::referenceTarget, 44100.0, fam, hooks);
            if (fam == EarPracticeFamily::verb)
            {
                const float expectedRouting = def->check.parameterID == "dryWet" ? 0.0f : beforeParams.at ("routing");
                if (std::abs (p.effectiveDspParameterValue ("routing") - expectedRouting) > 1.0e-4f)
                    errors.add (label + " A: Verb routing override policy wrong for " + def->id);
            }
            earcore::leaveAndCleanUp (m.refs(), hooks);
            checkClean ("skill switch " + juce::String (s));
        }

        for (const auto& kv : beforeParams)
        {
            const float dspNow = p.effectiveDspParameterValue (kv.first);
            if (std::abs (dspNow - kv.second) > 1.0e-4f)
                errors.add (label + " A exit: DSP read of " + kv.first + " is " + juce::String (dspNow)
                            + " expected APVTS " + juce::String (kv.second));
        }

        const auto afterBlock = stateBlock (p);
        if (! (afterBlock == beforeBlock))
            errors.add (label + " A: getStateInformation bytes differ after full training");
    }

    template <typename P>
    void runSafetyAutosaveB (P& p, const std::vector<TrainingModule::Definition>& mods, ModuleProgress& progress,
                             EarPracticeFamily fam, const juce::String& label, double sr, juce::StringArray& errors)
    {
        p.prepareToPlay (sr, 512);
        setDistinctProjectValues (p);
        const auto beforeParams = readParams (p.apvts);
        const auto beforeBlock = stateBlock (p);
        const auto beforeXml = stateXml (p.apvts);
        auto hooks = hooksFor (p);
        Model m;
        m.session.setModules (mods);
        earcore::prepareInitialQuestion (m.refs(), progress, hooks);

        for (int q = 0; q < 3; ++q)
        {
            const auto& check = m.session.current()->check;
            const float projectKnob = p.apvts.getRawParameterValue (check.parameterID)->load();
            const float span = check.maxTarget - check.minTarget;

            float knobVal = check.minTarget + 0.85f * span;
            if (std::abs (knobVal - projectKnob) < 0.2f * span)
                knobVal = check.minTarget + 0.15f * span;

            earcore::knobDragStart (m.refs(), 44100.0, fam, hooks);
            earcore::knobValueChanged (m.refs(), knobVal, 44100.0, fam, hooks);
            if (q == 2)
                earcore::submitCurrentAnswer (m.refs(), progress, 44100.0, fam, hooks);

            if (! m.practiceBaseApplied || p.activePracticeOverrideCount() <= 0)
                errors.add (label + " B: practice overrides not live before autosave");
            if (stateXml (p.apvts) != beforeXml)
                errors.add (label + " B: copyState XML changed mid-training");

            const auto midBlock = stateBlock (p);
            if (! (midBlock == beforeBlock))
                errors.add (label + " B: getStateInformation bytes changed mid-training after "
                            + juce::String (q + 1) + " knob-turned rounds");

            P restored;
            restored.setStateInformation (midBlock.getData(), (int) midBlock.getSize());
            const auto diff = firstParamDiff (beforeParams, readParams (restored.apvts), label + " B restored", 1.0e-3f);
            if (diff.isNotEmpty())
                errors.add (diff);

            const float savedVal = restored.apvts.getRawParameterValue (check.parameterID)->load();
            if (std::abs (savedVal - knobVal) < 0.05f * span && std::abs (knobVal - projectKnob) > 0.2f * span)
                errors.add (label + " B: saved state captured training knob value instead of project value");
        }
    }

    template <typename P>
    void runSafetyKnobSoundC (P& p, const std::vector<TrainingModule::Definition>& mods, ModuleProgress& progress,
                              EarPracticeFamily fam, const juce::String& label, juce::StringArray& errors)
    {
        p.prepareToPlay (48000.0, 512);
        setDistinctProjectValues (p);
        const auto projectParams = readParams (p.apvts);
        const auto beforeBlock = stateBlock (p);
        auto hooks = hooksFor (p);
        Model m;
        m.session.setModules (mods);
        earcore::prepareInitialQuestion (m.refs(), progress, hooks);

        const auto* def = m.session.current();
        const auto& check = def->check;
        const auto checkId = check.parameterID;
        const float projectVal = projectParams.at (checkId);

        if (m.soundState.source != EarSound::Source::none)
            errors.add (label + " C: initial source should be none (sound stopped)");
        if (std::abs (p.effectiveDspParameterValue (checkId) - projectVal) > 1.0e-4f)
            errors.add (label + " C: before sound start check param should read project APVTS value");

        earcore::knobDragStart (m.refs(), 44100.0, fam, hooks);
        const float knobA = check.minTarget + 0.08f * (check.maxTarget - check.minTarget);
        const float knobB = check.minTarget + 0.88f * (check.maxTarget - check.minTarget);
        earcore::knobValueChanged (m.refs(), knobA, 44100.0, fam, hooks);
        if (std::abs (p.effectiveDspParameterValue (checkId) - m.sessionKnobValue) > 1.0e-3f
            || std::abs (m.sessionKnobValue - knobA) > 1.0e-4f)
            errors.add (label + " C: knobNow at knobA DSP read != sessionKnobValue");

        juce::AudioBuffer<float> outA, outB;
        renderCapture (p, outA);
        earcore::knobValueChanged (m.refs(), knobB, 44100.0, fam, hooks);
        if (std::abs (p.effectiveDspParameterValue (checkId) - m.sessionKnobValue) > 1.0e-3f
            || std::abs (m.sessionKnobValue - knobB) > 1.0e-4f)
            errors.add (label + " C: knobNow at knobB DSP read != sessionKnobValue");
        renderCapture (p, outB);
        const float audioDiff = maxDiff (outA, outB);
        if (audioDiff <= 1.0e-4f)
            errors.add (label + " C: processBlock audio did NOT change when knob turned under knobNow (diff="
                        + juce::String (audioDiff) + ")");

        if (std::abs (p.apvts.getRawParameterValue (checkId)->load() - projectVal) > 1.0e-7f)
            errors.add (label + " C: APVTS check parameter changed while knob sounded");

        earcore::applyAuditionSource (m.refs(), EarSound::Source::referenceTarget, 44100.0, fam, hooks);
        if (m.soundState.source != EarSound::Source::referenceTarget
            || std::abs (p.effectiveDspParameterValue (checkId) - m.session.targetValue()) > 1.0e-3f)
            errors.add (label + " C: referenceTarget DSP read != targetValue");
        if (std::abs (m.sessionKnobValue - knobB) > 1.0e-4f)
            errors.add (label + " C: referenceTarget moved RAM knob");

        float knobPhrase = check.minTarget + 0.33f * (check.maxTarget - check.minTarget);
        if (std::abs (knobPhrase - projectVal) < 0.05f * (check.maxTarget - check.minTarget))
            knobPhrase = check.minTarget + 0.61f * (check.maxTarget - check.minTarget);
        earcore::knobValueChanged (m.refs(), knobPhrase, 44100.0, fam, hooks);
        earcore::applyAuditionSource (m.refs(), EarSound::Source::phrase, 44100.0, fam, hooks);
        if (m.soundState.source != EarSound::Source::phrase
            || std::abs (p.effectiveDspParameterValue (checkId) - m.sessionKnobValue) > 1.0e-3f)
            errors.add (label + " C: phrase source did not play sessionKnobValue via override");

        earcore::submitCurrentAnswer (m.refs(), progress, 44100.0, fam, hooks);
        earcore::applyAuditionSource (m.refs(), EarSound::Source::submittedAnswer, 44100.0, fam, hooks);
        if (std::abs (p.effectiveDspParameterValue (checkId) - m.session.answerValue()) > 1.0e-3f)
            errors.add (label + " C: submittedAnswer DSP read != session.answerValue");
        if (std::abs (m.sessionKnobValue - m.session.answerValue()) > 1.0e-4f)
            errors.add (label + " C: knob RAM drifted from answerValue");

        if (std::abs (p.apvts.getRawParameterValue (checkId)->load() - projectVal) > 1.0e-7f)
            errors.add (label + " C: APVTS check parameter changed over full audition cycle");

        earcore::leaveAndCleanUp (m.refs(), hooks);
        if (std::abs (p.effectiveDspParameterValue (checkId) - projectVal) > 1.0e-4f)
            errors.add (label + " C: after leaveAndCleanUp check param did not return to project APVTS");
        if (! (stateBlock (p) == beforeBlock))
            errors.add (label + " C: getStateInformation changed after knob/audition cycle");
    }

    template <typename P>
    void runSafetyPresetD (P& p, const std::vector<TrainingModule::Definition>& mods, ModuleProgress& progress,
                           EarPracticeFamily fam, const juce::String& label, juce::StringArray& errors)
    {
        p.prepareToPlay (48000.0, 512);
        setDistinctProjectValues (p);
        const auto initialParams = readParams (p.apvts);
        auto hooks = hooksFor (p);
        Model m;
        m.session.setModules (mods);
        earcore::prepareInitialQuestion (m.refs(), progress, hooks);

        for (int r = 0; r < 3; ++r)
        {
            earcore::knobDragStart (m.refs(), 44100.0, fam, hooks);
            earcore::knobValueChanged (m.refs(),
                                       m.session.current()->check.minTarget
                                           + 0.2f * (m.session.current()->check.maxTarget - m.session.current()->check.minTarget),
                                       44100.0, fam, hooks);
            earcore::submitCurrentAnswer (m.refs(), progress, 44100.0, fam, hooks);
            earcore::advanceToNextRound (m.refs(), progress, 44100.0, fam, hooks);
        }

        P presetSrc;
        for (auto* param : presetSrc.getParameters ())
            if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (param))
                param->setValueNotifyingHost (rp->convertTo0to1 ((float) rp->getNormalisableRange().convertFrom0to1 (0.29f)));
        const auto presetBlock = stateBlock (presetSrc);
        p.setStateInformation (presetBlock.getData(), (int) presetBlock.getSize());

        auto* paramA = p.apvts.getParameter ("threshold");
        if (paramA == nullptr) paramA = p.apvts.getParameter (m.session.current()->check.parameterID);
        auto* paramB = p.apvts.getParameter ("makeup");
        if (paramB == nullptr) paramB = p.apvts.getParameter ("dryWet");
        const float extA = paramA != nullptr ? paramA->convertFrom0to1 (0.61f) : 0.0f;
        const float extB = paramB != nullptr ? paramB->convertFrom0to1 (0.42f) : 0.0f;
        if (paramA != nullptr) paramA->setValueNotifyingHost (paramA->convertTo0to1 (extA));
        if (paramB != nullptr) paramB->setValueNotifyingHost (paramB->convertTo0to1 (extB));

        const auto expectedExternalParams = readParams (p.apvts);
        bool differsFromInitial = false;
        for (const auto& kv : expectedExternalParams)
            if (std::abs (kv.second - initialParams.at (kv.first)) > 1.0e-4f)
                differsFromInitial = true;
        if (! differsFromInitial)
            errors.add (label + " D: test setup external preset did not change parameters");

        earcore::knobDragStart (m.refs(), 44100.0, fam, hooks);
        earcore::knobValueChanged (m.refs(), m.session.current()->check.maxTarget * 0.8f, 44100.0, fam, hooks);
        earcore::applyAuditionSource (m.refs(), EarSound::Source::referenceTarget, 44100.0, fam, hooks);
        earcore::applyAuditionSource (m.refs(), EarSound::Source::submittedAnswer, 44100.0, fam, hooks);
        earcore::leaveAndCleanUp (m.refs(), hooks);

        const auto diff = firstParamDiff (expectedExternalParams, readParams (p.apvts), label + " D after exit");
        if (diff.isNotEmpty())
            errors.add (diff);
        if (p.activePracticeOverrideCount() != 0)
            errors.add (label + " D: practice overrides left active after exit");
    }
}


class TrainingModuleTest : public juce::UnitTest
{
public:
    TrainingModuleTest() : juce::UnitTest ("TrainingModule") {}

    void runTest() override
    {
        using namespace TrainingModule;

        beginTest ("the band narrows as the tier rises, and stops there");
        {
            Check check;
            check.toleranceAtTierOne = 0.6f;
            check.toleranceAtTopTier = 0.18f;

            const auto first = toleranceForTier (check, 1);
            const auto middle = toleranceForTier (check, 2);
            const auto top = toleranceForTier (check, numTiers);

            expectWithinAbsoluteError (first, 0.6f, 0.001f);
            expectWithinAbsoluteError (top, 0.18f, 0.001f);
            expect (middle < first && middle > top);

            // Out-of-range tiers clamp rather than extrapolating into a
            // band nobody could hit.
            expectWithinAbsoluteError (toleranceForTier (check, 0), first, 0.001f);
            expectWithinAbsoluteError (toleranceForTier (check, 99), top, 0.001f);
        }

        beginTest ("a proportional band is the same slack at every value");
        {
            // The whole reason attack is not graded in milliseconds. A 35%
            // band must accept 4.05 ms against 3 ms and 405 ms against
            // 300 ms, and reject the same overshoot doubled, at both ends.
            Check check;
            check.unit = Unit::proportion;
            check.toleranceAtTierOne = 0.35f;
            check.toleranceAtTopTier = 0.35f;

            expect (passes (check, 3.0f, 3.0f * 1.3f, 1));
            expect (passes (check, 300.0f, 300.0f * 1.3f, 1));
            expect (! passes (check, 3.0f, 3.0f * 1.6f, 1));
            expect (! passes (check, 300.0f, 300.0f * 1.6f, 1));

            // And symmetric: undershooting by the same ratio is the same
            // mistake as overshooting by it.
            expectWithinAbsoluteError (errorFor (check, 100.0f, 200.0f),
                                        errorFor (check, 100.0f, 50.0f), 0.0001f);
        }

        beginTest ("a decibel band is a fixed distance, not a ratio");
        {
            Check check;
            check.unit = Unit::decibels;
            check.toleranceAtTierOne = 2.0f;
            check.toleranceAtTopTier = 2.0f;

            expect (passes (check, -18.0f, -19.5f, 1));
            expect (! passes (check, -18.0f, -21.0f, 1));

            // Negative targets are ordinary here - a threshold is usually
            // one - and must not be treated as a broken ratio.
            expect (passes (check, -40.0f, -38.5f, 1));
        }

        beginTest ("an octave band tracks frequency the way hearing does");
        {
            Check check;
            check.unit = Unit::octaves;
            check.toleranceAtTierOne = 0.5f;
            check.toleranceAtTopTier = 0.5f;

            expect (passes (check, 200.0f, 260.0f, 1));
            expect (passes (check, 6400.0f, 8320.0f, 1));   // the same ratio, eight octaves up
            expect (! passes (check, 200.0f, 400.0f, 1));
        }

        beginTest ("quality is 1 dead on and 0 at the edge");
        {
            Check check;
            check.unit = Unit::decibels;
            check.toleranceAtTierOne = 4.0f;
            check.toleranceAtTopTier = 4.0f;

            expectWithinAbsoluteError (quality (check, -12.0f, -12.0f, 1), 1.0f, 0.001f);
            expectWithinAbsoluteError (quality (check, -12.0f, -14.0f, 1), 0.5f, 0.001f);
            expectEquals (quality (check, -12.0f, -16.0f, 1), 0.0f);

            // Well past the band it stays at zero rather than going
            // negative, so a bonus computed from it can never subtract.
            expectEquals (quality (check, -12.0f, -40.0f, 1), 0.0f);
        }

        beginTest ("a choice check is exact, and its tier changes nothing");
        {
            Check check;
            check.unit = Unit::choice;
            check.toleranceAtTierOne = 0.5f;
            check.toleranceAtTopTier = 0.01f;

            expect (passes (check, 2.0f, 2.0f, 1));
            expect (passes (check, 2.0f, 2.0f, numTiers));
            expect (! passes (check, 2.0f, 3.0f, 1));
            expect (! passes (check, 2.0f, 3.0f, numTiers));
        }

        beginTest ("a zero target under a ratio unit fails rather than blowing up");
        {
            // A module defined with a span starting at zero and a
            // proportional unit is a definition error. It must produce a
            // miss, not an infinity that silently poisons a score.
            Check check;
            check.unit = Unit::proportion;
            check.toleranceAtTierOne = 0.5f;
            check.toleranceAtTopTier = 0.5f;

            expect (! passes (check, 0.0f, 1.0f, 1));
            expectEquals (quality (check, 0.0f, 1.0f, 1), 0.0f);
        }

        beginTest ("drawn targets stay inside the span and honour quantising");
        {
            Check check;
            check.minTarget = 5.0f;
            check.maxTarget = 500.0f;
            check.drawLogarithmically = true;
            check.quantiseTo = 0.5f;

            juce::Random random (1234);
            auto sawSmall = false;
            auto sawLarge = false;

            for (int i = 0; i < 400; ++i)
            {
                const auto value = drawTarget (check, random);

                expect (value >= check.minTarget - 0.001f && value <= check.maxTarget + 0.001f);
                expectWithinAbsoluteError (value - std::round (value / 0.5f) * 0.5f, 0.0f, 0.001f);

                sawSmall = sawSmall || value < 50.0f;
                sawLarge = sawLarge || value > 200.0f;
            }

            // A log draw over 5..500 must actually reach both ends; a
            // uniform draw would put almost nothing below 50.
            expect (sawSmall, "log draw never produced a small target");
            expect (sawLarge, "log draw never produced a large target");
        }

        beginTest ("the same seed draws the same round");
        {
            Check check;
            check.minTarget = 1.0f;
            check.maxTarget = 100.0f;

            juce::Random a (77), b (77);
            expectEquals (drawTarget (check, a), drawTarget (check, b));
        }

        beginTest ("EarSession draws in-range targets, grades knob answers and keeps demo progress separate");
        {
            juce::PropertiesFile::Options options;
            options.applicationName = "EarTrainerTests";
            options.filenameSuffix = "settings";
            options.folderName = "EarTrainerTests_EarSession_"
                                 + juce::String (juce::Random::getSystemRandom ().nextInt (1000000));
            options.getDefaultFile ().deleteFile ();

            {
                juce::PropertiesFile props (options);
                ModuleProgress progress (props);

                std::vector<Definition> defs;
                {
                    Definition d;
                    d.id = "test.freq";
                    d.check.parameterID = "freq";
                    d.check.minTarget = 50.0f;
                    d.check.maxTarget = 500.0f;
                    d.check.drawLogarithmically = true;
                    d.check.unit = Unit::octaves;
                    d.check.toleranceAtTierOne = 0.5f;
                    d.check.toleranceAtTopTier = 0.1f;
                    defs.push_back (d);
                }
                {
                    Definition choiceDef;
                    choiceDef.id = "test.choice";
                    choiceDef.check.parameterID = "type";
                    choiceDef.check.unit = Unit::choice;
                    defs.push_back (choiceDef);
                }
                {
                    Definition walkDef;
                    walkDef.id = "test.walk";
                    walkDef.check.parameterID = "";
                    defs.push_back (walkDef);
                }

                EarSession session;
                session.setModules (defs);
                expectEquals (session.numModules (), 1, "choice and checkless definitions must be filtered out");

                EarSession sessionB;
                sessionB.setModules (defs);
                session.setSeed (42);
                sessionB.setSeed (42);
                session.beginQuestion (progress);
                sessionB.beginQuestion (progress);
                expectEquals (session.targetValue (), sessionB.targetValue (), "same seed draws the same hidden target");

                const auto key = session.progressKey ();
                expect (key.startsWith ("ear.") && key != "test.freq");
                expectEquals (EarSession::progressKeyFor ("test.freq"), juce::String ("ear.test.freq"));

                for (int i = 0; i < 200; ++i)
                {
                    session.beginQuestion (progress);
                    expect (session.targetValue () >= 50.0f && session.targetValue () <= 500.0f);
                }

                const auto initialLevel = progress.get (key).level;
                for (int pass = 0; pass < ModuleProgress::stepUpAfter; ++pass)
                {
                    session.beginQuestion (progress);
                    session.retrySameTarget (progress);
                    const auto beforeTarget = session.targetValue ();
                    const bool ok = session.evaluate (progress, beforeTarget);
                    expect (ok && session.lastPassedResult () && session.isFeedback ());
                    expectEquals (session.targetValue (), beforeTarget);
                }

                const auto stateAfterStreak = progress.get (key);
                expectEquals (stateAfterStreak.level, initialLevel + 1, "three passes in a row move one step harder");
                expect (stateAfterStreak.bestLevel >= stateAfterStreak.level);
                expectEquals (progress.get ("test.freq").attempts, 0, "raw demo module attempts must stay untouched");
                expect (! progress.isDone ("test.freq"), "Ear attempt must not mark the demo module done");

                session.beginQuestion (progress);
                const auto t = session.targetValue ();
                const auto lvl = session.level ();
                float missAnswer = t;
                for (int step = 0; step <= 100; ++step)
                {
                    const auto candidate = 50.0f + (450.0f * (float) step / 100.0f);
                    if (! TrainingModule::passesAtLevel (session.current ()->check, t, candidate, lvl))
                    {
                        missAnswer = candidate;
                        break;
                    }
                }

                expect (! TrainingModule::passesAtLevel (session.current ()->check, t, missAnswer, lvl),
                        "expected a findable out-of-band answer in the target span");
                const auto bestBefore = progress.get (key).bestLevel;
                session.retrySameTarget (progress);
                expectEquals (session.targetValue (), t);
                session.evaluate (progress, missAnswer);
                expect (! session.lastPassedResult ());
                expectEquals (progress.get (key).bestLevel, bestBefore, "bestLevel must not drop on a miss");
            }

            options.getDefaultFile ().deleteFile ();
        }

        const auto makeTuningDefs = [] (int count, const juce::String& prefix)
        {
            std::vector<Definition> defs;
            for (int i = 0; i < count; ++i)
            {
                Definition d;
                d.id = prefix + "." + juce::String (i);
                d.check.parameterID = "param" + juce::String (i);
                d.check.unit = Unit::octaves;
                d.check.minTarget = 50.0f;
                d.check.maxTarget = 5000.0f;
                defs.push_back (d);
            }
            return defs;
        };

        const auto makeMapOptions = [] (const juce::String& tag)
        {
            juce::PropertiesFile::Options options;
            options.applicationName = "EarTrainerTests";
            options.filenameSuffix = "settings";
            options.folderName = "EarTrainerTests_EarMap_" + tag + "_"
                                 + juce::String (juce::Random::getSystemRandom ().nextInt (1000000));
            options.getDefaultFile ().deleteFile ();
            return options;
        };

        beginTest ("EarProgress smart review ranks attempted misses by real pass rate");
        {
            const auto options = makeMapOptions ("review");
            {
                juce::PropertiesFile props (options);
                ModuleProgress progress (props);
                EarSession session;
                session.setModules (makeTuningDefs (4, "map.rev"));

                expectEquals (session.numModules (), 4);

                auto pick = EarProgress::recommend (session, progress);
                expect (pick.reason == EarProgress::Reason::startUntried);
                expectEquals (pick.index, 0);

                const auto k0 = EarProgress::keyAt (session, 0);
                const auto k1 = EarProgress::keyAt (session, 1);
                progress.recordAttempt (k0, true);
                progress.recordAttempt (k0, true);

                pick = EarProgress::recommend (session, progress);
                expect (pick.reason == EarProgress::Reason::startUntried,
                        "with no misses on attempted skills, first untried skill is next");
                expectEquals (pick.index, 1);

                for (const bool passed : { false, true, false, true })
                    progress.recordAttempt (k1, passed);

                pick = EarProgress::recommend (session, progress);
                expect (pick.reason == EarProgress::Reason::reviewMisses);
                expectEquals (pick.index, 1);
                const auto st1 = progress.get (k1);
                expectEquals (st1.passes, 2);
                expectEquals (st1.attempts, 4);
                expectEquals (EarProgress::accuracyPercent (st1.passes, st1.attempts), 50);

                for (int i = 0; i < 4; ++i)
                    progress.recordAttempt (k0, false);

                pick = EarProgress::recommend (session, progress);
                expect (pick.reason == EarProgress::Reason::reviewMisses);
                expectEquals (pick.index, 0, "2/6 (33%) should beat 2/4 (50%) for smart review");

                const auto k3 = EarProgress::keyAt (session, 3);
                progress.recordAttempt (k3, false);
                progress.recordAttempt (k3, false);
                progress.recordAttempt (k3, true);

                pick = EarProgress::recommend (session, progress);
                expectEquals (pick.index, 0, "exact 1/3 tie is decided deterministically");

                expectEquals (progress.get ("map.rev.0").attempts, 0, "demo module progress stays untouched");
                expect (! progress.isDone ("map.rev.0"));

                const auto totals = EarProgress::totalsFor (session, progress);
                expectEquals (totals.skills, 4);
                expectEquals (totals.attempted, 3);
                expectEquals (totals.attempts, 6 + 4 + 3);
                expectEquals (totals.passes, 2 + 2 + 1);
            }
            options.getDefaultFile ().deleteFile ();
        }

        beginTest ("EarProgress climb and top-step fallbacks follow real ModuleProgress levels");
        {
            const auto options = makeMapOptions ("climb");
            {
                juce::PropertiesFile props (options);
                ModuleProgress progress (props);
                EarSession session;
                session.setModules (makeTuningDefs (2, "map.cl"));

                const auto k0 = EarProgress::keyAt (session, 0);
                const auto k1 = EarProgress::keyAt (session, 1);

                progress.recordAttempt (k0, true);
                for (int i = 0; i < 4; ++i)
                    progress.recordAttempt (k1, true);

                expectEquals (progress.get (k1).level, 2);
                expectEquals (progress.get (k0).level, 1);

                auto pick = EarProgress::recommend (session, progress);
                expect (pick.reason == EarProgress::Reason::climbClean);
                expectEquals (pick.index, 0);

                for (int i = 0; i < 3; ++i)
                    progress.recordAttempt (k0, true);
                expectEquals (progress.get (k0).level, 2);

                pick = EarProgress::recommend (session, progress);
                expect (pick.reason == EarProgress::Reason::climbClean && pick.index == 0);

                for (int i = 0; i < 40; ++i)
                {
                    progress.recordAttempt (k0, true);
                    progress.recordAttempt (k1, true);
                }

                expectEquals (progress.get (k0).level, ModuleProgress::maxLevel);
                expectEquals (progress.get (k1).level, ModuleProgress::maxLevel);

                pick = EarProgress::recommend (session, progress);
                expect (pick.reason == EarProgress::Reason::allAtTop);
                expect (pick.index == 0 || pick.index == 1);

                const auto totals = EarProgress::totalsFor (session, progress);
                expectEquals (totals.atTop, 2);
                expectEquals (totals.attempted, 2);
                expectEquals (totals.passes, totals.attempts);
                expectEquals (EarProgress::accuracyPercent (totals.passes, totals.attempts), 100);
            }
            options.getDefaultFile ().deleteFile ();
        }

        beginTest ("EarSound starts honestly stopped, never a lit My setting indicator");
        {
            EarSound::State st;
            expect (st.source == EarSound::Source::none);
            expect (! st.bedPlaying);
            expect (! EarSound::dotLit (st.source), "no lit dot before the user starts a sound");
            expect (EarSound::highlightedButton (st.source) == EarSound::Highlight::none);
            const auto startKey = juce::String (EarSound::statusKey (st.source));
            expectEquals (startKey, juce::String ("ear.sound.stopped"));
            expect (startKey != "ear.mySetting" && startKey != "ear.sound.nowMine",
                    "STEP1/STEP2 showed My setting at question start when nothing was playing");

            st.source = EarSound::Source::knobNow;
            st.bedPlaying = true;
            const auto stopAct = st.apply (EarSound::Source::none);
            expect (stopAct.stopBed && stopAct.clearParamOverride);
            expect (! st.bedPlaying && st.source == EarSound::Source::none);
        }

        beginTest ("EarSound button transitions bind one source to override, highlight and label");
        {
            EarSound::State st;

            const auto refAct = st.apply (EarSound::Source::referenceTarget);
            expect (st.source == EarSound::Source::referenceTarget);
            expect (refAct.ensureBed && refAct.overrideToTarget && ! refAct.clearParamOverride);
            expect (EarSound::highlightedButton (st.source) == EarSound::Highlight::reference);
            expectEquals (juce::String (EarSound::statusKey (st.source)), juce::String ("ear.sound.nowReference"));

            const auto mineAct = st.apply (EarSound::Source::knobNow);
            expect (mineAct.clearParamOverride && ! mineAct.overrideToTarget);
            expect (EarSound::highlightedButton (st.source) == EarSound::Highlight::mine);
            expectEquals (juce::String (EarSound::statusKey (st.source)), juce::String ("ear.sound.nowMine"));

            const auto subAct = st.apply (EarSound::Source::submittedAnswer);
            expect (subAct.overrideToAnswer);
            expect (EarSound::highlightedButton (st.source) == EarSound::Highlight::mine);

            const auto phAct = st.apply (EarSound::Source::phrase);
            expect (phAct.publishNewPhrase && phAct.clearParamOverride);
            expect (EarSound::highlightedButton (st.source) == EarSound::Highlight::otherPhrase);
            expectEquals (juce::String (EarSound::statusKey (st.source)), juce::String ("ear.sound.nowPhrase"));
            expect (juce::String (EarSound::statusKey (st.source)) != juce::String ("ear.sound.nowMine"),
                    "a new phrase must not be labelled My setting");
        }

        beginTest ("EarSound grading keeps knob on user answer and direction matches knob position");
        {
            const auto options = makeMapOptions ("knob");
            {
                juce::PropertiesFile props (options);
                ModuleProgress progress (props);
                EarSession session;
                session.setModules (makeTuningDefs (1, "map.knob"));
                session.setSeed (42);
                session.beginQuestion (progress);

                const auto target = session.targetValue ();
                const auto& check = session.current ()->check;

                float missAnswer = target * 2.0f;
                for (int i = 1; i <= 50; ++i)
                {
                    const auto candidate = target * (1.0f + (float) i * 0.2f);
                    if (! TrainingModule::passesAtLevel (check, target, candidate, session.level ()))
                    {
                        missAnswer = candidate;
                        break;
                    }
                }

                session.evaluate (progress, missAnswer);
                expect (session.isFeedback () && ! session.lastPassedResult ());

                const auto plan = EarSound::planSubmit (missAnswer, session.targetValue ());
                expectWithinAbsoluteError (plan.knobValueAfter, missAnswer, 0.0001f);
                expect (std::abs (plan.knobValueAfter - plan.targetForAudition) > 0.01f,
                        "knob must stay on user answer and never jump to target");

                EarSound::State st;
                const auto afterAct = st.apply (EarSound::Source::referenceTarget);
                expect (afterAct.overrideToTarget && st.source == EarSound::Source::referenceTarget);
            }
            options.getDefaultFile ().deleteFile ();

            Check freq;
            freq.unit = Unit::octaves;
            freq.minTarget = 50.0f;
            freq.maxTarget = 10000.0f;
            freq.toleranceAtTierOne = 1.0f;
            freq.toleranceAtTopTier = 0.2f;

            expect (EarSound::turnDirection (freq, 102.0f, 320.0f, 1) == EarSound::TurnDir::left);
            expectEquals (juce::String (EarSound::turnHintKey (freq, 102.0f, 320.0f, 1)), juce::String ("ear.turn.leftFromMine"));

            expect (EarSound::turnDirection (freq, 102.0f, 20.0f, 1) == EarSound::TurnDir::right);
            expectEquals (juce::String (EarSound::turnHintKey (freq, 102.0f, 20.0f, 1)), juce::String ("ear.turn.rightFromMine"));
            expectEquals (juce::String (EarSound::turnHintKey (freq, 102.0f, 42.0f, 1)), juce::String ("ear.turn.closeRightFromMine"));

            expect (EarSound::turnDirection (freq, 102.0f, 102.0f, 1) == EarSound::TurnDir::none);
            expect (EarSound::turnDirection (freq, 102.0f, 120.0f, 1) == EarSound::TurnDir::none);
            expectEquals (juce::String (EarSound::turnHintKey (freq, 102.0f, 120.0f, 1)), juce::String ("ear.passedTitle"));

            Check dB;
            dB.unit = Unit::decibels;
            dB.toleranceAtTierOne = 5.0f;
            dB.toleranceAtTopTier = 2.0f;
            expect (EarSound::turnDirection (dB, -30.0f, -20.0f, 1) == EarSound::TurnDir::left);
            expect (EarSound::turnDirection (dB, -30.0f, -40.0f, 1) == EarSound::TurnDir::right);
        }

        beginTest ("EarSound scalePosition maps linear and logarithmic rulers without leaking target");
        {
            Check lin;
            lin.unit = Unit::rangeFraction;
            lin.minTarget = 0.0f;
            lin.maxTarget = 100.0f;
            lin.drawLogarithmically = false;
            expectWithinAbsoluteError (EarSound::scalePosition (lin, 0.0f), 0.0f, 0.0001f);
            expectWithinAbsoluteError (EarSound::scalePosition (lin, 25.0f), 0.25f, 0.0001f);
            expectWithinAbsoluteError (EarSound::scalePosition (lin, 100.0f), 1.0f, 0.0001f);
            expectWithinAbsoluteError (EarSound::scalePosition (lin, -10.0f), 0.0f, 0.0001f);
            expectWithinAbsoluteError (EarSound::scalePosition (lin, 140.0f), 1.0f, 0.0001f);

            Check logF;
            logF.unit = Unit::octaves;
            logF.minTarget = 100.0f;
            logF.maxTarget = 10000.0f;
            logF.drawLogarithmically = true;
            expectWithinAbsoluteError (EarSound::scalePosition (logF, 1000.0f), 0.5f, 0.0001f);
            expectWithinAbsoluteError (EarSound::scalePosition (logF, 100.0f), 0.0f, 0.0001f);
            expectWithinAbsoluteError (EarSound::scalePosition (logF, 10000.0f), 1.0f, 0.0001f);
        }

        beginTest ("Ear project safety A: APVTS values, state XML and getStateInformation identical after full Ear training cycles");
        {
            using namespace ear_safety_test;
            juce::StringArray errors;

            for (int kind = 0; kind < 3; ++kind)
            {
                const auto opts = tempOptions ("SafetyA");
                {
                    juce::PropertiesFile props (opts);
                    ModuleProgress progress (props);
                    const EarPracticeFamily fam = kind == 0 ? EarPracticeFamily::comp
                                                    : kind == 1 ? EarPracticeFamily::eq : EarPracticeFamily::verb;
                    const juce::String label = kind == 0 ? "Comp" : kind == 1 ? "EQ" : "Verb";

                    if (kind == 0)
                    {
                        LearnerCompProcessor p;
                        p.prepareToPlay (48000.0, 512);
                        runSafetyCycleA (p, CompressorModules::all (), progress, fam, label, errors);
                    }
                    else if (kind == 1)
                    {
                        LearnerEQProcessor p;
                        p.prepareToPlay (48000.0, 512);
                        runSafetyCycleA (p, EQModules::all (), progress, fam, label, errors);
                    }
                    else
                    {
                        LearnerVerbProcessor p;
                        p.prepareToPlay (48000.0, 512);
                        runSafetyCycleA (p, ReverbModules::all (), progress, fam, label, errors);
                    }
                }
                removeTempFile (opts);
            }

            expect (errors.isEmpty(), errors.joinIntoString ("\n"));
        }

        beginTest ("Ear project safety B: mid-training autosave getStateInformation restores pure project state in a fresh processor");
        {
            using namespace ear_safety_test;
            juce::StringArray errors;

            for (const double sr : { 44100.0, 48000.0 })
                for (int kind = 0; kind < 3; ++kind)
                {
                    const auto opts = tempOptions ("SafetyB");
                    {
                        juce::PropertiesFile props (opts);
                        ModuleProgress progress (props);
                        const EarPracticeFamily fam = kind == 0 ? EarPracticeFamily::comp
                                                        : kind == 1 ? EarPracticeFamily::eq : EarPracticeFamily::verb;
                        const juce::String label = (kind == 0 ? "Comp" : kind == 1 ? "EQ" : "Verb")
                                                   + juce::String (" @") + juce::String ((int) sr) + "Hz";

                        if (kind == 0)
                        {
                            LearnerCompProcessor p;
                            runSafetyAutosaveB (p, CompressorModules::all (), progress, fam, label, sr, errors);
                        }
                        else if (kind == 1)
                        {
                            LearnerEQProcessor p;
                            runSafetyAutosaveB (p, EQModules::all (), progress, fam, label, sr, errors);
                        }
                        else
                        {
                            LearnerVerbProcessor p;
                            runSafetyAutosaveB (p, ReverbModules::all (), progress, fam, label, sr, errors);
                        }
                    }
                    removeTempFile (opts);
                }

            expect (errors.isEmpty(), errors.joinIntoString ("\n"));
        }

        beginTest ("Ear project safety C: DSP parameter reads follow knob override, reference target and submitted answer while APVTS stays fixed");
        {
            using namespace ear_safety_test;
            juce::StringArray errors;

            for (int kind = 0; kind < 3; ++kind)
            {
                const auto opts = tempOptions ("SafetyC");
                {
                    juce::PropertiesFile props (opts);
                    ModuleProgress progress (props);
                    const EarPracticeFamily fam = kind == 0 ? EarPracticeFamily::comp
                                                    : kind == 1 ? EarPracticeFamily::eq : EarPracticeFamily::verb;
                    const juce::String label = kind == 0 ? "Comp" : kind == 1 ? "EQ" : "Verb";

                    if (kind == 0)
                    {
                        LearnerCompProcessor p;
                        runSafetyKnobSoundC (p, CompressorModules::all (), progress, fam, label, errors);
                    }
                    else if (kind == 1)
                    {
                        LearnerEQProcessor p;
                        runSafetyKnobSoundC (p, EQModules::all (), progress, fam, label, errors);
                    }
                    else
                    {
                        LearnerVerbProcessor p;
                        runSafetyKnobSoundC (p, ReverbModules::all (), progress, fam, label, errors);
                    }
                }
                removeTempFile (opts);
            }

            expect (errors.isEmpty(), errors.joinIntoString ("\n"));
        }

        beginTest ("Ear project safety D: external host preset/parameter changes during Ear survive exit without stale snapshot restore");
        {
            using namespace ear_safety_test;
            juce::StringArray errors;

            for (int kind = 0; kind < 3; ++kind)
            {
                const auto opts = tempOptions ("SafetyD");
                {
                    juce::PropertiesFile props (opts);
                    ModuleProgress progress (props);
                    const EarPracticeFamily fam = kind == 0 ? EarPracticeFamily::comp
                                                    : kind == 1 ? EarPracticeFamily::eq : EarPracticeFamily::verb;
                    const juce::String label = kind == 0 ? "Comp" : kind == 1 ? "EQ" : "Verb";

                    if (kind == 0)
                    {
                        LearnerCompProcessor p;
                        runSafetyPresetD (p, CompressorModules::all (), progress, fam, label, errors);
                    }
                    else if (kind == 1)
                    {
                        LearnerEQProcessor p;
                        runSafetyPresetD (p, EQModules::all (), progress, fam, label, errors);
                    }
                    else
                    {
                        LearnerVerbProcessor p;
                        runSafetyPresetD (p, ReverbModules::all (), progress, fam, label, errors);
                    }
                }
                removeTempFile (opts);
            }

            expect (errors.isEmpty(), errors.joinIntoString ("\n"));
        }

        beginTest ("PracticeOverrideLayer priority over APVTS, single checkOverride above layer, and clean clear");
        {
            PracticeOverrideLayer layer;
            std::atomic<float> a { 1.0f }, b { 2.0f }, c { 3.0f };

            expectEquals (layer.valueFor (&a), 1.0f, "empty layer reads APVTS raw value");
            expectEquals (layer.valueFor (&b), 2.0f);

            PracticeOverrideLayer::Entry e1[] = { { &a, 11.0f }, { &b, 22.0f } };
            layer.publish (e1, 2);
            expectEquals (layer.activeCount(), 2);
            expectEquals (layer.valueFor (&a), 11.0f);
            expectEquals (layer.valueFor (&b), 22.0f);
            expectEquals (layer.valueFor (&c), 3.0f, "unlisted parameter still reads APVTS raw value");

            PracticeOverrideLayer::Entry e2[] = { { &a, 7.5f } };
            layer.publish (e2, 1);
            expectEquals (layer.valueFor (&a), 7.5f);
            expectEquals (layer.valueFor (&b), 2.0f, "second publish must not leave stale first-publish slots alive");
            expectEquals (layer.activeCount(), 1);

            layer.clear();
            expectEquals (layer.activeCount(), 0);
            expectEquals (layer.valueFor (&a), 1.0f);
            expectEquals (layer.valueFor (&b), 2.0f);

            LearnerCompProcessor comp;
            comp.setPracticeParameterOverrides ({ { "threshold", -3.0f }, { "ratio", 9.0f } });
            expectWithinAbsoluteError (comp.effectiveDspParameterValue ("threshold"), -3.0f, 1.0e-4f);
            expectWithinAbsoluteError (comp.effectiveDspParameterValue ("ratio"), 9.0f, 1.0e-4f);
            const auto apvtsThresh = comp.apvts.getRawParameterValue ("threshold")->load();
            expect (std::abs (apvtsThresh - (-3.0f)) > 0.01f, "practice override never wrote into APVTS");

            comp.setCheckOverride ("threshold", -21.0f);
            expectWithinAbsoluteError (comp.effectiveDspParameterValue ("threshold"), -21.0f, 1.0e-4f,
                                       "single checkOverride wins over practice layer");
            comp.clearCheckOverride();
            expectWithinAbsoluteError (comp.effectiveDspParameterValue ("threshold"), -3.0f, 1.0e-4f,
                                       "clearing single override falls back to practice layer");
            comp.clearPracticeParameterOverrides();
            expectWithinAbsoluteError (comp.effectiveDspParameterValue ("threshold"), apvtsThresh, 1.0e-6f,
                                       "clearing practice layer returns exact APVTS value");
        }

        beginTest ("PracticeAudioSource resets read phase on new published bed only, and pill/line helpers agree");
        {
            using namespace EarSound;
            expect (! line1UsesPassKey (false, true));
            expect (line1UsesPassKey (true, true));
            expect (! line1UsesPassKey (true, false));
            expect (! pillShowsNewBand (false, 4, 4));
            expect (! pillShowsNewBand (true, 3, 3));
            expect (pillShowsNewBand (true, 3, 4), "level stepped up after grading: pill marks new step");
            expect (pillShowsNewBand (true, 4, 3), "level stepped down after miss: pill marks new step");

            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("abcTrain-ear-phase-test-"
                                                   + juce::String (juce::Random::getSystemRandom().nextInt (100000000)));
            folder.createDirectory();
            {
                juce::PropertiesFile::Options options;
                options.applicationName = "EarPhaseSourceTest";
                options.filenameSuffix = ".settings";
                options.folderName = folder.getFullPathName();
                options.storageFormat = juce::PropertiesFile::storeAsXML;
                juce::PropertiesFile properties (options);
                ReferenceAudioLibrary library (properties);
                PracticeAudioSource source (library);
                source.prepare (44100.0);

                constexpr int clipLen = 3000;
                juce::AudioBuffer<float> bedA (2, clipLen);
                for (int i = 0; i < clipLen; ++i)
                {
                    const float v = (float) (i % 997) * 0.001f;
                    bedA.setSample (0, i, v);
                    bedA.setSample (1, i, v);
                }
                source.publishOverrideBuffer (std::move (bedA));

                juce::AudioBuffer<float> out (2, 128);
                for (int b = 0; b < 20; ++b)
                    { out.clear (); source.fillBlock (out); }   // 20*128 = 2560 samples consumed -> gain 1.0, pos = 2560

                // Same buffer, next block continues at position 2560 (modulo clipLen).
                { out.clear (); source.fillBlock (out); }
                int expectedPos = 2560;
                for (int s = 0; s < 128; ++s)
                {
                    const float want = (float) (((expectedPos + s) % clipLen) % 997) * 0.001f;
                    expectWithinAbsoluteError (out.getSample (0, s), want, 2.0e-5f,
                                               "same published bed keeps continuous phase without reset");
                }

                juce::AudioBuffer<float> bedB (2, clipLen);
                for (int i = 0; i < clipLen; ++i)
                {
                    const float v = 0.5f + (float) (i % 997) * 0.0005f;
                    bedB.setSample (0, i, v);
                    bedB.setSample (1, i, v);
                }
                source.publishOverrideBuffer (std::move (bedB));
                { out.clear (); source.fillBlock (out); }
                for (int s = 0; s < 128; ++s)
                {
                    const float want = 0.5f + (float) (s % 997) * 0.0005f;
                    expectWithinAbsoluteError (out.getSample (0, s), want, 2.0e-5f,
                                               "newly published phrase starts from sample 0, not previous loop position");
                }

                source.clearOverrideBuffer();
                bool lastFillResult = true;
                for (int b = 0; b < 15; ++b)
                {
                    juce::AudioBuffer<float> silentBuf (2, 512);
                    silentBuf.clear();
                    lastFillResult = source.fillBlock (silentBuf);
                }
                expect (! lastFillResult, "after clearOverrideBuffer and fade-out the practice source stops playing");
            }
            folder.deleteRecursively();
        }
    }
};

static TrainingModuleTest trainingModuleTest;
