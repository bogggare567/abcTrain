#include "OwnPluginsPanel.h"
#include "OwnPluginLogic.h"
#include <set>
#include "shared/learning/KnobGlossary.h"
#include "shared/ui/AbcTrainLookAndFeel.h"
#include "shared/ui/AbcTrainTheme.h"
#include "shared/audio/BuiltInSynth.h"
#include "../LessonLibrary.h"
#include <algorithm>
#include <map>

namespace
{
    constexpr int listWidth = 300;


    constexpr int rowHeight = 40;
    constexpr int bandHeight = 250;   // the steps' band under the plugin's window: one height for both

    using LnF = AbcTrainLookAndFeel;

    OwnPluginsPanel::Category toPanelCategory (OwnPluginLogic::Category pc)
    {
        switch (pc)
        {
            case OwnPluginLogic::Category::eq:         return OwnPluginsPanel::eq;
            case OwnPluginLogic::Category::dynamics:    return OwnPluginsPanel::dynamics;
            case OwnPluginLogic::Category::space:       return OwnPluginsPanel::space;
            case OwnPluginLogic::Category::saturation:  return OwnPluginsPanel::saturation;
            case OwnPluginLogic::Category::modulation:  return OwnPluginsPanel::modulation;
            case OwnPluginLogic::Category::rack:        return OwnPluginsPanel::rack;
            case OwnPluginLogic::Category::instrument:  return OwnPluginsPanel::instrument;
            default:                                   return OwnPluginsPanel::other;
        }
    }

    juce::String variantKeyText (const juce::String& vendor, const juce::String& name, const juce::String& format)
    {
        return OwnPluginLogic::pluginGroupKey (vendor, name) + "|" + format;
    }

}

//==============================================================================
void OwnPluginsPanel::LockCover::paint (juce::Graphics& g)
{
    // Opaque: a plugin's window is a native view and nothing JUCE draws can
    // sit on top of it, so during a round the window is hidden and this
    // stands in its place. The page's own colour, not a black well.
    const auto& theme = AbcTrainTheme::current();
    g.fillAll (theme.panelBackground);
    g.setColour (theme.outline);
    g.drawRect (getLocalBounds());
    g.setColour (theme.text);
    g.setFont (LnF::bodyFont());
    LnF::fitText (g, message, getLocalBounds().reduced (24), juce::Justification::centred, true);
}

//==============================================================================
juce::String OwnPluginsPanel::Entry::formatsText() const
{
    juce::StringArray f;
    for (const auto& v : variants)
        f.addIfNotAlreadyThere (v.format);
    return f.joinIntoString (" ");
}

OwnPluginsPanel::Category OwnPluginsPanel::categoryFromName (const juce::String& name)
{
    const auto pc = OwnPluginLogic::categoryFromName (name);
    if (pc == OwnPluginLogic::Category::analyzer)
        return other;
    return toPanelCategory (pc);
}

juce::String OwnPluginsPanel::vendorFromName (const juce::String& name)
{
    return OwnPluginLogic::vendorFromName (name);
}

void OwnPluginsPanel::readVst3Info (const juce::File& bundle, juce::String& vendor, Category& category)
{
    // A VST3 built with a recent SDK carries its vendor and categories in a
    // small JSON file inside the bundle: read without loading the plugin.
    const auto info = bundle.getChildFile ("Contents/Resources/moduleinfo.json");
    if (! info.existsAsFile())
        return;

    // The file may have trailing commas (JSON5); drop them before parsing.
    auto textOfFile = info.loadFileAsString();
    for (auto close : { "}", "]" })
        for (int guard = 0; guard < 64; ++guard)
        {
            const auto before = textOfFile;
            textOfFile = textOfFile.replace (juce::String (",\n") + close, juce::String ("\n") + close)
                                   .replace (juce::String (", ") + close, close)
                                   .replace (juce::String (",") + close, close);
            if (textOfFile == before)
                break;
        }

    const auto json = juce::JSON::parse (textOfFile);
    if (! json.isObject())
        return;

    const auto v = json.getProperty ("Factory Info", {}).getProperty ("Vendor", {}).toString();
    if (v.isNotEmpty())
        vendor = v;

    if (auto* classes = json.getProperty ("Classes", {}).getArray())
        for (const auto& c : *classes)
            if (auto* subs = c.getProperty ("Sub Categories", {}).getArray())
            {
                juce::StringArray s;
                for (const auto& x : *subs)
                    s.add (x.toString());

                if (s.contains ("Instrument"))     { category = instrument; return; }
                if (s.contains ("EQ"))             { category = eq; return; }
                if (s.contains ("Dynamics"))       { category = dynamics; return; }
                if (s.contains ("Reverb") || s.contains ("Delay") || s.contains ("Spatial")) { category = space; return; }
                if (s.contains ("Distortion"))     { category = saturation; return; }
                if (s.contains ("Modulation") || s.contains ("Pitch Shift")) { category = modulation; return; }
            }
}

//==============================================================================
OwnPluginsPanel::OwnPluginsPanel (OwnPluginPlayer& p)
    : juce::Thread ("OwnPluginsScan"), player (p)
{
   #if JUCE_PLUGINHOST_VST3 || JUCE_PLUGINHOST_AU
    juce::addDefaultFormatsToManager (formats);
   #endif

    searchBox.onTextChange = [this] { applyFilter(); };
    addAndMakeVisible (searchBox);

    sortChoice.setValue (0);
    sortChoice.setUppercase (false);
    sortChoice.onChange = [this] (int) { applyFilter(); };
    addAndMakeVisible (sortChoice);

    scanButton.onClick = [this] { scan(); };
    addAndMakeVisible (scanButton);

    list.setRowHeight (rowHeight);
    list.setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
    addAndMakeVisible (list);

    addChildComponent (lockCover);

    knobViewport.setViewedComponent (&knobHolder, false);
    knobViewport.setScrollBarsShown (true, false);
    addChildComponent (knobViewport);

    optionCount.setOptions ({ 2, 3, 5 }, { "2", "3", "5" });
    optionCount.setValue (3);
    addChildComponent (optionCount);

    modeChoice.setValue (0);
    modeChoice.onChange = [this] (int)
    {
        // Leaving a round half-way is allowed; it just ends. So does a
        // lesson, and the player's setting comes back with it.
        endLesson (false);
        lessonJustFinished = false;
        restoreDemoKnob (false);
        restoreRoundBase ();
        roundOn = answered = false;
        checking = false;
        stopTimer();
        setListen (OwnPluginPlayer::Listen::a);
        learnPlaying = -1.0f;
        rebuildKnobToggles();   // the knobs heard so far are the ones asked about
        refreshRoundUi();
        resized();
        repaint();
    };
    addChildComponent (modeChoice);

    for (auto* b : { &listenA, &listenB, &listenDry })
    {
        b->setClickingTogglesState (false);
        addChildComponent (*b);
    }
    listenA.onClick = [this] { setListen (OwnPluginPlayer::Listen::a); };
    listenB.onClick = [this] { setListen (OwnPluginPlayer::Listen::b); };
    listenDry.onClick = [this] { setListen (OwnPluginPlayer::Listen::dry); };

    startButton.onClick = [this] { startRound(); };
    addChildComponent (startButton);

    for (int i = 0; i < 5; ++i)
    {
        auto* b = optionButtons.add (new juce::TextButton());
        b->onClick = [this, i] { answer (i); };
        addChildComponent (b);
    }

    // Getting to know the knobs.
    knobList.setRowHeight (32);
    knobList.setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
    addChildComponent (knobList);
    learnLow.onClick = [this] { playLearnValue (learnLowValue); };
    learnHigh.onClick = [this] { playLearnValue (learnHighValue); };
    learnMine.onClick = [this] { restoreDemoKnob (true); learnPlaying = -1.0f; refreshRoundUi(); };
    learnSweep.onClick = [this]
    {
        // The whole travel and back to where it was: what the knob does,
        // heard as one movement.
        if (learnKnobs.empty() || player.getRig() == nullptr)
            return;
        const auto index = learnKnobs[(size_t) learnSelected].index;
        if (demoIndex != index)
        {
            restoreDemoKnob (false);
            demoIndex = index;
            demoSaved = player.getRig()->a->getParameters()[index]->getValue();
        }
        learnKnobs[(size_t) learnSelected].heard = true;
        motion = { index, 0.0f, 1.0f, juce::Time::getMillisecondCounterHiRes(), 5000.0, true };
        if (auto* p = player.getRig()->a->getParameters()[index])
            p->setValueNotifyingHost (0.0f);
        learnPlaying = 2.0f;   // "sweeping"
        setListen (OwnPluginPlayer::Listen::a);
        startTimerHz (60);
        knobList.repaint();
        refreshRoundUi();
    };
    learnNext.onClick = [this] { selectLearnKnob (learnSelected + 1 < (int) learnKnobs.size() ? learnSelected + 1 : 0); };
    for (auto* b : { &learnLow, &learnHigh, &learnMine, &learnNext, &learnSweep })
        addChildComponent (b);
    LnF::makePrimary (learnNext, true);

    // A course lesson on this plugin (ADR 068).
    lessonList.setRowHeight (56);
    lessonList.setColour (juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
    addChildComponent (lessonList);
    lessonBack.onClick = [this] { if (lessonStep > 0) showLessonStep (lessonStep - 1); };
    lessonNext.onClick = [this]
    {
        const auto* l = chosenLesson();
        if (l == nullptr)
            return;

        if (lessonStep + 1 < (int) l->steps.size())
        {
            lessonJustFinished = false;
            showLessonStep (lessonStep + 1);
            return;
        }

        // The last step: done, and the player's own setting comes back.
        if (markLessonDone != nullptr)
            markLessonDone (l->id);
        endLesson (true);
        lessonJustFinished = true;
        lessonList.repaint();
        refreshRoundUi();
        repaint();
    };
    lessonDry.setClickingTogglesState (false);
    lessonDry.onClick = [this]
    {
        const auto dry = player.getListen() != OwnPluginPlayer::Listen::dry;
        setListen (dry ? OwnPluginPlayer::Listen::dry : OwnPluginPlayer::Listen::a);
        refreshRoundUi();
    };
    for (auto* b : { &lessonBack, &lessonNext, &lessonDry })
        addChildComponent (b);
    LnF::makePrimary (lessonNext, true);

    loadGuard = std::make_unique<OwnPluginLogic::LoadGuard> (
        stateDirectory().getChildFile ("loading-marker.json"),
        stateDirectory().getChildFile ("quarantine.json"));

    {
        const auto f = guessLevelFile();
        if (f.existsAsFile())
            guessLevel = juce::jlimit (1, 10, f.loadFileAsString().trim().getIntValue());
    }

    setStrings (text);
}

OwnPluginsPanel::~OwnPluginsPanel()
{
    if (isThreadRunning())
        stopThread (5000);
    releasePlugin();
}

void OwnPluginsPanel::setStrings (Strings s)
{
    text = std::move (s);
    searchBox.setTextToShowWhenEmpty (text.search, AbcTrainTheme::current().textDim);
    sortChoice.setOptions ({ 0, 1, 2 }, { text.sortPurpose, text.sortName, text.sortVendor });
    modeChoice.setOptions ({ lessonStepId, knobsStepId, guessStepId }, { text.lessonsStep, text.learn, text.guess });
    lessonBack.setButtonText (text.lessonBack);
    lessonDry.setButtonText (text.lessonDry);
    scanButton.setButtonText (text.scan);
    listenA.setButtonText (text.yours);
    listenB.setButtonText (text.hidden);
    listenDry.setButtonText (text.dry);
    learnMine.setButtonText (text.mine);
    learnNext.setButtonText (text.nextKnob);
    learnSweep.setButtonText (text.sweep);
    lockCover.message = text.locked;
    applyFilter();
    refreshRoundUi();
    repaint();
}

juce::String OwnPluginsPanel::fill (juce::String t, const juce::String& key, const juce::String& value) const
{
    return t.replace ("{{" + key + "}}", value);
}

//==============================================================================
void OwnPluginsPanel::scanIfNeeded()
{
    if (! startupCrashChecked && loadGuard != nullptr)
    {
        startupCrashChecked = true;
        const auto crashedName = loadGuard->consumeStartupCrash();
        if (crashedName.isNotEmpty())
            quarantineNotice = fill (text.quarantineSkipped, "name", crashedName);
    }

    if (frozen)
        return;

    // Session cache hit: switching back to the tab shows the known list
    // immediately without rescanning or spawning a worker.
    if (! scanned && sessionCacheValid())
    {
        all = sessionCacheList();
        scanned = true;
        status = quarantineNotice.isNotEmpty() ? quarantineNotice
                 : (all.empty() ? text.none : text.found.replace ("{{n}}", juce::String ((int) all.size())));
        applyFilter();
        refreshRoundUi();
        repaint();
        return;
    }

    if (scanned || isThreadRunning())
        return;

    status = quarantineNotice.isNotEmpty() ? quarantineNotice : text.scanning;
    startBackgroundScan();
}

void OwnPluginsPanel::scan()
{
    if (frozen || isThreadRunning())
        return;
    status = text.scanning;
    startBackgroundScan();
}

void OwnPluginsPanel::startBackgroundScan()
{
    if (frozen || isThreadRunning())
        return;
    status = text.scanning;
    applyFilter();
    repaint();
    startThread();
}

void OwnPluginsPanel::finishScanOnMessageThread (const std::vector<Entry>& found)
{
    if (frozen)
        return;

    all = found;
    scanned = true;

    sessionCacheList() = all;
    sessionCacheValid() = true;

    status = quarantineNotice.isNotEmpty() ? quarantineNotice
             : (all.empty() ? text.none : text.found.replace ("{{n}}", juce::String ((int) all.size())));
    applyFilter();
    refreshRoundUi();
    repaint();
}

void OwnPluginsPanel::run()
{
    // Worker thread: local format manager so nothing shared with the GUI
    // thread is touched. Path scan + findAllTypesForFile metadata read
    // (instantiates no audio processors), cancellable per plugin.
    std::vector<Entry> found;

   #if JUCE_PLUGINHOST_VST3 || JUCE_PLUGINHOST_AU
    juce::AudioPluginFormatManager workerFormats;
    juce::addDefaultFormatsToManager (workerFormats);

    std::map<juce::String, Entry> byKey;

    for (auto* format : workerFormats.getFormats())
    {
        if (threadShouldExit())
            return;

        const auto fmt = format->getName() == "AudioUnit" ? juce::String ("AU") : format->getName();
        const auto ids = format->searchPathsForPlugins (format->getDefaultLocationsToSearch(), true, false);

        for (const auto& id : ids)
        {
            if (threadShouldExit())
                return;

            auto bundleName = format->getNameOfPluginFromIdentifier (id);
            if (bundleName.containsChar ('/') || bundleName.containsChar ('\\'))
                bundleName = juce::File (bundleName).getFileNameWithoutExtension();

            if (bundleName.containsIgnoreCase ("Ear Trainer") || bundleName.startsWith ("ABC Learner"))
                continue;

            if (fmt == "AU" && (id.contains ("/aumu") || id.contains ("/augn") || id.contains ("/aumi")
                                || id.contains ("Synths/") || id.contains ("Generators/") || id.contains ("MIDI")))
                continue;

            juce::OwnedArray<juce::PluginDescription> types;
            format->findAllTypesForFile (types, id);

            if (types.isEmpty())
            {
                const auto pure = OwnPluginLogic::categoryFromName (bundleName);
                if (pure == OwnPluginLogic::Category::instrument || pure == OwnPluginLogic::Category::analyzer)
                    continue;

                Variant v;
                v.format = fmt;
                v.id = id;
                v.identity = id;

                auto vendor = OwnPluginLogic::vendorFromName (bundleName);
                auto category = toPanelCategory (pure);
                if (fmt == "VST3")
                    readVst3Info (juce::File (id), vendor, category);

                const auto key = OwnPluginLogic::pluginGroupKey (vendor, bundleName);
                auto& e = byKey[key];
                if (e.name.isEmpty())
                {
                    e.name = bundleName;
                    e.vendor = vendor;
                    e.category = category;
                }
                e.variants.push_back (v);
                continue;
            }

            for (int ti = 0; ti < types.size(); ++ti)
            {
                if (threadShouldExit())
                    return;

                const auto* desc = types[ti];
                if (desc == nullptr || desc->isInstrument)
                    continue;

                const auto name = desc->name.isNotEmpty() ? desc->name : bundleName;
                if (name.containsIgnoreCase ("Ear Trainer") || name.startsWith ("ABC Learner"))
                    continue;

                const auto pure = OwnPluginLogic::categoryFromName (name, desc->category);
                if (pure == OwnPluginLogic::Category::instrument || pure == OwnPluginLogic::Category::analyzer)
                    continue;

                Variant v;
                v.format = fmt;
                v.id = id;
                v.desc = *desc;
                v.hasDesc = true;
                v.identity = desc->fileOrIdentifier.isNotEmpty() ? desc->fileOrIdentifier : desc->createIdentifierString();

                auto vendor = OwnPluginLogic::vendorFromName (name, desc->manufacturerName);
                auto category = toPanelCategory (pure);
                if (fmt == "VST3")
                {
                    auto infoVendor = vendor;
                    auto infoCategory = category;
                    readVst3Info (juce::File (id), infoVendor, infoCategory);
                    vendor = infoVendor;
                    if (category == other)
                        category = infoCategory;
                }

                const auto key = OwnPluginLogic::pluginGroupKey (vendor, name);
                auto& e = byKey[key];
                if (e.name.isEmpty())
                {
                    e.name = name;
                    e.vendor = vendor;
                    e.category = category;
                }

                bool dup = false;
                for (const auto& existing : e.variants)
                    if (existing.format == v.format && existing.identity == v.identity)
                        dup = true;
                if (! dup)
                    e.variants.push_back (v);
            }
        }
    }

    for (auto& [key, e] : byKey)
    {
        std::stable_sort (e.variants.begin(), e.variants.end(), [] (const Variant& a, const Variant& b)
                          { return a.format == "VST3" && b.format != "VST3"; });
        if (e.category != instrument)
            found.push_back (e);
    }
   #endif

    // copyable shared_ptr capture for std::function callback; SafePointer
    // guarantees no use-after-free if the panel closes before delivery.
    auto results = std::make_shared<std::vector<Entry>> (std::move (found));
    juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<OwnPluginsPanel> (this), results]
    {
        if (safe != nullptr)
            safe->finishScanOnMessageThread (*results);
    });
}

