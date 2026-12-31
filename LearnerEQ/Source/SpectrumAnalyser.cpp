#include "SpectrumAnalyser.h"
#include "FrequencyGuide.h"
#include "FrequencyZones.h"
#include "shared/ui/AbcTrainTheme.h"
#include "shared/ui/AbcTrainLookAndFeel.h"

namespace
{
    constexpr float zoneLabelHeight = 16.0f;
}

void SpectrumAnalyserComponent::setEQState (double sampleRate, std::vector<Band> activeBands)
{
    eqSampleRate = sampleRate;
    bands = std::move (activeBands);
    setSampleRate (sampleRate);
    repaint();
}

void SpectrumAnalyserComponent::setOverlayCurves (std::vector<OverlayCurve> curves, juce::String caption, bool prominent)
{
    overlayCurves = std::move (curves);
    overlayCaption = std::move (caption);
    overlayProminent = prominent;
    repaint();
}

void SpectrumAnalyserComponent::paintOverlayCurves (juce::Graphics& g, juce::Rectangle<float> bounds) const
{
    if (overlayCurves.empty())
        return;

    constexpr int numPoints = 256;
    const auto area = curveArea (bounds);

    for (const auto& curve : overlayCurves)
    {
        // Designed once per paint, like the EQ's own bands: the same bells
        // the Studio runs (HearingCompensation::design).
        const auto design = HearingCompensation::designForTargets (curve.bands, eqSampleRate);
        juce::Path path;

        for (int i = 0; i < numPoints; ++i)
        {
            const auto proportion = (float) i / (float) (numPoints - 1);
            const auto freq = FrequencyGuide::proportionToFrequency (proportion);
            double db = 0.0;

            for (int b = 0; b < design.count; ++b)
            {
                const auto& c = design.c[(size_t) b];
                db += juce::Decibels::gainToDecibels (
                    EQCoefficients::magnitudeOf ({ c[0], c[1], c[2], 1.0f, c[3], c[4] }, (double) freq, eqSampleRate), -200.0);
            }

            const auto x = area.getX() + area.getWidth() * proportion;
            const auto y = yForGain ((float) db, area);

            if (i == 0)
                path.startNewSubPath (x, y);
            else
                path.lineTo (x, y);
        }

        if (overlayProminent)
        {
            g.setColour (curve.colour.withAlpha (0.25f));
            g.strokePath (path, juce::PathStrokeType (4.0f, juce::PathStrokeType::curved));
            g.setColour (curve.colour);
            g.strokePath (path, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved));
        }
        else
        {
            juce::Path dashed;
            const float dashes[] { 6.0f, 4.0f };
            juce::PathStrokeType (1.5f).createDashedStroke (dashed, path, dashes, 2);
            g.setColour (curve.colour.withAlpha (0.55f));
            g.fillPath (dashed);
        }
    }

    if (overlayCaption.isNotEmpty())
    {
        const auto& theme = AbcTrainTheme::current();
        g.setColour (theme.textDim);
        g.setFont (AbcTrainLookAndFeel::captionFont());
        AbcTrainLookAndFeel::fitText (g, overlayCaption,
                                      area.reduced (8.0f, 4.0f).removeFromTop (14.0f),
                                      juce::Justification::centredRight, true);
    }
}

void SpectrumAnalyserComponent::setSelectedBand (int bandIndex) noexcept
{
    selectedBandIndex = bandIndex;
    repaint();
}

void SpectrumAnalyserComponent::setZonesVisible (bool shouldBeVisible)
{
    zonesVisible = shouldBeVisible;
    repaint();
}

juce::Rectangle<float> SpectrumAnalyserComponent::curveArea (juce::Rectangle<float> bounds) const
{
    // Trimmed from the *top*. The zone names went along the bottom first
    // and landed straight on the base class's own frequency labels - two
    // rows of text in one strip, reading "Sub 50 Bass 100 Boom Body 500".
    // The bottom belongs to the Hz axis; the sensations get their own band
    // above it.
    return bounds.withTrimmedTop (zonesVisible ? zoneLabelHeight : 0.0f);
}

