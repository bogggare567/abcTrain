#pragma once

#include "Game.h"
#include "shared/audio/GainMatch.h"
#include "shared/audio/TestSignalGenerator.h"
#include "shared/dsp/ReverbEngine.h"
#include "shared/dsp/ReverbMeasure.h"
#include <array>
#include <atomic>
#include <vector>
#include "shared/audio/PresetFamily.h"

// "Guess the reverb type": a hit, and the space it is played in.
//
// Since ADR 040 the space is Learner Verb's own engine
// (shared/dsp/ReverbEngine): Room and Chamber are its FDN with short lines
// and strong early reflections, Hall its FDN with long lines, Plate is
// Dattorro's tank and Spring two dispersive loops. What a player learns to
// recognise here is exactly what the plugin they then turn produces. It
// used to be Freeverb tuned by ear, plus four all-pass filters standing in
// for a spring - a different reverb from the one the product teaches with.
//
// The hit is the exercise's own synthesized single hit (LessonAudioBed),
// not a burst of noise: reverb is judged on a clap or a snare, where the
// direct sound and the tail can be told apart.
class ReverbGame : public Game
{
public:
    // The closest pair this level can offer - what the level means here.
    LevelMeaning describeLevel (int level) const override;
    static const std::vector<float>& characterPositions();

    // Five, not four. Room vs. Hall on its own is a size question and
    // nothing else - one is short and one is long, and a first-time player
    // gets it right by accident. Chamber sits deliberately *between* them,
    // so the easy tier is no longer a coin flip with a giveaway, and the
    // whole set has to be told apart by character rather than by length.
    static constexpr int numTypes = 5;

    juce::String getName() const override { return "Guess the Reverb"; }
    juce::String getInstructions() const override
    {
        return "Listen to the repeating hit, then guess the reverb type. "
               "Room and Hall differ mainly in decay length, Plate is a "
               "bright studio character with no real geometry, and Spring "
               "has a distinctive metallic clang.";
    }

    void prepare (const juce::dsp::ProcessSpec&) override;
    void process (juce::AudioBuffer<float>&) override;
    void setDifficulty (int level) override;
    void setReferenceAudioLibrary (const ReferenceAudioLibrary* library) override { noise.setLibrary (library); }
    void setNoiseColour (NoiseColour colour) override { noise.setNoiseColour (colour); }
    void setPreferExerciseSound (bool shouldPrefer) override { noise.setPreferBed (shouldPrefer); }

    // A/B - the same hooks the other seven games wire up (see
    // Game::supportsBeforeAfter). This game and StereoWidthGame were the
    // two skipped when A/B first landed, which read on the training
    // screen as "every exercise can compare except these" - and naming a
    // reverb without ever hearing the dry hit is the harder version of
    // the exercise for no reason.
    bool supportsBeforeAfter() const override { return true; }
    void setPlayProcessed (bool shouldPlayProcessed) override { playProcessed.store (shouldPlayProcessed); }
    bool isPlayingProcessed() const override { return playProcessed.load(); }
    juce::String getBeforeLabel() const override { return "Dry"; }
    juce::String getAfterLabel() const override { return "Wet"; }

    void newRound() override;

    float getMatchGainForTest() const noexcept { return matchGain; }

    void seedNextRound (juce::int64 seed) override { random.setSeed (seed); }
    void submitAnswer (int choiceIndex) override;

    // **Always two.**
    //
    // It used to be two, three, four or five depending on level, which
    // makes a hard round harder in the wrong way: more buttons is more
    // reading and more luck, not finer hearing. Two alternatives is what
    // every listening test worth the name uses - the question becomes
    // "which of these two", and difficulty is how close together the two
    // are. Level 1 offers a tiled booth against a cathedral; level 10
    // offers a big live room against a small chamber.
    //
    // It also means the choice count never changes mid-session, which is
    // the one thing ADR 002 made the editor cope with.
    int getNumChoices() const override { return 2; }
    // The type and its decay in seconds (t01): "Hall 2.4 s" - the number
    // a sound engineer would dial in, next to the name it goes with. The
    // playing side shows its own decay, the other side its type's
    // textbook one. The key stays the bare type, for the descriptions.
    juce::String getChoiceLabel (int choiceIndex) const override;
    juce::String getChoiceKey (int choiceIndex) const override
    {
        return typeLabels[(size_t) pairTypes[(size_t) juce::jlimit (0, 1, choiceIndex)]];
    }

    bool hasAnswered() const override { return answered; }
    int getCorrectChoiceIndex() const override { return correctTypeIndex; }

    // The bucket is the *type* that was correct, so the map reads
    // "you keep missing Plate" - which names the thing to go and listen
    // to, where "you were wrong 4 times" names nothing.
    int getNumSkillBuckets() const override { return numTypes; }
    juce::String getSkillBucketLabel (int i) const override
    {
        return typeLabels[(size_t) juce::jlimit (0, numTypes - 1, i)];
    }
    int getSkillBucketForRound() const override
    {
        return hasAnswered() ? pairTypes[(size_t) correctTypeIndex] : -1;
    }
    int getChosenChoiceIndex() const override { return chosenTypeIndex; }
    bool wasLastAnswerCorrect() const override { return lastAnswerCorrect; }
    juce::String getFeedbackText() const override;

