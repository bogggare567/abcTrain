#include <juce_core/juce_core.h>
#include "../LearnerVerb/Source/PluginProcessor.h"
#include "TestUtils.h"
#include "../LearnerVerb/Source/RoomView.h"
#include "../LearnerVerb/Source/ReverbModules.h"
#include "shared/learning/EarSession.h"
#include "shared/learning/EarPracticeCore.h"
#include "shared/learning/ModuleProgress.h"
#include "shared/audio/LessonAudioBed.h"
#include <set>
#include <cmath>
#include <vector>

// Reverb has no clean closed-form target the way LearnerComp's compression
// math does, so these are behavioral/smoke tests: does a tail persist
// after the input stops, does dryWet = 0 give a pure passthrough, does
// every type produce sound without crashing, does applyPreset set what
// it claims to.
class LearnerVerbTest : public juce::UnitTest
{
public:
    LearnerVerbTest() : juce::UnitTest ("LearnerVerb", "Plugins") {}

    void runTest() override
    {
        beginTest ("reverb tail persists after the input signal stops");
        {
            constexpr double sampleRate = 44100.0;
            constexpr int burstSamples = 1000;
            constexpr int silenceSamples = 4000;
            constexpr int totalSamples = burstSamples + silenceSamples;

            LearnerVerbProcessor processor;
            processor.prepareToPlay (sampleRate, totalSamples);

            processor.apvts.getRawParameterValue (LearnerVerbProcessor::typeParamId)->store (1.0f); // Hall
            processor.apvts.getRawParameterValue (LearnerVerbProcessor::decayParamId)->store (3.0f);
            processor.apvts.getRawParameterValue (LearnerVerbProcessor::dryWetParamId)->store (100.0f);

            juce::AudioBuffer<float> buffer (2, totalSamples);
            buffer.clear();

            juce::Random random;
            for (int i = 0; i < burstSamples; ++i)
            {
                const auto sample = random.nextFloat() * 2.0f - 1.0f;
                buffer.setSample (0, i, sample);
                buffer.setSample (1, i, sample);
            }

            juce::MidiBuffer midi;
            processor.processBlock (buffer, midi);

            // Right after the burst ends, the reverb tail should still be
            // audible - a dry passthrough would be silent here.
            const auto tailPeak = buffer.getMagnitude (0, burstSamples, 1000);
            expect (tailPeak > 0.001f);
        }

        beginTest ("dryWet = 0 gives a pure dry passthrough");
        {
            constexpr double sampleRate = 44100.0;
            constexpr int numSamples = 512;

            LearnerVerbProcessor processor;

            // Before prepare: the mix glides (ADR 037), and prepare is where
            // it starts from the stored value rather than gliding to it.
            processor.apvts.getRawParameterValue (LearnerVerbProcessor::dryWetParamId)->store (0.0f);
            processor.prepareToPlay (sampleRate, numSamples);

            const auto input = TestUtils::generateSineBuffer (1000.0f, sampleRate, numSamples, 2, 0.5f);
            auto buffer = input;
            juce::MidiBuffer midi;
            processor.processBlock (buffer, midi);

            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < numSamples; ++i)
                    expectWithinAbsoluteError (buffer.getSample (ch, i), input.getSample (ch, i), 1.0e-4f);
        }

        beginTest ("every reverb type produces sound without crashing");
        {
            constexpr double sampleRate = 44100.0;
            constexpr int numSamples = 2048;

            for (int typeIndex = 0; typeIndex < 4; ++typeIndex)
            {
                LearnerVerbProcessor processor;
                processor.prepareToPlay (sampleRate, numSamples);
                processor.apvts.getRawParameterValue (LearnerVerbProcessor::typeParamId)->store ((float) typeIndex);
                processor.apvts.getRawParameterValue (LearnerVerbProcessor::dryWetParamId)->store (100.0f);

                auto buffer = TestUtils::generateSineBuffer (500.0f, sampleRate, numSamples, 2, 0.8f);
                juce::MidiBuffer midi;
                processor.processBlock (buffer, midi);

                const auto peak = buffer.getMagnitude (0, 0, numSamples);
                expect (peak > 0.0f);
            }
        }

