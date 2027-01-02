#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <cmath>

// Transparent safety ceiling on the trainer's own output, placed after
// outputGain (up to +6 dB) and before outputMeter.
//
// 2.5 ms of look-ahead: the output is read lookaheadSamples behind the
// write pointer, so every sample leaving now is included in the peak
// window measured over [now, now + lookahead]. The gain follower pulls
// down with a 0.25 ms attack (the look-ahead hides it before the peak
// reaches the reader) and lets go with a 150 ms release towards 1.0. The
// gain is never allowed above 1.0, so the limiter cannot pump a quiet
// passage above unity, and a final sample clamp guarantees |out| never
// exceeds ceilingLinear even on a single-sample square edge.
//
// Signals that never cross the ceiling keep gain == 1.0 exactly (zero
// attenuation - they are only delayed by the fixed 2.5 ms look-ahead).
//
// prepare() is the only method that allocates; process() runs on the
// audio thread without heap allocation, locks or file I/O.
class OutputPeakLimiter
{
public:
    // -1.01 dBFS: strictly below 0.891 so float rounding can never push
    // an output sample past the requested 0.891 ceiling.
    static constexpr float ceilingLinear = 0.890f;

    void prepare (double sampleRate, int maximumBlockSize, int numChannels)
    {
        rate = sampleRate > 0.0 ? sampleRate : 48000.0;
        channels = juce::jlimit (1, 8, numChannels);
        lookaheadSamples = juce::jmax (1, (int) std::lround (rate * 0.0025));

        const int needed = lookaheadSamples + juce::jmax (64, maximumBlockSize) + 64;
        int ringSize = 1024;
        while (ringSize < needed)
            ringSize <<= 1;
        ringMask = ringSize - 1;

        ring.setSize (channels, ringSize, false, true, false);
        reset();

        attackCoeff = (float) std::exp (-1.0 / (0.00025 * rate));
        releaseCoeff = (float) std::exp (-1.0 / (0.15 * rate));
    }

    void reset() noexcept
    {
        ring.clear();
        writeIndex = 0;
        gain = 1.0f;
    }

    void process (juce::AudioBuffer<float>& buffer) noexcept
    {
        const int n = buffer.getNumSamples();
        const int chans = juce::jmin (buffer.getNumChannels(), channels);
        if (n <= 0 || chans <= 0 || ring.getNumSamples() == 0)
            return;

        const float* in[8] = {};
        float* out[8] = {};
        float* r[8] = {};
        for (int ch = 0; ch < chans; ++ch)
        {
            in[ch] = buffer.getReadPointer (ch);
            out[ch] = buffer.getWritePointer (ch);
            r[ch] = ring.getWritePointer (ch);
        }

        const int mask = ringMask;
        const int ringSize = ringMask + 1;
        const int la = lookaheadSamples;
        const float ceil = ceilingLinear;
        float g = gain;
        int pos = writeIndex;

        for (int i = 0; i < n; ++i)
        {
            for (int ch = 0; ch < chans; ++ch)
                r[ch][pos] = in[ch][i];

            float windowPeak = 0.0f;
            for (int k = 0; k <= la; ++k)
            {
                const int idx = (pos - la + k + 2 * ringSize) & mask;
                for (int ch = 0; ch < chans; ++ch)
                    windowPeak = juce::jmax (windowPeak, std::abs (r[ch][idx]));
            }

            const float need = windowPeak > ceil ? ceil / windowPeak : 1.0f;
            if (need < g)
                g = need + (g - need) * attackCoeff;
            else
                g = 1.0f + (g - 1.0f) * releaseCoeff;
            g = juce::jlimit (0.0f, 1.0f, g);

            const int readPos = (pos - la + 2 * ringSize) & mask;
            for (int ch = 0; ch < chans; ++ch)
                out[ch][i] = juce::jlimit (-ceil, ceil, r[ch][readPos] * g);

            pos = (pos + 1) & mask;
        }

        writeIndex = pos;
        gain = g;
    }

    float getGain() const noexcept { return gain; }
    float getCeiling() const noexcept { return ceilingLinear; }
    int getLookaheadSamples() const noexcept { return lookaheadSamples; }

private:
    juce::AudioBuffer<float> ring;
    double rate = 48000.0;
    int channels = 2, lookaheadSamples = 120;
    int ringMask = 0, writeIndex = 0;
    float gain = 1.0f, attackCoeff = 0.9f, releaseCoeff = 0.999f;
};
