#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "shared/dsp/OutputPeakLimiter.h"
#include "shared/audio/ActiveRmsNorm.h"
#include "shared/audio/ReferenceAudioLibrary.h"
#include <cmath>
#include <vector>

// Stage-1 tests for AUD-OUT-PEAK-NO-LIMITER and AUD-IMPORT-NO-LOUDNESS-NORM.
class AudioSafetyStage1Test : public juce::UnitTest
{
public:
    AudioSafetyStage1Test() : juce::UnitTest ("AudioSafetyStage1", "Safety") {}

    static juce::File writeToneWav (const juce::File& destination, double sampleRate, int numSamples,
                                    double freqHz, float amplitude)
    {
        destination.getParentDirectory().createDirectory();
        destination.deleteFile();

        juce::AudioBuffer<float> buf (1, numSamples);
        for (int i = 0; i < numSamples; ++i)
            buf.setSample (0, i, (float) (amplitude * std::sin (2.0 * juce::MathConstants<double>::pi * freqHz * (double) i / sampleRate)));

        juce::WavAudioFormat wav;
        auto stream = destination.createOutputStream();
        std::unique_ptr<juce::AudioFormatWriter> writer (
            wav.createWriterFor (stream.get(), sampleRate, 1, 16, {}, 0));
        if (writer != nullptr)
        {
            stream.release();
            writer->writeFromAudioSampleBuffer (buf, 0, numSamples);
        }
        return destination;
    }

    static juce::PropertiesFile::Options tempProps (const juce::String& tag)
    {
        juce::PropertiesFile::Options o;
        o.applicationName = "EarTrainerTests";
        o.filenameSuffix = "settings";
        o.folderName = "EarTrainerTests_stage1_" + tag;
        o.commonToAllUsers = false;
        o.getDefaultFile().deleteFile();
        return o;
    }

    void runTest() override
    {
        beginTest ("limiter is exactly unity below ceiling at normal output levels");
        {
            OutputPeakLimiter lim;
            lim.prepare (48000.0, 512, 2);

            std::vector<float> src ((size_t) (512 * 10));
            for (size_t i = 0; i < src.size(); ++i)
                src[i] = 0.6f * (float) std::sin (2.0 * 3.14159265358979323846 * 997.0 * (double) i / 48000.0);

            std::vector<float> rendered ((size_t) (512 * 10), 0.0f);
            for (int b = 0; b < 10; ++b)
            {
                juce::AudioBuffer<float> block (2, 512);
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < 512; ++i)
                        block.setSample (ch, i, src[(size_t) (b * 512 + i)]);
                lim.process (block);
                for (int i = 0; i < 512; ++i)
                    rendered[(size_t) (b * 512 + i)] = block.getSample (0, i);
            }

            const int la = lim.getLookaheadSamples();
            float maxErr = 0.0f;
            for (int i = la; i < (int) rendered.size(); ++i)
                maxErr = juce::jmax (maxErr, std::abs (rendered[(size_t) i] - src[(size_t) (i - la)]));

            expect (maxErr < 1.0e-5f, "normal signal changed beyond look-ahead delay: err=" + juce::String (maxErr));
            expectWithinAbsoluteError (lim.getGain(), 1.0f, 1.0e-6f);
        }