float SpectrumAnalyserComponent::xForFrequency (float freqHz, juce::Rectangle<float> area)
{
    return area.getX() + area.getWidth() * FrequencyGuide::frequencyToProportion (freqHz);
}

float SpectrumAnalyserComponent::frequencyForX (float x, juce::Rectangle<float> area)
{
    const auto proportion = juce::jlimit (0.0f, 1.0f, (x - area.getX()) / juce::jmax (1.0f, area.getWidth()));
    return FrequencyGuide::proportionToFrequency (proportion);
}

float SpectrumAnalyserComponent::yForGain (float gainDb, juce::Rectangle<float> area)
{
    return area.getY() + area.getHeight() * (0.5f - juce::jlimit (-maxDb, maxDb, gainDb) / (2.0f * maxDb));
}

float SpectrumAnalyserComponent::gainForY (float y, juce::Rectangle<float> area)
{
    const auto proportion = juce::jlimit (0.0f, 1.0f, (y - area.getY()) / juce::jmax (1.0f, area.getHeight()));
    return (0.5f - proportion) * 2.0f * maxDb;
}

const SpectrumAnalyserComponent::Band* SpectrumAnalyserComponent::findBand (int index) const
{
    for (const auto& band : bands)
        if (band.index == index)
            return &band;

    return nullptr;
}

int SpectrumAnalyserComponent::bandAtPosition (juce::Point<float> position) const
{
    const auto area = curveArea (getLocalBounds().toFloat());

    auto best = -1;
    auto bestDistance = nodeRadius * 2.4f;   // a generous but bounded grab radius

    for (const auto& band : bands)
    {
        const auto centre = juce::Point<float> (
            xForFrequency (band.freqHz, area),
            EQCoefficients::usesGain (band.type) ? yForGain (band.gainDb, area) : area.getCentreY());

        const auto distance = centre.getDistanceFrom (position);

        if (distance < bestDistance)
        {
            bestDistance = distance;
            best = band.index;
        }
    }

    return best;
}

juce::Path SpectrumAnalyserComponent::buildResponseCurvePath (juce::Rectangle<float> bounds) const
{
    constexpr int numPoints = 512;
    const auto area = curveArea (bounds);
    juce::Path path;

    // Design each band once, not once per point. EQCoefficients::make is a
    // heap allocation plus a full biquad design, and it depends on the band
    // only - so having it inside the point loop meant 512 x 8 = 4096
    // allocate/design/free cycles per paint, at 30 Hz, for a curve that
    // needs eight. That was the single largest source of "the plugin feels
    // slow", and it got worse with every band the user added.
    // A steep pass filter is several sections; the curve multiplies them
    // exactly as the processor runs them.
    std::vector<EQCoefficients::Sections> coefficients;
    coefficients.reserve (bands.size());

    for (const auto& band : bands)
        coefficients.push_back (EQCoefficients::makeSections (band.type, eqSampleRate,
                                                              band.freqHz, band.gainDb, band.q, band.slope));

    for (int i = 0; i < numPoints; ++i)
    {
        const auto proportion = (float) i / (float) (numPoints - 1);
        const auto freq = FrequencyGuide::proportionToFrequency (proportion);

        // Summed in dB, which is what putting filters in series does to
        // the magnitude response. Every active band contributes whatever
        // its own type says at this frequency - a pass filter's skirt is
        // just as much a part of the curve as a bell's bump.
        float totalDb = 0.0f;

        for (const auto& sections : coefficients)
            for (int stage = 0; stage < sections.count; ++stage)
                totalDb += juce::Decibels::gainToDecibels ((float)
                    EQCoefficients::magnitudeOf (sections.coefficients[(size_t) stage], (double) freq, eqSampleRate));

        const auto x = area.getX() + area.getWidth() * proportion;
        const auto y = yForGain (totalDb, area);

        if (i == 0)
            path.startNewSubPath (x, y);
        else
            path.lineTo (x, y);
    }

    return path;
}

