#include "shared/ui/AbcTrainFonts.h"

#include "FontBinaryData.h"

#include <vector>

namespace AbcTrainFonts
{

namespace
{
    struct EmbeddedFonts
    {
        struct Entry
        {
            juce::String family, weightStyle;
            juce::Typeface::Ptr face;
        };

        EmbeddedFonts()
        {
            // Every face in the binary target, whatever it is called: the
            // list is derived from the generated data rather than repeated
            // here, so adding a weight to CMakeLists.txt is the only edit
            // needed. A file that fails to parse is skipped rather than
            // fatal - a missing weight should cost a weight, not a window.
            for (int i = 0; i < FontBinaryData::namedResourceListSize; ++i)
            {
                const juce::String resName = FontBinaryData::namedResourceList[i];
                const auto* name = FontBinaryData::namedResourceList[i];
                int size = 0;

                if (const auto* data = FontBinaryData::getNamedResource (name, size);
                    data != nullptr && size > 0)
                {
                    if (auto face = juce::Typeface::createSystemTypefaceFor (data, (size_t) size))
                    {
                        // OpenType name ID 2 in our subset files is "Regular" for Medium
                        // and SemiBold too; the weight name lives in resource/file name.
                        juce::String weightStyle = "Regular";
                        if (resName.contains ("SemiBold"))
                            weightStyle = "SemiBold";
                        else if (resName.contains ("Medium"))
                            weightStyle = "Medium";
                        else if (resName.contains ("Bold"))
                            weightStyle = "Bold";

                        juce::String family = Family::body;
                        if (resName.contains ("abcTrainCyr"))
                        {
                            if (resName.contains ("SemiCondensed"))
                                family = Family::cyrSemiCondensed;
                            else if (resName.contains ("Condensed"))
                                family = Family::cyrCondensed;
                            else
                                family = Family::cyrBody;
                        }
                        else if (resName.contains ("SemiCondensed"))
                            family = Family::semiCondensed;
                        else if (resName.contains ("Condensed"))
                            family = Family::condensed;

                        entries.push_back ({ family, weightStyle, face });
                        faces.push_back (std::move (face));
                    }
                }
            }
        }

        std::vector<juce::Typeface::Ptr> faces;
        std::vector<Entry> entries;
    };

    EmbeddedFonts& embedded()
    {
        // Function-local static: the registration happens on first use,
        // and the Ptrs live until the process ends. JUCE keeps a typeface
        // registered exactly as long as something owns it, so letting
        // these go out of scope would unregister the whole interface font
        // in the middle of a paint.
        static EmbeddedFonts fonts;
        return fonts;
    }

    juce::Font make (const char* family, const char* fallback,
                     float height, const juce::String& style)
    {
        ensureRegistered();

        if (! areEmbeddedFontsAvailable())
            return juce::Font (juce::FontOptions (height, juce::Font::plain));

        // Bind the loaded Typeface directly rather than asking for (family, style)
        // by strings. On Android JUCE keys memory font cache by OpenType name ID 1
        // and ID 2 ("Regular" for Medium/SemiBold), so a "Medium"/"SemiBold" string
        // lookup misses, builds an empty HbFace and segfaults in glyph EdgeTable.
        const juce::String wantFamily (family), wantStyle (style);
        const EmbeddedFonts::Entry* chosen = nullptr;

        for (const auto& e : embedded().entries)
            if (e.family == wantFamily && e.weightStyle == wantStyle)
            {
                chosen = &e;
                break;
            }

        if (chosen == nullptr)
            for (const auto& e : embedded().entries)
                if (e.family == wantFamily)
                {
                    chosen = &e;
                    break;
                }

        if (chosen != nullptr && chosen->face != nullptr)
            return juce::Font (juce::FontOptions (chosen->face).withHeight (height)
                                   .withFallbacks ({ juce::String (fallback) }));

        return juce::Font (juce::FontOptions (height, juce::Font::plain));
    }
}

void ensureRegistered()
{
    embedded();
}

bool areEmbeddedFontsAvailable()
{
    return ! embedded().faces.empty();
}

juce::Font condensed (float height, const juce::String& style)
{
    return make (Family::condensed, Family::cyrCondensed, height, style);
}

juce::Font semiCondensed (float height, const juce::String& style)
{
    return make (Family::semiCondensed, Family::cyrSemiCondensed, height, style);
}

juce::Font body (float height, const juce::String& style)
{
    return make (Family::body, Family::cyrBody, height, style);
}

} // namespace AbcTrainFonts