    // See Game::getHintView.
    // The reflections of this round's space over time - direct hit, first
    // reflections, tail - the picture Learner Verb draws for its knobs.
    HintView getHintView() const override { return HintView::reflections; }

    // This round's space, for that picture. Message thread; it is plain
    // data copied at newRound().
    ReverbMeasure::Setting getRoundSetting() const
    {
        ReverbMeasure::Setting s;
        s.type = roundVariant.engine;
        s.decaySeconds = roundVariant.decaySeconds;
        s.preDelayMs = roundVariant.preDelayMs;
        s.size = roundVariant.size;
        s.damping = roundVariant.damping;
        return s;
    }

    // How far apart two type *names* are on the character axis, for
    // tests/ReverbGameTest - which needs to check that harder levels
    // really do offer closer pairs, and has only the labels to go on.
    // Public because the alternative is a friend declaration for one
    // assertion, which hides the seam rather than naming it.
    static float confusabilityForTest (const juce::String& labelA, const juce::String& labelB);

    int getScore() const override { return correctCount; }
    int getRoundsPlayed() const override { return totalCount; }

private:
    // One member of the chosen type's family, redrawn every round.
    //
    // Each type has several genuinely different settings rather than one
    // with a nudge on it - a tiled booth and a big wooden live room are
    // both Rooms, and somebody who recognises only one of them has learned
    // a recording, not a room. Which member you get depends on the level:
    // early on the archetypes, later the ones sitting against the
    // neighbouring type. See shared/audio/PresetFamily.h.
    // One space: which algorithm, and the numbers a sound engineer would
    // actually dial into it. Measured in real units since ADR 040 - the
    // engine is Learner Verb's, so Decay is seconds of RT60 and Pre-delay
    // is milliseconds, where the Freeverb this replaced took a unitless
    // "room size" tuned by ear.
    struct Variant
    {
        ReverbEngine::Type engine;
        float decaySeconds;
        float preDelayMs;
        float size;         // 0..1, the engine's Size
        float damping;      // 0..1
        float width;        // 0..1
        float send;         // wet level against the dry hit
        float archetypal;   // 1 = textbook, 0 = borderline
    };

    static const std::vector<Variant>& familyFor (int type);

    Variant roundVariant {};
    int difficultyLevel = 1;

    // Index into typeLabels, not a slot. Chamber was inserted at index 1,
    // so Spring moved from 3 to 4 - the kind of silent shift a named
    // constant exists to make loud.
    static constexpr int plateTypeIndex = 3;
    static constexpr int springTypeIndex = 4;
    static const std::array<const char*, numTypes> typeLabels;

    // Unlock order: Room, Hall, Plate, Chamber, Spring. Indices into
    // typeLabels - see setDifficulty for why this order and not label
    // order.
    static constexpr std::array<int, numTypes> typeOrder { { 0, 2, 3, 1, 4 } };

    // Draws the two types this round asks about, ordered randomly so the
    // answer does not favour one side.
    std::array<int, 2> drawPair();

    static std::vector<PresetFamily::Weighted> weightsFor (const std::vector<Variant>&);

    void updateReverbForType();

    TestSignalGenerator noise;
    ReverbEngine engine;
    juce::AudioBuffer<float> wetScratch;
    double sampleRate = 44100.0;
    // Defaults to the easy tier (matches EQGame/CompressionGame both
    // defaulting to their easy values) in case something ever constructs
    // a game and calls newRound() before setDifficulty() - the real app
    // always calls setDifficulty() during ProgressManager construction,
    // before the host's first prepareToPlay(), so this default is a
    // defensive fallback, not something normally observed.
    // The two types on offer this round, as indices into typeLabels.
    // pairTypes[0] is choice 0.
    std::array<int, 2> pairTypes { { 0, 2 } };

    // How confusable a pair is, 0..1: 1 = the two furthest-apart types,
    // 0 = adjacent ones. Which pairs a level may draw is the whole of its
    // difficulty now.
    static float confusabilityOf (int typeA, int typeB);

    int samplesSinceBurstStart = 0;
    int attackSamples = 1;
    int decayTauSamples = 1;
    int burstPeriodSamples = 1;

    juce::Random random;

    // Levels the wet signal against the dry hit. A reverb adds its own
    // energy on top of what went in, so without this "Wet" is simply
    // louder and the A/B answers itself.
    float matchGain = 1.0f;

    // Reused offline level-match workspace: prepared once, never
    // reallocated per round after its first sizing.
    ReverbEngine measuringEngine;
    bool measuringPrepared = false;
    std::vector<float> measureSource;
    juce::AudioBuffer<float> measureWetBuffer, measureDryScratch, measureWetScratch;
    void updateMatchGain();

    // Read on the audio thread every block, written from the UI.
    std::atomic<bool> playProcessed { true };


    int correctTypeIndex = 0;
    int chosenTypeIndex = -1;
    bool answered = false;
    bool lastAnswerCorrect = false;

    int correctCount = 0;
    int totalCount = 0;
};