void SpectrumAnalyserComponent::paintZones (juce::Graphics& g, juce::Rectangle<float> bounds) const
{
    const auto& theme = AbcTrainTheme::current();
    const auto area = curveArea (bounds);
    const auto labelStrip = bounds.withBottom (area.getY());

    for (size_t i = 0; i < FrequencyZones::all.size(); ++i)
    {
        const auto& zone = FrequencyZones::all[i];

        const auto left = xForFrequency (zone.lowHz, area);
        const auto right = xForFrequency (zone.highHz, area);
        const auto strip = juce::Rectangle<float> (left, area.getY(), right - left, area.getHeight());

        const auto underPointer = pointerFreq >= zone.lowHz && pointerFreq < zone.highHz;

        // The zone under the pointer lifts; the rest are alternating
        // near-nothing. Eight distinct colours would turn the analyser
        // into a rainbow and fight the curve for attention.
        g.setColour (underPointer ? theme.accent.withAlpha (0.10f)
                                  : theme.textDim.withAlpha (FrequencyZones::shadeFor ((int) i)));
        g.fillRect (strip);

        if (i > 0)
        {
            g.setColour (theme.outline.withAlpha (0.35f));
            g.drawLine (left, area.getY(), left, area.getBottom(), 1.0f);
        }

        // The name only, in the strip below. What the zone *feels* like is
        // a sentence, and a sentence per zone across the width would be a
        // wall of text - the editor puts that one line under the pointer
        // instead.
        const auto labelBox = juce::Rectangle<float> (left, labelStrip.getY(),
                                                       right - left, labelStrip.getHeight());

        if (labelBox.getWidth() > 26.0f)
        {
            g.setColour (underPointer ? theme.textBright : theme.textDim);
            g.setFont (AbcTrainLookAndFeel::microFont());
            const auto name = (int) i < zoneNames.size() && zoneNames[(int) i].isNotEmpty() ? zoneNames[(int) i]
                                                                                          : juce::String (zone.name);
            AbcTrainLookAndFeel::fitText (g, name, labelBox, juce::Justification::centred, false);
        }
    }
}

juce::Colour SpectrumAnalyserComponent::colourForBand (int index)
{
    static const juce::uint32 palette[] = { 0xff9a9aa6, 0xff4fa3d1, 0xffd05a5a, 0xff5fb37f,
                                            0xff9b7ad8, 0xffd99a45, 0xff4cc0b5, 0xffd46fa8,
                                            0xffb8b450, 0xff7f8fd9, 0xffc47a5a, 0xff6fb8d9 };
    return juce::Colour (palette[(size_t) juce::jmax (0, index) % std::size (palette)]);
}

void SpectrumAnalyserComponent::paintCustomZones (juce::Graphics& g, juce::Rectangle<float> bounds) const
{
    const auto& theme = AbcTrainTheme::current();
    const auto area = curveArea (bounds);
    const auto labelStrip = bounds.withBottom (area.getY());

    for (const auto& zone : customZones)
    {
        const auto left = xForFrequency (zone.lowHz, area);
        const auto right = xForFrequency (zone.highHz, area);
        const auto strip = juce::Rectangle<float> (left, bounds.getY(), right - left, bounds.getHeight());
        const auto underPointer = pointerFreq >= zone.lowHz && pointerFreq < zone.highHz;

        g.setColour (zone.colour.withAlpha (underPointer ? 0.20f : 0.12f));
        g.fillRect (strip);

        // Text in the palette's body colour: coloured labels on a tinted
        // strip fell to 1.5-3.5:1 in the light theme. The strip keeps the colour.
        g.setColour (theme.text);
        g.setFont (AbcTrainLookAndFeel::microFont());
        AbcTrainLookAndFeel::fitText (g, AbcTrainLookAndFeel::toCaps (zone.name),
                    juce::Rectangle<float> (left, labelStrip.getY(), right - left, labelStrip.getHeight()),
                    juce::Justification::centred, false);
    }
}

