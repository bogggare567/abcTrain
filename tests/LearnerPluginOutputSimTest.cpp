#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <cmath>
#include <complex>
#include <vector>

#include "../LearnerEQ/Source/PluginProcessor.h"
#include "../LearnerComp/Source/PluginProcessor.h"
#include "../LearnerVerb/Source/PluginProcessor.h"
#include "../LearnerComp/Source/TransferCurveView.h"
#include "shared/dsp/EQCoefficients.h"
#include "shared/dsp/ReverbEngine.h"
#include "shared/dsp/ReverbMeasure.h"
#include "shared/learning/ABCompare.h"
#include "shared/learning/PluginState.h"
#include "shared/learning/TrainingModule.h"
#include "shared/learning/ModuleProgress.h"
#include "TestUtils.h"

// End-to-end simulations through each Learner plugin's real processor and
// processBlock: parameter -> DSP -> measured output, anti-zipper, host state
// round-trip and type switches. Complements the engine-level tests, which
// drive CompressorEngine / ReverbEngine / EQCoefficients directly.
class LearnerPluginOutputSimTest : public juce::UnitTest
{
public:
    LearnerPluginOutputSimTest() : juce::UnitTest ("Learner plugin output simulation", "Plugins") {}

private:
    static void setRaw (juce::AudioProcessorValueTreeState& apvts, const juce::String& id, float value)
    {
        if (auto* p = apvts.getRawParameterValue (id))
            p->store (value);
    }

    static void setParam (juce::AudioProcessorValueTreeState& apvts, const juce::String& id, float value)
    {
        if (auto* p = apvts.getParameter (id))
            p->setValueNotifyingHost (p->convertTo0to1 (value));
    }

    static void fillSine (juce::AudioBuffer<float>& b, double freqHz, double sampleRate, double startSample, float amplitude)
    {
        for (int i = 0; i < b.getNumSamples(); ++i)
        {
            const auto v = amplitude * (float) std::sin (juce::MathConstants<double>::twoPi * freqHz
                                                        * (startSample + (double) i) / sampleRate);
            for (int ch = 0; ch < b.getNumChannels(); ++ch)
                b.setSample (ch, i, v);
        }
    }

    // Coherent (Hann-windowed) amplitude in dB at `freqHz` over [start, start+count)
    // of channel 0. Measuring one component at a time removes cross-tone RMS terms
    // and makes an EQ's measured gain comparable with |H(f)| from its coefficients.
    static double amplitudeDbAt (const std::vector<float>& x, size_t start, size_t count, double freqHz, double sampleRate)
    {
        std::complex<double> sum (0.0, 0.0);
        double windowSum = 0.0;

        for (size_t i = 0; i < count; ++i)
        {
            const auto w = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * (double) i / (double) juce::jmax (1.0, (double) count - 1.0));
            const auto phase = -juce::MathConstants<double>::twoPi * freqHz * (double) i / sampleRate;
            sum += (double) x[start + i] * w * std::complex<double> (std::cos (phase), std::sin (phase));
            windowSum += w;
        }

        if (windowSum <= 0.0)
            return -200.0;

        const auto amp = 2.0 * std::abs (sum) / windowSum;
        return amp > 1.0e-12 ? 20.0 * std::log10 (amp) : -240.0;
    }

    static bool allFinite (const juce::AudioBuffer<float>& b)
    {
        for (int ch = 0; ch < b.getNumChannels(); ++ch)
            for (int i = 0; i < b.getNumSamples(); ++i)
                if (! std::isfinite (b.getSample (ch, i)))
                    return false;
        return true;
    }

    // Expected steady-state magnitude (dB) of a band cascade, computed the
    // same way the editor's curve does from EQCoefficients::makeSections.
    static double expectedSectionsDb (EQCoefficients::BandType type, double sampleRate, float freq, float gain,
                                      float q, int slope, double atHz)
    {
        const auto sections = EQCoefficients::makeSections (type, sampleRate, freq, gain, q, slope);
        double db = 0.0;
        for (int s = 0; s < sections.count; ++s)
            db += juce::Decibels::gainToDecibels ((float) EQCoefficients::magnitudeOf (sections.coefficients[(size_t) s], atHz, sampleRate), -200.0f);
        return db;
    }