        beginTest ("applying a preset sets all of its parameter values");
        {
            LearnerVerbProcessor processor;
            processor.prepareToPlay (44100.0, 512);

            processor.applyPreset (2); // "Small Room"

            expectEquals ((int) processor.apvts.getRawParameterValue (LearnerVerbProcessor::typeParamId)->load(), 0);
            expectWithinAbsoluteError (
                processor.apvts.getRawParameterValue (LearnerVerbProcessor::decayParamId)->load(), 0.6f, 0.05f);
            expectWithinAbsoluteError (
                processor.apvts.getRawParameterValue (LearnerVerbProcessor::preDelayParamId)->load(), 10.0f, 0.5f);
            expectWithinAbsoluteError (
                processor.apvts.getRawParameterValue (LearnerVerbProcessor::dryWetParamId)->load(), 20.0f, 0.5f);
        }

        beginTest ("bypass forces a pure dry passthrough regardless of Dry/Wet");
        {
            constexpr double sampleRate = 44100.0;
            constexpr int numSamples = 512;

            LearnerVerbProcessor processor;
            processor.prepareToPlay (sampleRate, numSamples);

            // Dry/Wet stays at 100% wet - bypass should still force an exact
            // dry passthrough, and un-bypassing should restore this 100%
            // rather than leaving Dry/Wet clobbered at 0.
            processor.apvts.getRawParameterValue (LearnerVerbProcessor::dryWetParamId)->store (100.0f);
            processor.apvts.getRawParameterValue (LearnerVerbProcessor::bypassParamId)->store (1.0f);

            const auto input = TestUtils::generateSineBuffer (1000.0f, sampleRate, numSamples, 2, 0.5f);
            auto buffer = input;
            juce::MidiBuffer midi;
            // Bypass crossfades over 20 ms rather than stepping (ADR 037);
            // once it has, the passthrough is exact.
            for (int warmUp = 0; warmUp < 4; ++warmUp)
            {
                auto settle = TestUtils::generateSineBuffer (1000.0f, sampleRate, 512, 2, 0.5f);
                processor.processBlock (settle, midi);
            }

            processor.processBlock (buffer, midi);

            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < numSamples; ++i)
                    expectWithinAbsoluteError (buffer.getSample (ch, i), input.getSample (ch, i), 1.0e-6f);

