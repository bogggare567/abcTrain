#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "shared/learning/PracticeAudioSource.h"
#include "shared/learning/PracticeParameterOverrides.h"
#include "shared/dsp/ReverbEngine.h"
#include <atomic>
#include <utility>
#include <vector>

class WaveformDisplay;
class SpectrumAnalyzerComponent;

// A real reverb that processes the host's audio, like LearnerEQ/
// LearnerComp but for space instead of frequency/dynamics. See
// ReverbEngine.h for the Room/Hall/Plate (juce::dsp::Reverb) vs. Spring
// (custom allpass cascade) split.
class LearnerVerbProcessor : public juce::AudioProcessor
{
public:
    LearnerVerbProcessor();
    ~LearnerVerbProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "ABC Learner Verb"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 10.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::AudioProcessorValueTreeState apvts;

    void setWaveformDisplay (WaveformDisplay* display) noexcept { waveformDisplay = display; }
    void setSpectrumAnalyzer (SpectrumAnalyzerComponent* analyzer) noexcept { spectrumAnalyzer = analyzer; }

    // Sets every parameter to one of ReverbGuide::presets by index.
    // Exposed here (not just as an editor button handler) so it's
    // testable without constructing an editor/GUI.
    void applyPreset (int presetIndex);

    static constexpr const char* typeParamId = "type";
    static constexpr const char* decayParamId = "decay";
    static constexpr const char* preDelayParamId = "preDelay";
    static constexpr const char* sizeParamId = "size";
    static constexpr const char* dampingParamId = "damping";
    static constexpr const char* dryWetParamId = "dryWet";
    static constexpr const char* widthParamId = "width";
    static constexpr const char* bypassParamId = "bypass";

    // Insert or Send (2026-10). In a mix a reverb almost always lives on
    // an aux return, fed by sends from several tracks, at 100% wet - the
    // dry signal stays on its own fader. Send makes the plugin behave like
    // that return: wet only, Mix ignored. Inside the app's Studio there is
    // no aux bus, so there the whole send/return is simulated instead:
    // dry untouched, Mix becomes the return fader (see setSimulatesSendBus).
    static constexpr const char* routingParamId = "routing";
    enum Routing { insert = 0, send = 1 };

    // The app's Studio calls this once: it has no aux return of its own.
    void setSimulatesSendBus (bool shouldSimulate) noexcept { simulateSendBus.store (shouldSimulate); }
    bool simulatesSendBus() const noexcept { return simulateSendBus.load(); }

    // Practice audio: the shared reference library, played through this
    // plugin so it is not silent outside a DAW. Off by default - see
    // shared/learning/PracticeAudioSource.h.
    // While a training module's check is auditioning its hidden reference,
    // one parameter is processed at a value the *knob does not show*.
    //
    // The obvious implementation - write the target into the parameter -
    // is the one that cannot work: the knob is bound to that parameter, so
    // it would move to the answer and give it away. So the parameter keeps
    // holding whatever the player dialled, and the override is applied on
    // the way into the DSP instead.
    //
    // Matched by pointer rather than by ID string, because the comparison
    // happens per block on the audio thread and comparing juce::Strings
    // there is work with no reason to exist.
    void setCheckOverride (const juce::String& parameterID, float value);
    void clearCheckOverride();

    // Non-parametric temporary parameter layer for "Ear" training (message thread).
    // Never written into APVTS or getStateInformation. Priority: checkOverride ->
    // practice parameter layer -> APVTS.
    void setPracticeParameterOverrides (const std::vector<std::pair<juce::String, float>>& list)
    {
        PracticeOverrideLayer::Entry entries[PracticeOverrideLayer::maxOverrides];
        int n = 0;
        for (const auto& item : list)
        {
            if (n >= PracticeOverrideLayer::maxOverrides)
                break;
            if (auto* raw = apvts.getRawParameterValue (item.first))
            {
                entries[n].param = raw;
                entries[n].value = item.second;
                ++n;
            }
        }
        practiceOverridesLayer.publish (entries, n);
    }

    void clearPracticeParameterOverrides() noexcept { practiceOverridesLayer.clear(); }
    int activePracticeOverrideCount() const noexcept { return practiceOverridesLayer.activeCount(); }

    float effectiveDspParameterValue (const juce::String& parameterID) const noexcept
    {
        if (auto* raw = apvts.getRawParameterValue (parameterID))
            return valueOf (raw);
        return 0.0f;
    }

    ReferenceAudioLibrary& getPracticeLibrary() noexcept { return practiceLibrary; }
    PracticeAudioSource& getPracticeSource() noexcept { return practiceSource; }
    juce::PropertiesFile& getSharedProperties() noexcept { return sharedProperties; }

private:

    // See setCheckOverride. Null target means "no override", which is the
    // state for all but a few seconds of this plugin's life.
    std::atomic<std::atomic<float>*> checkOverrideTarget { nullptr };
    std::atomic<float> checkOverrideValue { 0.0f };
    PracticeOverrideLayer practiceOverridesLayer;

    // Resolved once at construction: no parameter-map lookup on the audio thread.
    struct CachedParams
    {
        std::atomic<float>* type = nullptr;
        std::atomic<float>* decay = nullptr;
        std::atomic<float>* preDelay = nullptr;
        std::atomic<float>* size = nullptr;
        std::atomic<float>* damping = nullptr;
        std::atomic<float>* dryWet = nullptr;
        std::atomic<float>* width = nullptr;
        std::atomic<float>* bypass = nullptr;
        std::atomic<float>* routing = nullptr;
    } params;

    // Audio thread: setCheckOverride -> practiceOverridesLayer -> APVTS raw.
    // Fixed array + atomics only; never moves the host parameter or allocates.
    float valueOf (std::atomic<float>* raw) const noexcept
    {
        if (raw == nullptr)
            return 0.0f;
        if (raw == checkOverrideTarget.load (std::memory_order_acquire))
            return checkOverrideValue.load (std::memory_order_acquire);
        return practiceOverridesLayer.valueFor (raw);
    }

    // Product-wide preferences (the same "abcTrain" file the theme,
    // language and reference library already share), not APVTS state:
    // which clip you practise on is a property of the person, not of the
    // host session, and it should not travel in a saved project.
    juce::PropertiesFile sharedProperties { ReferenceAudioLibrary::makeDefaultOptions() };
    ReferenceAudioLibrary practiceLibrary { sharedProperties };
    PracticeAudioSource practiceSource { practiceLibrary };
    juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    void updateEngineParameters();

    ReverbEngine engine;
    juce::AudioBuffer<float> wetBuffer;
    juce::SmoothedValue<float> wetAmount { 0.3f };
    juce::SmoothedValue<float> dryAmount { 1.0f };
    std::atomic<bool> simulateSendBus { false };

    // Wet and dry levels the routing, the Mix knob and bypass ask for.
    std::pair<float, float> targetLevels() const noexcept;
    std::atomic<WaveformDisplay*> waveformDisplay { nullptr };
    std::atomic<SpectrumAnalyzerComponent*> spectrumAnalyzer { nullptr };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LearnerVerbProcessor)
};
