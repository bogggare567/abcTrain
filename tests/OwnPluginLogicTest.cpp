#include <juce_core/juce_core.h>
#include "../Source/OwnPlugins/OwnPluginRound.h"
#include "../Source/OwnPlugins/OwnPluginLogic.h"
#include <map>
#include <set>

// Stage-1 P1/P2 unit tests for the pure «Свой плагин» rules: categories on
// word boundaries, vendor metadata and keys, WaveShell type choice, rack
// group keys and toggle persistence, round base/ladder/miss format, and
// the crash-marker/quarantine LoadGuard. No plugins or windows needed.
class OwnPluginLogicTest : public juce::UnitTest
{
public:
    OwnPluginLogicTest() : juce::UnitTest ("OwnPluginLogicStage1", "OwnPlugins") {}

    static OwnPluginRound::Knob knob (int index, const char* name, const char* group = "", int steps = 0x7fffffff)
    {
        OwnPluginRound::Knob k;
        k.index = index;
        k.name = name;
        k.groupPath = group;
        k.steps = steps;
        k.discrete = steps < 1000;
        return k;
    }

    void runTest() override
    {
        beginTest ("categories use word boundaries across 35+ real plugin and brand names");
        {
            using PC = OwnPluginLogic::Category;
            const std::pair<const char*, PC> cases[] {
                { "FabFilter Pro-Q 4", PC::eq }, { "FabFilter Pro-Q 3", PC::eq }, { "Pro-Q 4", PC::eq },
                { "FabFilter Pro-C 3", PC::dynamics }, { "Pro-C 3", PC::dynamics },
                { "FabFilter Pro-L 2", PC::dynamics }, { "Pro-L 2", PC::dynamics },
                { "FabFilter Pro-DS", PC::dynamics }, { "Pro-DS", PC::dynamics },
                { "FabFilter Pro-MB", PC::dynamics }, { "Pro-MB", PC::dynamics },
                { "FabFilter Pro-G", PC::dynamics },
                { "FabFilter Pro-R 2", PC::space }, { "Pro-R 2", PC::space },
                { "FabFilter Saturn 2", PC::saturation }, { "Saturn 2", PC::saturation },
                { "FabFilter Timeless 3", PC::space }, { "Timeless 3", PC::space },
                { "FabFilter Volcano 3", PC::eq },
                { "Waves CLA-76", PC::dynamics }, { "CLA-76", PC::dynamics },
                { "Waves H-Delay", PC::space },
                { "WaveShell-VST3 14.12", PC::rack }, { "WaveShell1", PC::rack },
                { "Ozone 12", PC::rack }, { "Ozone 11", PC::rack },
                { "bx_glue", PC::dynamics }, { "bx_limiter True Peak", PC::dynamics },
                { "bx_masterdesk Pro", PC::rack }, { "bx_clipper", PC::dynamics },
                { "ShaperBox 3", PC::rack }, { "Sugar Bytes Turnado", PC::rack },
                { "ValhallaRoom", PC::space }, { "Valhalla Delay", PC::space },
                { "Gullfoss", PC::eq }, { "Soothe 2", PC::eq },
                { "Decapitator", PC::saturation }, { "Some Generic Compressor", PC::dynamics },
                { "Some Generic EQ", PC::eq }, { "Some Generic Reverb", PC::space },
            };

            for (const auto& [name, expected] : cases)
                expect (OwnPluginLogic::categoryFromName (name) == expected,
                        juce::String ("wrong category for ") + name);

            expect (OwnPluginLogic::categoryFromName ("SPAN") == PC::analyzer);
            expect (OwnPluginLogic::categoryFromName ("Voxengo SPAN") == PC::analyzer);
            expect (OwnPluginLogic::categoryFromName ("Tonal Balance Control 3") == PC::analyzer);
            expect (OwnPluginLogic::categoryFromName ("Serum 2") == PC::instrument);
            expect (OwnPluginLogic::categoryFromName ("Kontakt 8") == PC::instrument);
            expect (OwnPluginLogic::categoryFromName ("Custom Tool", "Analyzer") == PC::analyzer);
        }

        beginTest ("vendor comes from PluginDescription metadata first, prefixes only fallback");
        {
            namespace OPL = OwnPluginLogic;
            expectEquals (OPL::vendorFromName ("Pro-C 3", "FabFilter"), juce::String ("FabFilter"));
            expectEquals (OPL::vendorFromName ("Anything", "ACME Audio Labs"), juce::String ("ACME Audio Labs"));
            expectEquals (OPL::vendorFromName ("WaveShell-VST3 14", "Waves Audio"), juce::String ("Waves"));
            expectEquals (OPL::vendorFromName ("WaveShell-VST3 14"), juce::String ("Waves"));
            expectEquals (OPL::vendorFromName ("waveshell1-vst3"), juce::String ("Waves"));
            expectEquals (OPL::vendorFromName ("bx_glue"), juce::String ("Brainworx"));
            expectEquals (OPL::vendorFromName ("Pro-C 3"), juce::String ("FabFilter"));
            expectEquals (OPL::vendorFromName ("Ozone 12"), juce::String ("iZotope"));
            expectEquals (OPL::vendorFromName ("SPAN"), juce::String ("Voxengo"));
        }

        beginTest ("latency-changing parameters are excluded from the round pool, Texture/Extra kept");
        {
            expect (OwnPluginRound::isTrainable (knob (0, "Texture")));
            expect (OwnPluginRound::isTrainable (knob (1, "Extra")));
            expect (OwnPluginRound::isTrainable (knob (2, "Extend")));
            expect (! OwnPluginRound::isTrainable (knob (3, "External SC In")));
            expect (! OwnPluginRound::isTrainable (knob (4, "Lookahead")));
            expect (! OwnPluginRound::isTrainable (knob (5, "Look-Ahead")));
            expect (! OwnPluginRound::isTrainable (knob (6, "Look Ahead")));
            expect (! OwnPluginRound::isTrainable (knob (7, "Oversampling")));
            expect (! OwnPluginRound::isTrainable (knob (8, "Latency")));
            expect (! OwnPluginRound::isTrainable (knob (9, "Lookahead Samples")));

            auto k = knob (10, "Drive");
            k.changesLatency = true;
            expect (! OwnPluginRound::isTrainable (k));
        }

        beginTest ("pluginGroupKey separates same names by vendor and falls back on empty vendor");
        {
            namespace OPL = OwnPluginLogic;
            const auto k1 = OPL::pluginGroupKey ("FabFilter", "Clone");
            const auto k2 = OPL::pluginGroupKey ("Waves", "Clone");
            expect (k1 != k2);
            expectEquals (k1, juce::String ("fabfilter|clone"));
            expectEquals (OPL::pluginGroupKey ("", "Solo Plugin"), juce::String ("solo plugin"));
            expectEquals (OPL::pluginGroupKey ("   ", "Solo Plugin"), juce::String ("solo plugin"));
        }

        beginTest ("settingFileNameFor is unique per vendor/format/identity and stable");
        {
            const auto a = OwnPluginLogic::settingFileNameFor ("FabFilter", "Twin", "VST3", "id-1");
            const auto b = OwnPluginLogic::settingFileNameFor ("Waves", "Twin", "VST3", "id-2");
            const auto a2 = OwnPluginLogic::settingFileNameFor ("FabFilter", "Twin", "VST3", "id-1");
            const auto diffId = OwnPluginLogic::settingFileNameFor ("FabFilter", "Twin", "VST3", "id-3");
            const auto diffFmt = OwnPluginLogic::settingFileNameFor ("FabFilter", "Twin", "AU", "id-1");
            expect (a != b && a != diffId && a != diffFmt);
            expectEquals (a, a2);
            expect (a.endsWith (".state"));
            expect (! a.contains ("/"));
        }

        beginTest ("selectPluginTypeIndex picks the requested inner type, not types[0]");
        {
            std::vector<juce::PluginDescription> types (3);
            types[0].name = "Shell Default";
            types[0].pluginFormatName = "VST3";
            types[0].manufacturerName = "Waves";
            types[0].uniqueId = 111;
            types[0].fileOrIdentifier = "/lib/WaveShell.vst3/0";

            types[1].name = "Renaissance Compressor";
            types[1].pluginFormatName = "VST3";
            types[1].manufacturerName = "Waves";
            types[1].uniqueId = 222;
            types[1].fileOrIdentifier = "/lib/WaveShell.vst3/1";

            types[2].name = "H-Delay";
            types[2].pluginFormatName = "VST3";
            types[2].manufacturerName = "Waves";
            types[2].uniqueId = 333;

            const auto wanted = types[1];
            expectEquals (OwnPluginLogic::selectPluginTypeIndex (types, wanted, true), 1);

            auto byName = wanted;
            byName.uniqueId = 0;
            byName.fileOrIdentifier = {};
            expectEquals (OwnPluginLogic::selectPluginTypeIndex (types, byName, true), 1);

            expectEquals (OwnPluginLogic::selectPluginTypeIndex (types, wanted, false), 0);
            std::vector<juce::PluginDescription> empty;
            expectEquals (OwnPluginLogic::selectPluginTypeIndex (empty, wanted, true), -1);
        }

        beginTest ("rack knobs with same name in different groups get distinct keys and labels");
        {
            std::vector<OwnPluginRound::Knob> knobs {
                knob (0, "Threshold", "Compressor"), knob (1, "Threshold", "Gate"),
                knob (2, "Dry/Wet", "Reverb"), knob (3, "Dry/Wet", "Delay"),
                knob (4, "Band 1 Frequency", "Band 1"), knob (5, "Band 2 Frequency", "Band 2"),
                knob (6, "Attack", "Compressor")
            };

            expect (OwnPluginRound::dedupGroupKey (knobs[0]) != OwnPluginRound::dedupGroupKey (knobs[1]));
            expect (OwnPluginRound::dedupGroupKey (knobs[2]) != OwnPluginRound::dedupGroupKey (knobs[3]));
            // Numbered EQ bands still merge into one kind of band knob
            expectEquals (OwnPluginRound::dedupGroupKey (knobs[4]), OwnPluginRound::dedupGroupKey (knobs[5]));

            std::map<juce::String, int> groupCount;
            for (const auto& k : knobs)
                groupCount[OwnPluginRound::dedupGroupKey (k)]++;

            expectEquals ((int) groupCount.size(), 6);   // 4 rack-pair keys + 1 shared band key + Attack
            expectEquals (groupCount[OwnPluginRound::dedupGroupKey (knobs[4])], 2);
            expectEquals (groupCount[OwnPluginRound::dedupGroupKey (knobs[6])], 1);

            std::vector<std::pair<juce::String, juce::String>> namesAndGroups;
            for (const auto& k : knobs)
                namesAndGroups.emplace_back (k.name, k.groupPath);

            const auto l0 = OwnPluginLogic::knobDisplayLabel (knobs[0].name, knobs[0].groupPath, namesAndGroups);
            const auto l1 = OwnPluginLogic::knobDisplayLabel (knobs[1].name, knobs[1].groupPath, namesAndGroups);
            expect (l0 != l1);
            expect (l0.contains ("Threshold") && l1.contains ("Threshold"));
            expectEquals (OwnPluginLogic::knobDisplayLabel (knobs[6].name, knobs[6].groupPath, namesAndGroups),
                          juce::String ("Attack"));
        }

        beginTest ("toggle states survive list rebuilds by parameter index, not row position");
        {
            const std::vector<int> firstOrder { 10, 20, 30, 40 };
            const std::vector<int> defaults { 10, 30 };
            std::map<int, bool> saved;
            const auto t1 = OwnPluginLogic::toggleStatesInDisplayOrder (firstOrder, saved, defaults);
            for (size_t i = 0; i < t1.size(); ++i)
                saved[firstOrder[i]] = t1[i];
            expectEquals ((int) t1.size(), 4);
            expect (t1[0] && ! t1[1] && t1[2] && ! t1[3]);

            // User changes parameter 10 off and parameter 20 on.
            saved[10] = false;
            saved[20] = true;

            const std::vector<int> reordered { 30, 40, 10, 20 };
            const auto t2 = OwnPluginLogic::toggleStatesInDisplayOrder (reordered, saved, defaults);
            expect (t2[0] == true);    // param 30 still on
            expect (t2[1] == false);   // param 40 still off
            expect (t2[2] == false);   // param 10 moved to row 2 and stayed off
            expect (t2[3] == true);    // param 20 moved to row 3 and stayed on
        }

        beginTest ("level window width narrows monotonically and options stay inside it without forced stops");
        {
            for (int l = 1; l <= 9; ++l)
                expect (OwnPluginRound::windowWidthForLevel (l) > OwnPluginRound::windowWidthForLevel (l + 1),
                        "not monotonic at level " + juce::String (l));
            expectWithinAbsoluteError (OwnPluginRound::windowWidthForLevel (1), 0.85f, 1.0e-4f);
            expectWithinAbsoluteError (OwnPluginRound::windowWidthForLevel (10), 0.10f, 1.0e-4f);

            juce::Random random (77);
            const auto k = knob (0, "Drive");
            for (int level = 1; level <= 10; ++level)
            {
                const float w = OwnPluginRound::windowWidthForLevel (level);
                for (int r = 0; r < 100; ++r)
                {
                    const float centre = 0.08f + 0.84f * random.nextFloat();
                    const auto pos = OwnPluginRound::windowPositions (k, 4, level, centre, random);
                    expectEquals ((int) pos.size(), 4);
                    const float span = *std::max_element (pos.begin(), pos.end()) - *std::min_element (pos.begin(), pos.end());
                    for (auto v : pos)
                        expect (v > 0.0f && v < 1.0f);
                    expect (span <= w + 1.0e-4f, "span wider than window at level " + juce::String (level));
                }
            }
        }

        beginTest ("stepped level window lands on neighbour steps and leaves a base outside options");
        {
            juce::Random random (19);
            const auto k = knob (0, "Ratio", "", 11);
            for (int level = 1; level <= 10; ++level)
                for (int r = 0; r < 100; ++r)
                {
                    const auto r1 = OwnPluginRound::make ({ k }, { 0.5f }, 4, random,
                                                           [] (int, float v) { return juce::String (juce::roundToInt (v * 10.0f)); },
                                                           {}, level);
                    expect (r1.correct >= 0 && r1.correct < (int) r1.options.size());
                    expect (r1.optionTexts.size() == (int) r1.options.size());
                    expect (r1.options.size() >= 2 && (int) r1.options.size() <= 4);
                    for (size_t i = 0; i < r1.options.size(); ++i)
                    {
                        const float stepsF = r1.options[i] * 10.0f;
                        expectWithinAbsoluteError (stepsF, std::round (stepsF), 1.0e-3f);
                        expect (std::abs (r1.options[i] - r1.base) > 1.0e-4f);
                    }
                    expect (! r1.optionTexts.contains (juce::String (juce::roundToInt (r1.base * 10.0f))));
                }
        }

        beginTest ("5000 rounds x 2 options: uniform 1/n correct and base never matches a button value or text");
        {
            juce::Random random (2027);
            const auto k = knob (0, "Drive");
            std::vector<int> hits (2, 0);
            const float orig = 0.37f;
            int validBaseText = 0;

            for (int i = 0; i < 5000; ++i)
            {
                const auto text = [] (int, float v) { return juce::String ((double) v, 4); };
                const auto r = OwnPluginRound::make ({ k }, { orig }, 2, random, text, {}, 1 + (i % 10));
                expect (r.knob == 0);
                expectEquals ((int) r.options.size(), 2);
                expect (r.correct == 0 || r.correct == 1);
                expect (std::abs (r.options[(size_t) r.correct] - r.base) > 1.0e-4f);
                for (auto v : r.options)
                    expect (std::abs (v - r.base) > 1.0e-4f);
                if (! r.optionTexts.contains (text (0, r.base).trim()))
                    ++validBaseText;
                expectWithinAbsoluteError (r.original, orig, 1.0e-6f);
                if (r.correct >= 0 && r.correct < 2)
                    ++hits[(size_t) r.correct];
            }

            expectEquals (validBaseText, 5000);
            const double expected = 2500.0;
            for (auto h : hits)
                expect (std::abs ((double) h - expected) < expected * 0.12,
                        "2-option skew: hits " + juce::String (hits[0]) + " / " + juce::String (hits[1]));
        }

        beginTest ("5000 rounds x 4 options: all buttons reachable and close to 1/n");
        {
            juce::Random random (9001);
            const auto k = knob (0, "Threshold");
            std::vector<int> hits (4, 0);
            for (int i = 0; i < 5000; ++i)
            {
                // Vary original so it sometimes lands on a candidate position too.
                const float orig = (float) (i % 7) * 0.14f + 0.03f;
                const auto r = OwnPluginRound::make ({ k }, { orig }, 4, random,
                                                     [] (int, float v) { return juce::String ((double) v, 4); }, {}, 3);
                expectEquals ((int) r.options.size(), 4);
                expect (r.correct >= 0 && r.correct < 4);
                for (int j = 0; j < 4; ++j)
                    expect (std::abs (r.options[(size_t) j] - r.base) > 1.0e-4f);
                if (r.correct >= 0 && r.correct < 4)
                    ++hits[(size_t) r.correct];
            }
            for (auto h : hits)
            {
                expect (h > 0);
                expect (std::abs ((double) h - 1250.0) < 1250.0 * 0.15,
                        "4-option skew: " + juce::String (hits[0]) + "," + juce::String (hits[1]) + ","
                            + juce::String (hits[2]) + "," + juce::String (hits[3]));
            }
        }

        beginTest ("soft error weights raise knob frequency without touching 1/n option balance");
        {
            std::vector<OwnPluginRound::Knob> pool;
            for (int i = 0; i < 4; ++i)
                pool.push_back (knob (i, ("Knob" + juce::String (i)).toRawUTF8()));
            std::vector<double> weights { 1.0, 1.0, 1.0, 4.0 };   // knob 3 missed more -> weight 4

            juce::Random random (5150);
            std::vector<int> picked (4, 0);
            int correctHits [4][4] = {};
            for (int r = 0; r < 6000; ++r)
            {
                const auto rr = OwnPluginRound::make (pool, { 0.5f, 0.5f, 0.5f, 0.5f }, 2, random,
                                                      [] (int, float v) { return juce::String ((double) v, 4); },
                                                      {}, 4, weights);
                expect (rr.knob >= 0 && rr.knob < 4);
                if (rr.knob >= 0 && rr.knob < 4)
                {
                    ++picked[(size_t) rr.knob];
                    if (rr.correct >= 0 && rr.correct < 2)
                        ++correctHits[rr.knob][rr.correct];
                }
            }
            for (int k = 0; k < 3; ++k)
                expect (picked[3] > picked[(size_t) k] * 1.5,
                        "weighted knob 3 did not appear more often: " + juce::String (picked[3]) + " vs " + juce::String (picked[(size_t) k]));

            // correct option still uniform on buttons regardless of knob weights
            for (int k = 0; k < 4; ++k)
                if (picked[(size_t) k] > 0)
                    expect (std::abs ((double) correctHits[k][0] / (double) picked[(size_t) k] - 0.5) < 0.12);
        }

        beginTest ("miss delta formatting is clean in plugin units");
        {
            expectEquals (OwnPluginRound::decimalsInText ("1.85 ms"), 2);
            expectEquals (OwnPluginRound::decimalsInText ("30"), 0);
            expectEquals (OwnPluginRound::formatMissDelta (0.34, 1, "dB"), juce::String ("+0.3 dB"));
            expectEquals (OwnPluginRound::formatMissDelta (-12.0, 0, "ms"), juce::String ("-12 ms"));
            expectEquals (OwnPluginRound::formatMissDelta (0.001, 1, "dB"), juce::String ("0.0 dB"));
        }

        beginTest ("LoadGuard: fresh start clean; clean finish removes marker without quarantine");
        {
            const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                 .getChildFile ("OwnPluginLogicGuardClean_" + juce::String (juce::Random::getSystemRandom().nextInt64()));
            dir.deleteRecursively();
            dir.createDirectory();
            {
                OwnPluginLogic::LoadGuard g (dir.getChildFile ("marker.json"), dir.getChildFile ("quarantine.json"));
                expect (! g.hasMarker());
                expect (g.consumeStartupCrash().isEmpty());
                expectEquals (g.quarantineCount(), 0);

                expect (g.writeMarker ("brainworx|bx_glue|VST3", "bx_glue"));
                expect (g.hasMarker());
                g.clearMarker();
                expect (! g.hasMarker());
            }
            {
                OwnPluginLogic::LoadGuard next (dir.getChildFile ("marker.json"), dir.getChildFile ("quarantine.json"));
                expect (next.consumeStartupCrash().isEmpty());
                expectEquals (next.quarantineCount(), 0);
            }
            dir.deleteRecursively();
        }

        beginTest ("LoadGuard: survived marker quarantines plugin on next start, persists, manual release clears");
        {
            const auto key = juce::String ("waves|wave shell|VST3");
            const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                 .getChildFile ("OwnPluginLogicGuardCrash_" + juce::String (juce::Random::getSystemRandom().nextInt64()));
            dir.deleteRecursively();
            dir.createDirectory();
            {
                OwnPluginLogic::LoadGuard before (dir.getChildFile ("marker.json"), dir.getChildFile ("quarantine.json"));
                expect (before.writeMarker (key, "Wave Shell Test"));
                expect (before.writeMarker (key, "Wave Shell Test"));   // overwrite before crash still valid JSON
            }   // destructor without clearMarker == process died while loading

            juce::String reported;
            {
                OwnPluginLogic::LoadGuard after (dir.getChildFile ("marker.json"), dir.getChildFile ("quarantine.json"));
                expect (after.hasMarker());
                reported = after.consumeStartupCrash();
                expectEquals (reported, juce::String ("Wave Shell Test"));
                expect (! after.hasMarker());
                expect (after.isQuarantined (key));
                expect (! after.canAutoLoad (key));
                expectEquals (after.quarantineCount(), 1);

                after.allowManually (key);
                expect (! after.isQuarantined (key));
            }
            {
                OwnPluginLogic::LoadGuard reopened (dir.getChildFile ("marker.json"), dir.getChildFile ("quarantine.json"));
                expect (! reopened.isQuarantined (key));
                expect (reopened.canAutoLoad (key));
                expect (reopened.consumeStartupCrash().isEmpty());

                // Persistence check with a fresh quarantine entry: leave quarantine in place across instances.
                reopened.writeMarker (key, "Wave Shell Test");
                expect (reopened.writeMarker (key, "Wave Shell Test 2"));
            }
            {
                OwnPluginLogic::LoadGuard secondCrash (dir.getChildFile ("marker.json"), dir.getChildFile ("quarantine.json"));
                expectEquals (secondCrash.consumeStartupCrash(), juce::String ("Wave Shell Test 2"));
                expectEquals (secondCrash.quarantineCount(), 1);
                secondCrash.allowManually (key);
            }
            {
                OwnPluginLogic::LoadGuard finalCheck (dir.getChildFile ("marker.json"), dir.getChildFile ("quarantine.json"));
                expectEquals (finalCheck.quarantineCount(), 0);
                expect (! dir.getChildFile ("marker.json.writing").existsAsFile());
            }
            dir.deleteRecursively();
        }
    }
};

static OwnPluginLogicTest ownPluginLogicTest;