std::vector<OwnPluginsPanel::Entry>& OwnPluginsPanel::sessionCacheList()
{
    static std::vector<Entry> cache;
    return cache;
}

bool& OwnPluginsPanel::sessionCacheValid()
{
    static bool valid = false;
    return valid;
}

void OwnPluginsPanel::applyFilter()
{
    const auto q = searchBox.getText().trim();
    std::vector<int> matching;
    for (int i = 0; i < (int) all.size(); ++i)
        if (q.isEmpty() || all[(size_t) i].name.containsIgnoreCase (q) || all[(size_t) i].vendor.containsIgnoreCase (q))
            matching.push_back (i);

    const auto sort = sortChoice.getValue();
    std::sort (matching.begin(), matching.end(), [this, sort] (int a, int b)
    {
        const auto& x = all[(size_t) a];
        const auto& y = all[(size_t) b];
        if (sort == 0 && x.category != y.category) return x.category < y.category;
        if (sort == 2 && x.vendor != y.vendor)     return x.vendor.compareNatural (y.vendor) < 0;
        return x.name.compareNatural (y.name) < 0;
    });

    rows.clear();
    juce::String lastHeader;
    for (auto i : matching)
    {
        const auto& e = all[(size_t) i];
        const auto header = sort == 0 ? text.categories[juce::jlimit (0, text.categories.size() - 1, (int) e.category)]
                          : sort == 2 ? e.vendor : juce::String();
        if (header.isNotEmpty() && header != lastHeader)
        {
            rows.push_back ({ true, header, -1 });
            lastHeader = header;
        }
        rows.push_back ({ false, {}, i });
    }

    list.updateContent();
    list.repaint();
}

int OwnPluginsPanel::getNumRows()
{
    return (int) rows.size();
}

void OwnPluginsPanel::paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected)
{
    if (row < 0 || row >= (int) rows.size())
        return;

    const auto& theme = AbcTrainTheme::current();
    const auto& r0 = rows[(size_t) row];
    auto r = juce::Rectangle<int> (0, 0, width, height);

    if (r0.header)
    {
        // A group's caption: small, spaced, the accent's colour.
        g.setColour (theme.accent);
        g.setFont (LnF::microFont());
        LnF::fitText (g, r0.caption.toUpperCase(), r.reduced (12, 0).withTrimmedTop (height / 3), juce::Justification::centredLeft, true);
        return;
    }

    const auto& e = all[(size_t) r0.entry];

    if (selected)
    {
        g.setColour (theme.accent.withAlpha (0.25f));
        g.fillRect (r);
    }

    g.setColour (theme.divider);
    g.fillRect (r.removeFromBottom (1));

    // The formats it has, small at the right: "VST3 AU".
    if (! shortBandLayout || width >= 200)
    {
        const int badgeW = 78;
        auto badge = r.removeFromRight (badgeW).reduced (6, 12);
        g.setColour (theme.textDim);
        g.setFont (LnF::microFont());
        LnF::fitText (g, e.formatsText(), badge, juce::Justification::centredRight, false);
    }

    // The name, and the vendor under it when sorted by name.
    auto textArea = r.reduced (12, 3);
    g.setColour (selected ? theme.textBright : theme.text);
    g.setFont (LnF::bodyFont());

    if (sortChoice.getValue() == 1)
    {
        LnF::fitText (g, e.name, textArea.removeFromTop (textArea.getHeight() * 3 / 5), juce::Justification::bottomLeft, true);
        g.setColour (theme.textDim);
        g.setFont (LnF::captionFont());
        LnF::fitText (g, e.vendor, textArea, juce::Justification::topLeft, true);
    }
    else
    {
        LnF::fitText (g, e.name, textArea, juce::Justification::centredLeft, true);
    }
}

void OwnPluginsPanel::selectedRowsChanged (int lastRowSelected)
{
    if (frozen || lastRowSelected < 0 || lastRowSelected >= (int) rows.size())
        return;

    const auto& r = rows[(size_t) lastRowSelected];
    if (r.header)
    {
        list.deselectRow (lastRowSelected);
        return;
    }

    load (all[(size_t) r.entry], true);
}

//==============================================================================
juce::AudioBuffer<float> OwnPluginsPanel::practiceLoop (double sampleRate)
{
    // The first built-in groove: a compressor or a reverb is learnt on
    // music, not on one hit (BuiltInSynth). Rendered here, at the device
    // rate, so the player never resamples.
    for (const auto& s : BuiltInSynth::all())
        if (juce::String (s.category) == "Built-in Loops")
        {
            auto mono = s.render (sampleRate);
            juce::AudioBuffer<float> stereo (2, mono.getNumSamples());
            const auto rms = mono.getRMSLevel (0, 0, mono.getNumSamples());
            const auto gain = rms > 1.0e-5f ? juce::Decibels::decibelsToGain (-18.0f) / rms : 1.0f;
            for (int ch = 0; ch < 2; ++ch)
                stereo.copyFromWithRamp (ch, 0, mono.getReadPointer (0), mono.getNumSamples(), gain, gain);
            return stereo;
        }

    return {};
}