void SpectrumAnalyserComponent::paintNodes (juce::Graphics& g, juce::Rectangle<float> bounds) const
{
    const auto& theme = AbcTrainTheme::current();
    const auto area = curveArea (bounds);

    for (const auto& band : bands)
    {
        const auto usesGain = EQCoefficients::usesGain (band.type);
        const auto x = xForFrequency (band.freqHz, area);
        const auto y = usesGain ? yForGain (band.gainDb, area) : area.getCentreY();

        const auto isSelected = band.index == selectedBandIndex;
        const auto isHovered = band.index == hoveredBandIndex;
        const auto radius = nodeRadius * (isSelected ? 1.22f : isHovered ? 1.1f : 1.0f);

        // A pass filter has no gain, so its node has no meaningful height
        // - it gets a full-height guide line instead, which is also what
        // its shape actually does to the signal.
        if (! usesGain)
        {
            g.setColour (theme.accentWarm.withAlpha (isSelected ? 0.55f : 0.3f));
            g.drawLine (x, area.getY(), x, area.getBottom(), isSelected ? 2.0f : 1.0f);
        }

        const auto colour = colourForBand (band.index);

        if (isSelected || isHovered)
        {
            g.setColour (colour.withAlpha (isSelected ? 0.32f : 0.16f));
            g.fillEllipse (x - radius * 1.9f, y - radius * 1.9f, radius * 3.8f, radius * 3.8f);
        }

        g.setColour (colour);
        g.fillEllipse (x - radius, y - radius, radius * 2.0f, radius * 2.0f);

        g.setColour (isSelected ? theme.textBright : theme.displayBackground.withAlpha (0.9f));
        g.drawEllipse (x - radius, y - radius, radius * 2.0f, radius * 2.0f, isSelected ? 2.0f : 1.5f);

        // The band's number, so the dot and its chip below name each other.
        // Band dot colours are fixed hexes in both themes, so their ink is too
        // (displayBackground was pale paper in light mode: 1.6:1 on the dot).
        g.setColour (theme.bandInk);
        g.setFont (AbcTrainLookAndFeel::microFont().withHeight (radius * 1.3f));
        AbcTrainLookAndFeel::fitText (g, juce::String (band.index + 1), juce::Rectangle<float> (x - radius, y - radius, radius * 2.0f, radius * 2.0f),
                    juce::Justification::centred, false);
    }
}

void SpectrumAnalyserComponent::paintOverlay (juce::Graphics& g, juce::Rectangle<float> bounds)
{
    const auto& theme = AbcTrainTheme::current();

    if (! customZones.empty())
        paintCustomZones (g, bounds);
    else if (zonesVisible)
        paintZones (g, bounds);

    const auto area = curveArea (bounds);

    // The 0 dB line: without it a flat curve and a curve pushed off the
    // top look the same.
    g.setColour (theme.outline.withAlpha (0.5f));
    g.drawLine (area.getX(), area.getCentreY(), area.getRight(), area.getCentreY(), 1.0f);

    paintOverlayCurves (g, bounds);

    if (! responseCurveVisible)
    {
        paintNodes (g, bounds);
        return;
    }

    const auto curve = buildResponseCurvePath (bounds);

    g.setColour (theme.accent.withAlpha (0.25f));
    g.strokePath (curve, juce::PathStrokeType (4.0f, juce::PathStrokeType::curved));

    // The curve in bright neutral over the family-coloured analyser, so
    // it reads as the thing you are drawing rather than more spectrum.
    g.setColour (theme.textBright.withAlpha (0.92f));
    g.strokePath (curve, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved));

    paintNodes (g, bounds);
}

// ---------------------------------------------------------------------------
// Interaction
// ---------------------------------------------------------------------------

void SpectrumAnalyserComponent::mouseDown (const juce::MouseEvent& event)
{
    const auto hit = bandAtPosition (event.position);

    if (hit >= 0)
    {
        draggingBandIndex = hit;
        selectedBandIndex = hit;

        if (onBandSelected != nullptr)
            onBandSelected (hit);

        repaint();
    }
}

void SpectrumAnalyserComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (draggingBandIndex < 0 || onBandMoved == nullptr)
        return;

    const auto area = curveArea (getLocalBounds().toFloat());
    const auto freq = frequencyForX (event.position.x, area);
    const auto gain = gainForY (event.position.y, area);

    onBandMoved (draggingBandIndex, freq, gain);
    pointerFreq = freq;
    repaint();
}

