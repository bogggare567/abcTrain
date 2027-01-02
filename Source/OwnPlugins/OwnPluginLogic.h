#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <algorithm>
#include <cstdio>
#include <map>
#include <vector>

// Pure, GUI-free logic behind «Свой плагин» that EarTrainerTests runs on
// both macOS and Linux without any third-party plugin installed:
// name/category/vendor classification on token boundaries, bundle type
// selection and unique keys, toggle-list state by parameter index, and
// the crash-marker / quarantine guard.
namespace OwnPluginLogic
{
    enum class Category { eq = 0, dynamics, space, saturation, modulation, other, rack, analyzer, instrument };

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

        struct TokenIndex
        {
            std::vector<juce::String> list;
            juce::String norm = " ";

            explicit TokenIndex (const juce::String& name)
            {
                list = tokensOf (name);
                for (const auto& t : list)
                    norm << t << " ";
            }

            bool tok (const char* w) const
            {
                const auto s = juce::String (w);
                return std::find (list.begin(), list.end(), s) != list.end();
            }

            bool phr (const char* p) const
            {
                return norm.contains (juce::String (" ") + p + " ");
            }

            bool pref (const char* pre) const
            {
                const auto p = juce::String (pre);
                for (const auto& t : list)
                    if (t.startsWith (p))
                        return true;
                return false;
            }
        };
    }

    /** Category from plugin name using whole tokens/phrases, never raw
        substring "filter" inside a brand like FabFilter. formatCategory is
        the optional PluginDescription.category metadata hint. */
    inline Category categoryFromName (const juce::String& name, const juce::String& formatCategory = {})
    {
        const detail::TokenIndex ti (name);

        // Metadata Analyzer/Metering (VST3 Sub Categories / AU) wins over name guesses.
        const detail::TokenIndex fi (formatCategory);
        if (fi.tok ("analyzer") || fi.tok ("analyser") || fi.tok ("metering"))
            return Category::analyzer;

        if (ti.tok ("analyzer") || ti.tok ("analyser") || ti.pref ("analyz") || ti.pref ("analys")
            || ti.tok ("span") || ti.phr ("tonal balance") || ti.phr ("loudness meter") || ti.tok ("youlean")
            || ti.tok ("metering"))
            return Category::analyzer;

        // Multi-effect racks and mastering suites.
        if (ti.tok ("ozone"))
        {
            const bool explicitModule = ti.tok ("eq") || ti.tok ("equalizer") || ti.tok ("equaliser")
                                        || ti.tok ("maximizer") || ti.tok ("imager") || ti.tok ("compressor");
            if (! explicitModule)
                return Category::rack;
        }
        if (ti.tok ("masterdesk") || ti.tok ("shaperbox") || ti.tok ("amplitube") || ti.tok ("effectrix")
            || ti.tok ("looperator") || ti.tok ("turnado") || ti.phr ("guitar rig") || ti.phr ("stutter edit"))
            return Category::rack;
        if (ti.tok ("neutron") && ! (ti.tok ("eq") || ti.tok ("equalizer") || ti.tok ("equaliser")))
            return Category::rack;
        // Bare shell bundle names with no specific inner type are containers, not EQs.
        if (ti.pref ("waveshell"))
            return Category::rack;

        // Instruments / synths.
        for (auto* w : { "synth", "piano", "organ", "kontakt", "serum", "vital", "sampler", "halion", "falcon", "twin" })
            if (ti.tok (w))
                return Category::instrument;
        if (ti.phr ("drum machine"))
            return Category::instrument;

        // Specific product lines and effect types (FabFilter "filter" in brand never matches).
        if (ti.phr ("pro q"))
            return Category::eq;
        if (ti.phr ("pro c") || ti.phr ("pro l") || ti.phr ("pro mb") || ti.phr ("pro ds") || ti.phr ("pro g"))
            return Category::dynamics;
        if (ti.phr ("pro r"))
            return Category::space;

        // Dynamics.
        for (auto* w : { "comp", "compressor", "limiter", "limit", "maximizer", "maximiser", "clipper",
                         "gate", "expander", "glue", "1176", "distressor", "deesser", "transient",
                         "leveler", "rider", "dynamics", "cla" })
            if (ti.tok (w))
                return Category::dynamics;
        if (ti.phr ("la2a") || ti.phr ("la 2a") || ti.phr ("de ess") || ti.phr ("r vox"))
            return Category::dynamics;

        // Space.
        for (auto* w : { "verb", "reverb", "room", "hall", "plate", "chamber", "shimmer", "delay", "echo",
                         "timeless", "space", "imager", "width", "stereo", "panner", "spatial",
                         "valhallaroom", "dearvr", "hdelay", "supermassive" })
            if (ti.tok (w))
                return Category::space;
        if (ti.phr ("h delay"))
            return Category::space;

        // EQ (whole token "filter" only — "fabfilter" is its own token).
        for (auto* w : { "eq", "equalizer", "equaliser", "filter", "gullfoss", "soothe", "tilt", "pultec",
                         "q4", "q3", "hpf", "lpf", "volcano" })
            if (ti.tok (w))
                return Category::eq;
        if (ti.phr ("q 4") || ti.phr ("q 3"))
            return Category::eq;

        // Saturation.
        for (auto* w : { "sat", "saturn", "tape", "tube", "drive", "decapitator", "crush", "cassette",
                         "dirt", "warm", "fuzz", "amp", "exciter", "trash", "heat", "color", "colour", "lofi" })
            if (ti.tok (w))
                return Category::saturation;
        if (ti.pref ("saturat") || ti.pref ("distort") || ti.phr ("lo fi"))
            return Category::saturation;

        // Modulation.
        for (auto* w : { "chorus", "phaser", "tremolo", "vibrato", "rotary", "ensemble", "pitch", "doubler" })
            if (ti.tok (w))
                return Category::modulation;
        if (ti.pref ("flang") || ti.pref ("modul"))
            return Category::modulation;

        // Fall back to format metadata when the name said nothing specific.
        if (fi.tok ("eq") || fi.phr ("equalizer") || fi.phr ("equaliser")) return Category::eq;
        if (fi.tok ("dynamics")) return Category::dynamics;
        if (fi.tok ("reverb") || fi.tok ("delay") || fi.tok ("spatial")) return Category::space;
        if (fi.tok ("distortion")) return Category::saturation;
        if (fi.tok ("modulation") || fi.phr ("pitch shift")) return Category::modulation;

        return Category::other;
    }

    /** Vendor: PluginDescription.manufacturerName when available, with
        vendorFromName prefixes strictly as fallback. */
    inline juce::String vendorFromName (const juce::String& name, const juce::String& manufacturerName = {})
    {
        const auto meta = manufacturerName.trim();
        if (meta.isNotEmpty())
        {
            if (meta.startsWithIgnoreCase ("waves"))
                return "Waves";
            return meta;
        }

        const auto clean = name.trim();
        const auto lower = clean.toLowerCase();
        static const std::pair<const char*, const char*> prefixes[] {
            { "bx_", "Brainworx" }, { "waveshell", "Waves" }, { "waves", "Waves" }, { "khs ", "Kilohearts" },
            { "khs", "Kilohearts" }, { "fabfilter", "FabFilter" }, { "valhalla", "Valhalla DSP" },
            { "dearvr", "Dear Reality" }, { "pro-", "FabFilter" }, { "pro ", "FabFilter" },
            { "izotope", "iZotope" }, { "ozone", "iZotope" }, { "neutron", "iZotope" }, { "rx ", "iZotope" },
            { "soundtoys", "Soundtoys" }, { "uad", "Universal Audio" }, { "arturia", "Arturia" },
            { "softube", "Softube" }, { "tdr", "Tokyo Dawn Labs" }, { "dls", "Apple" }, { "melda", "MeldaProduction" },
            { "shaperbox", "Cableguys" }, { "sugarbytes", "Sugar Bytes" }, { "sugar bytes", "Sugar Bytes" },
            { "voxengo", "Voxengo" }, { "black box", "Black Box Analog Design" },
        };

        for (const auto& [prefix, vendor] : prefixes)
            if (lower.startsWith (prefix))
                return vendor;

        if (lower == "span" || lower.startsWith ("span "))
            return "Voxengo";

        return clean.upToFirstOccurrenceOf (" ", false, false);
    }

    /** Group key for the list: manufacturer|name, or plain name when the
        vendor is empty (single plugin fallback). */
    inline juce::String pluginGroupKey (const juce::String& manufacturer, const juce::String& name)
    {
        const auto m = manufacturer.trim().toLowerCase();
        const auto n = name.trim().toLowerCase();
        return m.isEmpty() ? n : m + "|" + n;
    }

    /** Choose which entry of a bundle's `types` to instantiate for
        `wanted`: matches format + uid/identifier, then name+manufacturer,
        then name — never blindly types[0]. Falls back to 0 only when
        `hasWanted` is false (legacy row without metadata) or nothing in a
        non-empty list matches the requested name at all. Returns -1 on an
        empty `types`. */
    inline int selectPluginTypeIndex (const std::vector<juce::PluginDescription>& types,
                                      const juce::PluginDescription& wanted, bool hasWanted)
    {
        if (types.empty())
            return -1;
        if (! hasWanted)
            return 0;

        const auto fmtMatches = [&] (const juce::PluginDescription& t)
        {
            return wanted.pluginFormatName.isEmpty() || t.pluginFormatName.isEmpty()
                || wanted.pluginFormatName.equalsIgnoreCase (t.pluginFormatName);
        };

        for (int i = 0; i < (int) types.size(); ++i)
        {
            const auto& t = types[(size_t) i];
            if (! fmtMatches (t))
                continue;
            const bool uidMatch = (wanted.uniqueId != 0 && t.uniqueId == wanted.uniqueId);
            const bool fileMatch = wanted.fileOrIdentifier.isNotEmpty()
                                && (t.fileOrIdentifier == wanted.fileOrIdentifier
                                    || t.fileOrIdentifier.equalsIgnoreCase (wanted.fileOrIdentifier));
            if (uidMatch || fileMatch)
                return i;
        }

        for (int i = 0; i < (int) types.size(); ++i)
        {
            const auto& t = types[(size_t) i];
            if (! fmtMatches (t) || wanted.name.isEmpty() || ! t.name.equalsIgnoreCase (wanted.name))
                continue;
            if (wanted.manufacturerName.isEmpty() || t.manufacturerName.isEmpty()
                || t.manufacturerName.equalsIgnoreCase (wanted.manufacturerName))
                return i;
        }

        if (wanted.name.isNotEmpty())
            for (int i = 0; i < (int) types.size(); ++i)
                if (types[(size_t) i].name.equalsIgnoreCase (wanted.name))
                    return i;

        return 0;
    }

    /** Deterministic unique state-file name per vendor + plugin + format
        + description identity: two plugins with the same name never share
        a state file, and the same plugin always gets the same file. */
    inline juce::String settingFileNameFor (const juce::String& vendor, const juce::String& name,
                                            const juce::String& format, const juce::String& identity)
    {
        const auto key = pluginGroupKey (vendor, name) + "|" + format + "|" + identity;
        const auto hash = (juce::uint32) key.hashCode();
        const juce::String label = juce::File::createLegalFileName (
            (vendor.trim().isNotEmpty() ? vendor.trim() + " " : "") + name.trim() + " " + format);
        return label + "-" + juce::String ((juce::uint64) hash) + ".state";
    }

    /** Knobs display label: when several distinct groups contain the
        same knob name (rack modules), prefix the last group segment so
        the existing row/toggle text tells them apart. */
    inline juce::String knobDisplayLabel (const juce::String& name, const juce::String& groupPath,
                                          const std::vector<std::pair<juce::String, juce::String>>& namesAndGroups)
    {
        if (groupPath.trim().isEmpty())
            return name;

        int sameNameCount = 0;
        bool differentGroup = false;
        for (const auto& [n, g] : namesAndGroups)
            if (n.equalsIgnoreCase (name))
            {
                ++sameNameCount;
                if (g != groupPath)
                    differentGroup = true;
            }

        if (sameNameCount <= 1 || ! differentGroup)
            return name;

        const auto tail = groupPath.fromLastOccurrenceOf ("/", false, false).trim();
        return (tail.isEmpty() ? groupPath.trim() : tail) + ": " + name;
    }

    /** Toggle ticked state preserved by parameter index across list
        rebuilds. `orderedIndices` is the list's display order (arbitrary
        order), `saved` maps parameter index -> user's tick (if known),
        `defaultTicked` gives initial ticks for never-seen indices. */
    inline std::vector<bool> toggleStatesInDisplayOrder (const std::vector<int>& orderedIndices,
                                                         const std::map<int, bool>& saved,
                                                         const std::vector<int>& defaultTicked)
    {
        std::vector<bool> out;
        out.reserve (orderedIndices.size());
        for (auto idx : orderedIndices)
        {
            const auto it = saved.find (idx);
            const bool on = it != saved.end()
                                ? it->second
                                : std::find (defaultTicked.begin(), defaultTicked.end(), idx) != defaultTicked.end();
            out.push_back (on);
        }
        return out;
    }

    /** Crash marker and quarantine store, file-backed so a process crash
        during plugin load leaves evidence on disk for the next launch.
        All methods run on the message thread (or unit-test main thread). */
    class LoadGuard
    {
    public:
        LoadGuard (const juce::File& markerFileToUse, const juce::File& quarantineFileToUse)
            : markerFile (markerFileToUse), quarantineFile (quarantineFileToUse)
        {
            loadQuarantine();
        }

        bool writeMarker (const juce::String& key, const juce::String& displayName)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("key", key);
            o->setProperty ("name", displayName);
            o->setProperty ("at", (juce::int64) juce::Time::getCurrentTime().toMilliseconds());
            const auto json = juce::JSON::toString (juce::var (o));
            return writeTextAtomic (markerFile, json);
        }

        void clearMarker()
        {
            if (markerFile.existsAsFile())
                markerFile.deleteFile();
        }

        bool hasMarker() const
        {
            return markerFile.existsAsFile() && markerFile.getSize() > 0;
        }

        // Returns the human-readable name (or key) of a plugin whose
        // marker survived from a previous launch, adds its key to the
        // persisted quarantine and clears the marker. Empty string when
        // there was no crash marker.
        juce::String consumeStartupCrash()
        {
            if (! markerFile.existsAsFile())
                return {};

            juce::String key, name;
            const auto text = markerFile.loadFileAsString();
            clearMarker();

            const auto v = juce::JSON::parse (text);
            if (v.isObject())
            {
                key = v.getProperty ("key", {}).toString();
                name = v.getProperty ("name", {}).toString();
            }

            if (key.isEmpty())
                return {};

            if (! isQuarantined (key))
            {
                quarantined.add (key);
                saveQuarantine();
            }
            return name.isNotEmpty() ? name : key;
        }

        bool isQuarantined (const juce::String& key) const
        {
            return quarantined.contains (key);
        }

        bool canAutoLoad (const juce::String& key) const
        {
            return ! isQuarantined (key);
        }

        void allowManually (const juce::String& key)
        {
            if (quarantined.contains (key))
            {
                quarantined.removeString (key);
                saveQuarantine();
            }
        }

        int quarantineCount() const noexcept
        {
            return quarantined.size();
        }

    private:
        static bool writeTextAtomic (const juce::File& target, const juce::String& text)
        {
            if (! target.getParentDirectory().createDirectory())
                return false;

            const auto tmp = target.getSiblingFile (target.getFileName() + ".writing");
            if (! tmp.replaceWithText (text, false, false, "\n"))
            {
                tmp.deleteFile();
                return false;
            }

           #if JUCE_WINDOWS
            target.deleteFile();
            if (! tmp.moveFileTo (target))
            {
                tmp.deleteFile();
                return false;
            }
            return true;
           #else
            if (std::rename (tmp.getFullPathName().toRawUTF8(), target.getFullPathName().toRawUTF8()) != 0)
            {
                tmp.deleteFile();
                return false;
            }
            return true;
           #endif
        }

        void loadQuarantine()
        {
            quarantined.clear();
            if (! quarantineFile.existsAsFile())
                return;
            const auto v = juce::JSON::parse (quarantineFile.loadFileAsString());
            if (v.isObject())
                if (const auto* arr = v.getProperty ("ids", {}).getArray())
                    for (const auto& item : *arr)
                    {
                        const auto s = item.toString();
                        if (s.isNotEmpty())
                            quarantined.addIfNotAlreadyThere (s);
                    }
        }

        void saveQuarantine()
        {
            juce::Array<juce::var> ids;
            for (const auto& s : quarantined)
                ids.add (s);
            auto* o = new juce::DynamicObject();
            o->setProperty ("ids", ids);
            writeTextAtomic (quarantineFile, juce::JSON::toString (juce::var (o)));
        }

        juce::File markerFile, quarantineFile;
        juce::StringArray quarantined;
    };
}