std::unique_ptr<OwnPluginPlayer::Rig> OwnPluginsPanel::buildRig (const Variant& v, juce::String& error)
{
    juce::AudioPluginFormat* format = nullptr;
    for (auto* f : formats.getFormats())
        if ((f->getName() == "AudioUnit" ? juce::String ("AU") : f->getName()) == v.format)
            format = f;

    if (format == nullptr)
    {
        error = "no format";
        return {};
    }

    juce::OwnedArray<juce::PluginDescription> types;
    format->findAllTypesForFile (types, v.id);
    if (types.isEmpty())
    {
        error = "not a plugin";
        return {};
    }

    std::vector<juce::PluginDescription> typeList;
    for (auto* t : types)
        if (t != nullptr)
            typeList.push_back (*t);

    const int chosenIdx = OwnPluginLogic::selectPluginTypeIndex (typeList, v.desc, v.hasDesc);
    if (chosenIdx < 0 || chosenIdx >= (int) typeList.size())
    {
        error = "not a plugin";
        return {};
    }
    const auto& chosen = typeList[(size_t) chosenIdx];

    const auto rate = player.getSampleRate();
    const auto block = player.getBlockSize();
    auto rig = std::make_unique<OwnPluginPlayer::Rig>();
    rig->a = formats.createPluginInstance (chosen, rate, block, error);
    if (rig->a == nullptr)
        return {};
    rig->b = formats.createPluginInstance (chosen, rate, block, error);
    if (rig->b == nullptr)
        return {};

    for (auto* inst : { rig->a.get(), rig->b.get() })
    {
        inst->disableNonMainBuses();   // the sidechain stays silent
        inst->setRateAndBufferSizeDetails (rate, block);
        inst->prepareToPlay (rate, block);
    }

    rig->loop = practiceLoop (rate);
    return rig;
}

juce::File OwnPluginsPanel::stateDirectory()
{
   #if JUCE_MAC
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
               .getChildFile ("Application Support/abcTrain/own-plugins");
   #else
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
               .getChildFile ("abcTrain/own-plugins");
   #endif
}

juce::File OwnPluginsPanel::settingFile (const juce::String& name, const juce::String& format)
{
    // Legacy file key (name + format): kept for one-time read migration.
    return stateDirectory().getChildFile (juce::File::createLegalFileName (name + " " + format) + ".state");
}

juce::File OwnPluginsPanel::settingFile (const juce::String& vendor, const juce::String& name,
                                         const juce::String& format, const juce::String& identity)
{
    return stateDirectory().getChildFile (OwnPluginLogic::settingFileNameFor (vendor, name, format, identity));
}

juce::String OwnPluginsPanel::variantKey (const Entry& e, const Variant& v)
{
    return variantKeyText (e.vendor, e.name, v.format);
}

juce::File OwnPluginsPanel::guessLevelFile()
{
    return stateDirectory().getChildFile ("guess-ladder-level.txt");
}

void OwnPluginsPanel::saveGuessLevel() const
{
    guessLevelFile().replaceWithText (juce::String (guessLevel), false, false, "\n");
}

void OwnPluginsPanel::releasePlugin()
{
    endLesson (false);
    restoreDemoKnob (false);
    restoreRoundBase();   // A must be at the player's own value before saving its state

    if (auto* rig = player.getRig(); rig != nullptr && ! frozen && current.name.isNotEmpty())
    {
        juce::MemoryBlock state;
        rig->a->getStateInformation (state);
        const auto file = settingFile (current.vendor, current.name, currentFormat, currentVariantIdentity);
        if (state.getSize() > 0 && state.getSize() < 8 * 1024 * 1024 && file.getParentDirectory().createDirectory())
            file.replaceWithData (state.getData(), state.getSize());
    }

    if (loadGuard != nullptr)
    {
        ++markerGeneration;
        loadGuard->clearMarker();
    }

    lessonsHere.clear();
    knobMap.clear();
    lessonList.updateContent();
    restoreDemoKnob (false);
    motion = {};
    roundOn = answered = false;
    userHidPluginWindow = false;

    if (pluginWindow != nullptr)
    {
        pluginWindow->clearContentComponent();
        pluginWindow.reset();
    }

    if (pluginEditor != nullptr)
    {
        if (auto* p = pluginEditor->getAudioProcessor())
            p->editorBeingDeleted (pluginEditor.get());
        pluginEditor.reset();
    }

    player.setRig (nullptr);
    silentKnobs.clear();
    checking = false;
    stopTimer();
    knobs.clear();
    knobToggles.clear();
    knobToggleStates.clear();
    learnKnobs.clear();
    knobList.updateContent();
    learnPlaying = -1.0f;
    current = {};
    currentFormat = {};
    currentVariantIdentity = {};
    currentVariantKey = {};
    refreshRoundUi();
}

void OwnPluginsPanel::load (const Entry& e, bool manual)
{
    if (loadGuard != nullptr && manual)
        for (const auto& v : e.variants)
            loadGuard->allowManually (variantKey (e, v));

    if (e.name == current.name && e.vendor == current.vendor && player.getRig() != nullptr)
        return;

    releasePlugin();
    status = fill (text.loading, "name", e.name);
    repaint();

    // VST3 first (an AU of bx_glue crashed as two instances on the
    // author's Mac), then whatever else the plugin comes as. Quarantined
    // variants never auto-load; a manual click has cleared quarantine above.
    juce::String error;
    std::unique_ptr<OwnPluginPlayer::Rig> rig;
    Variant usedVariant;
    bool skippedQuarantined = false;

    for (const auto& v : e.variants)
    {
        const auto vKey = variantKey (e, v);
        if (loadGuard != nullptr)
        {
            if (! manual && loadGuard->isQuarantined (vKey))
            {
                skippedQuarantined = true;
                continue;
            }
            ++markerGeneration;
            loadGuard->writeMarker (vKey, e.name);
        }

        rig = buildRig (v, error);
        if (rig != nullptr)
        {
            currentFormat = v.format;
            usedVariant = v;
            currentVariantIdentity = v.identity;
            currentVariantKey = vKey;
            break;
        }
        // Clean failure (no crash): this variant's marker is not evidence
        // of a process crash. Clear it before trying the next format.
        if (loadGuard != nullptr)
            loadGuard->clearMarker();
    }

    if (rig == nullptr)
    {
        ++markerGeneration;
        if (loadGuard != nullptr)
            loadGuard->clearMarker();

        if (skippedQuarantined)
            status = fill (text.quarantineSkipped, "name", e.name);
        else
            status = fill (fill (text.failed, "name", e.name), "why", error);
        repaint();
        return;
    }

    current = e;

    // The setting he left it with last time: unique vendor/identity file
    // first, legacy name-only file as read fallback (migrates on save).
    {
        juce::MemoryBlock saved;
        const auto newFile = settingFile (e.vendor, e.name, currentFormat, currentVariantIdentity);
        if (! (newFile.loadFileAsData (saved) && saved.getSize() > 0))
            settingFile (e.name, currentFormat).loadFileAsData (saved);
        if (saved.getSize() > 0)
            for (auto* inst : { rig->a.get(), rig->b.get() })
                inst->setStateInformation (saved.getData(), (int) saved.getSize());
    }

    // The knobs, as the host reads them, with parameter-group path.
    knobs.clear();
    const auto& params = rig->a->getParameters();
    const auto& rootGroup = rig->a->getParameterTree();
    for (int i = 0; i < params.size(); ++i)
    {
        auto* p = params[i];
        OwnPluginRound::Knob k;
        k.index = i;
        k.name = p->getName (64);
        k.label = p->getLabel();
        k.steps = p->getNumSteps();
        k.discrete = p->isDiscrete();
        k.boolean = p->isBoolean();
        k.meta = p->isMetaParameter();
        k.automatable = p->isAutomatable();
        k.changesLatency = OwnPluginRound::changesLatencyName (k.name);

        juce::String gp;
        for (auto* g : rootGroup.getGroupsForParameter (p))
            if (g != nullptr && g->getParent() != nullptr && g->getName().isNotEmpty())
                gp = gp.isEmpty() ? g->getName() : gp + "/" + g->getName();
        k.groupPath = gp;
        knobs.push_back (k);
    }

    if (rig->a->hasEditor())
        pluginEditor.reset (rig->a->createEditorAndMakeActive());

    player.setListen (OwnPluginPlayer::Listen::a);
    player.setRig (std::move (rig));
    userHidPluginWindow = false;
    quarantineNotice = {};
    status = text.pick;

    rebuildLearnKnobs();
    rebuildLessons();
    modeChoice.setValue (lessonsHere.empty() ? knobsStepId : lessonStepId, juce::dontSendNotification);
    rebuildKnobToggles();
    selectLearnKnob (0);
    resized();
    placeEditor();
    refreshRoundUi();
    repaint();

    // Clear the crash marker only after 5 s of stable running. If loading,
    // editor creation or early playback crashed the process, the marker
    // stays on disk and quarantines this plugin on the next start.
    const int gen = ++markerGeneration;
    juce::Timer::callAfterDelay (5000, [safe = juce::Component::SafePointer<OwnPluginsPanel> (this), gen]
    {
        if (safe != nullptr && safe->markerGeneration == gen && safe->loadGuard != nullptr)
            safe->loadGuard->clearMarker();
    });
}

void OwnPluginsPanel::placeEditor()
{
    if (pluginEditor == nullptr)
        return;

    const auto fits = pluginEditor->getWidth() <= editorFrame.getWidth()
                   && pluginEditor->getHeight() <= editorFrame.getHeight();

    if (fits)
    {
        if (pluginWindow != nullptr)
        {
            pluginWindow->clearContentComponent();
            pluginWindow.reset();
        }
        addAndMakeVisible (*pluginEditor);
        pluginEditor->setTopLeftPosition (editorFrame.getCentreX() - pluginEditor->getWidth() / 2, editorFrame.getY());
        return;
    }

    if (pluginWindow == nullptr)
    {
        struct PluginWindow : public juce::DocumentWindow
        {
            PluginWindow (const juce::String& name, OwnPluginsPanel& o)
                : juce::DocumentWindow (name, AbcTrainTheme::current().windowBackground, juce::DocumentWindow::closeButton), owner (o) {}
            void closeButtonPressed() override
            {
                setVisible (false);
                owner.noteUserClosedPluginWindow();
            }
            OwnPluginsPanel& owner;
        };

        removeChildComponent (pluginEditor.get());
        pluginWindow = std::make_unique<PluginWindow> (current.name, *this);
        pluginWindow->setUsingNativeTitleBar (true);
        pluginWindow->setContentNonOwned (pluginEditor.get(), true);

        if (auto* top = getTopLevelComponent())
        {
            auto at = top->getScreenBounds();
            int x = at.getRight() + 8;
            int y = at.getY();
            if (const auto* d = juce::Desktop::getInstance().getDisplays().getDisplayForRect (at))
            {
                if (x + pluginWindow->getWidth() > d->userBounds.getRight())
                    x = juce::jmax (d->userBounds.getX(), d->userBounds.getRight() - pluginWindow->getWidth());
                if (y + pluginWindow->getHeight() > d->userBounds.getBottom())
                    y = juce::jmax (d->userBounds.getY(), d->userBounds.getBottom() - pluginWindow->getHeight());
            }
            pluginWindow->setTopLeftPosition (x, y);
        }
    }

    pluginWindow->setVisible (! userHidPluginWindow);
    if (! userHidPluginWindow)
        pluginWindow->toFront (false);
}

void OwnPluginsPanel::showPluginWindow (bool shouldShow)
{
    if (pluginWindow != nullptr)
        pluginWindow->setVisible (shouldShow);
    else if (pluginEditor != nullptr)
        pluginEditor->setVisible (shouldShow);
}

//==============================================================================
// Getting to know the knobs

