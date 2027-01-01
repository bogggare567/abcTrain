#pragma once

#include "shared/learning/TrainingModule.h"
#include "shared/learning/ModuleProgress.h"
#include <cmath>
#include <vector>

// Pure state of one "Ear" round on top of TrainingModule and ModuleProgress.
//
// No Component, no APVTS, no audio calls: the view owns knob and sound side
// effects and passes the knob's value into evaluate(). Progress is stored
// under "ear.<moduleId>" keys so recording hearing attempts never marks the
// old demo module done through ModuleProgress::isDone().
class EarSession
{
public:
    enum class Phase { tuning, feedback };

    static juce::String progressKeyFor (const juce::String& moduleId)
    {
        return "ear." + moduleId;
    }

    static bool isTuningCheck (const TrainingModule::Definition& d)
    {
        return d.check.parameterID.isNotEmpty() && d.check.unit != TrainingModule::Unit::choice;
    }

    static float neutralValueFor (const TrainingModule::Check& check) noexcept
    {
        return check.drawLogarithmically && check.minTarget > 0.0f
                   ? std::sqrt (check.minTarget * check.maxTarget)
                   : (check.minTarget + check.maxTarget) * 0.5f;
    }

    void setModules (const std::vector<TrainingModule::Definition>& definitions)
    {
        modules.clear();

        for (const auto& d : definitions)
            if (isTuningCheck (d))
                modules.push_back (d);

        index = 0;
    }

    int numModules() const noexcept { return (int) modules.size(); }

    int moduleIndex() const noexcept { return index; }

    const TrainingModule::Definition* moduleAt (int i) const noexcept
    {
        return juce::isPositiveAndBelow (i, (int) modules.size()) ? &modules[(size_t) i] : nullptr;
    }

    const TrainingModule::Definition* current() const noexcept { return moduleAt (index); }

    bool selectModule (int newIndex, ModuleProgress& progress)
    {
        if (! juce::isPositiveAndBelow (newIndex, (int) modules.size()))
            return false;

        index = newIndex;
        return beginQuestion (progress);
    }

    void setSeed (int seed) { random.setSeed (seed); }

    juce::String progressKey() const
    {
        const auto* def = current();
        return def != nullptr ? progressKeyFor (def->id) : juce::String ("ear.none");
    }

    bool beginQuestion (ModuleProgress& progress)
    {
        const auto* def = current();
        if (def == nullptr)
            return false;

        target = TrainingModule::drawTarget (def->check, random);
        levelValue = progress.get (progressKey()).level;
        answer = 0.0f;
        levelBeforeValue = levelValue;
        lastPassed = false;
        lastOutcome = ModuleProgress::Outcome {};
        lastOutcome.after = progress.get (progressKey());
        phase = Phase::tuning;
        return true;
    }

    bool retrySameTarget (ModuleProgress& progress)
    {
        const auto* def = current();
        if (def == nullptr)
            return false;

        levelValue = progress.get (progressKey()).level;
        answer = 0.0f;
        lastOutcome.after = progress.get (progressKey());
        phase = Phase::tuning;
        return true;
    }

    bool evaluate (ModuleProgress& progress, float knobValue)
    {
        const auto* def = current();
        if (def == nullptr || phase == Phase::feedback)
            return false;

        answer = knobValue;
        levelBeforeValue = levelValue;
        lastPassed = TrainingModule::passesAtLevel (def->check, target, knobValue, levelValue);
        lastOutcome = progress.recordAttempt (progressKey(), lastPassed);
        phase = Phase::feedback;
        return true;
    }

    bool isFeedback() const noexcept { return phase == Phase::feedback; }
    Phase currentPhase() const noexcept { return phase; }
    float targetValue() const noexcept { return target; }
    float answerValue() const noexcept { return answer; }
    int level() const noexcept { return levelValue; }
    int levelBefore() const noexcept { return levelBeforeValue; }
    bool lastPassedResult() const noexcept { return lastPassed; }
    const ModuleProgress::Outcome& outcome() const noexcept { return lastOutcome; }

private:
    std::vector<TrainingModule::Definition> modules;
    int index = 0;
    Phase phase = Phase::tuning;
    float target = 0.0f;
    float answer = 0.0f;
    int levelValue = 1;
    int levelBeforeValue = 1;
    bool lastPassed = false;
    ModuleProgress::Outcome lastOutcome {};
    juce::Random random;
};