        beginTest ("limiter output never exceeds ceiling at +6 dB output gain or +12 dB peaks");
        {
            OutputPeakLimiter lim;
            lim.prepare (48000.0, 512, 2);
            const float maxGainFactor = (float) juce::Decibels::decibelsToGain (6.0);   // maxOutputGainDb
            float minGain = 1.0f;
            float maxPeak = 0.0f;

            juce::Random random (321);
            for (int b = 0; b < 40; ++b)
            {
                juce::AudioBuffer<float> block (2, 512);
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < 512; ++i)
                    {
                        // Mix of full-scale sine, square edges and random impulses, then +6 dB user volume.
                        float x = (b % 3 == 0) ? ((i / 24) % 2 == 0 ? 1.0f : -1.0f)
                                : (b % 3 == 1) ? (random.nextFloat() < 0.02f ? (random.nextBool() ? 1.0f : -1.0f) : 0.05f)
                                               : (float) std::sin (2.0 * 3.14159265358979 * 220.0 * (b * 512 + i) / 48000.0);
                        block.setSample (ch, i, x * maxGainFactor * (ch == 0 ? 1.0f : -1.0f));
                    }

                lim.process (block);
                minGain = juce::jmin (minGain, lim.getGain());
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < 512; ++i)
                    {
                        const float v = block.getSample (ch, i);
                        expect (std::isfinite (v));
                        maxPeak = juce::jmax (maxPeak, std::abs (v));
                        expect (std::abs (v) <= 0.891f);
                    }
                expect (lim.getGain() <= 1.0f + 1.0e-6f);
            }

            expect (minGain < 0.7f, "limiter did not attenuate loud +6 dB signal: minGain=" + juce::String (minGain));
            expect (maxPeak > 0.85f, "ceiling was far below expected");
        }

        beginTest ("limiter release recovers monotonically to 1 without overshoot, pumping or clicks");
        {
            OutputPeakLimiter lim;
            lim.prepare (48000.0, 512, 2);

            for (int b = 0; b < 12; ++b)
            {
                juce::AudioBuffer<float> loud (2, 512);
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < 512; ++i)
                        loud.setSample (ch, i, 1.8f);
                lim.process (loud);
            }
            expect (lim.getGain() < 0.8f);

            float prevGain = lim.getGain();
            float maxQuietStep = 0.0f;
            float prevSample = 0.0f;
            int sampleCounter = 0;

            // 3 seconds of quiet tone at 0.2 peak: well below ceiling.
            const int quietBlocks = 282;
            for (int b = 0; b < quietBlocks; ++b)
            {
                juce::AudioBuffer<float> quiet (2, 512);
                for (int i = 0; i < 512; ++i)
                {
                    const float v = 0.2f * (float) std::sin (2.0 * 3.141592653589793 * 440.0 * (double) sampleCounter++ / 48000.0);
                    quiet.setSample (0, i, v);
                    quiet.setSample (1, i, v);
                }
                lim.process (quiet);

                const float g = lim.getGain();
                expect (g >= prevGain - 0.002f, "gain dipped while input was quiet (pumping)");
                expect (g <= 1.0f + 1.0e-6f, "gain overshot unity (pumping)");
                prevGain = g;

                // After first 0.5 s of recovery check output slope continuity (no clicks).
                for (int i = 0; i < 512; ++i)
                {
                    const float s = quiet.getSample (0, i);
                    if (b > 48)
                        maxQuietStep = juce::jmax (maxQuietStep, std::abs (s - prevSample));
                    prevSample = s;
                }
            }

            expect (lim.getGain() > 0.999f, "gain did not return to unity after 3 s: " + juce::String (lim.getGain()));
            expect (maxQuietStep < 0.03f, "output click detected in quiet recovery: step=" + juce::String (maxQuietStep));
        }

        beginTest ("active RMS norm levels quiet and loud clips, caps boost at +12 dB and peak <= 0.891");
        {
            const double targetDb = (double) ActiveRmsNorm::targetActiveRmsDb;
            auto makeClip = [] (float amp, int burstSamples, int padSamples)
            {
                juce::AudioBuffer<float> b (1, burstSamples + 2 * padSamples);
                b.clear();
                for (int i = 0; i < burstSamples; ++i)
                    b.setSample (0, padSamples + i, amp * (float) std::sin (2.0 * 3.141592653589793 * 500.0 * i / 48000.0));
                return b;
            };

            auto bQuiet = makeClip (0.06f, 24000, 24000);
            auto bLoud = makeClip (0.85f, 24000, 24000);
            const float gainQ = ActiveRmsNorm::gainFor (bQuiet);
            const float gainL = ActiveRmsNorm::gainFor (bLoud);
            expect (gainL < 1.0f);   // loud clip is attenuated towards the target level

            ActiveRmsNorm::apply (bQuiet);
            ActiveRmsNorm::apply (bLoud);

            const auto sQ = ActiveRmsNorm::measure (bQuiet);
            const auto sL = ActiveRmsNorm::measure (bLoud);
            const double rmsQ = 20.0 * std::log10 ((double) sQ.activeRms);
            const double rmsL = 20.0 * std::log10 ((double) sL.activeRms);

            expectWithinAbsoluteError (rmsQ, targetDb, 0.3);
            expectWithinAbsoluteError (rmsL, targetDb, 0.3);
            expect (juce::Decibels::gainToDecibels (gainQ) <= 12.05f);
            expect (sQ.peak <= 0.891f && sL.peak <= 0.891f);

            // Micro-clip shorter than 0.4 s (0.084 s): active RMS still works.
            auto micro = makeClip (0.05f, 4032, 0);
            ActiveRmsNorm::apply (micro);
            const auto sM = ActiveRmsNorm::measure (micro);
            expectWithinAbsoluteError (20.0 * std::log10 ((double) sM.activeRms), targetDb, 0.5);
            expect (sM.peak <= 0.891f);

            // Pure silence never turns up: gain stays 1 and samples stay zero.
            juce::AudioBuffer<float> silence (1, 48000);
            silence.clear();
            expectWithinAbsoluteError (ActiveRmsNorm::gainFor (silence), 1.0f, 1.0e-6f);
            ActiveRmsNorm::apply (silence);
            expectWithinAbsoluteError (silence.getRMSLevel (0, 0, 48000), 0.0f, 1.0e-7f);

            // High crest-factor impulses: peak ceiling binds and stays <= 0.891 with <= +12 dB gain.
            juce::AudioBuffer<float> impulses (1, 48000);
            impulses.clear();
            for (int p = 0; p < 20; ++p)
                for (int i = 0; i < 24; ++i)
                    impulses.setSample (0, p * 2400 + i, 0.95f);
            const float gi = ActiveRmsNorm::gainFor (impulses);
            ActiveRmsNorm::apply (impulses);
            expect (juce::Decibels::gainToDecibels (gi) <= 12.05f);
            expect (ActiveRmsNorm::measure (impulses).peak <= 0.891f);
        }

        beginTest ("importAndSlice levels written user slices by active RMS with peak ceiling");
        {
            const auto root = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                  .getChildFile ("EarTrainerStage1Import_" + juce::String (juce::Random::getSystemRandom().nextInt64())).getNonexistentSibling();
            root.createDirectory();
            const auto outside = root.getSiblingFile (root.getFileName() + "_sources");
            outside.deleteRecursively();
            outside.createDirectory();

            // 24 s continuous 500 Hz tone at peak 0.06 (active RMS about -27.5 dBFS):
            // lift to -18 dBFS needs about +9.5 dB, inside the +12 dB cap.
            const auto src = writeToneWav (outside.getChildFile ("quiet-pad.wav"), 44100.0, 24 * 44100, 500.0, 0.06f);

            {
                auto opts = tempProps ("importnorm");
                juce::PropertiesFile props (opts);
                ReferenceAudioLibrary lib (props);
                lib.setRootFolder (root);

                const int written = lib.importAndSlice (src);
                expect (written > 0, "expected slices from 24 s tone source");

                const auto clips = root.findChildFiles (juce::File::findFiles, true, "*.wav");
                expectEquals (clips.size(), written);

                juce::AudioFormatManager fm;
                fm.registerBasicFormats();
                for (const auto& f : clips)
                {
                    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
                    expect (r != nullptr);
                    if (r == nullptr)
                        continue;
                    juce::AudioBuffer<float> buf ((int) r->numChannels, (int) r->lengthInSamples);
                    r->read (&buf, 0, (int) r->lengthInSamples, 0, true, true);
                    const auto st = ActiveRmsNorm::measure (buf);
                    const double rmsDb = 20.0 * std::log10 ((double) juce::jmax (1.0e-9f, st.activeRms));
                    expectWithinAbsoluteError (rmsDb, (double) ActiveRmsNorm::targetActiveRmsDb, 1.2);
                    expect (st.peak <= 0.891f, "imported slice exceeded peak ceiling");
                }
                expect (src.existsAsFile());
            }
            root.deleteRecursively();
            outside.deleteRecursively();
        }

        beginTest ("ReferenceAudioLibrary: selectFile keeps file levels, resamples 44.1->48 kHz pitch accurately, LRU reuses pointer");
        {
            const auto root = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                  .getChildFile ("EarTrainerStage1Lib_" + juce::String (juce::Random::getSystemRandom().nextInt64()));
            root.deleteRecursively();
            root.createDirectory();

            const auto userDir = root.getChildFile ("OwnLoops");
            writeToneWav (userDir.getChildFile ("tone440.wav"), 44100.0, 44100, 440.0, 0.15f);

            {
                auto opts = tempProps ("pitch");
                juce::PropertiesFile props (opts);
                ReferenceAudioLibrary lib (props);
                lib.setRootFolder (root);

                const auto userFile = userDir.getChildFile ("tone440.wav");
                expect (lib.selectFile (userFile, 48000.0, false));
                const auto* buf = lib.getActiveBuffer();
                expect (buf != nullptr);
                expectEquals (props.getValue ("referenceAudio.selectedFile", juce::String()), juce::String());

                if (buf != nullptr)
                {
                    expect (std::abs (buf->getNumSamples() - 48000) < 300);
                    const auto* firstPtr = buf;
                    expect (lib.selectFile (userFile, 48000.0, false));
                    expect (lib.getActiveBuffer() == firstPtr);

                    const auto* d = buf->getReadPointer (0);
                    const int s0 = 2400, s1 = juce::jmin (buf->getNumSamples(), 45600);
                    int crossings = 0;
                    for (int i = s0 + 1; i < s1; ++i)
                        if (d[i - 1] < 0.0f && d[i] >= 0.0f)
                            ++crossings;
                    expect (crossings >= 384 && crossings <= 408,
                            "pitch shifted after 44.1->48 kHz resample, crossings=" + juce::String (crossings));
                }

                // Built-in and runtime selection preserve the file's own level (normalisation happens at import write).
                juce::File builtInFile;
                for (const auto& cat : lib.getCategories())
                    if (cat.name.startsWith ("Built-in") && ! cat.files.isEmpty())
                    {
                        builtInFile = cat.files.getReference (0);
                        break;
                    }
                expect (builtInFile.existsAsFile());
                if (builtInFile.existsAsFile())
                {
                    juce::AudioFormatManager fm;
                    fm.registerBasicFormats();
                    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (builtInFile));
                    expect (r != nullptr);
                    if (r != nullptr)
                    {
                        juce::AudioBuffer<float> raw ((int) r->numChannels, (int) r->lengthInSamples);
                        r->read (&raw, 0, (int) r->lengthInSamples, 0, true, true);
                        juce::AudioBuffer<float> rawMono (1, raw.getNumSamples());
                        rawMono.clear();
                        for (int ch = 0; ch < raw.getNumChannels(); ++ch)
                            rawMono.addFrom (0, 0, raw, ch, 0, raw.getNumSamples(), 1.0f / (float) raw.getNumChannels());
                        const double rawRms = (double) ActiveRmsNorm::measure (rawMono).activeRms;

                        expect (lib.selectFile (builtInFile, r->sampleRate, false));
                        const auto* bbuf = lib.getActiveBuffer();
                        expect (bbuf != nullptr);
                        if (bbuf != nullptr)
                        {
                            const double loadedRms = (double) ActiveRmsNorm::measure (*bbuf).activeRms;
                            expect (rawRms > 1.0e-6 && std::abs (20.0 * std::log10 (loadedRms / rawRms)) < 0.05,
                                    "selectFile altered stored clip level");
                        }
                    }
                }
            }

            root.deleteRecursively();
        }
    }
};

static AudioSafetyStage1Test audioSafetyStage1Test;