void OwnPluginsPanel::rebuildLearnKnobs()
{
    learnKnobs.clear();
    std::vector<LearnKnob> unknown;

    std::vector<int> copies;
    const auto distinct = distinctKnobs (&copies);

    std::vector<std::pair<juce::String, juce::String>> namesAndGroups;
    for (const auto& k : knobs)
        namesAndGroups.emplace_back (k.name, k.groupPath);

    for (size_t i = 0; i < distinct.size(); ++i)
    {
        const auto& k = distinct[i];
        const auto label = OwnPluginLogic::knobDisplayLabel (k.name, k.groupPath, namesAndGroups);
        LearnKnob lk { k.index, label, KnobGlossary::keyFor (k.name), false, copies[i] };
        (lk.key.isNotEmpty() ? learnKnobs : unknown).push_back (lk);
    }

    std::stable_sort (learnKnobs.begin(), learnKnobs.end(), [] (const LearnKnob& a, const LearnKnob& b)
                      { return KnobGlossary::orderOf (a.key) < KnobGlossary::orderOf (b.key); });
    learnKnobs.insert (learnKnobs.end(), unknown.begin(), unknown.end());
    learnSelected = 0;
    knobList.updateContent();
}

int OwnPluginsPanel::knownCount() const
{
    int n = 0;
    for (const auto& k : learnKnobs)
        n += k.key.isNotEmpty() ? 1 : 0;
    return n;
}

std::vector<OwnPluginRound::Knob> OwnPluginsPanel::distinctKnobs (std::vector<int>* copiesOut) const
{
    // "Band 7 Frequency" and "Band 12 Frequency" are one kind of knob: the
    // digits make the difference. One of each kind, preferably from a band
    // the player's setting uses ("Band 3 Used" on), so the knob moves
    // something that is actually sounding.
    const auto bandOf = [] (const juce::String& name)
    {
        const auto at = name.indexOfAnyOf ("0123456789");
        return at < 0 ? -1 : name.substring (at).getIntValue();
    };

    std::map<int, bool> bandInUse;
    if (auto* rig = player.getRig())
        for (const auto& k : knobs)
        {
            const auto lower = k.name.toLowerCase();
            const auto band = bandOf (k.name);
            if (band >= 0 && (lower.contains ("used") || lower.contains ("enabled") || lower.contains ("active")
                              || lower.endsWith (" on")))
                if (auto* p = rig->a->getParameters()[k.index])
                    bandInUse[band] = bandInUse[band] || p->getValue() >= 0.5f;
        }

    std::vector<juce::String> order;
    std::map<juce::String, std::vector<OwnPluginRound::Knob>> groups;
    for (const auto& k : knobs)
    {
        if (! OwnPluginRound::isTrainable (k))
            continue;
        const auto key = OwnPluginRound::dedupGroupKey (k);
        if (groups.find (key) == groups.end())
            order.push_back (key);
        groups[key].push_back (k);
    }

    std::vector<OwnPluginRound::Knob> out;
    for (const auto& key : order)
    {
        const auto& members = groups[key];
        auto chosen = members.front();
        if (members.size() > 1 && ! bandInUse.empty())
            for (const auto& m : members)
            {
                const auto it = bandInUse.find (bandOf (m.name));
                if (it != bandInUse.end() && it->second)
                {
                    chosen = m;
                    break;
                }
            }
        out.push_back (chosen);
        if (copiesOut != nullptr)
            copiesOut->push_back ((int) members.size());
    }
    return out;
}

void OwnPluginsPanel::moveKnob (int index, float target, double lengthMs)
{
    auto* rig = player.getRig();
    if (rig == nullptr)
        return;
    auto* p = rig->a->getParameters()[index];
    if (p == nullptr)
        return;
    motion = { index, p->getValue(), target, juce::Time::getMillisecondCounterHiRes(), lengthMs, false };
    startTimerHz (60);
}

void OwnPluginsPanel::stepMotion()
{
    auto* rig = player.getRig();
    if (rig == nullptr || motion.index < 0)
    {
        motion = {};
        return;
    }

    const auto t = juce::jlimit (0.0, 1.0, (juce::Time::getMillisecondCounterHiRes() - motion.startMs) / juce::jmax (1.0, motion.lengthMs));
    float v;
    if (motion.sweep)
    {
        // Up over the first 70 %, back down to the player's value after.
        v = t < 0.7 ? (float) (t / 0.7) : juce::jmap ((float) ((t - 0.7) / 0.3), 1.0f, demoSaved);
    }
    else
    {
        const auto eased = (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::pi * t));
        v = motion.from + (motion.to - motion.from) * eased;
    }

    if (auto* p = rig->a->getParameters()[motion.index])
        p->setValueNotifyingHost (v);

    if (t >= 1.0)
    {
        if (motion.sweep)
        {
            learnPlaying = -1.0f;
            refreshRoundUi();
        }
        motion = {};
        if (! checking)
            stopTimer();
    }
}

void OwnPluginsPanel::restoreDemoKnob (bool animated)
{
    if (demoIndex < 0)
        return;

    if (animated)
        moveKnob (demoIndex, demoSaved, 400.0);
    else if (auto* rig = player.getRig())
        if (auto* p = rig->a->getParameters()[demoIndex])
        {
            motion = {};
            p->setValueNotifyingHost (demoSaved);
        }

    if (! animated)
        demoIndex = -1;
    else
        juce::Timer::callAfterDelay (450, [safe = juce::Component::SafePointer<OwnPluginsPanel> (this)]
        {
            if (safe != nullptr && safe->motion.index < 0)
                safe->demoIndex = -1;
        });
}

void OwnPluginsPanel::selectLearnKnob (int i)
{
    restoreDemoKnob (false);
    learnSelected = juce::jlimit (0, juce::jmax (0, (int) learnKnobs.size() - 1), i);
    learnPlaying = -1.0f;
    setListen (OwnPluginPlayer::Listen::a);
    knobList.selectRow (learnSelected, false, true);
    knobList.scrollToEnsureRowIsOnscreen (learnSelected);
    refreshRoundUi();
    repaint();
}

juce::String OwnPluginsPanel::learnValueText (float normalised) const
{
    auto* rig = player.getRig();
    if (rig == nullptr || learnKnobs.empty())
        return juce::String (juce::roundToInt (normalised * 100.0f)) + "%";

    const auto index = learnKnobs[(size_t) learnSelected].index;
    if (auto* p = rig->a->getParameters()[index])
    {
        auto t = p->getText (normalised, 24).trim();
        const auto unit = p->getLabel().trim();
        if (unit.isNotEmpty() && ! t.endsWithIgnoreCase (unit))
            t << " " << unit;
        return t;
    }
    return {};
}

void OwnPluginsPanel::playLearnValue (float normalised)
{
    auto* rig = player.getRig();
    if (rig == nullptr || learnKnobs.empty())
        return;

    auto& lk = learnKnobs[(size_t) learnSelected];

    // The knob turns in the plugin's own window (A), as a lesson turns a
    // Learner's: the player sees which knob it is and hears it move. A's
    // own value is kept and goes back with "Your setting" or the next card.
    if (demoIndex != lk.index)
    {
        restoreDemoKnob (false);
        demoIndex = lk.index;
        if (auto* p = rig->a->getParameters()[lk.index])
            demoSaved = p->getValue();
    }

    moveKnob (lk.index, normalised, 450.0);
    lk.heard = true;
    learnPlaying = normalised;
    setListen (OwnPluginPlayer::Listen::a);
    knobList.repaint();
    refreshRoundUi();
    repaint();
}

int OwnPluginsPanel::KnobListModel::getNumRows()
{
    return (int) owner.learnKnobs.size();
}

void OwnPluginsPanel::KnobListModel::paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected)
{
    if (row < 0 || row >= (int) owner.learnKnobs.size())
        return;

    const auto& theme = AbcTrainTheme::current();
    const auto& k = owner.learnKnobs[(size_t) row];
    auto r = juce::Rectangle<int> (0, 0, width, height);

    // The line between the described knobs and the rest.
    if (k.key.isEmpty() && (row == 0 || owner.learnKnobs[(size_t) row - 1].key.isNotEmpty()))
    {
        g.setColour (theme.divider);
        g.fillRect (r.getX(), 0, width, 1);
    }

    if (selected)
    {
        g.setColour (theme.accent.withAlpha (0.22f));
        g.fillRect (r);
    }

    // A tick once heard.
    auto mark = r.removeFromLeft (24);
    if (k.heard)
    {
        g.setColour (theme.positive);
        g.setFont (LnF::bodyFont());
        LnF::fitText (g, juce::String::fromUTF8 ("\xe2\x9c\x93"), mark, juce::Justification::centred, false);
    }

    g.setColour (k.key.isEmpty() ? theme.textDim : selected ? theme.textBright : theme.text);
    g.setFont (LnF::bodyFont());
    LnF::fitText (g, k.name, r.reduced (4, 0), juce::Justification::centredLeft, true);
}

void OwnPluginsPanel::KnobListModel::selectedRowsChanged (int row)
{
    if (row >= 0 && row != owner.learnSelected)
        owner.selectLearnKnob (row);
}

//==============================================================================
// Guessing

void OwnPluginsPanel::rebuildKnobToggles()
{
    // Read current button states back into the per-index map before any rebuild.
    for (auto* t : knobToggles)
        knobToggleStates[t->getComponentID().getIntValue()] = t->getToggleState();

    std::vector<int> heard, known;
    for (const auto& lk : learnKnobs)
    {
        if (lk.key.isNotEmpty())
            known.push_back (lk.index);
        if (lk.heard)
            heard.push_back (lk.index);
    }

    std::vector<int> defaultTicked;
    if (! heard.empty())
        defaultTicked = heard;
    else
        for (size_t i = 0; i < known.size() && i < 4; ++i)
            defaultTicked.push_back (known[i]);

    // All trainable knobs in display order: the learning order first,
    // then any other trainable knobs not listed there. Every knob is
    // available to tick (not only learnKnobs, as an old comment promised).
    std::vector<int> orderedIndices;
    auto addIndex = [&orderedIndices] (int idx)
    {
        if (std::find (orderedIndices.begin(), orderedIndices.end(), idx) == orderedIndices.end())
            orderedIndices.push_back (idx);
    };
    for (const auto& lk : learnKnobs)
        for (const auto& k : knobs)
            if (k.index == lk.index && OwnPluginRound::isTrainable (k))
                addIndex (k.index);
    for (const auto& k : knobs)
        if (OwnPluginRound::isTrainable (k))
            addIndex (k.index);

    const auto ticked = OwnPluginLogic::toggleStatesInDisplayOrder (orderedIndices, knobToggleStates, defaultTicked);

    std::vector<std::pair<juce::String, juce::String>> namesAndGroups;
    for (const auto& k : knobs)
        namesAndGroups.emplace_back (k.name, k.groupPath);

    knobToggles.clear();
    for (size_t i = 0; i < orderedIndices.size(); ++i)
    {
        const int idx = orderedIndices[i];
        knobToggleStates[idx] = ticked[i];

        juce::String label;
        for (const auto& k : knobs)
            if (k.index == idx)
            {
                label = OwnPluginLogic::knobDisplayLabel (k.name, k.groupPath, namesAndGroups);
                break;
            }

        auto* t = knobToggles.add (new juce::ToggleButton (label));
        t->setComponentID (juce::String (idx));
        t->setToggleState (ticked[i], juce::dontSendNotification);
        t->onClick = [this, t]
        {
            knobToggleStates[t->getComponentID().getIntValue()] = t->getToggleState();
            updateKnobsStatus();
            repaint();
        };
        knobHolder.addAndMakeVisible (t);
    }

    updateKnobsStatus();
}

void OwnPluginsPanel::updateKnobsStatus()
{
    if (frozen || player.getRig() == nullptr)
        return;
    int ticked = 0;
    for (const auto& [idx, on] : knobToggleStates)
        if (on)
            ++ticked;

    status = text.knobsCount.replace ("{{visible}}", juce::String ((int) knobToggleStates.size()))
                          .replace ("{{total}}", juce::String ((int) knobs.size()))
                          .replace ("{{ticked}}", juce::String (ticked));
}

