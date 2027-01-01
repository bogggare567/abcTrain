#include <juce_core/juce_core.h>
#include "shared/learning/TrainingModule.h"
#include "shared/learning/ModuleProgress.h"
#include "shared/learning/EarSession.h"

// The grading rules for a module's check, driven directly. Everything here
// is pure, so none of the message-loop concerns in docs/testing-strategy.md
// apply - and the thing worth protecting is exactly the thing a reading
// cannot confirm: that "within 35%" means the same slack at 3 ms and at
// 300 ms, and that it does not quietly mean something else at the top tier.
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
    }
};

static TrainingModuleTest trainingModuleTest;
