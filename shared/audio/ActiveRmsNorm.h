#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <cmath>

// Loudness levelling for the learner's own imported clips (not for the
// calibrated built-in starter/synth material).
//
// RMS is measured only over active samples above -60 dBFS, so quiet
// pauses before or between phrases do not wind the gain up, and very
// short one-shots below EBU R128's 0.4 s window still get a sensible
// level. Gain is capped at +12 dB of lift (silence itself never turns
// up at all: zero active samples means gain 1), and attenuation to the
// target is bounded by a hard peak ceiling strictly below 0.891.
namespace ActiveRmsNorm
{
    constexpr float targetActiveRmsDb = -18.0f;
    constexpr float silenceThresholdDb = -60.0f;
    constexpr float maxBoostDb = 12.0f;
    constexpr float peakCeilingLinear = 0.890f;

    struct Stats
    {
        float activeRms = 0.0f;
        float peak = 0.0f;
        int activeCount = 0;
    };

    inline Stats measure (const juce::AudioBuffer<float>& b) noexcept
    {
        Stats s;
        const double thresholdSq = std::pow (10.0, silenceThresholdDb / 10.0);

        double sumSq = 0.0;
        for (int ch = 0; ch < b.getNumChannels(); ++ch)
        {
            const auto* d = b.getReadPointer (ch);
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const double x = (double) d[i];
                const double ax = std::abs (x);
                if (ax > s.peak)
                    s.peak = (float) ax;
                if (x * x >= thresholdSq)
                {
                    sumSq += x * x;
                    ++s.activeCount;
                }
            }
        }

        if (s.activeCount > 0)
            s.activeRms = (float) std::sqrt (sumSq / (double) s.activeCount);
        return s;
    }

    inline float gainForStats (const Stats& s) noexcept
    {
        if (s.activeCount <= 0 || s.activeRms <= 1.0e-9f || s.peak <= 1.0e-9f)
            return 1.0f;

        const double targetLinear = std::pow (10.0, (double) targetActiveRmsDb / 20.0);
        const double maxBoostLinear = std::pow (10.0, (double) maxBoostDb / 20.0);

        double g = targetLinear / (double) s.activeRms;
        if (g > maxBoostLinear)
            g = maxBoostLinear;

        if (s.peak > 0.0 && (double) s.peak * g > (double) peakCeilingLinear)
            g = (double) peakCeilingLinear / (double) s.peak;

        return (float) juce::jmax (0.0, g);
    }

    inline float gainFor (const juce::AudioBuffer<float>& b) noexcept
    {
        return gainForStats (measure (b));
    }

    inline void apply (juce::AudioBuffer<float>& b) noexcept
    {
        b.applyGain (gainFor (b));
    }
}
