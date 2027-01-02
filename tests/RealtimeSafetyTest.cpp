#include <juce_audio_processors/juce_audio_processors.h>
#include "../LearnerEQ/Source/PluginProcessor.h"
#include "../LearnerComp/Source/PluginProcessor.h"
#include "../LearnerVerb/Source/PluginProcessor.h"
#include "shared/learning/PracticeAudioSource.h"
#include "shared/learning/ABCompare.h"
#include "shared/dsp/HearingCompensation.h"
#include "shared/audio/HearingProfile.h"
#include "../Source/ProbeTone.h"
#include "../Source/OwnPlugins/OwnPluginPlayer.h"
#include "shared/dsp/OutputPeakLimiter.h"
#include <cstdlib>
#include <new>

// ADR 038: what the audio thread may and may not do, checked rather than
// promised.
//
// The global allocation functions are replaced in this test binary so a
// test can count every heap allocation and free made *by the thread that
// is inside processBlock*, and only while it is (a thread-local switch).
// The rule is zero: an allocation on the audio thread can take a lock
// inside the allocator and miss a deadline, and a plugin that does it
// "only sometimes" glitches only sometimes, which is the worst kind.
//
// This is what found EQCoefficients::make being called every 32 samples
// per gliding band - a `new` per call - which no reading of the code had.
namespace RtAlloc
{
    thread_local bool armed = false;
    thread_local int allocations = 0;
    thread_local int frees = 0;
}

void* operator new (std::size_t size)
{
    if (RtAlloc::armed)
        ++RtAlloc::allocations;

    if (auto* p = std::malloc (size > 0 ? size : 1))
        return p;

    throw std::bad_alloc();
}

void* operator new[] (std::size_t size)
{
    if (RtAlloc::armed)
        ++RtAlloc::allocations;

    if (auto* p = std::malloc (size > 0 ? size : 1))
        return p;

    throw std::bad_alloc();
}

void* operator new (std::size_t size, const std::nothrow_t&) noexcept
{
    if (RtAlloc::armed)
        ++RtAlloc::allocations;

    return std::malloc (size > 0 ? size : 1);
}

void* operator new[] (std::size_t size, const std::nothrow_t&) noexcept
{
    if (RtAlloc::armed)
        ++RtAlloc::allocations;

    return std::malloc (size > 0 ? size : 1);
}