void OwnPluginsPanel::restoreRoundBase()
{
    if (! roundBaseActive)
        return;

    if (auto* rig = player.getRig())
        if (juce::isPositiveAndBelow (roundBaseIndex, rig->a->getParameters().size()))
            if (auto* p = rig->a->getParameters()[roundBaseIndex])
                p->setValueNotifyingHost (roundBaseSaved);

    roundBaseActive = false;
    roundBaseIndex = -1;
}

void OwnPluginsPanel::startRound()
{
    auto* rig = player.getRig();
    if (rig == nullptr)
        return;

    restoreRoundBase();     // A back to the player's setting before reading/copying it
    restoreDemoKnob (false);

    // B starts from A's state, then only the round's knob moves. Done before
    // A is parked at `base` so B carries the player's own setting, not base.
    juce::MemoryBlock state;
    rig->a->getStateInformation (state);
    rig->b->setStateInformation (state.getData(), (int) state.getSize());

    std::vector<OwnPluginRound::Knob> ticked;
    for (auto* t : knobToggles)
        if (t->getToggleState())
            for (const auto& k : knobs)
                if (k.index == t->getComponentID().getIntValue())
                    ticked.push_back (k);

    std::vector<float> values;
    for (auto* p : rig->a->getParameters())
        values.push_back (p->getValue());

    const auto& params = rig->a->getParameters();
    int maxIdx = 0;
    for (const auto& k : knobs)
        maxIdx = juce::jmax (maxIdx, k.index);
    std::vector<double> knobWeights ((size_t) (maxIdx + 1), 1.0);
    for (const auto& [idx, tries] : knobTries)
        if (tries > 0 && idx >= 0 && idx < maxIdx + 1)
        {
            const double missRate = (double) knobMisses[idx] / (double) tries;
            // 1.0 for never-missed knob, smoothly up to ~3.0 for a knob missed every time.
            knobWeights[(size_t) idx] = 1.0 + 2.0 * missRate;
        }

    round = OwnPluginRound::make (ticked, values, optionCount.getValue(), random,
                                  [&params] (int knob, float v) { return params[knob]->getText (v, 32).trim(); },
                                  silentKnobs, guessLevel, knobWeights);

    if (round.knob < 0)
    {
        status = text.noKnobs;
        roundOn = false;
        refreshRoundUi();
        repaint();
        return;
    }

    if (auto* pb = rig->b->getParameters()[round.knob])
        pb->setValueNotifyingHost (round.options[(size_t) round.correct]);

    // Park A at the neutral base position: its window stays open (Bogdan's
    // rule) but shows a value matching no option button, so nothing on the
    // buttons can be ruled out by looking at A's window. `original` returns
    // in answer() or on cancel/unload.
    if (auto* pa = rig->a->getParameters()[round.knob])
    {
        roundBaseActive = true;
        roundBaseIndex = round.knob;
        roundBaseSaved = round.original;
        pa->setValueNotifyingHost (round.base);
    }

    settleUntilMs = juce::Time::getMillisecondCounterHiRes() + 400.0;
    checkUntilMs = settleUntilMs + 600.0;
    settled = false;
    checking = true;
    startTimer (50);

    for (const auto& k : knobs)
        if (k.index == round.knob)
            player.setLoudnessMatch (! OwnPluginRound::isLevelKnob (k));

    roundOn = true;
    answered = false;
    answeredIndex = -1;
    verdict = {};
    status = {};
    setListen (OwnPluginPlayer::Listen::b);
    refreshRoundUi();
    resized();
    repaint();
}

void OwnPluginsPanel::timerCallback()
{
    if (! lessonGlides.empty())
    {
        stepLessonGlides();
        return;
    }

    if (motion.index >= 0)
    {
        stepMotion();
        if (! checking)
            return;
    }

    const auto now = juce::Time::getMillisecondCounterHiRes();

    if (checking && ! settled && now >= settleUntilMs)
    {
        player.resetDifference();
        settled = true;
    }

    if (! checking || now < checkUntilMs)
        return;

    checking = false;
    if (motion.index < 0)
        stopTimer();

    auto levelKnob = false;
    for (const auto& k : knobs)
        if (k.index == round.knob)
            levelKnob = OwnPluginRound::isLevelKnob (k);

    const auto silent = player.getDifferenceDb() < OwnPluginRound::inaudibleBelowDb;
    const auto tell = ! levelKnob && std::abs (player.getLevelGapDb()) > OwnPluginRound::unmatchableAboveDb;

    if (roundOn && ! answered && (silent || tell))
    {
        silentKnobs.push_back (round.knob);
        const auto skipped = round.knobName;
        startRound();
        if (round.knob >= 0)
            status = fill (text.silent, "knob", skipped);
        repaint();
    }
}

void OwnPluginsPanel::answer (int option)
{
    if (! roundOn || answered || checking || option < 0 || option >= (int) round.options.size())
        return;

    answered = true;
    answeredIndex = option;
    ++roundCount;
    restoreRoundBase();   // A's window shows the player's own setting on the verdict

    const auto ok = option == round.correct;
    if (ok)
        ++rightCount;
    if (round.knob >= 0)
    {
        knobTries[round.knob] = knobTries[round.knob] + 1;
        if (! ok)
            knobMisses[round.knob] = knobMisses[round.knob] + 1;
    }

    // Guess ladder (persisted separately from the session tally):
    // 3 in a row moves a level up, a miss moves one level down.
    if (ok)
    {
        if (++guessStepRun >= 3)
        {
            guessLevel = juce::jmin (10, guessLevel + 1);
            guessStepRun = 0;
        }
    }
    else
    {
        guessLevel = juce::jmax (1, guessLevel - 1);
        guessStepRun = 0;
    }
    saveGuessLevel();

    const auto truth = round.optionTexts[round.correct];
    verdict = ok ? fill (text.right, "value", truth)
                 : fill (fill (text.wrong, "value", truth), "answer", round.optionTexts[option]);

    // Miss magnitude in the plugin's own units on a wrong answer, using
    // RangedAudioParameter's real range conversion and the plugin's decimal
    // precision (no pseudo-precise float strings). Existing text line only.
    if (! ok)
    {
        juce::String missPart;
        if (auto* rig = player.getRig(); rig != nullptr)
            if (juce::isPositiveAndBelow (round.knob, rig->a->getParameters().size()))
                if (auto* p = rig->a->getParameters()[round.knob])
                    if (const auto* ranged = dynamic_cast<const juce::RangedAudioParameter*> (p))
                    {
                        const double chosenReal = (double) ranged->convertFrom0to1 (round.options[(size_t) option]);
                        const double truthReal = (double) ranged->convertFrom0to1 (round.options[(size_t) round.correct]);
                        const int decimals = OwnPluginRound::decimalsInText (truth);
                        missPart = OwnPluginRound::formatMissDelta (chosenReal - truthReal, decimals, p->getLabel());
                    }

        if (missPart.isEmpty())
        {
            const double deltaPct = ((double) round.options[(size_t) option] - (double) round.options[(size_t) round.correct]) * 100.0;
            missPart = OwnPluginRound::formatMissDelta (deltaPct, 1, "%");
        }
        verdict << " (" << missPart << ")";
    }

    refreshRoundUi();
    repaint();
}

void OwnPluginsPanel::setListen (OwnPluginPlayer::Listen l)
{
    player.setListen (l);
    listenA.setToggleState (l == OwnPluginPlayer::Listen::a, juce::dontSendNotification);
    listenB.setToggleState (l == OwnPluginPlayer::Listen::b, juce::dontSendNotification);
    listenDry.setToggleState (l == OwnPluginPlayer::Listen::dry, juce::dontSendNotification);
}

void OwnPluginsPanel::refreshRoundUi()
{
    const auto loaded = player.getRig() != nullptr || ! knobs.empty();
    const auto learn = loaded && learning();
    const auto guessing = loaded && modeChoice.getValue() == guessStepId;

    modeChoice.setVisible (loaded);

    // Step 0: a lesson.
    const auto lessonOn = loaded && lessonMode();
    const auto* chosen = chosenLesson();
    const auto started = lessonOn && chosen != nullptr && lessonStep >= 0;
    lessonList.setVisible (lessonOn && ! lessonsHere.empty());
    lessonNext.setVisible (lessonOn && chosen != nullptr);
    lessonBack.setVisible (started);
    lessonDry.setVisible (started);
    if (chosen != nullptr)
    {
        lessonNext.setButtonText (lessonStep < 0 ? text.lessonStart
                                  : lessonStep + 1 >= (int) chosen->steps.size() ? text.lessonDone : text.lessonNext);
        lessonBack.setEnabled (lessonStep > 0);
        LnF::makePrimary (lessonDry, player.getListen() == OwnPluginPlayer::Listen::dry);
    }

    // Step 1.
    knobList.setVisible (learn);
    const auto any = learn && ! learnKnobs.empty();
    learnLow.setVisible (any);
    learnHigh.setVisible (any);
    learnMine.setVisible (any);
    learnNext.setVisible (any);
    learnSweep.setVisible (any);
    if (any)
    {
        learnLow.setButtonText (fill (text.low, "v", learnValueText (learnLowValue)));
        learnHigh.setButtonText (fill (text.high, "v", learnValueText (learnHighValue)));
        LnF::makePrimary (learnLow, learnPlaying >= 0.0f && learnPlaying < 0.5f);
        LnF::makePrimary (learnHigh, learnPlaying >= 0.5f && learnPlaying <= 1.0f);
        LnF::makePrimary (learnSweep, learnPlaying > 1.0f);
        LnF::makePrimary (learnMine, learnPlaying < 0.0f);
    }

    // Step 2.
    for (auto* b : { &listenA, &listenB, &listenDry, &startButton })
        b->setVisible (guessing);
    optionCount.setVisible (guessing && ! roundOn);
    knobViewport.setVisible (guessing && ! roundOn);

    startButton.setButtonText (roundOn ? text.next : text.start);
    startButton.setEnabled (! roundOn || answered);

    // The plugin's window stays open during a round (Bogdan: "после начала
    // раунда он пропадает" must not happen). While roundOn && ! answered it
    // shows A parked at `base` (matching no button); after answer it shows
    // A's own value again. Respect an explicit close until the next load.
    showPluginWindow (! userHidPluginWindow);
    // Over the frame: "locked" during a round, or, when the plugin lives in
    // its own window beside the app, where it went.
    lockCover.setVisible (pluginWindow != nullptr);
    lockCover.message = text.ownWindow;
    if (lockCover.isVisible())
        lockCover.toFront (false);

    const auto& theme = AbcTrainTheme::current();
    for (int i = 0; i < optionButtons.size(); ++i)
    {
        auto* b = optionButtons[i];
        const auto exists = guessing && roundOn && i < (int) round.options.size();
        b->setVisible (exists);
        if (! exists)
            continue;

        b->setButtonText (round.optionTexts[i]);
        auto colour = theme.widgetBackground;
        if (answered && i == round.correct)
            colour = theme.positive.withAlpha (0.55f);
        else if (answered && i == answeredIndex)
            colour = theme.negative.withAlpha (0.55f);
        b->setColour (juce::TextButton::buttonColourId, colour);
        b->setEnabled (true);   // answer() ignores a second press; disabled text was unreadable on the verdict colours
    }
}