namespace EarProgress
{
    struct Totals
    {
        int skills = 0;
        int attempted = 0;
        int atTop = 0;
        int attempts = 0;
        int passes = 0;
    };

    enum class Reason { reviewMisses, startUntried, climbClean, allAtTop };

    struct Pick
    {
        int index = 0;
        Reason reason = Reason::startUntried;
    };

    inline juce::String keyAt (const EarSession& session, int index)
    {
        const auto* def = session.moduleAt (index);
        return def != nullptr ? EarSession::progressKeyFor (def->id) : juce::String();
    }

    inline int accuracyPercent (int passes, int attempts) noexcept
    {
        if (attempts <= 0)
            return 0;

        return (int) std::lround (100.0 * (double) passes / (double) attempts);
    }

    inline Totals totalsFor (const EarSession& session, const ModuleProgress& progress)
    {
        Totals t;
        const auto n = session.numModules();
        t.skills = n;

        for (int i = 0; i < n; ++i)
        {
            const auto st = progress.get (keyAt (session, i));
            t.attempts += st.attempts;
            t.passes += st.passes;
            t.attempted += st.attempts > 0 ? 1 : 0;
            t.atTop += st.level >= ModuleProgress::maxLevel ? 1 : 0;
        }

        return t;
    }

    inline Pick recommend (const EarSession& session, const ModuleProgress& progress)
    {
        const auto n = session.numModules();
        if (n <= 0)
            return {};

        int reviewBest = -1;
        for (int i = 0; i < n; ++i)
        {
            const auto st = progress.get (keyAt (session, i));
            if (st.attempts <= 0 || st.passes >= st.attempts)
                continue;

            if (reviewBest < 0)
            {
                reviewBest = i;
                continue;
            }

            const auto bestSt = progress.get (keyAt (session, reviewBest));
            const auto lhs = (juce::int64) st.passes * (juce::int64) bestSt.attempts;
            const auto rhs = (juce::int64) bestSt.passes * (juce::int64) st.attempts;

            if (lhs < rhs || (lhs == rhs && (st.level < bestSt.level
                                            || (st.level == bestSt.level && i < reviewBest))))
                reviewBest = i;
        }

        if (reviewBest >= 0)
            return { reviewBest, Reason::reviewMisses };

        for (int i = 0; i < n; ++i)
            if (progress.get (keyAt (session, i)).attempts == 0)
                return { i, Reason::startUntried };

        int lowest = 0;
        for (int i = 1; i < n; ++i)
            if (progress.get (keyAt (session, i)).level < progress.get (keyAt (session, lowest)).level)
                lowest = i;

        if (progress.get (keyAt (session, lowest)).level < ModuleProgress::maxLevel)
            return { lowest, Reason::climbClean };

        return { juce::jlimit (0, n - 1, session.moduleIndex()), Reason::allAtTop };
    }
}

namespace EarSound
{
    enum class Source { none, referenceTarget, knobNow, submittedAnswer, phrase };
    enum class Highlight { none, reference, mine, otherPhrase };
    enum class TurnDir { left, right, none };

    struct Action
    {
        bool clearParamOverride = false;
        bool overrideToTarget = false;
        bool overrideToAnswer = false;
        bool ensureBed = false;
        bool publishNewPhrase = false;
        bool stopBed = false;
    };

    struct State
    {
        Source source = Source::none;
        bool bedPlaying = false;

        void resetStopped() noexcept
        {
            source = Source::none;
            bedPlaying = false;
        }

