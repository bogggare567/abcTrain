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
