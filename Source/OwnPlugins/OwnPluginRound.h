#pragma once

#include <juce_core/juce_core.h>
#include "shared/learning/DifficultyRamp.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

/**
    The rules of a round on a third-party plugin (ADR 065, «Свой плагин»).

    No GUI, no plugin, no audio: a knob is described by what the host can
    read about it, and its text comes through a callback, so the rules are
    tested without any plugin installed (tests/OwnPluginRoundTest,
    tests/OwnPluginLogicTest).

    A round: instance B is the player's setting with one knob moved to a
    hidden option; instance A is shown in the plugin's window at a neutral
    reference `base` (a position between option positions whose plugin
    text matches no button, restored to `original` after the answer).
    Because A's visible value is `base` and NOT `original`, no option is
    excluded by what the open window shows: `correct` is uniform over all
    `options` (1 / options.size() for every button). B (at options[correct])
    differs from A (at base) both in position and in the plugin's own text.
*/
namespace OwnPluginRound
{
    struct Knob
    {
        int index = -1;
        juce::String name, label;
        juce::String groupPath;        // AudioProcessorParameterGroup path, "Module A/EQ" etc.
        int steps = 0x7fffffff;        // AudioProcessorParameter::getNumSteps()
        bool discrete = false, boolean = false, meta = false, automatable = true;
        bool changesLatency = false;   // explicit flag from host/model if known
    };

    namespace detail
    {
        inline std::vector<juce::String> tokensOf (const juce::String& name)
        {
            std::vector<juce::String> out;
            juce::String cur;
            const auto lower = name.toLowerCase();

            for (int i = 0; i < lower.length(); ++i)
            {
                const auto c = lower[i];
                const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
                if (alnum)
                    cur << c;
                else if (cur.isNotEmpty())
                {
                    out.push_back (cur);
                    cur.clear();
                }
            }
            if (cur.isNotEmpty())
                out.push_back (cur);
            return out;
        }

        inline juce::String paddedNorm (const std::vector<juce::String>& ts)
        {
            juce::String norm = " ";
            for (const auto& t : ts)
                norm << t << " ";
            return norm;
        }

        inline bool hasPhrase (const juce::String& norm, const char* phrase)
        {
            return norm.contains (juce::String (" ") + phrase + " ");
        }
    }

    /** True for parameters that change the plugin's own processing
        latency (lookahead, latency, oversampling) - turning them in an
        A/B round would shift B against A in time. */
    inline bool changesLatencyName (const juce::String& name)
    {
        const auto ts = detail::tokensOf (name);
        const auto norm = detail::paddedNorm (ts);
        if (detail::hasPhrase (norm, "latency") || detail::hasPhrase (norm, "lookahead")
            || detail::hasPhrase (norm, "look ahead") || detail::hasPhrase (norm, "oversampling")
            || detail::hasPhrase (norm, "oversample"))
            return true;

        for (const auto& t : ts)
            if (t.startsWith ("oversampl"))
                return true;
        return false;
    }

    // Names that are never a sound: power, bypass, listen/solo switches,
    // meters, presets, sidechain routing, latency controls, the UI. Whole
    // tokens/phrases, so "Texture", "Extra", "Extend" are not caught by
    // "ext" (they used to be: substring matching), while "Ext In",
    // "External SC In" and "Lookahead" are.
    inline bool nameIsNotASound (const juce::String& name)
    {
        const auto ts = detail::tokensOf (name);
        const auto norm = detail::paddedNorm (ts);

        for (auto* phrase : { "bypass", "power", "listen", "solo", "mute", "meter", "preset", "bank",
                              "sidechain", "side chain", "sc in", "quality", "ui", "gui", "zoom", "scale",
                              "theme", "midi", "link", "auto output", "auto gain", "auto release", "on",
                              "enable", "active", "analy", "display", "view", "ext", "ext in", "ext out",
                              "external" })
            if (detail::hasPhrase (norm, phrase))
                return true;

        return changesLatencyName (name);
    }

    /** A knob a round can be about: it moves the sound, has room for at
        least two distinguishable options and does not change latency. */
    inline bool isTrainable (const Knob& k)
    {
        if (k.index < 0 || k.boolean || k.meta || ! k.automatable || k.changesLatency)
            return false;
        if (k.name.trim().isEmpty())
            return false;
        if (k.discrete && k.steps < 2)
            return false;
        return ! nameIsNotASound (k.name);
    }