        Action apply (Source next) noexcept
        {
            Action a;
            source = next;

            switch (next)
            {
                case Source::none:
                    a.clearParamOverride = true;
                    a.stopBed = bedPlaying;
                    bedPlaying = false;
                    break;

                case Source::referenceTarget:
                    a.ensureBed = true;
                    a.overrideToTarget = true;
                    bedPlaying = true;
                    break;

                case Source::knobNow:
                    a.ensureBed = true;
                    a.clearParamOverride = true;
                    bedPlaying = true;
                    break;

                case Source::submittedAnswer:
                    a.ensureBed = true;
                    a.overrideToAnswer = true;
                    bedPlaying = true;
                    break;

                case Source::phrase:
                    a.ensureBed = true;
                    a.publishNewPhrase = true;
                    a.clearParamOverride = true;
                    bedPlaying = true;
                    break;
            }

            return a;
        }
    };

    struct SubmitPlan
    {
        float knobValueAfter = 0.0f;
        float targetForAudition = 0.0f;
    };

    inline SubmitPlan planSubmit (float userKnobValue, float targetValue) noexcept
    {
        return { userKnobValue, targetValue };
    }

    // In feedback the ladder already displays out.after.level; if grading moved
    // the step (up on 3rd pass, down on miss), the pill explicitly says "now
    // {{tol}}" for that new level while line 1 states "band was {{tol}}" of the
    // level that actually graded the answer (session.level()). When level did
    // not change, both pill and line 1 show the exact same band number.
    inline bool pillShowsNewBand (bool isFeedback, int sessionLevel, int progressLevel) noexcept
    {
        return isFeedback && sessionLevel != progressLevel;
    }

    inline bool line1UsesPassKey (bool isFeedback, bool passed) noexcept
    {
        return isFeedback && passed;
    }

    inline bool dotLit (Source s) noexcept
    {
        return s != Source::none;
    }

    inline Highlight highlightedButton (Source s) noexcept
    {
        switch (s)
        {
            case Source::referenceTarget: return Highlight::reference;
            case Source::knobNow:
            case Source::submittedAnswer: return Highlight::mine;
            case Source::phrase:          return Highlight::otherPhrase;
            case Source::none:            break;
        }

        return Highlight::none;
    }

    inline const char* statusKey (Source s) noexcept
    {
        switch (s)
        {
            case Source::none:            return "ear.sound.stopped";
            case Source::referenceTarget: return "ear.sound.nowReference";
            case Source::knobNow:
            case Source::submittedAnswer: return "ear.sound.nowMine";
            case Source::phrase:          return "ear.sound.nowPhrase";
        }

        return "ear.sound.stopped";
    }

    inline TurnDir turnDirection (const TrainingModule::Check& check, float target, float knobValue, int level) noexcept
    {
        if (TrainingModule::passesAtLevel (check, target, knobValue, level))
            return TurnDir::none;

        return knobValue > target ? TurnDir::left : TurnDir::right;
    }

    inline const char* turnHintKey (const TrainingModule::Check& check, float target, float knobValue, int level) noexcept
    {
        const auto dir = turnDirection (check, target, knobValue, level);
        if (dir == TurnDir::none)
            return "ear.passedTitle";

        const auto r = TrainingModule::readout (check, target, knobValue, level);
        const auto close = std::abs (r.signedError) <= std::abs (r.tolerance) * 1.4f;

        if (dir == TurnDir::left)
            return close ? "ear.turn.closeLeftFromMine" : "ear.turn.leftFromMine";
        return close ? "ear.turn.closeRightFromMine" : "ear.turn.rightFromMine";
    }

    inline float scalePosition (const TrainingModule::Check& check, float v) noexcept
    {
        const auto lo = check.minTarget;
        const auto hi = check.maxTarget;
        if (hi <= lo)
            return 0.5f;

        float t = 0.0f;
        if (check.drawLogarithmically && lo > 0.0f && v > 0.0f)
            t = std::log (v / lo) / std::log (hi / lo);
        else
            t = (v - lo) / (hi - lo);

        return juce::jlimit (0.0f, 1.0f, t);
    }
}