//==============================================================================
void OwnPluginsPanel::paint (juce::Graphics& g)
{
    const auto& theme = AbcTrainTheme::current();
    LnF::paintPanelBackground (g, getLocalBounds().toFloat());

    // The list's rail.
    auto rail = getLocalBounds().removeFromLeft (railPaintWidth);
    g.setColour (theme.panelBackground.withAlpha (0.6f));
    g.fillRect (rail);
    g.setColour (theme.divider);
    g.fillRect (rail.removeFromRight (1));

    g.setColour (theme.textDim);
    g.setFont (LnF::microFont());
    if (! shortBandLayout)
        LnF::fitText (g, all.empty() && ! scanned ? text.scanning : status.isNotEmpty() && current.name.isEmpty() ? status : juce::String(),
                      juce::Rectangle<int> (12, getHeight() - 30, listWidth - 24, 24), juce::Justification::centredLeft, true);

    // Header: the plugin's name, its vendor and format, and the page's state.
    if (! headerArea.isEmpty())
    {
        auto h = headerArea;
        if (modeChoice.isVisible() && modeChoiceInHeader)
            h.removeFromRight (modeChoice.getWidth() + 16);
        auto top = h.removeFromTop (30);
        g.setColour (theme.textBright);
        g.setFont (LnF::headingFont());
        const auto title = current.name.isNotEmpty() ? current.name : text.title;
        const auto tw = shortBandLayout ? juce::jmin (top.getWidth() / 2, juce::roundToInt (juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), title)) + 8)
                                        : juce::jmin (top.getWidth(), juce::roundToInt (juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), title)) + 8);
        LnF::fitText (g, title, top.removeFromLeft (tw), juce::Justification::centredLeft, true);
        if (current.name.isNotEmpty())
        {
            g.setColour (theme.textDim);
            g.setFont (LnF::labelFont());
            LnF::fitText (g, current.vendor + juce::String::fromUTF8 ("  \xc2\xb7  ") + currentFormat, top.withTrimmedLeft (12),
                          juce::Justification::centredLeft, true);
        }

        g.setColour (theme.textDim);
        g.setFont (LnF::bodyFont());
        const auto line = current.name.isEmpty() ? text.pick
                        : status.isNotEmpty() && status != text.pick ? status
                        : lessonMode() ? text.lessonIntro
                        : learning() ? text.learnIntro : text.guessIntro;
        if (! h.isEmpty())
        {
            if (shortBandLayout)
                LnF::fitLines (g, line, h, juce::Justification::centredLeft, 2, 0.85f);
            else
                LnF::fitText (g, line, h, juce::Justification::centredLeft, true);
        }
    }

    // The editor's frame where the plugin draws nothing yet.
    if (! editorFrame.isEmpty() && pluginEditor == nullptr)
    {
        g.setColour (theme.outline);
        g.drawRect (editorFrame);
        g.setColour (theme.textDim);
        g.setFont (LnF::bodyFont());
        if (shortBandLayout)
            LnF::fitLines (g, current.name.isNotEmpty() ? current.name : text.pick, editorFrame.reduced (12), juce::Justification::centred, 3, 0.85f);
        else
            LnF::fitText (g, current.name.isNotEmpty() ? current.name : text.pick, editorFrame.reduced (20), juce::Justification::centred, true);
    }

    if (roundArea.isEmpty() || (player.getRig() == nullptr && knobs.empty()))
        return;

    // ---- step 0: a lesson ----
    if (lessonMode())
    {
        g.setColour (theme.divider);
        g.fillRect (roundArea.getX(), roundArea.getY(), roundArea.getWidth(), 1);

        const auto* l = chosenLesson();
        if (l == nullptr)
        {
            g.setColour (theme.textDim);
            g.setFont (LnF::bodyFont());
            LnF::fitLines (g, text.noLessons, roundArea.withTrimmedTop (30).withHeight (90), juce::Justification::topLeft, 3, 0.9f);
            return;
        }

        auto progress = roundArea.withHeight (26).withTrimmedTop (4);
        if (lessonStep >= 0)
        {
            g.setColour (theme.textDim);
            g.setFont (LnF::labelFont());
            LnF::fitText (g, text.lessonStepOf.replace ("{{n}}", juce::String (lessonStep + 1))
                                              .replace ("{{m}}", juce::String ((int) l->steps.size())),
                          progress, juce::Justification::centredRight, true);
        }

        auto c = cardArea;
        g.setColour (theme.textBright);
        g.setFont (LnF::headingFont().withHeight (24.0f));
        LnF::fitText (g, l->title (text.language), c.removeFromTop (34), juce::Justification::centredLeft, true);

        if (lessonStep < 0)
        {
            g.setColour (lessonJustFinished ? theme.positive : theme.textDim);
            g.setFont (LnF::labelFont());
            const auto meta = lessonJustFinished ? text.lessonFinished
                            : text.lessonMeta.replace ("{{n}}", juce::String ((int) l->steps.size()))
                                             .replace ("{{m}}", juce::String (l->minutes));
            LnF::fitText (g, meta, c.removeFromTop (22), juce::Justification::centredLeft, true);
            c.removeFromTop (6);
            g.setColour (theme.textDim);
            g.setFont (LnF::captionFont());
            // A guest author is named on the lesson (lessons/CONTRIBUTING.md).
            const auto credit = l->author.isNotEmpty() && l->author != "abcTrain" ? l->author + ". " : juce::String();
            LnF::fitLines (g, credit + fill (text.lessonSources, "s", l->sources), c, juce::Justification::topLeft, 4, 0.9f);
            return;
        }

        const auto& step = l->steps[(size_t) lessonStep];
        auto body = c;
        juce::Rectangle<int> note;
        if (lessonReachProblem)
            note = body.removeFromBottom (20);

        g.setColour (theme.text);
        g.setFont (LnF::bodyFont());
        LnF::fitLines (g, l->text (step, text.language), body, juce::Justification::topLeft, 7, 0.85f);

        if (! note.isEmpty())
        {
            g.setColour (theme.accentWarm);
            g.setFont (LnF::captionFont());
            LnF::fitText (g, text.lessonReach, note, juce::Justification::centredLeft, true);
        }
        return;
    }

    // ---- step 1: the card of the chosen knob ----
    if (learning())
    {
        g.setColour (theme.divider);
        g.fillRect (roundArea.getX(), roundArea.getY(), roundArea.getWidth(), 1);

        auto progress = roundArea.withHeight (26).withTrimmedTop (4);
        int heardKnown = 0;
        for (const auto& k : learnKnobs)
            heardKnown += k.heard && k.key.isNotEmpty() ? 1 : 0;
        g.setColour (theme.textDim);
        g.setFont (LnF::labelFont());
        LnF::fitText (g, text.heard.replace ("{{n}}", juce::String (heardKnown)).replace ("{{m}}", juce::String (knownCount())),
                      progress, juce::Justification::centredRight, true);

        if (learnKnobs.empty())
        {
            g.setColour (theme.textDim);
            g.setFont (LnF::bodyFont());
            LnF::fitText (g, text.noKnobs, cardArea, juce::Justification::centredLeft, true);
            return;
        }

        const auto& k = learnKnobs[(size_t) learnSelected];
        auto c = cardArea;
        g.setColour (theme.textBright);
        g.setFont (LnF::headingFont().withHeight (24.0f));
        LnF::fitText (g, k.name, c.removeFromTop (34), juce::Justification::centredLeft, true);

        if (k.key.isEmpty() || text.glossary == nullptr)
        {
            g.setColour (theme.textDim);
            g.setFont (LnF::bodyFont());
            LnF::fitLines (g, text.noDescription, c.removeFromTop (48), juce::Justification::topLeft, 2, 0.9f);
        }
        else
        {
            g.setColour (theme.text);
            g.setFont (LnF::bodyFont());
            LnF::fitLines (g, text.glossary (k.key + ".what"), c.removeFromTop (48), juce::Justification::topLeft, 2, 0.9f);
            c.removeFromTop (4);
            g.setColour (theme.accent);
            g.setFont (LnF::labelFont());
            LnF::fitLines (g, fill (text.listenFor, "what", text.glossary (k.key + ".listen")), c.removeFromTop (40),
                           juce::Justification::topLeft, 2, 0.9f);
        }

        // Pro-Q's 24 identical bands: said once, and which one is shown.
        g.setColour (theme.textDim);
        g.setFont (LnF::captionFont());
        if (k.copies > 1)
            LnF::fitText (g, text.copies.replace ("{{n}}", juce::String (k.copies)).replace ("{{name}}", k.name),
                          c.removeFromTop (20), juce::Justification::centredLeft, true);
        if (pluginEditor != nullptr || frozen)
            LnF::fitText (g, text.watch, c.removeFromTop (20), juce::Justification::centredLeft, true);
        return;
    }

    // ---- step 2: the round: question, what to listen for, tally, verdict ----
    {
        auto r = roundArea;
        auto top = r.removeFromTop (28);

        if (roundOn)
        {
            g.setColour (theme.textBright);
            g.setFont (LnF::headingFont());
            LnF::fitText (g, fill (text.question, "knob", round.knobName), top.removeFromLeft (top.getWidth() * 2 / 3),
                          juce::Justification::centredLeft, true);

            if (! shortBandLayout)
            {
                const auto key = KnobGlossary::keyFor (round.knobName);
                if (key.isNotEmpty() && text.glossary != nullptr)
                {
                    g.setColour (theme.accent);
                    g.setFont (LnF::labelFont());
                    LnF::fitText (g, fill (text.listenFor, "what", text.glossary (key + ".listen")),
                                  roundArea.withTrimmedTop (28).withHeight (18), juce::Justification::centredLeft, true);
                }
            }
        }
        else if (knobViewport.isVisible())
        {
            g.setColour (theme.textDim);
            g.setFont (LnF::captionFont());
            LnF::fitText (g, LnF::toCaps (text.knobs), top.removeFromLeft (top.getWidth() / 2), juce::Justification::centredLeft, true);
            LnF::fitText (g, LnF::toCaps (text.options), top.withTrimmedRight (170), juce::Justification::centredRight, true);
        }

        if (roundCount > 0)
        {
            g.setColour (theme.textDim);
            g.setFont (LnF::labelFont());
            LnF::fitText (g, text.tally.replace ("{{n}}", juce::String (rightCount)).replace ("{{m}}", juce::String (roundCount)),
                          roundArea.withHeight (28), juce::Justification::centredRight, false);
        }

        if (verdict.isNotEmpty())
        {
            g.setColour (answeredIndex == round.correct ? theme.positive : theme.negative);
            g.setFont (LnF::headingFont());
            LnF::fitText (g, verdict, verdictArea, juce::Justification::centredLeft, true);
        }
    }
}