public:
    void runTest() override
    {
        beginTest ("EQ processBlock gain and cascade response match the drawn magnitude curve");
        {
            const double sr = 48000.0;
            constexpr int blockSize = 512;

            for (const float centreGain : { -9.0f, 0.0f, 9.0f })
            {
                LearnerEQProcessor eq;
                eq.setPlayConfigDetails (2, 2, sr, blockSize);
                setRaw (eq.apvts, LearnerEQProcessor::gainParamId (0), centreGain);
                setRaw (eq.apvts, LearnerEQProcessor::qParamId (0), 1.0f);
                eq.prepareToPlay (sr, blockSize);

                juce::AudioBuffer<float> buf (2, blockSize);
                juce::MidiBuffer midi;
                double pos = 0.0;

                // Warm up past the 50 ms parameter glide and filter settling.
                for (int b = 0; b < 60; ++b)
                {
                    fillSine (buf, 1000.0f, sr, pos, 0.25f);
                    pos += blockSize;
                    eq.processBlock (buf, midi);
                }

                std::vector<float> inSamples, outSamples;
                for (int b = 0; b < 40; ++b)
                {
                    fillSine (buf, 1000.0f, sr, pos, 0.25f);
                    const auto copy = buf;
                    pos += blockSize;
                    eq.processBlock (buf, midi);
                    for (int i = 0; i < blockSize; ++i)
                    {
                        inSamples.push_back (copy.getSample (0, i));
                        outSamples.push_back (buf.getSample (0, i));
                    }
                }

                const auto inDb = amplitudeDbAt (inSamples, 0, inSamples.size(), 1000.0, sr);
                const auto outDb = amplitudeDbAt (outSamples, 0, outSamples.size(), 1000.0, sr);
                expectWithinAbsoluteError ((float) (outDb - inDb), centreGain, 0.6f,
                                           "1 kHz bell gain " + juce::String (centreGain) + " measured " + juce::String (outDb - inDb));
            }

            // Multi-sine through a bell + a 24 dB/oct high-pass, measured at five
            // frequencies and compared with the curve's magnitude formula.
            {
                LearnerEQProcessor eq;
                eq.setPlayConfigDetails (2, 2, sr, blockSize);
                const auto hpBand = eq.addBand (120.0f, 0.0f, EQCoefficients::BandType::highPass);
                setRaw (eq.apvts, LearnerEQProcessor::slopeParamId (0), 0.0f); // band 0 bell
                setRaw (eq.apvts, LearnerEQProcessor::freqParamId (0), 1500.0f);
                setRaw (eq.apvts, LearnerEQProcessor::gainParamId (0), 6.0f);
                setRaw (eq.apvts, LearnerEQProcessor::qParamId (0), 1.1f);
                setRaw (eq.apvts, LearnerEQProcessor::slopeParamId (hpBand), 2.0f); // HP 24 dB/oct
                setRaw (eq.apvts, LearnerEQProcessor::freqParamId (hpBand), 120.0f);
                setRaw (eq.apvts, LearnerEQProcessor::qParamId (hpBand), 0.7071f);
                eq.prepareToPlay (sr, blockSize);

                const std::array<double, 5> probes { 80.0, 250.0, 1500.0, 2500.0, 5000.0 };
                auto makeMulti = [&] (juce::AudioBuffer<float>& b, double start)
                {
                    b.clear();
                    for (int i = 0; i < b.getNumSamples(); ++i)
                    {
                        double v = 0.0;
                        for (auto f : probes)
                            v += 0.06 * std::sin (juce::MathConstants<double>::twoPi * f * (start + (double) i) / sr);
                        for (int ch = 0; ch < b.getNumChannels(); ++ch)
                            b.setSample (ch, i, (float) v);
                    }
                };

                juce::AudioBuffer<float> buf (2, blockSize);
                juce::MidiBuffer midi;
                double pos = 0.0;

                for (int b = 0; b < 90; ++b)
                {
                    makeMulti (buf, pos);
                    pos += blockSize;
                    eq.processBlock (buf, midi);
                }

                std::vector<float> inSig, outSig;
                for (int b = 0; b < 60; ++b)
                {
                    makeMulti (buf, pos);
                    pos += blockSize;
                    auto dry = buf;
                    eq.processBlock (buf, midi);
                    for (int i = 0; i < blockSize; ++i)
                    {
                        inSig.push_back (dry.getSample (0, i));
                        outSig.push_back (buf.getSample (0, i));
                    }
                }

                for (auto f : probes)
                {
                    const auto measuredDb = amplitudeDbAt (outSig, 0, outSig.size(), f, sr)
                                          - amplitudeDbAt (inSig, 0, inSig.size(), f, sr);
                    const auto curveDb = expectedSectionsDb (EQCoefficients::BandType::bell, sr, 1500.0f, 6.0f, 1.1f, 1, f)
                                       + expectedSectionsDb (EQCoefficients::BandType::highPass, sr, 120.0f, 0.0f, 0.7071f, 2, f);
                    expectWithinAbsoluteError ((float) measuredDb, (float) curveDb, 0.6f,
                                               "response at " + juce::String (f) + " Hz: processBlock "
                                               + juce::String (measuredDb, 2) + " dB, curve " + juce::String (curveDb, 2) + " dB");
                }

                // The curve's high-pass cascade must also predict a steep cut below corner.
                const auto lowMeasured = amplitudeDbAt (outSig, 0, outSig.size(), 80.0, sr)
                                       - amplitudeDbAt (inSig, 0, inSig.size(), 80.0, sr);
                expect (lowMeasured < -8.0, "80 Hz two octaves below 120 Hz HP 24 dB/oct should be cut: " + juce::String (lowMeasured));
            }
        }

        beginTest ("Comp processBlock compresses loud more than quiet and tracks attack time");
        {
            const double sr = 48000.0;
            constexpr int blockSize = 256;

            LearnerCompProcessor comp;
            comp.setPlayConfigDetails (2, 2, sr, blockSize);
            comp.prepareToPlay (sr, blockSize);

            setRaw (comp.apvts, LearnerCompProcessor::thresholdParamId, -20.0f);
            setRaw (comp.apvts, LearnerCompProcessor::ratioParamId, 4.0f);
            setRaw (comp.apvts, LearnerCompProcessor::attackParamId, 2.0f);
            setRaw (comp.apvts, LearnerCompProcessor::releaseParamId, 60.0f);
            setRaw (comp.apvts, LearnerCompProcessor::kneeParamId, 0.0f);
            setRaw (comp.apvts, LearnerCompProcessor::makeupParamId, 0.0f);
            setRaw (comp.apvts, LearnerCompProcessor::dryWetParamId, 100.0f);

            juce::MidiBuffer midi;
            juce::AudioBuffer<float> buf (2, blockSize);

            const auto runLevel = [&] (float amplitude, int settleBlocks, int measureBlocks) -> std::pair<double, double>
            {
                double pos = 0.0;
                for (int b = 0; b < settleBlocks; ++b)
                {
                    fillSine (buf, 1000.0f, sr, pos, amplitude);
                    pos += blockSize;
                    comp.processBlock (buf, midi);
                }
                double inSq = 0.0, outSq = 0.0;
                int count = 0;
                for (int b = 0; b < measureBlocks; ++b)
                {
                    fillSine (buf, 1000.0f, sr, pos, amplitude);
                    const auto dry = buf;
                    pos += blockSize;
                    comp.processBlock (buf, midi);
                    for (int i = 0; i < blockSize; ++i)
                    {
                        inSq += (double) dry.getSample (0, i) * dry.getSample (0, i);
                        outSq += (double) buf.getSample (0, i) * buf.getSample (0, i);
                        ++count;
                    }
                }
                const auto inRms = std::sqrt (inSq / juce::jmax (1, count));
                const auto outRms = std::sqrt (outSq / juce::jmax (1, count));
                return { juce::Decibels::gainToDecibels ((float) inRms, -120.0f), juce::Decibels::gainToDecibels ((float) outRms, -120.0f) };
            };

            // Quiet -30 dBFS sine below -20 dB threshold: untouched.
            const auto quiet = runLevel (0.0316228f, 40, 40);
            expectWithinAbsoluteError ((float) (quiet.second - quiet.first), 0.0f, 0.8f,
                                       "quiet signal should pass uncompressed");

            // Loud -6 dBFS sine: 14 dB over threshold at 4:1 -> ~10.5 dB static reduction.
            const auto loud = runLevel (0.501187f, 40, 40);
            const auto loudReduction = loud.first - loud.second;
            const auto quietReduction = quiet.first - quiet.second;
            expect (loudReduction > 5.0 && loudReduction < 13.0,
                    "loud reduction should be in 5..13 dB, got " + juce::String (loudReduction, 2));
            expect (loudReduction > quietReduction + 4.0, "loud must be reduced more than quiet");

            // Stronger ratio reduces loud more.
            setRaw (comp.apvts, LearnerCompProcessor::ratioParamId, 12.0f);
            const auto loudStrong = runLevel (0.501187f, 40, 40);
            expect (loudStrong.first - loudStrong.second > loudReduction + 2.0,
                    "ratio 12:1 must compress the loud segment more than 4:1");

            // Attack transient: after a step from quiet to loud with a 40 ms attack,
            // the first milliseconds come out louder than the settled body.
            setRaw (comp.apvts, LearnerCompProcessor::thresholdParamId, -20.0f);
            setRaw (comp.apvts, LearnerCompProcessor::ratioParamId, 4.0f);
            setRaw (comp.apvts, LearnerCompProcessor::attackParamId, 40.0f);
            runLevel (0.02f, 40, 4);   // settle on quiet material

            double pos = 0.0;
            double earlySq = 0.0, lateSq = 0.0;
            int earlyN = 0, lateN = 0;
            const auto earlyEnd = (int) (0.012 * sr);
            const auto lateStart = (int) (0.20 * sr);
            const auto lateEnd = (int) (0.30 * sr);
            const auto totalSamples = lateEnd;

            for (int s = 0; s < totalSamples; s += blockSize)
            {
                const auto n = juce::jmin (blockSize, totalSamples - s);
                juce::AudioBuffer<float> view (buf.getArrayOfWritePointers(), 2, 0, n);
                fillSine (view, 1000.0f, sr, pos, 0.5f);
                pos += n;
                comp.processBlock (view, midi);
                for (int i = 0; i < n; ++i)
                {
                    const auto t = (double) (s + i);
                    if (t >= 0.0 && t < earlyEnd)
                    {
                        earlySq += (double) view.getSample (0, i) * view.getSample (0, i);
                        ++earlyN;
                    }
                    if (t >= lateStart && t < lateEnd)
                    {
                        lateSq += (double) view.getSample (0, i) * view.getSample (0, i);
                        ++lateN;
                    }
                }
            }

            const auto earlyDb = 10.0 * std::log10 (earlySq / juce::jmax (1, earlyN));
            const auto lateDb = 10.0 * std::log10 (lateSq / juce::jmax (1, lateN));
            expect (earlyDb > lateDb + 2.0,
                    "with a 40 ms attack the first 12 ms must be louder than 200..300 ms: early "
                    + juce::String (earlyDb, 2) + " dB, late " + juce::String (lateDb, 2) + " dB");
            expect (allFinite (buf), "Comp output must be finite");
        }

        beginTest ("Comp transfer curve including Dry/Wet mix agrees with processBlock output peak");
        {
            expectWithinAbsoluteError (TransferCurveView::steadyStateOutputDb (-10.0f, -20.0f, 4.0f, 0.0f, 3.0f, 0.0f), -10.0f, 0.001f);
            expectWithinAbsoluteError (TransferCurveView::steadyStateOutputDb (-10.0f, -20.0f, 4.0f, 0.0f, 3.0f, 1.0f), -14.5f, 0.01f,
                                       "wet out with in=-10, thr=-20, ratio=4, knee=0, makeup=3 should be -10 - 7.5 + 3 = -14.5 dB");

            const double sr = 48000.0;
            for (float mixPercent : { 100.0f, 50.0f })
            {
                LearnerCompProcessor comp;
                comp.setPlayConfigDetails (2, 2, sr, 256);
                setRaw (comp.apvts, LearnerCompProcessor::thresholdParamId, -20.0f);
                setRaw (comp.apvts, LearnerCompProcessor::ratioParamId, 4.0f);
                setRaw (comp.apvts, LearnerCompProcessor::kneeParamId, 0.0f);
                setRaw (comp.apvts, LearnerCompProcessor::makeupParamId, 0.0f);
                setRaw (comp.apvts, LearnerCompProcessor::attackParamId, 5.0f);
                setRaw (comp.apvts, LearnerCompProcessor::releaseParamId, 150.0f);
                setRaw (comp.apvts, LearnerCompProcessor::dryWetParamId, mixPercent);
                comp.prepareToPlay (sr, 256);

                const float amp = 0.2511886f;   // -12 dBFS peak
                juce::AudioBuffer<float> buf (2, 256);
                juce::MidiBuffer midi;
                double pos = 0.0;

                for (int b = 0; b < 200; ++b)
                {
                    fillSine (buf, 1000.0f, sr, pos, amp);
                    pos += 256;
                    comp.processBlock (buf, midi);
                }

                float peak = 0.0f;
                for (int b = 0; b < 60; ++b)
                {
                    fillSine (buf, 1000.0f, sr, pos, amp);
                    pos += 256;
                    comp.processBlock (buf, midi);
                    peak = juce::jmax (peak, buf.getMagnitude (0, 0, 256));
                }

                const auto outPeakDb = juce::Decibels::gainToDecibels (peak, -100.0f);
                const auto curveDb = TransferCurveView::steadyStateOutputDb (
                    juce::Decibels::gainToDecibels (amp, -100.0f), -20.0f, 4.0f, 0.0f, 0.0f, mixPercent / 100.0f);
                expectWithinAbsoluteError (outPeakDb, curveDb, 1.5f,
                                           "curve peak at mix " + juce::String (mixPercent) + ": curve "
                                           + juce::String (curveDb, 2) + ", processBlock " + juce::String (outPeakDb, 2));
            }
        }

        beginTest ("Verb processBlock impulse response tail grows and its measured RT60 follows Decay");
        {
            const double sr = 44100.0;
            constexpr int blockSize = 256;

            const auto measureThroughPlugin = [&] (float decaySeconds, double seconds) -> std::pair<double, std::vector<float>>
            {
                LearnerVerbProcessor verb;
                verb.setPlayConfigDetails (2, 2, sr, blockSize);
                setRaw (verb.apvts, LearnerVerbProcessor::typeParamId, 0.0f);   // Room
                setRaw (verb.apvts, LearnerVerbProcessor::decayParamId, decaySeconds);
                setRaw (verb.apvts, LearnerVerbProcessor::preDelayParamId, 10.0f);
                setRaw (verb.apvts, LearnerVerbProcessor::sizeParamId, 50.0f);
                setRaw (verb.apvts, LearnerVerbProcessor::dampingParamId, 20.0f);
                setRaw (verb.apvts, LearnerVerbProcessor::dryWetParamId, 100.0f);
                verb.prepareToPlay (sr, blockSize);

                // Let wet level, pre-delay glide and engine settle on silence.
                juce::AudioBuffer<float> buf (2, blockSize);
                juce::MidiBuffer midi;
                for (int b = 0; b < 80; ++b)
                {
                    buf.clear();
                    verb.processBlock (buf, midi);
                }

                std::vector<float> ir;
                ir.reserve ((size_t) (seconds * sr) + blockSize);
                const auto totalBlocks = (int) std::ceil (seconds * sr / (double) blockSize);

                for (int b = 0; b < totalBlocks; ++b)
                {
                    buf.clear();
                    if (b == 0)
                    {
                        buf.setSample (0, 0, 1.0f);
                        buf.setSample (1, 0, 1.0f);
                    }
                    verb.processBlock (buf, midi);
                    for (int i = 0; i < blockSize; ++i)
                        ir.push_back (buf.getSample (0, i));
                }

                return { ReverbMeasure::rt60 (ir, sr), std::move (ir) };
            };

            const auto shortTail = measureThroughPlugin (1.0f, 4.0);
            const auto longTail = measureThroughPlugin (3.0f, 5.0);

            expect (shortTail.first > 0.3 && shortTail.first < 2.5,
                    "RT60 at Decay 1.0 measured off plugin output = " + juce::String (shortTail.first, 2) + " s");
            expect (longTail.first > 1.5 && longTail.first < 5.0,
                    "RT60 at Decay 3.0 measured off plugin output = " + juce::String (longTail.first, 2) + " s");
            expect (longTail.first > shortTail.first * 1.6,
                    "Doubling/tripling Decay must lengthen the real output tail");

            // Tail present after impulse and decays with time.
            const auto& ir = longTail.second;
            float earlyPeak = 0.0f, latePeak = 0.0f;
            const auto srInt = (int) sr;
            for (int i = srInt / 20; i < srInt / 5; ++i)
                earlyPeak = juce::jmax (earlyPeak, std::abs (ir[(size_t) i]));
            for (int i = srInt * 2; i < srInt * 2 + 4410; ++i)
                latePeak = juce::jmax (latePeak, std::abs (ir[(size_t) i]));

            expect (earlyPeak > 1.0e-4f, "reverb tail after impulse is silent");
            expect (latePeak < earlyPeak * 0.5f, "reverb tail must decay: early " + juce::String (earlyPeak)
                                              + ", late " + juce::String (latePeak));
        }

        beginTest ("Anti-zipper: stepped EQ gain and stepped Comp threshold stay continuous");
        {
            // EQ: gain step 0 -> +12 dB on 1 kHz sine, measured as max change
            // between adjacent 1-period RMS windows. Unsmoothed step jumps
            // window RMS by >3 dB; the 50 ms glide moves ~0.6 dB per window.
            {
                const double sr = 48000.0;
                const int win = (int) std::lround (sr / 1000.0);   // one period of 1 kHz

                LearnerEQProcessor eq;
                eq.setPlayConfigDetails (2, 2, sr, 128);
                setRaw (eq.apvts, LearnerEQProcessor::freqParamId (0), 1000.0f);
                setRaw (eq.apvts, LearnerEQProcessor::gainParamId (0), 0.0f);
                setRaw (eq.apvts, LearnerEQProcessor::qParamId (0), 1.0f);
                eq.prepareToPlay (sr, 128);

                juce::AudioBuffer<float> buf (2, 128);
                juce::MidiBuffer midi;
                double pos = 0.0;
                for (int b = 0; b < 40; ++b)
                {
                    fillSine (buf, 1000.0, sr, pos, 0.25f);
                    pos += 128;
                    eq.processBlock (buf, midi);
                }

                std::vector<float> y;
                for (int b = 0; b < 40; ++b)
                {
                    if (b == 0)
                        setRaw (eq.apvts, LearnerEQProcessor::gainParamId (0), 12.0f);
                    fillSine (buf, 1000.0, sr, pos, 0.25f);
                    pos += 128;
                    eq.processBlock (buf, midi);
                    for (int i = 0; i < 128; ++i)
                        y.push_back (buf.getSample (0, i));
                }

                double prevRmsDb = -120.0, maxWindowStepDb = 0.0;
                for (size_t s = 0; s + (size_t) win <= y.size(); s += (size_t) win)
                {
                    double sq = 0.0;
                    for (int i = 0; i < win; ++i)
                        sq += (double) y[s + (size_t) i] * y[s + (size_t) i];
                    const auto db = 20.0 * std::log10 (std::sqrt (sq / win) + 1.0e-12);
                    if (s >= (size_t) win)
                        maxWindowStepDb = juce::jmax (maxWindowStepDb, std::abs (db - prevRmsDb));
                    prevRmsDb = db;
                }

                expect (maxWindowStepDb < 1.8, "EQ gain step caused a " + juce::String (maxWindowStepDb, 2)
                                              + " dB jump between adjacent 1 ms windows");
            }

            // Comp: threshold stepped from -6 (no compression) to -30 dB while a
            // 1 kHz sine runs. Processed signal is dry * gain (zero lookahead),
            // so y/x near peaks is the applied gain itself: one-sample gain steps
            // must stay well below an abrupt jump. Measured on model: unsmoothed
            // threshold gives ~1.4 dB (48 kHz) / ~0.7 dB (96 kHz) jumps; smoothed
            // 20 ms gives ~0.16 dB / ~0.08 dB.
            for (const double sr : { 48000.0, 96000.0 })
            {
                LearnerCompProcessor comp;
                comp.setPlayConfigDetails (2, 2, sr, 128);
                setRaw (comp.apvts, LearnerCompProcessor::thresholdParamId, -6.0f);
                setRaw (comp.apvts, LearnerCompProcessor::ratioParamId, 8.0f);
                setRaw (comp.apvts, LearnerCompProcessor::attackParamId, 0.1f);
                setRaw (comp.apvts, LearnerCompProcessor::releaseParamId, 50.0f);
                setRaw (comp.apvts, LearnerCompProcessor::kneeParamId, 0.0f);
                setRaw (comp.apvts, LearnerCompProcessor::makeupParamId, 0.0f);
                setRaw (comp.apvts, LearnerCompProcessor::dryWetParamId, 100.0f);
                comp.prepareToPlay (sr, 128);

                juce::AudioBuffer<float> buf (2, 128);
                juce::MidiBuffer midi;
                double pos = 0.0;
                for (int b = 0; b < 80; ++b)
                {
                    fillSine (buf, 1000.0, sr, pos, 0.25f);
                    pos += 128;
                    comp.processBlock (buf, midi);
                }

                std::vector<float> out, inp;
                for (int b = 0; b < 16; ++b)
                {
                    if (b == 0)
                        setRaw (comp.apvts, LearnerCompProcessor::thresholdParamId, -30.0f);
                    fillSine (buf, 1000.0, sr, pos, 0.25f);
                    pos += 128;
                    const auto dry = buf;
                    comp.processBlock (buf, midi);
                    for (int i = 0; i < 128; ++i)
                    {
                        inp.push_back (dry.getSample (0, i));
                        out.push_back (buf.getSample (0, i));
                    }
                }

                double maxOneSampleGainJumpDb = 0.0;
                bool havePrev = false;
                double prevGain = 1.0;
                for (size_t i = 0; i < out.size(); ++i)
                {
                    if (std::abs (inp[i]) > 0.15f)
                    {
                        const auto g = out[i] / inp[i];
                        if (havePrev && g > 1.0e-6 && prevGain > 1.0e-6)
                            maxOneSampleGainJumpDb = juce::jmax (maxOneSampleGainJumpDb,
                                                                 std::abs (20.0 * std::log10 (g / prevGain)));
                        prevGain = g;
                        havePrev = true;
                    }
                    else
                    {
                        havePrev = false;
                    }
                }

                expect (maxOneSampleGainJumpDb < 0.45, "Comp threshold jump at "
                        + juce::String (sr) + " Hz caused a " + juce::String (maxOneSampleGainJumpDb, 3)
                        + " dB one-sample gain step");
                expect (allFinite (buf));
            }
        }

        beginTest ("ReverbEngine rapid A->B->C and A->B->A switches settle on the type the knob shows");
        {
            const double sr = 48000.0;
            const juce::dsp::ProcessSpec spec { sr, 64, 2 };
            juce::AudioBuffer<float> blockBuf (2, 64);
            juce::dsp::AudioBlock<float> block (blockBuf);

            // Room -> Plate -> Spring within the 20 ms fade-out.
            {
                ReverbEngine engine;
                engine.prepare (spec);
                blockBuf.clear();
                engine.setParameters (ReverbEngine::Type::plate, 2.0f, 20.0f, 0.5f, 0.4f, 1.0f);
                for (int i = 0; i < 4; ++i)
                    engine.process (block);   // 256 samples: ~5 ms into the fade
                engine.setParameters (ReverbEngine::Type::spring, 2.0f, 20.0f, 0.5f, 0.4f, 1.0f);
                for (int i = 0; i < 80; ++i)   // plenty for fade out and fade in
                    engine.process (block);
                expectEquals ((int) engine.getType(), (int) ReverbEngine::Type::spring,
                              "last selected type must win over a switch already fading");
            }

            // Room -> Hall -> Room within the fade: must stay Room and keep running.
            {
                ReverbEngine engine;
                engine.prepare (spec);
                blockBuf.clear();
                engine.setParameters (ReverbEngine::Type::hall, 2.0f, 20.0f, 0.5f, 0.4f, 1.0f);
                for (int i = 0; i < 4; ++i)
                    engine.process (block);
                engine.setParameters (ReverbEngine::Type::room, 2.0f, 20.0f, 0.5f, 0.4f, 1.0f);
                for (int i = 0; i < 80; ++i)
                    engine.process (block);
                expectEquals ((int) engine.getType(), (int) ReverbEngine::Type::room,
                              "switching back to the active type during fade must cancel the switch");
            }
        }

        beginTest ("Host state round-trip restores every parameter and is idempotent when applied twice");
        {
            const auto checkProcessor = [&] (juce::AudioProcessor& p, juce::AudioProcessorValueTreeState& apvts,
                                             const juce::String& name)
            {
                p.setPlayConfigDetails (2, 2, 48000.0, 256);
                p.prepareToPlay (48000.0, 256);

                // Set every parameter away from its default deterministically.
                // Bool switches take legal host positions 0 or 1 (JUCE 8 AudioParameterBool::setValue
                // stores an unsnapped float in memory, whereas APVTS persists switch positions 0/1;
                // every processor reads these switches with > 0.5f).
                int idx = 0;
                for (auto* raw : apvts.processor.getParameters())
                {
                    if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (raw))
                    {
                        const auto norm = rp->isBoolean()
                                            ? ((idx % 2 == 0) ? 0.0f : 1.0f)
                                            : (0.13f + 0.011f * (float) (idx % 63));
                        rp->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, norm));
                        ++idx;
                    }
                }

                std::vector<juce::RangedAudioParameter*> params;
                std::vector<float> savedValues;
                for (auto* raw : apvts.processor.getParameters())
                    if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (raw))
                    {
                        params.push_back (rp);
                        savedValues.push_back (rp->getValue());
                    }

                juce::MemoryBlock stateA;
                p.getStateInformation (stateA);
                expect (stateA.getSize() > 0, name + ": state chunk must not be empty");

                // Dirty all parameters so restoration cannot accidentally match defaults.
                for (auto* rp : params)
                    rp->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, 1.0f - rp->getValue()));

                p.setStateInformation (stateA.getData(), (int) stateA.getSize());
                float worstErr1 = 0.0f;
                size_t worstIdx1 = 0;
                for (size_t i = 0; i < params.size(); ++i)
                {
                    const auto err = std::abs (params[i]->getValue() - savedValues[i]);
                    if (err > worstErr1)
                    {
                        worstErr1 = err;
                        worstIdx1 = i;
                    }
                }
                expect (worstErr1 < 1.0e-4f, name + ": round-trip parameter error " + juce::String (worstErr1)
                                             + " at [" + params[worstIdx1]->getParameterID() + "] saved="
                                             + juce::String (savedValues[worstIdx1], 6) + " got="
                                             + juce::String (params[worstIdx1]->getValue(), 6));

                // Second apply of the same chunk, as hosts do when restoring presets/sessions.
                p.setStateInformation (stateA.getData(), (int) stateA.getSize());
                float worstErr2 = 0.0f;
                size_t worstIdx2 = 0;
                for (size_t i = 0; i < params.size(); ++i)
                {
                    const auto err = std::abs (params[i]->getValue() - savedValues[i]);
                    if (err > worstErr2)
                    {
                        worstErr2 = err;
                        worstIdx2 = i;
                    }
                }
                expect (worstErr2 < 1.0e-4f, name + ": second setStateInformation moved parameters by "
                                             + juce::String (worstErr2) + " at [" + params[worstIdx2]->getParameterID()
                                             + "] saved=" + juce::String (savedValues[worstIdx2], 6) + " got="
                                             + juce::String (params[worstIdx2]->getValue(), 6));

                juce::AudioBuffer<float> buf (2, 256);
                juce::MidiBuffer midi;
                double pos = 0.0;
                float peak = 0.0f;
                for (int b = 0; b < 40; ++b)
                {
                    fillSine (buf, 440.0, 48000.0, pos, 0.3f);
                    pos += 256;
                    p.processBlock (buf, midi);
                    expect (allFinite (buf), name + ": NaN/Inf after state restore");
                    peak = juce::jmax (peak, buf.getMagnitude (0, 0, 256));
                }
                expect (peak < 16.0f, name + ": restored state produced runaway output");
            };

            {
                LearnerEQProcessor eq;
                checkProcessor (eq, eq.apvts, "EQ");
            }
            {
                LearnerCompProcessor comp;
                checkProcessor (comp, comp.apvts, "Comp");
            }
            {
                LearnerVerbProcessor verb;
                checkProcessor (verb, verb.apvts, "Verb");
            }

            // A/B slot and Bypass preservation survive host save/load.
            {
                LearnerCompProcessor comp;
                setParam (comp.apvts, LearnerCompProcessor::thresholdParamId, -30.0f);
                ABCompare ab (comp.apvts, { LearnerCompProcessor::bypassParamId });
                ab.select (1);
                setParam (comp.apvts, LearnerCompProcessor::thresholdParamId, -12.0f);

                juce::MemoryBlock chunk;
                comp.getStateInformation (chunk);

                LearnerCompProcessor restored;
                restored.setStateInformation (chunk.getData(), (int) chunk.getSize());
                ABCompare ab2 (restored.apvts, { LearnerCompProcessor::bypassParamId });
                expectEquals (ab2.getActive(), 1, "active A/B slot saved with host chunk");
                expectWithinAbsoluteError (
                    restored.apvts.getRawParameterValue (LearnerCompProcessor::thresholdParamId)->load(), -12.0f, 0.05f);
                ab2.select (0);
                expectWithinAbsoluteError (
                    restored.apvts.getRawParameterValue (LearnerCompProcessor::thresholdParamId)->load(), -30.0f, 0.2f);
            }

            // Module staircase progress belongs to PropertiesFile, not host session chunks:
            // loading a host chunk must neither reset nor double-apply it.
            {
                juce::PropertiesFile::Options options;
                options.applicationName = "EarTrainerTests";
                options.filenameSuffix = "settings";
                options.folderName = "EarTrainerTests_OutputSim_Progress";
                options.getDefaultFile().deleteFile();

                {
                    juce::PropertiesFile file (options);
                    ModuleProgress progress (file);
                    for (int i = 0; i < 3; ++i)
                        progress.recordAttempt ("eq.gain", true);

                    LearnerEQProcessor eq;
                    juce::MemoryBlock chunk;
                    eq.getStateInformation (chunk);
                    eq.setStateInformation (chunk.getData(), (int) chunk.getSize());
                    eq.setStateInformation (chunk.getData(), (int) chunk.getSize());

                    ModuleProgress again (file);
                    expectEquals (again.get ("eq.gain").level, 2);
                    expectEquals (again.get ("eq.gain").bestLevel, 2);
                    expectEquals (again.get ("eq.gain").attempts, 3);
                }

                options.getDefaultFile().deleteFile();
            }
        }
    }
};

static LearnerPluginOutputSimTest learnerPluginOutputSimTest;