    /** Knobs whose whole job is level: loudness matching is switched off
        for them, or the answer could never be heard (ADR 055's rule has
        exactly this exception). */
    inline bool isLevelKnob (const Knob& k)
    {
        const auto n = k.name.toLowerCase();

        for (auto* tone : { "band", "shelf", "bell", "low", "high", "mid", "emphasis", "empahsis" /* sic, bx_glue */, "eq", "tilt", "sc ", "sidechain" })
            if (n.contains (tone))
                return false;

        return n.contains ("gain") || n.contains ("output") || n.contains ("volume")
            || n.contains ("level") || n.contains ("makeup") || n.contains ("make-up")
            || n.contains ("headroom") || n.contains ("trim");
    }

    constexpr float inaudibleBelowDb = -40.0f;
    constexpr float unmatchableAboveDb = 10.0f;

    /** Digits replaced by '#': "Band 7 Frequency" -> "band # frequency". */
    inline juce::String knobNamePattern (const juce::String& name)
    {
        juce::String out;
        bool inDigits = false;
        for (auto c : name)
        {
            const auto digit = juce::CharacterFunctions::isDigit (c);
            if (digit && ! inDigits) out << '#';
            if (! digit) out << c;
            inDigits = digit;
        }
        return out.toLowerCase().trim();
    }

    /** Grouping key for distinctKnobs: numbered band knobs keep their
        shared pattern so 24 EQ bands stay one kind of knob, while plain
        same-name knobs ("Threshold", "Dry/Wet") in different parameter
        groups (rack modules) stay separate via groupPath. */
    inline juce::String dedupGroupKey (const Knob& k)
    {
        const auto pattern = knobNamePattern (k.name);
        if (pattern.containsChar ('#'))
            return juce::String ("pat:") + pattern;
        return juce::String ("grp:") + k.groupPath.toLowerCase().trim() + "|" + pattern;
    }

    /** Legacy helper kept unchanged: evenly over the travel, or over
        the steps for a stepped knob. */
    inline std::vector<float> optionPositions (const Knob& k, int wanted)
    {
        std::vector<float> out;
        const auto stepped = k.discrete && k.steps >= 2 && k.steps < 1000;
        const auto n = stepped ? juce::jmin (wanted, k.steps) : juce::jmax (2, wanted);

        for (int i = 0; i < n; ++i)
        {
            auto v = n == 1 ? 0.0f : (float) i / (float) (n - 1);
            if (stepped)
            {
                const auto step = juce::roundToInt (v * (float) (k.steps - 1));
                v = (float) step / (float) (k.steps - 1);
            }
            if (out.empty() || std::abs (out.back() - v) > 1.0e-4f)
                out.push_back (v);
        }
        return out;
    }

    /** Width of the option window in normalised travel: narrows smoothly
        from 0.85 at level 1 to 0.10 at level 10 on the project's
        DifficultyRamp geometric ramp. Strictly monotonically decreasing. */
    inline float windowWidthForLevel (int level) noexcept
    {
        return DifficultyRamp::geometric (level, 0.85f, 0.10f);
    }

    /** Level window of positions around `centre`: neighbour values within
        the level's window width, without forcing the 0 and 1 travel stops. */
    inline std::vector<float> windowPositions (const Knob& k, int wanted, int level,
                                              float centre, juce::Random& random)
    {
        const auto w = windowWidthForLevel (level);
        const auto half = 0.5f * w;
        const auto c = juce::jlimit (half + 0.01f, 1.0f - half - 0.01f, centre);
        const auto lo = c - half, hi = c + half;

        std::vector<float> out;
        const auto stepped = k.discrete && k.steps >= 2 && k.steps < 1000;

        if (stepped)
        {
            const int total = k.steps;
            const int n = juce::jmin (juce::jmax (2, wanted), total >= 3 ? total - 1 : total);
            const int loStep = juce::jmax (0, juce::roundToInt (lo * (float) (total - 1)));
            const int hiStep = juce::jmin (total - 1, juce::roundToInt (hi * (float) (total - 1)));
            const int avail = hiStep - loStep + 1;

            int start = 0;
            if (avail >= n)
                start = loStep + random.nextInt (avail - n + 1);
            else
            {
                const int mid = juce::jlimit (loStep, hiStep, juce::roundToInt (c * (float) (total - 1)));
                start = juce::jlimit (0, total - n, mid - n / 2);
            }

            for (int i = 0; i < n; ++i)
            {
                const float v = (float) (start + i) / (float) (total - 1);
                out.push_back (v);
            }
            return out;
        }

        const int n = juce::jmax (2, wanted);
        for (int i = 0; i < n; ++i)
            out.push_back (juce::jlimit (0.001f, 0.999f, lo + (hi - lo) * (float) i / (float) (n - 1)));
        return out;
    }