void OwnPluginsPanel::resized()
{
    using namespace AbcTrainTheme;
    auto area = getLocalBounds();

    shortBandLayout = false;
    modeChoiceInHeader = true;
    railPaintWidth = listWidth;

    if (area.getHeight() < 400 && area.getWidth() > 0)
    {
        // Compact landscape strip (e.g. phone sideways inside Studio):
        // same blocks and controls, rearranged into non-overlapping rows
        // so every control keeps a pressable size and every text line fits.
        shortBandLayout = true;
        modeChoiceInHeader = false;
        railPaintWidth = juce::jlimit (160, 210, area.getWidth() * 33 / 100);

        {
            auto left = area.removeFromLeft (railPaintWidth).reduced (6, 6);
            searchBox.setBounds (left.removeFromTop (32));
            left.removeFromTop (6);
            sortChoice.setBounds (left.removeFromTop (32));
            left.removeFromTop (6);
            scanButton.setBounds (left.removeFromBottom (32));
            left.removeFromBottom (6);
            list.setBounds (left);
        }

        auto rest = area.reduced (8, 6);
        headerArea = rest.removeFromTop (64);
        rest.removeFromTop (4);

        const int mcW = juce::jmin (rest.getWidth(), juce::jmax (180, modeChoice.getPreferredWidth() + 16));
        modeChoice.setBounds (rest.removeFromTop (32).withWidth (mcW));
        rest.removeFromTop (6);

        roundArea = rest;

        const int gap = 6;
        const int rowH = 34;
        const int listenY = roundArea.getY() + 28;
        verdictArea = juce::Rectangle<int> (roundArea.getX(), roundArea.getBottom() - 28, roundArea.getWidth(), 28);

        if (modeChoice.getValue() == guessStepId)
        {
            auto listenRow = juce::Rectangle<int> (roundArea.getX(), listenY, roundArea.getWidth(), rowH);
            const int dryW = juce::jlimit (48, 64, roundArea.getWidth() / 6);
            const int nextW = juce::jlimit (56, 84, roundArea.getWidth() / 5);
            const int abW = juce::jmax (30, (roundArea.getWidth() - dryW - nextW - 3 * gap) / 2);
            listenA.setBounds (listenRow.removeFromLeft (abW));
            listenRow.removeFromLeft (gap);
            listenB.setBounds (listenRow.removeFromLeft (abW));
            listenRow.removeFromLeft (gap);
            listenDry.setBounds (listenRow.removeFromLeft (dryW));
            listenRow.removeFromLeft (gap);
            startButton.setBounds (listenRow);

            const int secondY = listenY + rowH + gap;
            if (roundOn)
            {
                auto optRow = juce::Rectangle<int> (roundArea.getX(), secondY, roundArea.getWidth(), rowH);
                const int nOpt = juce::jmax (1, (int) round.options.size());
                const int ow = juce::jmax (30, (optRow.getWidth() - (nOpt - 1) * gap) / nOpt);
                for (int i = 0; i < optionButtons.size(); ++i)
                {
                    optionButtons[i]->setBounds (optRow.removeFromLeft (ow));
                    optRow.removeFromLeft (gap);
                }

                const int edTop = secondY + rowH + 8;
                const int edBottom = verdictArea.getY() - 8;
                editorFrame = edBottom - edTop >= 30
                            ? juce::Rectangle<int> (roundArea.getX(), edTop, roundArea.getWidth(), edBottom - edTop)
                            : juce::Rectangle<int>();
                lockCover.setBounds (editorFrame);
                knobViewport.setBounds (juce::Rectangle<int> (roundArea.getX(), secondY, juce::jmax (1, roundArea.getWidth() - 140 - 8), rowH));
                optionCount.setBounds (juce::Rectangle<int> (roundArea.getRight() - 140, secondY, 140, rowH));
            }
            else
            {
                optionCount.setBounds (juce::Rectangle<int> (roundArea.getRight() - 140, secondY, 140, rowH));
                knobViewport.setBounds (juce::Rectangle<int> (roundArea.getX(), secondY,
                                                              juce::jmax (1, roundArea.getWidth() - 140 - 8), rowH));
                editorFrame = juce::Rectangle<int>();
                lockCover.setBounds (editorFrame);
            }

            knobHolder.setSize (juce::jmax (1, knobViewport.getWidth() - 12), juce::jmax (rowH, (int) knobToggles.size() * 32));
            for (int i = 0; i < knobToggles.size(); ++i)
                knobToggles[i]->setBounds (0, i * 32, juce::jmax (40, knobViewport.getWidth() - 20), 30);

            knobList.setBounds (roundArea);
            lessonList.setBounds (roundArea);
            cardArea = roundArea;
            for (auto* b : { &learnLow, &learnHigh, &learnSweep, &learnMine, &learnNext })
                b->setBounds (juce::Rectangle<int>());
            for (auto* b : { &lessonNext, &lessonBack, &lessonDry })
                b->setBounds (juce::Rectangle<int>());
            if (pluginEditor != nullptr && pluginWindow == nullptr && pluginEditor->getParentComponent() == this)
                pluginEditor->setTopLeftPosition (editorFrame.getCentreX() - pluginEditor->getWidth() / 2, editorFrame.getY());
            return;
        }

        // Non-guessing modes (lesson or get-to-know-it): controls in a clean
        // row above a shared list/card area, below header, never over verdict.
        for (auto* b : { &listenA, &listenB, &listenDry, &startButton })
            b->setBounds (juce::Rectangle<int>());
        for (auto* b : optionButtons)
            b->setBounds (juce::Rectangle<int>());
        optionCount.setBounds (juce::Rectangle<int>());
        knobViewport.setBounds (juce::Rectangle<int>());

        const int controlY = listenY;
        if (learning())
        {
            auto btnRow = juce::Rectangle<int> (roundArea.getX(), controlY, roundArea.getWidth(), rowH);
            const int lw = juce::jmax (30, (btnRow.getWidth() - 4 * gap) / 5);
            for (auto* b : { &learnLow, &learnHigh, &learnSweep, &learnMine })
            {
                b->setBounds (btnRow.removeFromLeft (lw));
                btnRow.removeFromLeft (gap);
            }
            learnNext.setBounds (btnRow);
            for (auto* b : { &lessonNext, &lessonBack, &lessonDry })
                b->setBounds (juce::Rectangle<int>());
        }
        else
        {
            auto btnRow = juce::Rectangle<int> (roundArea.getX(), controlY, roundArea.getWidth(), rowH);
            const int lw = juce::jmax (30, (btnRow.getWidth() - 2 * gap) / 3);
            lessonNext.setBounds (btnRow.removeFromLeft (lw));
            btnRow.removeFromLeft (gap);
            lessonBack.setBounds (btnRow.removeFromLeft (lw));
            btnRow.removeFromLeft (gap);
            lessonDry.setBounds (btnRow);
            for (auto* b : { &learnLow, &learnHigh, &learnSweep, &learnMine, &learnNext })
                b->setBounds (juce::Rectangle<int>());
        }

        const int bodyTop = controlY + rowH + gap;
        const int bodyH = juce::jmax (0, verdictArea.getY() - gap - bodyTop);
        knobList.setBounds (roundArea.getX(), bodyTop, juce::jmax (1, roundArea.getWidth() * 2 / 5), bodyH);
        cardArea = juce::Rectangle<int> (knobList.getRight() + gap, bodyTop,
                                         juce::jmax (1, roundArea.getWidth() - knobList.getWidth() - gap), bodyH);
        lessonList.setBounds (knobList.getBounds());
        editorFrame = juce::Rectangle<int>();
        lockCover.setBounds (editorFrame);
        return;
    }

    // Left: search, how to sort, the list, scan.
    {
        auto left = area.removeFromLeft (listWidth).reduced (Spacing::medium);
        searchBox.setBounds (left.removeFromTop (32));
        left.removeFromTop (Spacing::small);
        sortChoice.setBounds (left.removeFromTop (30));
        left.removeFromTop (Spacing::small);
        left.removeFromBottom (30);   // the status line
        scanButton.setBounds (left.removeFromBottom (32));
        left.removeFromBottom (Spacing::small);
        list.setBounds (left);
    }

    auto right = area.reduced (Spacing::large, Spacing::medium);
    headerArea = right.removeFromTop (56);
    modeChoice.setBounds (headerArea.withTrimmedLeft (headerArea.getWidth() - juce::jmin (headerArea.getWidth() / 2, juce::jmax (360, modeChoice.getPreferredWidth())))
                              .removeFromTop (34));
    right.removeFromTop (Spacing::small);

    // The steps take one fixed band at the bottom - the same in both, with
    // or without a round on, so nothing moves (the stable window rule).
    roundArea = right.removeFromBottom (bandHeight);
    right.removeFromBottom (Spacing::medium);

    // The plugin's window gets the rest, at its own size if it fits.
    editorFrame = right;
    lockCover.setBounds (right);
    if (pluginEditor != nullptr && pluginWindow == nullptr && pluginEditor->getParentComponent() == this)
        pluginEditor->setTopLeftPosition (right.getCentreX() - pluginEditor->getWidth() / 2, right.getY());

    // ---- step 1 ----
    {
        auto band = roundArea.withTrimmedTop (30);
        knobList.setBounds (band.removeFromLeft (juce::jmin (280, band.getWidth() / 3)));
        band.removeFromLeft (Spacing::large);
        auto buttons = band.removeFromBottom (44);
        cardArea = band.withTrimmedBottom (Spacing::small);
        const auto nextWidth = juce::jmin (230, buttons.getWidth() / 4);
        const auto w = (buttons.getWidth() - nextWidth - 4 * Spacing::small) / 4;
        for (auto* b : { &learnLow, &learnHigh, &learnSweep, &learnMine })
        {
            b->setBounds (buttons.removeFromLeft (w));
            buttons.removeFromLeft (Spacing::small);
        }
        learnNext.setBounds (buttons);
    }

    // ---- step 0: a lesson - the same band as the knob cards ----
    {
        auto band = roundArea.withTrimmedTop (30);
        lessonList.setBounds (band.removeFromLeft (juce::jmin (280, band.getWidth() / 3)));
        band.removeFromLeft (Spacing::large);
        auto buttons = band.removeFromBottom (44);
        const auto nextWidth = juce::jmin (230, buttons.getWidth() / 3);
        lessonNext.setBounds (buttons.removeFromRight (nextWidth));
        const auto w = juce::jmin (180, (buttons.getWidth() - 2 * Spacing::small) / 2);
        lessonBack.setBounds (buttons.removeFromLeft (w));
        buttons.removeFromLeft (Spacing::small);
        lessonDry.setBounds (buttons.removeFromLeft (w));
    }

    // ---- step 2 ----
    auto r = roundArea;
    r.removeFromTop (28 + 18 + Spacing::small);

    auto listenRow = r.removeFromTop (44);
    startButton.setBounds (listenRow.removeFromRight (170));
    listenRow.removeFromRight (Spacing::medium);
    const auto third = juce::jmin (200, listenRow.getWidth() / 3);
    listenA.setBounds (listenRow.removeFromLeft (third));
    listenRow.removeFromLeft (Spacing::hairline);
    listenB.setBounds (listenRow.removeFromLeft (third));
    listenRow.removeFromLeft (Spacing::hairline);
    listenDry.setBounds (listenRow.removeFromLeft (juce::jmin (120, listenRow.getWidth())));
    r.removeFromTop (Spacing::medium);

    // Either the knob list and the option count (between rounds) or the
    // options (during one): the same band.
    auto band = r.removeFromTop (juce::jmin (r.getHeight() - 34, 100));
    optionCount.setBounds (band.removeFromRight (170).withHeight (34));
    band.removeFromRight (Spacing::medium);
    knobViewport.setBounds (band);
    {
        const auto cols = juce::jmax (1, band.getWidth() / 200);
        const auto rowsN = (knobToggles.size() + cols - 1) / cols;
        knobHolder.setSize (band.getWidth() - 10, juce::jmax (band.getHeight(), rowsN * 30));
        for (int i = 0; i < knobToggles.size(); ++i)
            knobToggles[i]->setBounds ((i % cols) * 200, (i / cols) * 30, 196, 28);
    }

    const auto n = juce::jmax (1, (int) round.options.size());
    auto optionsRow = roundArea.withTrimmedTop (28 + 18 + Spacing::small + 44 + Spacing::medium).withHeight (64);
    const auto w = (optionsRow.getWidth() - (n - 1) * Spacing::small) / n;
    for (int i = 0; i < optionButtons.size(); ++i)
    {
        optionButtons[i]->setBounds (optionsRow.removeFromLeft (w));
        optionsRow.removeFromLeft (Spacing::small);
    }
    verdictArea = roundArea.withTrimmedTop (roundArea.getHeight() - 30).withTrimmedRight (200);
}