            expectEquals (processor.apvts.getRawParameterValue (LearnerVerbProcessor::dryWetParamId)->load(), 100.0f);
        }

        beginTest ("an out-of-range preset index is ignored, not a crash");
        {
            LearnerVerbProcessor processor;
            processor.prepareToPlay (44100.0, 512);

            const auto decayBefore = processor.apvts.getRawParameterValue (LearnerVerbProcessor::decayParamId)->load();
            processor.applyPreset (99);
            processor.applyPreset (-1);

            expectEquals (processor.apvts.getRawParameterValue (LearnerVerbProcessor::decayParamId)->load(), decayBefore);
        }

        beginTest ("the room's geometry gives the pre-delay the knob asks for");
        {
            // RoomView places the source so that the first reflection off
            // the walls or ceiling arrives Pre-delay after the direct
            // sound. Where the room can make that gap, it must.
            RoomView room;

            for (const auto type : { 0, 1 })
                for (const auto size : { 0.2f, 0.5f, 0.9f })
                    for (const auto ms : { 2.0f, 8.0f, 15.0f })
                    {
                        room.setRoom (type, size, ms, 0.4f);

                        if (! room.isPreDelayBeyondRoom())
                            expectWithinAbsoluteError (room.getGeometricPreDelayMs(), ms, 1.5f,
                                                       "type " + juce::String (type) + " size " + juce::String (size));
                    }

            // And a knob beyond what the walls can give is said, not faked.
            room.setRoom (0, 0.0f, 240.0f, 0.4f);
            expect (room.isPreDelayBeyondRoom());
        }

        beginTest ("Send in a DAW: wet only - the dry impulse does not come out, the tail does");
        {
            constexpr double rate = 44100.0;
            constexpr int n = 16384;
            LearnerVerbProcessor p;
            p.prepareToPlay (rate, n);
            p.apvts.getRawParameterValue (LearnerVerbProcessor::routingParamId)->store ((float) LearnerVerbProcessor::send);
            p.apvts.getRawParameterValue (LearnerVerbProcessor::dryWetParamId)->store (20.0f);
            p.apvts.getRawParameterValue (LearnerVerbProcessor::preDelayParamId)->store (30.0f);
            p.prepareToPlay (rate, n);   // settle the smoothed levels on the new routing

            juce::AudioBuffer<float> b (2, n);
            b.clear();
            b.setSample (0, 0, 1.0f); b.setSample (1, 0, 1.0f);
            juce::MidiBuffer midi;
            p.processBlock (b, midi);

            expect (std::abs (b.getSample (0, 0)) < 0.05f, "dry impulse leaked: " + juce::String (b.getSample (0, 0)));
            expect (b.getMagnitude (0, 2000, n - 2000) > 0.001f, "no tail");
        }

        beginTest ("Send in the app's Studio: the dry track stays at unity, Mix is the return level");
        {
            constexpr double rate = 44100.0;
            constexpr int n = 16384;
            LearnerVerbProcessor p;
            p.setSimulatesSendBus (true);
            p.apvts.getRawParameterValue (LearnerVerbProcessor::routingParamId)->store ((float) LearnerVerbProcessor::send);
            p.apvts.getRawParameterValue (LearnerVerbProcessor::dryWetParamId)->store (20.0f);
            p.apvts.getRawParameterValue (LearnerVerbProcessor::preDelayParamId)->store (30.0f);
            p.prepareToPlay (rate, n);

            juce::AudioBuffer<float> b (2, n);
            b.clear();
            b.setSample (0, 0, 1.0f); b.setSample (1, 0, 1.0f);
            juce::MidiBuffer midi;
            p.processBlock (b, midi);

            expectWithinAbsoluteError (b.getSample (0, 0), 1.0f, 0.02f);
            expect (b.getMagnitude (0, 2000, n - 2000) > 0.0005f, "no tail");
        }
    beginTest ("verb.preDelayVocal definition is a vocal tuning check with 5..120 ms log targets and 1 ms quantising");
    {
        const auto allVerb = ReverbModules::all ();
        const TrainingModule::Definition* found = nullptr;
        for (const auto& d : allVerb)
            if (d.id == "verb.preDelayVocal")
                found = &d;
        expect (found != nullptr, "new module is present at the end of ReverbModules::all()");

        const auto& def = *found;
        expectEquals (def.check.parameterID, juce::String ("preDelay"));
        expect (def.check.bed == TrainingModule::Bed::vocal, "uses live embedded vocal bed");
        expect (def.check.unit == TrainingModule::Unit::proportion);
        expect (EarSession::isTuningCheck (def), "accepted by EarSession tuning filter");
        expectEquals (def.check.minTarget, 5.0f);
        expectEquals (def.check.maxTarget, 120.0f);
        expect (def.check.drawLogarithmically);
        expectEquals (def.check.quantiseTo, 1.0f);
        expectEquals (def.check.toleranceAtTierOne, 0.7f);
        expectEquals (def.check.toleranceAtTopTier, 0.22f);
        expect (def.demoSteps.size () >= 1 && ! def.demoSteps[0].targetParameters.empty (),
                "demoSteps[0] provides base room parameters for practice base");

        // Base room parameters come from demoSteps[0] into the non-parametric layer,
        // never into APVTS, and exclude the checked preDelay itself.
        const auto base = earcore::buildPracticeBase (def, EarPracticeFamily::verb);
        bool hasPreDelay = false, hasDryWet50 = false, hasBypass0 = false, hasRouting = false;
        for (const auto& kv : base)
        {
            if (kv.first == "preDelay") hasPreDelay = true;
            if (kv.first == "dryWet") { hasDryWet50 = std::abs (kv.second - 50.0f) < 1.0e-4f; }
            if (kv.first == "bypass") { hasBypass0 = std::abs (kv.second) < 1.0e-4f; }
            if (kv.first == "routing") hasRouting = true;
        }
        expect (! hasPreDelay, "checked preDelay excluded from base layer (supplied by knob/target override)");
        expect (hasDryWet50 && hasBypass0, "base layer carries room dryWet 50 and bypass 0");
        expect (! hasRouting, "routing is not forced for preDelay skill - project routing kept");
        expect (base.size () <= (size_t) PracticeOverrideLayer::maxOverrides, "base fits fixed practice layer");

        juce::Random rng (20270101);
        std::set<float> seenTargets;
        for (int i = 0; i < 2000; ++i)
        {
            const auto t = TrainingModule::drawTarget (def.check, rng);
            expect (t >= 5.0f - 1.0e-4f && t <= 120.0f + 1.0e-4f, "target inside 5..120 ms");
            expect (std::abs (t - std::round (t)) < 1.0e-4f, "target quantised to 1 ms");
            seenTargets.insert (t);
        }
        expect (seenTargets.size () >= 80, "at least 80 distinct integer ms targets drawn from 116");
        expect (std::abs (EarSession::neutralValueFor (def.check) - std::sqrt (600.0f)) < 1.0e-3f);
    }

    beginTest ("verb.preDelayVocal EarSession progress writes only ear.verb.preDelayVocal and leaves verb.preDelay keys untouched");
    {
        juce::PropertiesFile::Options options;
        options.applicationName = "EarTrainerTests";
        options.filenameSuffix = "settings";
        options.folderName = "EarTrainerTests_PreDelayVocal_"
                             + juce::String (juce::Random::getSystemRandom ().nextInt (1000000));
        options.getDefaultFile ().deleteFile ();

        {
            juce::PropertiesFile props (options);
            ModuleProgress progress (props);

            expectEquals (progress.get ("verb.preDelay").attempts, 0);
            expect (! progress.isDone ("verb.preDelay"), "old demo module starts not done");
            expectEquals (progress.get ("ear.verb.preDelay").attempts, 0);
            const auto legacyDemoBefore = progress.get ("verb.preDelay");
            const auto legacyEarBefore = progress.get ("ear.verb.preDelay");

            EarSession session;
            session.setModules (ReverbModules::all ());
            expectEquals (session.numModules (), 7, "Verb Ear now has 7 tuning skills");
            int newIdx = -1;
            for (int i = 0; i < session.numModules (); ++i)
                if (session.moduleAt (i)->id == "verb.preDelayVocal")
                    newIdx = i;
            expectEquals (newIdx, 6, "appended last - existing 6 skill indices unchanged");
            expect (newIdx >= 0);
            expect (session.selectModule (newIdx, progress));

            for (int round = 0; round < 12; ++round)
            {
                session.beginQuestion (progress);
                const auto target = session.targetValue ();
                const auto answer = (round % 3 != 2) ? target : juce::jmin (250.0f, target * 1.9f + 8.0f);
                expect (session.evaluate (progress, answer));
                expect (session.isFeedback ());
            }

            const auto newSt = progress.get ("ear.verb.preDelayVocal");
            expectEquals (newSt.attempts, 12);
            const auto legacyDemoAfter = progress.get ("verb.preDelay");
            const auto legacyEarAfter = progress.get ("ear.verb.preDelay");
            expectEquals (legacyDemoAfter.attempts, legacyDemoBefore.attempts, "old demo attempts still zero");
            expectEquals (legacyDemoAfter.level, legacyDemoBefore.level, "old demo level still 1");
            expectEquals (legacyEarAfter.attempts, legacyEarBefore.attempts, "old ear.preDelay attempts still zero");
            expect (! progress.isDone ("verb.preDelay"),
                    "playing new skill did NOT mark old verb.preDelay module done");
        }

        options.getDefaultFile ().deleteFile ();
        options.getDefaultFile ().getParentDirectory ().deleteRecursively ();
    }

    beginTest ("verb.preDelayVocal ten-step tolerance ladder and acceptRange match specification and are knob-reachable");
    {
        const auto* def = [&]() -> const TrainingModule::Definition*
        {
            for (const auto& d : ReverbModules::all ())
                if (d.id == "verb.preDelayVocal")
                    return &d;
            return nullptr;
        }();
        expect (def != nullptr);

        // Exact ladder values from geometric(0.7 -> 0.22) in TrainingModule.cpp / F spec table.
        const float expectedTol[10] = { 0.7f, 0.615524f, 0.541243f, 0.475926f, 0.418492f,
                                        0.367988f, 0.32358f, 0.28453f, 0.250193f, 0.22f };
        for (int i = 0; i < 10; ++i)
            expectWithinAbsoluteError (TrainingModule::toleranceForLevel (def->check, i + 1),
                                       expectedTol[i], 2.0e-5f, "toleranceForLevel matches 10-step ladder table");

        for (int level = 1; level <= 10; ++level)
        {
            const auto tol = TrainingModule::toleranceForLevel (def->check, level);
            const auto r = TrainingModule::readout (def->check, 0.0f, 0.0f, level);
            expect (r.percent, "proportion tolerance displays as percent");
            expect (std::abs (r.tolerance - tol * 100.0f) < 1.0e-3f);

            for (const float target : { 5.0f, 24.5f, 40.0f, 80.0f, 120.0f })
            {
                const auto band = TrainingModule::acceptRange (def->check, target, level);
                const auto expectedStart = target / (1.0f + tol);
                const auto expectedEnd = target * (1.0f + tol);
                expect (std::abs (band.getStart () - expectedStart) < 1.0e-3f);
                expect (std::abs (band.getEnd () - expectedEnd) < 1.0e-3f);
                expect (band.getStart () >= 0.0f && band.getEnd () <= 250.0f,
                        "entire accept band lies inside physical knob range 0..250 ms");

                expect (TrainingModule::passesAtLevel (def->check, target, target, level));
                expect (! TrainingModule::passesAtLevel (def->check, target, expectedEnd * 1.02f, level));
            }
        }

        float prevTol = TrainingModule::toleranceForLevel (def->check, 1);
        for (int level = 2; level <= 10; ++level)
        {
            const auto t = TrainingModule::toleranceForLevel (def->check, level);
            expect (t < prevTol, "each step narrows tolerance");
            prevTol = t;
        }
    }

    beginTest ("verb.preDelayVocal live vocal material non-empty, unclipped, right length at 44100/48000 and alternates phrases");
    {
        for (const double sr : { 44100.0, 48000.0 })
            for (const int seed : { 100, 101, 100, 101 })
            {
                const auto v = LessonAudioBed::render (TrainingModule::Bed::vocal, sr, seed);
                expectEquals (v.getNumChannels (), 2);
                expectWithinAbsoluteError (v.getNumSamples () / sr, 9.1, 0.3);
                expect (v.getRMSLevel (0, 0, v.getNumSamples ()) > 0.02f, "vocal bed is not silent");
                expect (v.getMagnitude (0, 0, v.getNumSamples ()) <= 0.52f, "vocal bed peak normalised, never clips");
            }

        const auto n44 = LessonAudioBed::render (TrainingModule::Bed::vocal, 44100.0, 100).getNumSamples ();
        const auto n48 = LessonAudioBed::render (TrainingModule::Bed::vocal, 48000.0, 100).getNumSamples ();
        expect (std::abs ((double) n48 - (double) n44 * (48000.0 / 44100.0)) < 6.0,
                "decodeVocal resamples to requested SR so durations in ms stay equal");

        const auto a = LessonAudioBed::render (TrainingModule::Bed::vocal, 48000.0, 100);
        const auto b = LessonAudioBed::render (TrainingModule::Bed::vocal, 48000.0, 101);
        expect (a.getNumSamples () != b.getNumSamples () || std::abs (a.getSample (0, 20000) - b.getSample (0, 20000)) > 1.0e-7f,
                "two phrases are genuinely different embedded recordings");

        juce::PropertiesFile::Options options;
        options.applicationName = "EarTrainerTests";
        options.filenameSuffix = "settings";
        options.folderName = "EarTrainerTests_PreDelayVocalMaterial_"
                             + juce::String (juce::Random::getSystemRandom ().nextInt (100000000));
        options.storageFormat = juce::PropertiesFile::storeAsXML;

        {
            juce::PropertiesFile props (options);
            ModuleProgress progress (props);
            LearnerVerbProcessor p;
            // In a real DAW the host calls setRateAndBufferSizeDetails before prepareToPlay;
            // that also updates AudioProcessor::getSampleRate() which liveSampleRate reads.
            p.setRateAndBufferSizeDetails (48000.0, 512);
            p.prepareToPlay (48000.0, 512);   // host runs at 48 kHz even though card default fallback is 44.1 kHz

            struct RoundState
            {
                EarSession session;
                EarSound::State soundState;
                float knob = 0.0f;
                bool baseApplied = false;
                bool bedLive = false;
                double lastSr = 0.0;
                int bedSeed = 1234;
                int bedCounter = 0;
                earcore::StateRefs refs()
                {
                    return { session, soundState, knob, baseApplied, bedLive, lastSr, bedSeed, bedCounter };
                }
            } st;

            double recordedSr = 0.0;
            int recordedSeed = -1;
            int publishCount = 0;
            earcore::SoundHooks hooks;
            hooks.setPracticeParams = [&p] (const std::vector<std::pair<juce::String, float>>& l)
            { p.setPracticeParameterOverrides (l); };
            hooks.clearPracticeParams = [&p] { p.clearPracticeParameterOverrides(); };
            hooks.setCheckOverride = [&p] (const juce::String& id, float v) { p.setCheckOverride (id, v); };
            hooks.clearCheckOverride = [&p] { p.clearCheckOverride(); };
            hooks.publishBed = [&p, &recordedSr, &recordedSeed, &publishCount] (TrainingModule::Bed bed, double sr, int seed)
            {
                recordedSr = sr;
                recordedSeed = seed;
                ++publishCount;
                p.getPracticeSource ().publishOverrideBuffer (LessonAudioBed::render (bed, sr, seed));
            };
            hooks.clearBed = [&p] { p.getPracticeSource ().clearOverrideBuffer (); };
            hooks.liveSampleRate = [&p] { return p.getSampleRate (); };
            hooks.setWidgetKnobSilently = [] (float v) { return v; };

            st.session.setModules (ReverbModules::all ());
            for (int i = 0; i < st.session.numModules (); ++i)
                if (st.session.moduleAt (i)->id == "verb.preDelayVocal")
                    st.session.selectModule (i, progress);

            int lastParity = -1;
            juce::Random rng (424242);
            for (int step = 0; step < 300; ++step)
            {
                const int op = rng.nextInt (4);
                const int prevSeed = st.bedSeed;
                bool phraseExpectedNew = false;

                if (op == 0)
                {
                    earcore::prepareInitialQuestion (st.refs (), progress, hooks);
                    phraseExpectedNew = true;
                }
                else if (op == 1)
                {
                    earcore::advanceToNextRound (st.refs (), progress, 44100.0, EarPracticeFamily::verb, hooks);
                    phraseExpectedNew = true;
                }
                else if (op == 2)
                {
                    earcore::applyAuditionSource (st.refs (), EarSound::Source::phrase, 44100.0, EarPracticeFamily::verb, hooks);
                    phraseExpectedNew = true;
                }
                else
                {
                    earcore::retryQuestion (st.refs (), progress, 44100.0, EarPracticeFamily::verb, hooks);
                }

                if (phraseExpectedNew)
                {
                    const int par = st.bedSeed % 2;
                    if (lastParity >= 0 && par == lastParity)
                    {
                        expect (false, "each new round / new phrase must alternate vocal-live-01 vs vocal-live-02");
                        break;
                    }
                    lastParity = par;
                }
                else if (st.bedSeed != prevSeed)
                {
                    expect (false, "retry on same question must keep the same phrase seed");
                    break;
                }

                if (st.bedLive && std::abs (recordedSr - 48000.0) > 1.0e-6)
                {
                    expect (false, "bed rendered at live host SR 48000, not stale editor-constructor SR");
                    break;
                }
            }

            expect (publishCount > 0, "bed was actually published across 300 mixed steps");

            // The published practice buffer actually feeds audio into the processor source.
            earcore::prepareInitialQuestion (st.refs (), progress, hooks);
            earcore::applyAuditionSource (st.refs (), EarSound::Source::referenceTarget, 44100.0, EarPracticeFamily::verb, hooks);
            expect (st.bedLive && recordedSeed == st.bedSeed);
            juce::AudioBuffer<float> srcBuf (2, 512);
            bool played = false;
            float maxMag = 0.0f;
            for (int bIdx = 0; bIdx < 40; ++bIdx)
            {
                srcBuf.clear ();
                played = p.getPracticeSource ().fillBlock (srcBuf);
                if (bIdx >= 20)
                    maxMag = juce::jmax (maxMag, srcBuf.getMagnitude (0, 0, srcBuf.getNumSamples ()));
            }
            expect (played, "practice override buffer plays");
            expect (maxMag > 0.05f,
                    "published vocal bed audio is non-silent across a 0.2 s window at processor practice source");

            earcore::leaveAndCleanUp (st.refs (), hooks);
            expect (! st.bedLive && ! st.baseApplied && p.activePracticeOverrideCount () == 0);
        }

        options.getDefaultFile ().deleteFile ();
        options.getDefaultFile ().getParentDirectory ().deleteRecursively ();
    }

    beginTest ("verb.preDelayVocal practiceOverrides preDelay shifts reverb tail by expected ms at 44100 and 48000 without APVTS writes");
    {
        for (const double sr : { 44100.0, 48000.0 })
        {
            LearnerVerbProcessor p;
            p.apvts.getRawParameterValue (LearnerVerbProcessor::routingParamId)->store (1.0f); // send: wet only at output
            p.apvts.getRawParameterValue ("dryWet")->store (50.0f);
            p.apvts.getRawParameterValue ("preDelay")->store (50.0f);  // project APVTS preDelay = 50 ms
            p.apvts.getRawParameterValue ("bypass")->store (0.0f);
            p.apvts.getRawParameterValue ("type")->store (1.0f);
            p.apvts.getRawParameterValue ("decay")->store (2.2f);
            p.apvts.getRawParameterValue ("size")->store (70.0f);
            p.apvts.getRawParameterValue ("damping")->store (40.0f);
            p.apvts.getRawParameterValue ("width")->store (100.0f);
            p.prepareToPlay (sr, 512);

            juce::MemoryBlock beforeState;
            p.getStateInformation (beforeState);

            auto measureForOverride = [&] (float preDelayMs, float& onsetMs, float& centroidMs)
            {
                p.prepareToPlay (sr, 512);   // fresh engine + buffers, preDelay layer re-applied below
                // Supply preDelay ONLY through the non-parametric practice layer (no setCheckOverride):
                // proves practiceOverridesLayer itself drives real processBlock DSP.
                p.setPracticeParameterOverrides ({
                    { "type", 1.0f }, { "decay", 2.2f }, { "preDelay", preDelayMs },
                    { "size", 70.0f }, { "damping", 40.0f }, { "width", 100.0f },
                    { "dryWet", 50.0f }, { "bypass", 0.0f }
                });
                expectWithinAbsoluteError (p.effectiveDspParameterValue ("preDelay"), preDelayMs, 1.0e-3f,
                                           "DSP valueOf reads preDelay from practiceOverrides layer");

                juce::MidiBuffer midi;
                juce::AudioBuffer<float> blk (2, 512);
                const int settleBlocks = (int) std::ceil (0.4 * sr / 512.0);   // >> 80 ms preDelay glide + 30 ms mix glide
                for (int b = 0; b < settleBlocks; ++b)
                {
                    blk.clear ();
                    p.processBlock (blk, midi);
                }

                const int captureN = (int) (sr * 3.0);
                std::vector<float> mag;
                mag.reserve ((size_t) captureN + 1024);
                bool first = true;
                while ((int) mag.size () < captureN)
                {
                    blk.clear ();
                    if (first)
                    {
                        for (int i = 0; i < 16; ++i)
                        {
                            blk.setSample (0, i, 1.0f);
                            blk.setSample (1, i, 1.0f);
                        }
                        first = false;
                    }
                    p.processBlock (blk, midi);
                    for (int i = 0; i < 512; ++i)
                        mag.push_back (std::abs (blk.getSample (0, i)) + std::abs (blk.getSample (1, i)));
                }

                float total = 0.0f, weighted = 0.0, onset = -1.0f;
                for (size_t i = 0; i < mag.size (); ++i)
                {
                    total += mag[i];
                    weighted += (double) i * (double) mag[i];
                    if (onset < 0.0f && mag[i] > 0.004f)
                        onset = (float) i;
                }
                expect (total > 0.5f, "reverb wet tail non-silent under practice layer override");
                expect (onset >= 0.0f, "wet onset found above threshold");
                onsetMs = (onset >= 0.0f ? onset : 0.0f) * 1000.0f / (float) sr;
                centroidMs = (total > 0.0f ? (float) (weighted / (double) total) : 0.0f) * 1000.0f / (float) sr;
            };

            float onset5 = 0.0f, cent5 = 0.0f, onset120 = 0.0f, cent120 = 0.0f;
            measureForOverride (5.0f, onset5, cent5);
            measureForOverride (120.0f, onset120, cent120);

            const float onsetDelta = onset120 - onset5;
            const float centDelta = cent120 - cent5;
            expectWithinAbsoluteError (onsetDelta, 115.0f, 4.0f,
                                       "wet tail onset shift (120 ms - 5 ms) equals 115 ms at host SR");
            expectWithinAbsoluteError (centDelta, 115.0f, 4.0f,
                                       "wet tail energy/time centroid shift equals 115 ms at host SR");

            p.clearPracticeParameterOverrides ();
            expectWithinAbsoluteError (p.effectiveDspParameterValue ("preDelay"), 50.0f, 1.0e-4f,
                                       "after clearPracticeParameterOverrides DSP reads APVTS 50 ms again");
            expectWithinAbsoluteError (p.apvts.getRawParameterValue ("preDelay")->load (), 50.0f, 0.0f,
                                       "APVTS preDelay stayed 50 ms all along");

            juce::MemoryBlock afterState;
            p.getStateInformation (afterState);
            expect (afterState == beforeState, "getStateInformation unchanged by preDelay practice layer");
        }
    }
    }
};

static LearnerVerbTest learnerVerbTest;