    struct Round
    {
        int knob = -1;                  // index into the plugin's parameters
        juce::String knobName;
        std::vector<float> options;     // normalised
        juce::StringArray optionTexts;  // in the plugin's words
        int correct = -1;               // index into options, uniform over all options
        float original = 0.0f;          // the player's own value, restored after the round
        float base = 0.0f;              // neutral reference A shows during the round
    };

    inline juce::String percentOptionText (float v, int decimals)
    {
        return juce::String ((double) v * 100.0, decimals) + "%";
    }

    /** Picks the knob (from the trainable ones not skipped) and a level
        window of options, plus a neutral base position for A's open
        window. Every option on the buttons is a valid correct answer and
        `correct` is uniform over all of them. `base` is never equal to any
        option position (and preferred to also have its own plugin text
        outside optionTexts), so A's window never crosses out a button. */
    inline Round make (const std::vector<Knob>& knobs, const std::vector<float>& currentValues,
                       int optionCount, juce::Random& random,
                       const std::function<juce::String (int knob, float value)>& textFor,
                       const std::vector<int>& skip = {}, int level = 1,
                       const std::vector<double>& knobWeights = {})
    {
        Round r;
        std::vector<const Knob*> pool;
        for (const auto& k : knobs)
            if (isTrainable (k) && std::find (skip.begin(), skip.end(), k.index) == skip.end())
                pool.push_back (&k);

        if (pool.empty())
            return r;

        // Weighted shuffle without replacement (Efraimidis-Spirakis key):
        // knobs with more misses get a larger weight and appear slightly
        // more often, never exclusively. Default weights all equal 1.
        std::vector<std::pair<double, const Knob*>> keyed;
        keyed.reserve (pool.size());
        for (const auto* k : pool)
        {
            double w = 1.0;
            if (k->index >= 0 && k->index < (int) knobWeights.size() && knobWeights[(size_t) k->index] > 0.0)
                w = knobWeights[(size_t) k->index];
            w = juce::jlimit (0.2, 5.0, w);
            const double u = juce::jmax (1.0e-9, (double) random.nextDouble());
            keyed.emplace_back (std::pow (u, 1.0 / w), k);
        }
        std::sort (keyed.begin(), keyed.end(), [] (const auto& a, const auto& b) { return a.first > b.first; });
        pool.clear();
        for (const auto& kv : keyed)
            pool.push_back (kv.second);

        const Knob* chosenKnob = nullptr;
        for (const auto* candidate : pool)
        {
            const auto& k = *candidate;
            const auto positions = windowPositions (k, optionCount, level,
                                                     0.08f + 0.84f * random.nextFloat(), random);
            std::vector<juce::String> texts;
            bool allSame = true;
            for (size_t i = 0; i < positions.size(); ++i)
            {
                const auto t = textFor (k.index, positions[i]).trim();
                if (i > 0 && t != texts[0])
                    allSame = false;
                texts.push_back (t);
            }

            auto buildWithDecimals = [&] (int pctDecimals)
            {
                r.options.clear();
                r.optionTexts.clear();
                for (size_t i = 0; i < positions.size(); ++i)
                {
                    const auto text = allSame ? percentOptionText (positions[i], pctDecimals) : texts[i];
                    bool posDuplicate = false;
                    for (auto prev : r.options)
                        if (std::abs (prev - positions[i]) < 1.0e-4f)
                            posDuplicate = true;
                    if (text.isEmpty() || posDuplicate || r.optionTexts.contains (text))
                        continue;
                    r.options.push_back (positions[i]);
                    r.optionTexts.add (text);
                }
            };

            buildWithDecimals (0);
            if (allSame && r.options.size() < 2) buildWithDecimals (1);
            if (allSame && r.options.size() < 2) buildWithDecimals (2);

            if (r.options.size() >= 2)
            {
                chosenKnob = &k;
                break;
            }
        }

        if (chosenKnob == nullptr || r.options.size() < 2)
        {
            r = {};
            return r;
        }

        r.knob = chosenKnob->index;
        r.knobName = chosenKnob->name;
        r.original = chosenKnob->index < (int) currentValues.size() ? currentValues[(size_t) chosenKnob->index] : 0.0f;

        // Choose base among positions strictly between option values.
        const auto& k = *chosenKnob;
        const bool stepped = k.discrete && k.steps >= 2 && k.steps < 1000;
        bool foundBase = false;

        if (stepped)
        {
            const int total = k.steps;
            std::vector<bool> used ((size_t) total, false);
            for (auto v : r.options)
            {
                const int s = juce::jlimit (0, total - 1, juce::roundToInt (v * (float) (total - 1)));
                used[(size_t) s] = true;
            }
            std::vector<float> unused;
            for (int s = 0; s < total; ++s)
                if (! used[(size_t) s])
                    unused.push_back ((float) s / (float) (total - 1));

            // Prefer unused steps close to the options and with their own text.
            for (int pass = 0; pass < 2 && ! foundBase && ! unused.empty(); ++pass)
            {
                std::vector<float> good;
                for (auto b : unused)
                {
                    const auto t = textFor (k.index, b).trim();
                    if (pass == 0 && (t.isEmpty() || r.optionTexts.contains (t)))
                        continue;
                    good.push_back (b);
                }
                if (! good.empty())
                {
                    r.base = good[(size_t) random.nextInt ((int) good.size())];
                    foundBase = true;
                }
            }
        }
        else
        {
            auto sorted = r.options;
            std::sort (sorted.begin(), sorted.end());

            std::vector<float> mids;
            float widest = -1.0f;
            int widestIdx = 0;
            for (size_t i = 0; i + 1 < sorted.size(); ++i)
            {
                const float a = sorted[i], b = sorted[i + 1];
                const float gap = b - a;
                if (gap > widest) { widest = gap; widestIdx = (int) i; }
                for (float f : { 0.25f, 0.5f, 0.75f })
                {
                    const float cand = a + gap * f;
                    if (cand > a + 1.0e-4f && cand < b - 1.0e-4f)
                        mids.push_back (cand);
                }
            }
            for (int i = (int) mids.size() - 1; i > 0; --i)
                std::swap (mids[(size_t) i], mids[(size_t) random.nextInt (i + 1)]);

            for (auto cand : mids)
            {
                const auto t = textFor (k.index, cand).trim();
                if (t.isNotEmpty() && ! r.optionTexts.contains (t))
                {
                    r.base = cand;
                    foundBase = true;
                    break;
                }
            }
            if (! foundBase && sorted.size() >= 2)
            {
                const int idx = juce::jlimit (0, (int) sorted.size() - 2, widestIdx);
                r.base = 0.5f * (sorted[(size_t) idx] + sorted[(size_t) idx + 1]);
                foundBase = true;
            }
        }

        if (! foundBase)
            r.base = r.options.front() < r.options.back() ? 0.5f * (r.options.front() + r.options.back())
                                                          : 0.5f * (r.options.back() + r.options.front());

        // Uniform over every button on screen: none is eliminated by the
        // value visible in A's open window (A shows `base`, not this).
        r.correct = random.nextInt ((int) r.options.size());
        return r;
    }