void SpectrumAnalyserComponent::mouseUp (const juce::MouseEvent&)
{
    draggingBandIndex = -1;
    repaint();
}

void SpectrumAnalyserComponent::mouseMove (const juce::MouseEvent& event)
{
    const auto area = curveArea (getLocalBounds().toFloat());
    const auto previousHover = hoveredBandIndex;

    hoveredBandIndex = bandAtPosition (event.position);
    pointerFreq = frequencyForX (event.position.x, area);

    setMouseCursor (hoveredBandIndex >= 0 ? juce::MouseCursor::DraggingHandCursor
                                          : juce::MouseCursor::CrosshairCursor);

    if (onPointerMoved != nullptr)
        onPointerMoved();

    if (hoveredBandIndex != previousHover || zonesVisible)
        repaint();
}

void SpectrumAnalyserComponent::mouseExit (const juce::MouseEvent&)
{
    hoveredBandIndex = -1;
    pointerFreq = -1.0f;

    if (onPointerMoved != nullptr)
        onPointerMoved();

    repaint();
}

void SpectrumAnalyserComponent::mouseDoubleClick (const juce::MouseEvent& event)
{
    // Double-click a node to remove it, empty space to add one. The same
    // gesture in two places, because "this one" and "here" is the whole
    // vocabulary the surface has.
    const auto hit = bandAtPosition (event.position);

    if (hit >= 0)
    {
        if (onBandRemoved != nullptr)
            onBandRemoved (hit);

        return;
    }

    if (onBandAdded == nullptr)
        return;

    const auto area = curveArea (getLocalBounds().toFloat());
    onBandAdded (frequencyForX (event.position.x, area), gainForY (event.position.y, area));
}

void SpectrumAnalyserComponent::mouseWheelMove (const juce::MouseEvent& event,
                                                 const juce::MouseWheelDetails& wheel)
{
    // Over a node: Q on the wheel - or, for a high-/low-pass, its slope,
    // the one thing about a pass filter worth turning (Alt: Q anyway).
    // Nothing happens when the pointer is not over a node, rather than the
    // wheel silently editing whatever was last selected.
    const auto target = bandAtPosition (event.position);

    if (target < 0 || wheel.deltaY == 0.0f)
        return;

    // A trackpad sends a stream of small deltas; a step per notch-sized
    // amount keeps the slope from racing through 6-48 in one flick.
    // A mouse wheel's notch is one step.
    wheelAccumulator += wheel.isSmooth ? wheel.deltaY : (wheel.deltaY > 0.0f ? 1.0f : -1.0f);

    if (std::abs (wheelAccumulator) < 0.12f)
        return;

    const auto direction = wheelAccumulator > 0.0f ? 1 : -1;
    wheelAccumulator = 0.0f;
    stepSlopeOrQ (target, direction, event.mods.isAltDown());
}

void SpectrumAnalyserComponent::mouseMagnify (const juce::MouseEvent& event, float scaleFactor)
{
    // Pinch over a node: the same as the wheel.
    const auto target = bandAtPosition (event.position);

    if (target < 0)
        return;

    pinchAccumulator *= scaleFactor;

    if (pinchAccumulator > 0.85f && pinchAccumulator < 1.18f)
        return;

    const auto direction = pinchAccumulator >= 1.18f ? 1 : -1;
    pinchAccumulator = 1.0f;
    stepSlopeOrQ (target, direction, event.mods.isAltDown());
}

void SpectrumAnalyserComponent::stepSlopeOrQ (int target, int direction, bool forceQ)
{
    const auto* band = findBand (target);

    if (band == nullptr)
        return;

    if (EQCoefficients::usesSlope (band->type) && ! forceQ)
    {
        if (onBandSlopeChanged != nullptr)
            onBandSlopeChanged (target, juce::jlimit (0, EQCoefficients::numSlopes - 1, band->slope + direction));
        return;
    }

    // Multiplied, not added: Q is a ratio, and a fixed step would crawl at
    // 0.2 and leap at 12.
    if (onBandQChanged != nullptr)
        onBandQChanged (target, juce::jlimit (0.1f, 18.0f, band->q * std::pow (1.25f, (float) direction)));
}