void operator delete (void* p) noexcept                        { if (p != nullptr && RtAlloc::armed) ++RtAlloc::frees; std::free (p); }
void operator delete[] (void* p) noexcept                      { if (p != nullptr && RtAlloc::armed) ++RtAlloc::frees; std::free (p); }
void operator delete (void* p, std::size_t) noexcept           { if (p != nullptr && RtAlloc::armed) ++RtAlloc::frees; std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept         { if (p != nullptr && RtAlloc::armed) ++RtAlloc::frees; std::free (p); }
void operator delete (void* p, const std::nothrow_t&) noexcept { if (p != nullptr && RtAlloc::armed) ++RtAlloc::frees; std::free (p); }
void operator delete[] (void* p, const std::nothrow_t&) noexcept { if (p != nullptr && RtAlloc::armed) ++RtAlloc::frees; std::free (p); }

namespace
{
    // Synthetic AudioPluginInstance that models an exact sample delay of
    // getLatencySamples() (like a limiter with lookahead). Buffers for the
    // delay simulation are preallocated in prepareToPlay: processBlock does
    // zero heap allocation. Latency-changing params are never added.
    class MockDelayPlugin : public juce::AudioPluginInstance
    {
    public:
        explicit MockDelayPlugin (int latencyToModel)
            : juce::AudioPluginInstance (juce::AudioProcessor::BusesProperties()
                                              .withInput ("In", juce::AudioChannelSet::stereo(), true)
                                              .withOutput ("Out", juce::AudioChannelSet::stereo(), true)),
              latencyToModel (latencyToModel)
        {}

        void fillInPluginDescription (juce::PluginDescription& d) const override
        {
            d.name = "MockLatency";
            d.pluginFormatName = "VST3";
        }

        const juce::String getName() const override { return "MockLatency"; }

        void prepareToPlay (double, int maxBlock) override
        {
            const int ringSize = 16384;
            ring.setSize (2, ringSize, false, true, false);
            ring.clear();
            ringMask = ringSize - 1;
            ringPos = 0;
            inCopy.setSize (2, juce::jmax (4096, maxBlock * 4), false, true, false);
            outCopy.setSize (2, juce::jmax (4096, maxBlock * 4), false, true, false);
            setLatencySamples (latencyToModel);
        }

        void releaseResources() override {}

        void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            const int n = buffer.getNumSamples();
            const int chans = juce::jmin (2, buffer.getNumChannels());
            const int ringSize = ring.getNumSamples();
            if (ringSize == 0 || n > inCopy.getNumSamples())
                return;

            const int lat = juce::jmin (juce::jmax (0, getLatencySamples()), ringMask);

            for (int ch = 0; ch < chans; ++ch)
                inCopy.copyFrom (ch, 0, buffer, ch, 0, n);

            float* outW[2] { outCopy.getWritePointer (0), outCopy.getWritePointer (1) };
            float* rW[2] { ring.getWritePointer (0), ring.getWritePointer (1) };
            const float* inR[2] { inCopy.getReadPointer (0), inCopy.getReadPointer (1) };

            // Read all delayed samples from ring first, then write inputs.
            for (int i = 0; i < n; ++i)
            {
                const int rIdx = (ringPos + i - lat + 2 * ringSize) & ringMask;
                for (int ch = 0; ch < chans; ++ch)
                    outW[ch][i] = rW[ch][rIdx];
            }
            for (int i = 0; i < n; ++i)
            {
                const int wIdx = (ringPos + i) & ringMask;
                for (int ch = 0; ch < chans; ++ch)
                    rW[ch][wIdx] = inR[ch][i];
            }
            ringPos = (ringPos + n) & ringMask;

            for (int ch = 0; ch < chans; ++ch)
                buffer.copyFrom (ch, 0, outCopy, ch, 0, n);
        }

        double getTailLengthSeconds() const override { return 0.0; }
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        bool hasEditor() const override { return false; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram (int) override {}
        const juce::String getProgramName (int) override { return {}; }
        void changeProgramName (int, const juce::String&) override {}
        void getStateInformation (juce::MemoryBlock&) override {}
        void setStateInformation (const void*, int) override {}

    private:
        int latencyToModel;
        juce::AudioBuffer<float> ring, inCopy, outCopy;
        int ringMask = 0, ringPos = 0;
    };
}

class RealtimeSafetyTest : public juce::UnitTest
{
public:
    RealtimeSafetyTest() : juce::UnitTest ("Realtime safety", "Realtime") {}

    struct Report
    {
        int allocations = 0, frees = 0;
        bool finite = true;
        float peak = 0.0f;
    };

    // Runs `blocks` blocks of noise through `processor`, calling `automate`
    // between blocks (off the counted region - that is the message thread's
    // side, or a host writing a parameter), counting only what happens
    // inside processBlock.
    template <typename Automate>
    static Report run (juce::AudioProcessor& processor, double sampleRate, int blockSize, int blocks, Automate&& automate)
    {
        processor.setPlayConfigDetails (2, 2, sampleRate, blockSize);
        processor.prepareToPlay (sampleRate, blockSize);

        juce::AudioBuffer<float> buffer (2, blockSize);
        juce::MidiBuffer midi;
        juce::Random random (1234);
        Report report;

        const auto fill = [&]
        {
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < blockSize; ++i)
                    buffer.setSample (c, i, (random.nextFloat() * 2.0f - 1.0f) * 0.5f);
        };

        // A few blocks first: anything a plugin legitimately sets up on
        // its very first callback is not what this test is about.
        for (int b = 0; b < 4; ++b)
        {
            fill();
            processor.processBlock (buffer, midi);
        }

        for (int b = 0; b < blocks; ++b)
        {
            automate (b);
            fill();

            RtAlloc::allocations = 0;
            RtAlloc::frees = 0;
            RtAlloc::armed = true;
            processor.processBlock (buffer, midi);
            RtAlloc::armed = false;

            report.allocations += RtAlloc::allocations;
            report.frees += RtAlloc::frees;

            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < blockSize; ++i)
                {
                    const auto v = buffer.getSample (c, i);

                    if (! std::isfinite (v))
                        report.finite = false;
                    else
                        report.peak = juce::jmax (report.peak, std::abs (v));
                }
        }

        processor.releaseResources();
        return report;
    }

    static void setParam (juce::AudioProcessorValueTreeState& apvts, const juce::String& id, float value)
    {
        if (auto* p = apvts.getParameter (id))
            p->setValueNotifyingHost (p->convertTo0to1 (value));
    }

    void check (const juce::String& what, const Report& r)
    {
        expectEquals (r.allocations, 0, what + ": heap allocations inside processBlock");
        expectEquals (r.frees, 0, what + ": heap frees inside processBlock");
        expect (r.finite, what + ": NaN or Inf in the output");
        expect (r.peak < 16.0f, what + ": output peaked at " + juce::String (r.peak));
    }

    void runTest() override
    {
        const double rates[] = { 44100.0, 48000.0, 88200.0, 96000.0, 192000.0 };
        const int sizes[] = { 32, 64, 128, 256, 512, 1024, 2048 };

        beginTest ("Learner EQ: every rate and block size, bands gliding, no allocation, no NaN");
        {
            for (auto rate : rates)
                for (auto size : sizes)
                {
                    LearnerEQProcessor eq;
                    eq.addBand (120.0f, 6.0f, EQCoefficients::BandType::lowShelf);
                    eq.addBand (3000.0f, -4.0f, EQCoefficients::BandType::bell);
                    eq.addBand (40.0f, 0.0f, EQCoefficients::BandType::highPass);
                    eq.addBand (12000.0f, 3.0f, EQCoefficients::BandType::highShelf);

                    const auto r = run (eq, rate, size, 24, [&] (int b)
                    {
                        // Sweeps across the whole range, so every band is
                        // gliding - the path that used to allocate.
                        const auto t = (float) b / 23.0f;
                        setParam (eq.apvts, LearnerEQProcessor::freqParamId (0), 20.0f * std::pow (1000.0f, t));
                        setParam (eq.apvts, LearnerEQProcessor::gainParamId (0), -18.0f + 36.0f * t);
                        setParam (eq.apvts, LearnerEQProcessor::qParamId (1), 0.1f + 17.0f * t);
                        setParam (eq.apvts, LearnerEQProcessor::freqParamId (1), 20000.0f - 19000.0f * t);
                        setParam (eq.apvts, LearnerEQProcessor::typeParamId (1), (float) (b % 6));
                        setParam (eq.apvts, LearnerEQProcessor::onParamId (3), (b / 4) % 2 == 0 ? 1.0f : 0.0f);
                        setParam (eq.apvts, LearnerEQProcessor::bypassParamId, b == 12 ? 1.0f : 0.0f);
                    });

                    check ("EQ at " + juce::String (rate) + " Hz / " + juce::String (size), r);
                }
        }

        beginTest ("Learner Comp: every rate and block size, knobs moving, no allocation, no NaN");
        {
            for (auto rate : rates)
                for (auto size : sizes)
                {
                    LearnerCompProcessor comp;
                    const auto r = run (comp, rate, size, 24, [&] (int b)
                    {
                        const auto t = (float) b / 23.0f;
                        setParam (comp.apvts, "threshold", -60.0f + 60.0f * t);
                        setParam (comp.apvts, "ratio", 1.0f + 19.0f * t);
                        setParam (comp.apvts, "attack", 0.1f + 100.0f * t);
                        setParam (comp.apvts, "release", 10.0f + 900.0f * t);
                        setParam (comp.apvts, "knee", 18.0f * t);
                        setParam (comp.apvts, "makeup", 24.0f * t);
                        setParam (comp.apvts, "dryWet", 100.0f * (1.0f - t));
                        setParam (comp.apvts, LearnerCompProcessor::bypassParamId, b == 12 ? 1.0f : 0.0f);
                    });

                    check ("Comp at " + juce::String (rate) + " Hz / " + juce::String (size), r);
                }
        }

        beginTest ("Learner Verb: every rate and block size, type switching, no allocation, no NaN");
        {
            for (auto rate : rates)
                for (auto size : sizes)
                {
                    LearnerVerbProcessor verb;
                    const auto r = run (verb, rate, size, 24, [&] (int b)
                    {
                        const auto t = (float) b / 23.0f;
                        setParam (verb.apvts, "type", (float) ((b / 3) % 4));
                        setParam (verb.apvts, "decay", 0.2f + 9.0f * t);
                        setParam (verb.apvts, "preDelay", 250.0f * t);
                        setParam (verb.apvts, "size", 100.0f * t);
                        setParam (verb.apvts, "damping", 100.0f * (1.0f - t));
                        setParam (verb.apvts, "width", 100.0f * t);
                        setParam (verb.apvts, LearnerVerbProcessor::bypassParamId, b == 12 ? 1.0f : 0.0f);
                    });

                    check ("Verb at " + juce::String (rate) + " Hz / " + juce::String (size), r);
                }
        }

        beginTest ("a block longer than the host announced does not allocate either");
        {
            // Some hosts send more samples than prepareToPlay promised
            // (offline bounces). The copies each processor keeps are sized
            // with headroom for exactly this.
            LearnerEQProcessor eq;
            eq.prepareToPlay (48000.0, 256);
            juce::AudioBuffer<float> big (2, 4096);
            big.clear();
            juce::MidiBuffer midi;
            eq.processBlock (big, midi);   // first call may settle

            RtAlloc::allocations = 0;
            RtAlloc::armed = true;
            eq.processBlock (big, midi);
            RtAlloc::armed = false;
            expectEquals (RtAlloc::allocations, 0);
        }

        beginTest ("hearing compensation and the probe tone: no allocation, coefficients swapped mid-stream");
        {
            // ADR 051. The compensation's coefficients arrive from the
            // message thread while audio runs; the probe's requests too.
            for (auto rate : rates)
            {
                HearingCompensation::Processor compensation;
                ProbeTone probe;
                compensation.prepare (rate);
                probe.prepare (rate);

                juce::AudioBuffer<float> buffer (2, 512);
                juce::Random random (5);
                RtAlloc::allocations = 0;
                RtAlloc::frees = 0;

                for (int b = 0; b < 40; ++b)
                {
                    // Message-thread side, not counted.
                    if (b % 5 == 0)
                    {
                        std::array<float, HearingProfile::numFrequencies> gains {};
                        gains[(size_t) (b / 5) % gains.size()] = 2.0f + (float) (b % 7);
                        compensation.setBands (HearingCompensation::makeBands (HearingProfile::frequencies, gains),
                                               HearingCompensation::makeBands (HearingProfile::frequencies, gains), b % 10 != 5);
                        probe.present (b % 2, 1000.0f * (float) (1 + b % 8), -40.0f, 0.01, b % 3 == 0);
                    }

                    for (int c = 0; c < 2; ++c)
                        for (int i = 0; i < 512; ++i)
                            buffer.setSample (c, i, (random.nextFloat() * 2.0f - 1.0f) * 0.5f);

                    RtAlloc::armed = true;
                    compensation.process (buffer);
                    RtAlloc::armed = false;

                    for (int c = 0; c < 2; ++c)
                        for (int i = 0; i < 512; ++i)
                            expect (std::isfinite (buffer.getSample (c, i)));

                    RtAlloc::armed = true;
                    probe.render (buffer);
                    RtAlloc::armed = false;
                }

                expectEquals (RtAlloc::allocations, 0, "hearing at " + juce::String (rate));
                expectEquals (RtAlloc::frees, 0);
            }
        }

        beginTest ("training beds are freed once no block can be reading them");
        {
            juce::PropertiesFile::Options options;
            options.applicationName = "RealtimeSafetyTest";
            options.filenameSuffix = ".settings";
            options.folderName = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                     .getChildFile ("abcTrain-rt-test").getFullPathName();
            juce::PropertiesFile properties (options);
            ReferenceAudioLibrary library (properties);
            PracticeAudioSource source (library);
            source.setEnabled (true);
            source.prepare (44100.0);

            for (int i = 0; i < 20; ++i)
            {
                juce::AudioBuffer<float> bed (2, 1024);
                bed.clear();
                source.publishOverrideBuffer (std::move (bed));

                juce::AudioBuffer<float> block (2, 256);
                source.fillBlock (block);
            }

            // The published bed, and at most the one the last block used.
            expect (source.getNumHeldOverrides() <= 2,
                    "beds held: " + juce::String (source.getNumHeldOverrides()));

            source.clearOverrideBuffer();
            juce::AudioBuffer<float> block (2, 256);
            source.fillBlock (block);
            source.clearOverrideBuffer();
            expectEquals (source.getNumHeldOverrides(), 0);
        }

        // ---- Learning-state transitions: everything a module, preset or A/B click
        // does before a block runs must not push work (or allocations) into the next
        // processBlock, and deferred fades (bed crossfades, type fades, glide) must
        // stay allocation-free inside processBlock. Counters are armed ONLY around
        // processBlock; message-thread UI work happens before armed = true.

        beginTest ("module, lesson, preset and A/B transitions around processBlock: no audio-thread allocations");
        {
            const double transRates[] = { 44100.0, 48000.0, 96000.0 };
            const int transSizes[] = { 32, 64, 128, 512 };

            auto counted = [] (juce::AudioProcessor& p, juce::AudioBuffer<float>& b, juce::MidiBuffer& midi, Report& rep)
            {
                RtAlloc::allocations = 0;
                RtAlloc::frees = 0;
                RtAlloc::armed = true;
                p.processBlock (b, midi);
                RtAlloc::armed = false;

                rep.allocations += RtAlloc::allocations;
                rep.frees += RtAlloc::frees;
                for (int ch = 0; ch < b.getNumChannels(); ++ch)
                    for (int i = 0; i < b.getNumSamples(); ++i)
                    {
                        const auto v = b.getSample (ch, i);
                        if (! std::isfinite (v))
                            rep.finite = false;
                        else
                            rep.peak = juce::jmax (rep.peak, std::abs (v));
                    }
            };

            const auto fillNoise = [] (juce::AudioBuffer<float>& b, juce::Random& rng)
            {
                for (int ch = 0; ch < b.getNumChannels(); ++ch)
                    for (int i = 0; i < b.getNumSamples(); ++i)
                        b.setSample (ch, i, (rng.nextFloat() * 2.0f - 1.0f) * 0.25f);
            };

            for (auto rate : transRates)
                for (auto size : transSizes)
                {
                    // Learner EQ: bands added/removed, type/slope switches, overrides and A/B slots.
                    {
                        LearnerEQProcessor eq;
                        eq.setPlayConfigDetails (2, 2, rate, size);
                        eq.prepareToPlay (rate, size);
                        ABCompare ab (eq.apvts, { LearnerEQProcessor::bypassParamId });
                        juce::AudioBuffer<float> buf (2, size);
                        juce::MidiBuffer midi;
                        juce::Random rng (42);
                        Report rep;

                        for (int warm = 0; warm < 6; ++warm)
                        {
                            fillNoise (buf, rng);
                            eq.processBlock (buf, midi);
                        }

                        for (int it = 0; it < 60; ++it)
                        {
                            // Message-thread / host side, outside the counted region.
                            if (it % 6 == 0)
                                eq.addBand (200.0f + 50.0f * (float) it, 4.0f, EQCoefficients::BandType::bell);
                            if (it % 6 == 3)
                                eq.removeBand (it % LearnerEQProcessor::maxBands);

                            setParam (eq.apvts, LearnerEQProcessor::freqParamId (it % 4), 100.0f + 500.0f * (it % 10));
                            setParam (eq.apvts, LearnerEQProcessor::gainParamId (it % 4), -12.0f + (float) (it % 24));
                            setParam (eq.apvts, LearnerEQProcessor::typeParamId (it % 4), (float) (it % 6));
                            setParam (eq.apvts, LearnerEQProcessor::slopeParamId (it % 4), (float) (it % 4));
                            setParam (eq.apvts, LearnerEQProcessor::bypassParamId, it % 9 == 4 ? 1.0f : 0.0f);

                            if (it % 3 == 0)
                                eq.setCheckOverride (LearnerEQProcessor::gainParamId (it % 3), 8.0f - (float) (it % 5));
                            else if (it % 3 == 1)
                                eq.clearCheckOverride();

                            if (it % 4 == 0)
                            {
                                juce::AudioBuffer<float> bed (2, 1024);
                                for (int i = 0; i < 1024; ++i)
                                {
                                    const auto s = 0.3f * std::sin (juce::MathConstants<float>::twoPi * 220.0f * (float) i / (float) rate);
                                    bed.setSample (0, i, s);
                                    bed.setSample (1, i, s);
                                }
                                eq.getPracticeSource().publishOverrideBuffer (std::move (bed));
                            }
                            else if (it % 4 == 2)
                            {
                                eq.getPracticeSource().clearOverrideBuffer();
                            }

                            if (it % 5 == 0)
                            {
                                setParam (eq.apvts, LearnerEQProcessor::freqParamId (0), 800.0f);
                                ab.select (1 - ab.getActive());
                            }

                            fillNoise (buf, rng);
                            counted (eq, buf, midi, rep);
                        }

                        eq.getPracticeSource().clearOverrideBuffer();
                        check ("EQ transitions at " + juce::String (rate) + " Hz / " + juce::String (size), rep);
                    }

                    // Learner Comp: preset buttons, check overrides, sidechain mode changes and beds.
                    {
                        LearnerCompProcessor comp;
                        comp.setPlayConfigDetails (2, 2, rate, size);
                        comp.prepareToPlay (rate, size);
                        ABCompare ab (comp.apvts, { LearnerCompProcessor::bypassParamId });
                        juce::AudioBuffer<float> buf (2, size);
                        juce::MidiBuffer midi;
                        juce::Random rng (77);
                        Report rep;

                        for (int warm = 0; warm < 6; ++warm)
                        {
                            fillNoise (buf, rng);
                            comp.processBlock (buf, midi);
                        }

                        for (int it = 0; it < 60; ++it)
                        {
                            if (it % 5 == 0)
                                comp.applyPreset (it % 4);
                            setParam (comp.apvts, LearnerCompProcessor::thresholdParamId, -50.0f + (float) (it % 40));
                            setParam (comp.apvts, LearnerCompProcessor::ratioParamId, 1.0f + (float) (it % 18));
                            setParam (comp.apvts, LearnerCompProcessor::scSourceParamId, (float) (it % 3));
                            setParam (comp.apvts, LearnerCompProcessor::scHpfParamId, it % 2 == 0 ? 20.0f : 120.0f);
                            setParam (comp.apvts, LearnerCompProcessor::scListenParamId, it % 11 == 0 ? 1.0f : 0.0f);
                            setParam (comp.apvts, LearnerCompProcessor::bypassParamId, it % 8 == 0 ? 1.0f : 0.0f);

                            if (it % 3 == 0)
                                comp.setCheckOverride (LearnerCompProcessor::thresholdParamId, -30.0f + (float) (it % 12));
                            else if (it % 3 == 1)
                                comp.clearCheckOverride();

                            if (it % 4 == 0)
                            {
                                juce::AudioBuffer<float> bed (2, 1024);
                                for (int i = 0; i < 1024; ++i)
                                {
                                    const auto s = 0.4f * std::sin (juce::MathConstants<float>::twoPi * 110.0f * (float) i / (float) rate);
                                    bed.setSample (0, i, s);
                                    bed.setSample (1, i, s);
                                }
                                comp.getPracticeSource().publishOverrideBuffer (std::move (bed));
                            }
                            else if (it % 4 == 2)
                            {
                                comp.getPracticeSource().clearOverrideBuffer();
                            }

                            if (it % 5 == 2)
                            {
                                setParam (comp.apvts, LearnerCompProcessor::makeupParamId, (float) (it % 12));
                                ab.select (1 - ab.getActive());
                            }

                            fillNoise (buf, rng);
                            counted (comp, buf, midi, rep);
                        }

                        comp.getPracticeSource().clearOverrideBuffer();
                        check ("Comp transitions at " + juce::String (rate) + " Hz / " + juce::String (size), rep);
                    }

                    // Learner Verb: routing Insert/Send, overrides, rapid type retargets, beds and A/B.
                    {
                        LearnerVerbProcessor verb;
                        verb.setPlayConfigDetails (2, 2, rate, size);
                        verb.prepareToPlay (rate, size);
                        ABCompare ab (verb.apvts, { LearnerVerbProcessor::bypassParamId });
                        juce::AudioBuffer<float> buf (2, size);
                        juce::MidiBuffer midi;
                        juce::Random rng (99);
                        Report rep;

                        for (int warm = 0; warm < 6; ++warm)
                        {
                            fillNoise (buf, rng);
                            verb.processBlock (buf, midi);
                        }

                        for (int it = 0; it < 60; ++it)
                        {
                            // Type changes faster than the 20 ms crossfade, including
                            // switches back to the still-playing type.
                            const int typeStep = it % 6 < 2 ? 1 : (it % 6 < 4 ? 2 : 0);
                            setParam (verb.apvts, LearnerVerbProcessor::typeParamId, (float) typeStep);
                            setParam (verb.apvts, LearnerVerbProcessor::decayParamId, 0.5f + (float) (it % 50) * 0.1f);
                            setParam (verb.apvts, LearnerVerbProcessor::routingParamId, (float) ((it / 4) % 2));
                            setParam (verb.apvts, LearnerVerbProcessor::bypassParamId, it % 10 == 0 ? 1.0f : 0.0f);
                            verb.setSimulatesSendBus ((it / 8) % 2 == 1);

                            if (it % 3 == 0)
                                verb.setCheckOverride (LearnerVerbProcessor::decayParamId, 0.8f + (float) (it % 20) * 0.1f);
                            else if (it % 3 == 1)
                                verb.clearCheckOverride();

                            if (it % 4 == 0)
                            {
                                juce::AudioBuffer<float> bed (2, 1024);
                                for (int i = 0; i < 1024; ++i)
                                {
                                    const auto s = 0.3f * std::sin (juce::MathConstants<float>::twoPi * 330.0f * (float) i / (float) rate);
                                    bed.setSample (0, i, s);
                                    bed.setSample (1, i, s);
                                }
                                verb.getPracticeSource().publishOverrideBuffer (std::move (bed));
                            }
                            else if (it % 4 == 2)
                            {
                                verb.getPracticeSource().clearOverrideBuffer();
                            }

                            if (it % 7 == 0)
                            {
                                setParam (verb.apvts, LearnerVerbProcessor::widthParamId, (float) (it % 100));
                                ab.select (1 - ab.getActive());
                            }

                            fillNoise (buf, rng);
                            counted (verb, buf, midi, rep);
                        }

                        verb.getPracticeSource().clearOverrideBuffer();
                        check ("Verb transitions at " + juce::String (rate) + " Hz / " + juce::String (size), rep);
                    }
                }
        }

        beginTest ("type switches run to completion (fade-out, tank reset, new algorithm) with zero allocations");
        {
            // Existing type-switch checks ran only 24 blocks of 32 samples = 768
            // samples, shorter than the 20 ms fade-out alone (882 samples at
            // 44.1 kHz), so the switch completion and the new algorithm were
            // never reached inside armed. Here each requested type is held long
            // enough to finish both fades under armed on every block.
            const double tsRates[] = { 44100.0, 48000.0, 96000.0 };
            const int tsSizes[] = { 32, 64, 512 };

            for (auto rate : tsRates)
                for (auto size : tsSizes)
                {
                    LearnerVerbProcessor verb;
                    verb.setPlayConfigDetails (2, 2, rate, size);
                    verb.prepareToPlay (rate, size);
                    juce::AudioBuffer<float> buf (2, size);
                    juce::MidiBuffer midi;
                    juce::Random rng (123);

                    const int blocksPerSwitch = (int) std::ceil (0.07 * rate / (double) size) + 8;
                    Report rep;

                    for (int targetType = 0; targetType < 8; ++targetType)
                    {
                        setParam (verb.apvts, LearnerVerbProcessor::typeParamId, (float) (targetType % 4));
                        for (int b = 0; b < blocksPerSwitch; ++b)
                        {
                            for (int ch = 0; ch < 2; ++ch)
                                for (int i = 0; i < size; ++i)
                                    buf.setSample (ch, i, (rng.nextFloat() * 2.0f - 1.0f) * 0.3f);

                            RtAlloc::allocations = 0;
                            RtAlloc::frees = 0;
                            RtAlloc::armed = true;
                            verb.processBlock (buf, midi);
                            RtAlloc::armed = false;

                            rep.allocations += RtAlloc::allocations;
                            rep.frees += RtAlloc::frees;
                            for (int ch = 0; ch < 2; ++ch)
                                for (int i = 0; i < size; ++i)
                                {
                                    const auto v = buf.getSample (ch, i);
                                    if (! std::isfinite (v))
                                        rep.finite = false;
                                    else
                                        rep.peak = juce::jmax (rep.peak, std::abs (v));
                                }
                        }
                    }

                    check ("Verb completed type switches at " + juce::String (rate) + " Hz / " + juce::String (size), rep);
                }
        }

        beginTest ("external sidechain input path allocates nothing inside processBlock");
        {
            LearnerCompProcessor comp;
            auto layout = comp.getBusesLayout();
            layout.inputBuses.getReference (1) = juce::AudioChannelSet::stereo();
            comp.setBusesLayout (layout);
            comp.setPlayConfigDetails (2, 2, 48000.0, 256);
            // Re-apply sidechain-enabled layout after setPlayConfigDetails, as a host would.
            layout = comp.getBusesLayout();
            layout.inputBuses.getReference (1) = juce::AudioChannelSet::stereo();
            comp.setBusesLayout (layout);
            comp.prepareToPlay (48000.0, 256);

            juce::AudioBuffer<float> buf (4, 256);
            juce::MidiBuffer midi;
            juce::Random rng (55);

            for (int b = 0; b < 24; ++b)
            {
                setParam (comp.apvts, LearnerCompProcessor::scSourceParamId, b % 2 == 0 ? 1.0f : 0.0f);
                setParam (comp.apvts, LearnerCompProcessor::scHpfParamId, b % 3 == 0 ? 20.0f : 200.0f);
                setParam (comp.apvts, LearnerCompProcessor::scListenParamId, b % 5 == 0 ? 1.0f : 0.0f);
                for (int ch = 0; ch < 4; ++ch)
                    for (int i = 0; i < 256; ++i)
                        buf.setSample (ch, i, (rng.nextFloat() * 2.0f - 1.0f) * 0.4f);

                RtAlloc::allocations = 0;
                RtAlloc::frees = 0;
                RtAlloc::armed = true;
                comp.processBlock (buf, midi);
                RtAlloc::armed = false;

                expectEquals (RtAlloc::allocations, 0);
                expectEquals (RtAlloc::frees, 0);
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < 256; ++i)
                        expect (std::isfinite (buf.getSample (ch, i)));
            }
        }

        beginTest ("silence and near-full-scale inputs at 44.1/48/96 kHz, blocks 32..512: finite and no allocation");
        {
            const double quietRates[] = { 44100.0, 48000.0, 96000.0 };
            const int quietSizes[] = { 32, 64, 128, 512 };

            for (auto rate : quietRates)
                for (auto size : quietSizes)
                {
                    LearnerEQProcessor eq;
                    eq.setPlayConfigDetails (2, 2, rate, size);
                    eq.prepareToPlay (rate, size);
                    setParam (eq.apvts, LearnerEQProcessor::gainParamId (0), 12.0f);
                    setParam (eq.apvts, LearnerEQProcessor::qParamId (0), 6.0f);

                    LearnerCompProcessor comp;
                    comp.setPlayConfigDetails (2, 2, rate, size);
                    comp.prepareToPlay (rate, size);
                    setParam (comp.apvts, LearnerCompProcessor::thresholdParamId, -48.0f);
                    setParam (comp.apvts, LearnerCompProcessor::ratioParamId, 20.0f);
                    setParam (comp.apvts, LearnerCompProcessor::attackParamId, 0.1f);

                    LearnerVerbProcessor verb;
                    verb.setPlayConfigDetails (2, 2, rate, size);
                    verb.prepareToPlay (rate, size);
                    setParam (verb.apvts, LearnerVerbProcessor::decayParamId, 6.0f);
                    setParam (verb.apvts, LearnerVerbProcessor::dryWetParamId, 70.0f);

                    juce::AudioProcessor* procs[] { &eq, &comp, &verb };
                    juce::AudioBuffer<float> buf (2, size);
                    juce::MidiBuffer midi;
                    double phase = 0.0;

                    for (auto* p : procs)
                    {
                        Report repSilence, repLoud;
                        for (int pass = 0; pass < 12; ++pass)
                        {
                            buf.clear();
                            RtAlloc::allocations = 0;
                            RtAlloc::frees = 0;
                            RtAlloc::armed = true;
                            p->processBlock (buf, midi);
                            RtAlloc::armed = false;
                            repSilence.allocations += RtAlloc::allocations;
                            repSilence.frees += RtAlloc::frees;
                            for (int ch = 0; ch < 2; ++ch)
                                for (int i = 0; i < size; ++i)
                                    if (! std::isfinite (buf.getSample (ch, i)))
                                        repSilence.finite = false;

                            for (int ch = 0; ch < 2; ++ch)
                                for (int i = 0; i < size; ++i)
                                {
                                    const auto v = 0.95f * std::sin ((float) ((phase + i) * 2.0 * juce::MathConstants<double>::pi * 997.0 / rate));
                                    buf.setSample (ch, i, v);
                                }
                            phase += size;

                            RtAlloc::allocations = 0;
                            RtAlloc::frees = 0;
                            RtAlloc::armed = true;
                            p->processBlock (buf, midi);
                            RtAlloc::armed = false;
                            repLoud.allocations += RtAlloc::allocations;
                            repLoud.frees += RtAlloc::frees;
                            for (int ch = 0; ch < 2; ++ch)
                                for (int i = 0; i < size; ++i)
                                {
                                    const auto v = buf.getSample (ch, i);
                                    if (! std::isfinite (v))
                                        repLoud.finite = false;
                                    else
                                        repLoud.peak = juce::jmax (repLoud.peak, std::abs (v));
                                }
                        }

                        const auto tag = juce::String (rate) + " Hz / " + juce::String (size);
                        check ("silence at " + tag, repSilence);
                        expect (repLoud.allocations == 0 && repLoud.frees == 0 && repLoud.finite && repLoud.peak < 16.0f,
                                "loud input at " + tag + ": alloc " + juce::String (repLoud.allocations)
                                + " free " + juce::String (repLoud.frees) + " finite "
                                + juce::String (repLoud.finite ? 1 : 0) + " peak " + juce::String (repLoud.peak));
                    }
                }
        }
        beginTest ("OwnPluginPlayer: dry matches latency of A (256 samples), switches cleanly, zero heap alloc");
        {
            auto rig = std::make_unique<OwnPluginPlayer::Rig>();
            rig->a = std::make_unique<MockDelayPlugin> (256);
            rig->b = std::make_unique<MockDelayPlugin> (256);

            rig->loop.setSize (2, 4096);
            rig->loop.clear();
            rig->loop.setSample (0, 500, 1.0f);
            rig->loop.setSample (1, 500, 1.0f);

            for (auto* p : { rig->a.get(), rig->b.get() })
            {
                p->setPlayConfigDetails (2, 2, 48000.0, 256);
                p->prepareToPlay (48000.0, 256);
            }

            OwnPluginPlayer player;
            player.prepare (48000.0, 256);
            player.setRig (std::move (rig));
            player.setLoudnessMatch (false);   // impulse loop: compare pure timing directly

            auto measurePeak = [&player] (OwnPluginPlayer::Listen mode, int& allocs, int& frees)
            {
                player.setListen (mode);
                juce::AudioBuffer<float> out (2, 256);

                // 16 blocks = exactly one 4096-sample loop period: loopPos returns
                // to the same phase for every phase below, and 25 ms crossfade settles.
                for (int b = 0; b < 16; ++b)
                    player.process (out);

                std::vector<float> collected (4096, 0.0f);
                allocs = 0;
                frees = 0;
                int idx = 0;
                for (int b = 0; b < 16; ++b)
                {
                    out.clear();
                    RtAlloc::allocations = 0;
                    RtAlloc::frees = 0;
                    RtAlloc::armed = true;
                    player.process (out);
                    RtAlloc::armed = false;
                    allocs += RtAlloc::allocations;
                    frees += RtAlloc::frees;
                    for (int i = 0; i < 256; ++i)
                        collected[(size_t) (idx++)] = out.getSample (0, i);
                }

                int peakIdx = 0;
                float peakVal = 0.0f;
                for (int i = 0; i < 4096; ++i)
                    if (std::abs (collected[(size_t) i]) > peakVal)
                    {
                        peakVal = std::abs (collected[(size_t) i]);
                        peakIdx = i;
                    }
                return peakIdx;
            };

            int allocA = 0, freeA = 0, allocDry = 0, freeDry = 0;
            const int peakA = measurePeak (OwnPluginPlayer::Listen::a, allocA, freeA);
            const int peakDry = measurePeak (OwnPluginPlayer::Listen::dry, allocDry, freeDry);

            expectEquals (peakA, peakDry);   // dry and A arrive at the exact same sample
            expect (peakA > 0, "no impulse found at all in A output");
            expectEquals (allocA, 0);
            expectEquals (freeA, 0);
            expectEquals (allocDry, 0);
            expectEquals (freeDry, 0);

            // Switching A <-> dry on a continuous aligned sine loop: bounded slope, no phase jump clicks.
            auto sineRig = std::make_unique<OwnPluginPlayer::Rig>();
            sineRig->a = std::make_unique<MockDelayPlugin> (256);
            sineRig->b = std::make_unique<MockDelayPlugin> (256);
            sineRig->loop.setSize (2, 4096);
            for (int i = 0; i < 4096; ++i)
            {
                const float s = 0.4f * (float) std::sin (2.0 * juce::MathConstants<double>::pi * 187.5 * (double) i / 48000.0);
                sineRig->loop.setSample (0, i, s);
                sineRig->loop.setSample (1, i, s);
            }
            for (auto* p : { sineRig->a.get(), sineRig->b.get() })
            {
                p->setPlayConfigDetails (2, 2, 48000.0, 256);
                p->prepareToPlay (48000.0, 256);
            }
            player.setLoudnessMatch (false);
            player.setRig (std::move (sineRig));
            player.setListen (OwnPluginPlayer::Listen::a);
            juce::AudioBuffer<float> switchOut (2, 256);
            for (int b = 0; b < 8; ++b)
                player.process (switchOut);   // settle crossfade once
            float prev = switchOut.getSample (0, 255), maxJump = 0.0f;
            for (int b = 0; b < 40; ++b)
            {
                player.setListen ((b % 2 == 0) ? OwnPluginPlayer::Listen::dry : OwnPluginPlayer::Listen::a);
                player.process (switchOut);
                for (int i = 0; i < 256; ++i)
                {
                    const float v = switchOut.getSample (0, i);
                    maxJump = juce::jmax (maxJump, std::abs (v - prev));
                    prev = v;
                }
            }
            expect (maxJump < 0.03f, "switching dry<->a produced a phase-jump click: " + juce::String (maxJump));
            player.setRig (nullptr);
        }

        beginTest ("OutputPeakLimiter: zero heap allocations/frees inside process on loud input");
        {
            OutputPeakLimiter lim;
            lim.prepare (48000.0, 512, 2);
            juce::AudioBuffer<float> buf (2, 512);

            for (int i = 0; i < 512; ++i)
            {
                buf.setSample (0, i, 1.4f);
                buf.setSample (1, i, -1.4f);
            }
            for (int b = 0; b < 4; ++b)
                lim.process (buf);

            int allocs = 0, frees = 0;
            float peak = 0.0f;
            for (int b = 0; b < 50; ++b)
            {
                RtAlloc::allocations = 0;
                RtAlloc::frees = 0;
                RtAlloc::armed = true;
                lim.process (buf);
                RtAlloc::armed = false;
                allocs += RtAlloc::allocations;
                frees += RtAlloc::frees;
                for (int i = 0; i < 512; ++i)
                {
                    peak = juce::jmax (peak, std::abs (buf.getSample (0, i)));
                    expect (std::isfinite (buf.getSample (0, i)));
                }
            }
            expectEquals (allocs, 0);
            expectEquals (frees, 0);
            expect (peak <= 0.891f, "limiter peak exceeded ceiling: " + juce::String (peak));
        }
    }
};

static RealtimeSafetyTest realtimeSafetyTest;