//==============================================================================
void OwnPluginsPanel::showForSnapshot (bool learningStep)
{
    frozen = true;
    if (isThreadRunning())
        stopThread (5000);
    // What the page looks like with plugins on the list and a round on
    // bx_glue's Attack - names and texts as PluginProbe read them on the
    // author's Mac (2026-10-23), no plugin loaded.
    const auto entry = [] (const char* name, const char* vendor, Category c, std::initializer_list<const char*> formatsList)
    {
        Entry e;
        e.name = name;
        e.vendor = vendor;
        e.category = c;
        for (const auto* f : formatsList)
            e.variants.push_back ({ f, name });
        return e;
    };

    all = { entry ("bx_clipper", "Brainworx", dynamics, { "VST3", "AU" }), entry ("bx_glue", "Brainworx", dynamics, { "VST3", "AU" }),
            entry ("bx_limiter True Peak", "Brainworx", dynamics, { "VST3" }), entry ("FabFilter Pro-C 3", "FabFilter", dynamics, { "VST3", "AU" }),
            entry ("FabFilter Pro-Q 4", "FabFilter", eq, { "VST3", "AU" }), entry ("Gullfoss", "Soundtheory", eq, { "VST3", "AU" }),
            entry ("kHs Compressor", "Kilohearts", dynamics, { "AU" }), entry ("ValhallaRoom", "Valhalla DSP", space, { "VST3", "AU" }),
            entry ("FabFilter Pro-R 2", "FabFilter", space, { "VST3" }), entry ("Cassette", "Cassette", saturation, { "VST3", "AU" }),
            entry ("dxRevive Pro", "Accentize", other, { "AU" }) };
    scanned = true;
    status = text.found.replace ("{{n}}", juce::String ((int) all.size()));
    applyFilter();

    for (int i = 0; i < (int) rows.size(); ++i)
        if (! rows[(size_t) i].header && all[(size_t) rows[(size_t) i].entry].name == "bx_glue")
            list.selectRow (i, true, true);   // does not load: no rig in a snapshot

    for (const auto& e : all)
        if (e.name == "bx_glue")
            current = e;
    currentFormat = "VST3";

    for (auto name : { "Input Gain", "XL Saturation", "Threshold", "Ratio", "Attack", "Release", "Band Tilt", "Mix", "Character" })
    {
        OwnPluginRound::Knob k;
        k.index = (int) knobs.size();
        k.name = name;
        knobs.push_back (k);
    }
    rebuildLearnKnobs();
    learnKnobs[0].heard = learnKnobs[1].heard = true;
    rebuildKnobToggles();

    if (learningStep)
    {
        modeChoice.setValue (knobsStepId, juce::dontSendNotification);
        learnSelected = 2;   // Attack
        knobList.selectRow (2, false, true);
        learnPlaying = learnHighValue;
        refreshRoundUi();
        learnLow.setButtonText (fill (text.low, "v", "0.3 ms"));
        learnHigh.setButtonText (fill (text.high, "v", "30 ms"));
        resized();
        return;
    }

    modeChoice.setValue (guessStepId, juce::dontSendNotification);
    round.knob = 4;
    round.knobName = "Attack";
    round.options = { 0.0f, 0.2f, 0.4f, 0.6f, 0.8f };
    round.optionTexts = { "0.1", "0.3", "1", "3", "10" };
    round.correct = 3;
    round.base = 0.35f;
    roundOn = true;
    answered = true;
    answeredIndex = 2;
    roundCount = 6;
    rightCount = 4;
    verdict = fill (fill (text.wrong, "value", "3"), "answer", "1");
    refreshRoundUi();
    for (auto* b : { &listenA, &listenB, &listenDry, &startButton })
        b->setVisible (true);
    setListen (OwnPluginPlayer::Listen::b);
    resized();
}

bool OwnPluginsPanel::handleHotkey (const juce::String& id)
{
    if (lessonMode())
    {
        if (id == "own.next") { if (lessonNext.isVisible()) lessonNext.triggerClick(); return true; }
        if (id == "own.dry")  { if (lessonDry.isVisible())  lessonDry.triggerClick();  return true; }
        if (id == "own.a")    { if (lessonBack.isVisible() && lessonBack.isEnabled()) lessonBack.triggerClick(); return true; }
        return false;
    }

    if (learning() && ! learnKnobs.empty())
    {
        if (id == "own.a")    { learnMine.triggerClick(); return true; }
        if (id == "own.b")    { learnHigh.triggerClick(); return true; }
        if (id == "own.dry")  { learnLow.triggerClick();  return true; }
        if (id == "own.next") { learnNext.triggerClick(); return true; }
        return false;
    }

    if (id == "own.a")   { if (listenA.isEnabled())   listenA.triggerClick();   return true; }
    if (id == "own.b")   { if (listenB.isEnabled())   listenB.triggerClick();   return true; }
    if (id == "own.dry") { if (listenDry.isEnabled()) listenDry.triggerClick(); return true; }
    if (id == "own.next"){ if (startButton.isEnabled() && startButton.isVisible()) startButton.triggerClick(); return true; }
    return false;
}

//==============================================================================
// A course lesson on this plugin (ADR 068)

void OwnPluginsPanel::rebuildLessons()
{
    // The plugin's knobs by glossary key: the first of each kind, as the
    // knob cards list them (a band in use before the others).
    knobMap.clear();
    for (const auto& lk : learnKnobs)
        if (lk.key.isNotEmpty() && knobMap.find (lk.key) == knobMap.end())
            knobMap[lk.key] = lk.index;

    static const juce::StringArray groupOf { "eq", "dynamics", "space", "saturation", "modulation" };
    const auto group = current.category < (int) groupOf.size() ? groupOf[(int) current.category] : juce::String();

    // A lesson for this kind of plugin that it has every knob for. A plugin
    // the list could not place ("Other") takes any lesson it has the knobs
    // for: bx_masterdesk is a compressor too.
    lessonsHere.clear();
    for (const auto* l : LessonLibrary::forOwnPlugins())
        if (OwnLesson::fits (*l, knobMap) && (group.isEmpty() || l->group == group))
            lessonsHere.push_back (l);

    lessonSelected = 0;
    lessonStep = -1;
    lessonJustFinished = false;
    lessonList.updateContent();
    if (! lessonsHere.empty())
        lessonList.selectRow (0, false, true);
}

const LessonFile::Lesson* OwnPluginsPanel::chosenLesson() const
{
    return juce::isPositiveAndBelow (lessonSelected, (int) lessonsHere.size()) ? lessonsHere[(size_t) lessonSelected] : nullptr;
}

void OwnPluginsPanel::selectLesson (int i)
{
    if (i == lessonSelected && lessonStep < 0)
        return;

    endLesson (true);
    lessonJustFinished = false;
    lessonSelected = juce::jlimit (0, juce::jmax (0, (int) lessonsHere.size() - 1), i);
    lessonList.selectRow (lessonSelected, false, true);
    refreshRoundUi();
    repaint();
}

void OwnPluginsPanel::showLessonStep (int k)
{
    const auto* l = chosenLesson();
    auto* rig = player.getRig();
    if (l == nullptr || rig == nullptr || l->steps.empty())
        return;

    const auto& params = rig->a->getParameters();

    // The player's setting, kept to come back to.
    if (lessonStep < 0)
    {
        restoreDemoKnob (false);
        lessonMine.clear();
        for (int i = 0; i < params.size(); ++i)
            lessonMine[i] = params[i]->getValue();
    }

    lessonStep = juce::jlimit (0, (int) l->steps.size() - 1, k);
    const auto state = OwnLesson::stateAfter (*l, lessonStep, knobMap, params, lessonMine);
    lessonReachProblem = ! state.problems.isEmpty();

    // Every knob the lesson turns goes where this step says - or back to
    // the player's value if the step comes before the one that turned it.
    lessonGlides.clear();
    for (const auto& [key, index] : knobMap)
    {
        auto* p = params[index];
        if (p == nullptr)
            continue;
        const auto it = state.positions.find (index);
        const auto target = it != state.positions.end() ? it->second : lessonMine[index];
        if (std::abs (p->getValue() - target) > 1.0e-4f)
            lessonGlides.push_back ({ index, p->getValue(), target });
    }

    setListen (state.dry ? OwnPluginPlayer::Listen::dry : OwnPluginPlayer::Listen::a);
    lessonGlideStartMs = juce::Time::getMillisecondCounterHiRes();
    if (! lessonGlides.empty())
        startTimerHz (60);

    refreshRoundUi();
    repaint();
}

void OwnPluginsPanel::stepLessonGlides()
{
    auto* rig = player.getRig();
    if (rig == nullptr)
    {
        lessonGlides.clear();
        return;
    }

    const auto t = juce::jlimit (0.0, 1.0, (juce::Time::getMillisecondCounterHiRes() - lessonGlideStartMs) / lessonGlideMs);
    const auto eased = (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::pi * t));
    const auto& params = rig->a->getParameters();

    for (const auto& gl : lessonGlides)
        if (auto* p = params[gl.index])
            p->setValueNotifyingHost (gl.from + (gl.to - gl.from) * eased);

    if (t >= 1.0)
    {
        lessonGlides.clear();
        if (motion.index < 0 && ! checking)
            stopTimer();
    }
}

void OwnPluginsPanel::endLesson (bool animated)
{
    auto* rig = player.getRig();
    const auto wasOn = lessonStep >= 0 || ! lessonGlides.empty();
    lessonStep = -1;
    lessonReachProblem = false;

    if (! wasOn || rig == nullptr || lessonMine.empty())
    {
        lessonGlides.clear();
        return;
    }

    const auto& params = rig->a->getParameters();
    lessonGlides.clear();
    for (const auto& [key, index] : knobMap)
        if (auto* p = params[index])
        {
            const auto mine = lessonMine[index];
            if (animated)
                lessonGlides.push_back ({ index, p->getValue(), mine });
            else
                p->setValueNotifyingHost (mine);
        }

    setListen (OwnPluginPlayer::Listen::a);
    if (animated && ! lessonGlides.empty())
    {
        lessonGlideStartMs = juce::Time::getMillisecondCounterHiRes();
        startTimerHz (60);
    }
    else
    {
        lessonGlides.clear();
    }
}

int OwnPluginsPanel::LessonListModel::getNumRows()
{
    return (int) owner.lessonsHere.size();
}

void OwnPluginsPanel::LessonListModel::paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected)
{
    if (! juce::isPositiveAndBelow (row, (int) owner.lessonsHere.size()))
        return;

    const auto& theme = AbcTrainTheme::current();
    const auto* l = owner.lessonsHere[(size_t) row];
    auto r = juce::Rectangle<int> (0, 0, width, height);

    if (selected)
    {
        g.setColour (theme.accent.withAlpha (0.22f));
        g.fillRect (r);
    }

    // A tick once done, like the Studio's lessons.
    auto mark = r.removeFromLeft (24);
    if (owner.lessonDone (l->id))
    {
        g.setColour (theme.positive);
        g.setFont (LnF::bodyFont());
        LnF::fitText (g, juce::String::fromUTF8 ("\xe2\x9c\x93"), mark, juce::Justification::centred, false);
    }

    // The title on up to two lines: a lesson title is a sentence, and the
    // list is a third of a 940 px window.
    r = r.reduced (4, 4);
    g.setColour (selected ? theme.textBright : theme.text);
    g.setFont (LnF::labelFont());
    LnF::fitLines (g, l->title (owner.text.language), r.removeFromTop (r.getHeight() - 16), juce::Justification::centredLeft, 2, 0.9f);
    g.setColour (theme.textDim);
    g.setFont (LnF::microFont());
    LnF::fitText (g, owner.text.lessonMeta.replace ("{{n}}", juce::String ((int) l->steps.size()))
                                          .replace ("{{m}}", juce::String (l->minutes)),
                  r, juce::Justification::centredLeft, true);
}

void OwnPluginsPanel::LessonListModel::selectedRowsChanged (int row)
{
    if (row >= 0 && row != owner.lessonSelected)
        owner.selectLesson (row);
}

void OwnPluginsPanel::showLessonForSnapshot()
{
    // bx_glue's knobs, the first compressor lesson on its third step.
    showForSnapshot (true);
    rebuildLessons();
    modeChoice.setValue (lessonStepId, juce::dontSendNotification);
    lessonSelected = 0;
    lessonList.selectRow (0, false, true);
    lessonStep = juce::jmin (2, juce::jmax (0, chosenLesson() != nullptr ? (int) chosenLesson()->steps.size() - 1 : 0));
    refreshRoundUi();
    resized();
    repaint();
}
