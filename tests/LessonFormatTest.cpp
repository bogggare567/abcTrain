#include <juce_core/juce_core.h>
#include "../Source/LessonLibrary.h"
#include "../Source/LessonRunner.h"
#include "../LearnerEQ/Source/PluginProcessor.h"
#include "../LearnerComp/Source/PluginProcessor.h"
#include "../LearnerVerb/Source/PluginProcessor.h"
#include <set>
#include "BinaryData.h"

// The course lessons are text a guest author writes (lessons/FORMAT.md,
// ADR 052). This is the check that stands between a typo in one of those
// files and a lesson that silently does nothing: every shipped file
// parses, every command lands on a parameter the plugin really has, at a
// value inside its range.
class LessonFormatTest : public juce::UnitTest
{
public:
    LessonFormatTest() : juce::UnitTest ("LessonFormat", "Learning") {}

    void runTest() override
    {
        beginTest ("every shipped lesson parses, with nothing to fix");
        {
            const auto results = LessonLibrary::parseEverything();
            expect (results.size() >= 20, "lessons shipped: " + juce::String ((int) results.size()));

            for (const auto& r : results)
                for (const auto& e : r.errors)
                    expect (false, e);
        }

        beginTest ("ids are unique, every course has lessons, orders do not collide");
        {
            std::set<juce::String> ids;
            std::set<juce::String> orders;

            for (const auto& l : LessonLibrary::all())
            {
                expect (ids.insert (l.id).second, "id twice: " + l.id);
                expect (orders.insert (l.course + "#" + juce::String (l.order)).second,
                        "order twice in " + l.course + ": " + juce::String (l.order));
                expect (l.id.startsWith (l.course + "-"), "id should start with its course: " + l.id);
            }

            expect (LessonLibrary::forOwnPlugins().size() >= 8,
                    "lessons for your own plugin: " + juce::String ((int) LessonLibrary::forOwnPlugins().size()));

            for (const auto& c : LessonFile::courses())
                expect (! std::none_of (LessonLibrary::all().begin(), LessonLibrary::all().end(),
                                        [&c] (const auto& l) { return l.course == c; }),
                        "no lesson in course " + c);
        }

        beginTest ("a lesson reads in the minutes it says: 3-5, about 120-220 words a minute");
        {
            for (const auto& l : LessonLibrary::all())
                for (const auto& p : LessonFile::styleProblems (l))
                    expect (false, p);
        }

        beginTest ("every command lands on a real parameter, inside its range");
        {
            LearnerEQProcessor eq;
            LearnerCompProcessor comp;
            LearnerVerbProcessor verb;

            for (const auto& l : LessonLibrary::all())
            {
                if (l.forOwnPlugin())
                    continue;   // OwnLessonTest: no parameter ids to land on

                auto& apvts = l.plugin == "eq" ? eq.apvts : l.plugin == "comp" ? comp.apvts : verb.apvts;

                for (const auto& s : l.steps)
                    for (const auto& [id, value] : LessonRunner::targetsFor (s, l.plugin))
                    {
                        auto* p = apvts.getParameter (id);
                        expect (p != nullptr, l.id + ": no parameter " + id);
                        if (p == nullptr)
                            continue;

                        const auto range = p->getNormalisableRange();
                        expect (value >= range.start - 1.0e-3f && value <= range.end + 1.0e-3f,
                                l.id + ": " + id + " = " + juce::String (value) + " outside "
                                    + juce::String (range.start) + ".." + juce::String (range.end));
                    }
            }
        }

        beginTest ("the parser names the line of each mistake");
        {
            const auto r = LessonFile::parse (
                "id: eq-test\ncourse: eq\norder: 1\nminutes: 4\nplugin: eq\nmaterial: vocal\nauthor: t\n"
                "title.ru: Т\ntitle.en: T\n\n"
                "@step\n@eq 1 bell 300 -40 1\n@eqq 2\nru: Текст.\n\n"
                "@step\n@comp ratio=4\nru: Только русский.\n",
                "bad.lesson");

            expect (! r.ok());
            const auto all = r.errors.joinIntoString ("\n");
            expect (all.contains ("bad.lesson:12") && all.contains ("gain"), all);
            expect (all.contains ("bad.lesson:13") && all.contains ("unknown command"), all);
            expect (all.contains ("without en"), all);
            expect (all.contains ("comp plugin"), all);
        }

        beginTest ("a lesson for your own plugin: glossary keys, values in units, its own course");
        {
            const auto head = juce::String ("id: own-t\ncourse: own\norder: 1\nminutes: 3\nplugin: any\ngroup: dynamics\n"
                                            "material: loop\nauthor: t\ntitle.ru: Т\ntitle.en: T\n@step\n");
            const auto ok = LessonFile::parse (head + "@knob threshold -20\n@knob attack min\n@knob drive pos=0.7\n@mine\n"
                                                      "@bypass on\nru: Т.\nen: T.\n", "ok.lesson");
            expect (ok.ok(), ok.errors.joinIntoString ("\n"));
            expect (ok.lesson.forOwnPlugin());
            expectEquals (ok.lesson.knobKeys().joinIntoString (" "), juce::String ("threshold attack drive"));

            const auto bad = LessonFile::parse (head + "@knob tresh -20\n@knob threshold -200\n@knob drive 6\n"
                                                       "@highlight 100 200\n@comp ratio=4\nru: Т.\nen: T.\n", "bad.lesson");
            const auto all = bad.errors.joinIntoString ("\n");
            expect (all.contains ("not a glossary key"), all);
            expect (all.contains ("threshold (dB) -200"), all);
            expect (all.contains ("no unit every plugin shares"), all);
            expect (all.contains ("no graph"), all);
            expect (all.contains ("comp plugin"), all);

            const auto wrongCourse = LessonFile::parse (head.replace ("course: own", "course: comp"), "c.lesson");
            expect (wrongCourse.errors.joinIntoString ("\n").contains ("course: own"));
        }

        beginTest ("indented lines continue the text; directives map to the knobs");
        {
            const auto r = LessonFile::parse (
                "id: verb-t\ncourse: verb\norder: 9\nminutes: 3\nplugin: verb\nmaterial: hit\nauthor: t\n"
                "title.ru: Т\ntitle.en: T\n"
                "@step\n@verb type=plate decay=1.8 predelay=30 mix=25 routing=send\n"
                "ru: Первая строка\n    вторая строка.\nen: First line\n    second line.\n",
                "ok.lesson");

            expect (r.ok(), r.errors.joinIntoString ("\n"));
            expectEquals (r.lesson.steps[0].textRu, juce::String ("Первая строка вторая строка."));

            const auto t = LessonRunner::targetsFor (r.lesson.steps[0], "verb");
            const auto find = [&t] (const char* id) { for (const auto& [k, v] : t) if (k == id) return v; return -999.0f; };
            expectEquals (find (LearnerVerbProcessor::typeParamId), 2.0f);
            expectEquals (find (LearnerVerbProcessor::routingParamId), (float) LearnerVerbProcessor::send);
            expectEquals (find (LearnerVerbProcessor::preDelayParamId), 30.0f);
            expectEquals (find (LearnerVerbProcessor::dryWetParamId), 25.0f);
        }

        beginTest ("the knobs glide to the step's values and end exactly there");
        {
            LearnerCompProcessor comp;
            LessonRunner runner;
            runner.apply (comp.apvts, { { LearnerCompProcessor::thresholdParamId, -24.0f },
                                        { LearnerCompProcessor::scSourceParamId, (float) LearnerCompProcessor::scKick } });

            // A choice does not glide; a float does, until finished.
            expectEquals ((int) comp.apvts.getRawParameterValue (LearnerCompProcessor::scSourceParamId)->load(),
                          (int) LearnerCompProcessor::scKick);
            expect (runner.isGliding());
            runner.finish();
            expectWithinAbsoluteError (comp.apvts.getRawParameterValue (LearnerCompProcessor::thresholdParamId)->load(), -24.0f, 0.51f);
        }
        beginTest ("all 32 lesson resources parse with non-empty RU/EN text and valid material");
        {
            const auto results = LessonLibrary::parseEverything();
            expectEquals ((int) results.size(), 32);

            const auto& shipped = LessonLibrary::all();
            expectEquals ((int) shipped.size(), 32);

            int studioCount = 0, ownCount = 0;
            for (const auto& l : shipped)
            {
                if (l.forOwnPlugin()) ++ownCount; else ++studioCount;
                expect (l.id.isNotEmpty() && l.titleRu.isNotEmpty() && l.titleEn.isNotEmpty(), l.id);
                expect (! l.steps.empty(), l.id + ": no steps");
                if (l.forOwnPlugin())
                    expect (l.material == "loop", l.id + ": own lesson material must be loop");
                else
                    expect (l.material.isNotEmpty() && LessonFile::materials().contains (l.material),
                            l.id + ": unknown material " + l.material);

                for (const auto& step : l.steps)
                {
                    expect (l.text (step, "ru").trim().isNotEmpty(), l.id + ": empty ru step");
                    expect (l.text (step, "en").trim().isNotEmpty(), l.id + ": empty en step");
                    if (l.forOwnPlugin())
                        expect (l.material == "loop", l.id + ": own lesson material must be loop");
                }
            }
            expectEquals (studioCount, 22);
            expectEquals (ownCount, 10);
        }

        beginTest ("lessons.englishOnly exists in every one of the 12 locale JSONs and key sets match");
        {
            struct LocaleRes { const char* code; const char* data; int size; };
            const LocaleRes res[] {
                { "en", BinaryData::en_json, BinaryData::en_jsonSize },
                { "ru", BinaryData::ru_json, BinaryData::ru_jsonSize },
                { "de", BinaryData::de_json, BinaryData::de_jsonSize },
                { "fr", BinaryData::fr_json, BinaryData::fr_jsonSize },
                { "es", BinaryData::es_json, BinaryData::es_jsonSize },
                { "pt", BinaryData::pt_json, BinaryData::pt_jsonSize },
                { "zh-Hans", BinaryData::zhHans_json, BinaryData::zhHans_jsonSize },
                { "ja", BinaryData::ja_json, BinaryData::ja_jsonSize },
                { "ko", BinaryData::ko_json, BinaryData::ko_jsonSize },
                { "it", BinaryData::it_json, BinaryData::it_jsonSize },
                { "pl", BinaryData::pl_json, BinaryData::pl_jsonSize },
                { "uk", BinaryData::uk_json, BinaryData::uk_jsonSize },
            };

            std::set<juce::String> referenceKeys;
            bool first = true;
            int checked = 0;
            for (const auto& r : res)
            {
                const auto v = juce::JSON::parse (juce::String::fromUTF8 (r.data, r.size));
                expect (v.isObject(), r.code);
                if (auto* obj = v.getDynamicObject())
                {
                    expect (obj->hasProperty ("lessons.englishOnly"), juce::String ("missing englishOnly in ") + r.code);
                    expect (obj->getProperty ("lessons.englishOnly").toString().isNotEmpty(), r.code);

                    std::set<juce::String> keys;
                    const auto& nvs = obj->getProperties();
                    for (int i = 0; i < nvs.size(); ++i)
                        keys.insert (nvs.getName (i).toString());

                    if (first)
                    {
                        referenceKeys = keys;
                        first = false;
                    }
                    else
                        expect (keys == referenceKeys, juce::String ("key set mismatch in ") + r.code);
                    ++checked;
                }
            }
            expectEquals (checked, 12);
            expectEquals ((int) referenceKeys.size(), 1781);
        }
    }
};

static LessonFormatTest lessonFormatTest;