    /** How far off an answer was, in options: 0 right, 1 the neighbour. */
    inline int stepsOff (const Round& r, int answer)
    {
        if (r.correct < 0 || answer < 0)
            return 0;
        return std::abs (answer - r.correct);
    }

    /** Number of digits after the decimal point in the plugin's own text. */
    inline int decimalsInText (const juce::String& text)
    {
        if (text.containsChar (':'))
            return 1;
        const int dot = text.lastIndexOfAnyOf (".,");
        if (dot < 0)
            return 0;
        int count = 0;
        for (int i = dot + 1; i < text.length(); ++i)
        {
            if (juce::CharacterFunctions::isDigit (text[i])) ++count;
            else break;
        }
        return juce::jlimit (0, 2, count);
    }

    /** Miss delta in the plugin's units, e.g. "+0.3 dB" or "-12 ms":
        no float tails, explicit sign for direction. */
    inline juce::String formatMissDelta (double realDelta, int decimals, const juce::String& unitLabel)
    {
        if (std::abs (realDelta) < 0.5 * std::pow (10.0, -decimals))
            realDelta = 0.0;
        juce::String s = realDelta > 0.0 ? "+" : "";
        s << juce::String (realDelta, decimals);
        const auto unit = unitLabel.trim();
        if (unit.isNotEmpty())
            s << " " << unit;
        return s;
    }
}
