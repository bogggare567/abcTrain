#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "PluginProcessor.h"
#include "shared/learning/LearnerEditorBase.h"
#include "shared/ui/KnobRow.h"
#include "shared/analysis/WaveformDisplay.h"
#include "TransferCurveView.h"
#include "shared/analysis/GainReductionMeter.h"
#include "SidechainStrip.h"

// Learner Comp: a real compressor with the analysis above and seven knobs
// below. Everything else - title row, theme, language, updates, bypass,
// the module panel - is LearnerEditorBase's (ADR 037).
class LearnerCompEditor : public LearnerEditorBase
{
public:
    explicit LearnerCompEditor (LearnerCompProcessor&);
    ~LearnerCompEditor() override;

    // Snapshot seam: a picture of every knob at its default is a picture
    // of a plugin nobody has used yet.
    void applyPresetForSnapshot (int index)
    {
        compProcessor.applyPreset (index);
        presets.setChosen (index);
    }

private:
    int analysisContentHeight() const override { return 250; }
    int controlsContentHeight() const override { return knobRowHeight() + controlsFooterHeight() + 3 * rowGap(); }
    // Two rows under the knobs: the sidechain, then "Start from".
    int controlsFooterHeight() const override { return 2 * 30 + 8; }
    void layoutAnalysis (juce::Rectangle<int>) override;
    void layoutControls (juce::Rectangle<int>) override;
    void themeChanged() override;
    void tick() override;
    void setInstrumentComponentsVisible (bool shouldShow) override;
    void updateTransferCurve();

    LearnerCompProcessor& compProcessor;

    TransferCurveView transferCurve;
    WaveformDisplay waveform;
    GainReductionMeter gainReductionMeter;
    KnobRow knobs;
    ChipRow presets;
    SidechainStrip sidechain;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LearnerCompEditor)
};
