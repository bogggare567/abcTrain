#include <juce_core/juce_core.h>
#include "../shared/ui/AbcTrainFonts.h"

// Embedded interface faces must bind directly to their loaded Typeface
// pointers and keep distinct weights (Medium != Regular, SemiBold != Bold)
// and JUCE height. Guards the Android font-cache mismatch that crashed in
// glyph EdgeTable drawing when asked for Medium/SemiBold by style string.
class FontRegistrationTest : public juce::UnitTest
{
public:
    FontRegistrationTest() : juce::UnitTest ("FontRegistration", "UI") {}

    void runTest() override
    {
        beginTest ("embedded faces are registered and available");
        expect (AbcTrainFonts::areEmbeddedFontsAvailable());

        beginTest ("body Regular and Medium bind distinct valid typefaces with expected family and height");
        {
            const auto reg = AbcTrainFonts::body (15.0f, "Regular");
            const auto med = AbcTrainFonts::body (15.0f, "Medium");
            expect (reg.getTypefacePtr() != nullptr);
            expect (med.getTypefacePtr() != nullptr);
            expect (reg.getTypefacePtr() != med.getTypefacePtr());
            if (reg.getTypefacePtr() != nullptr && med.getTypefacePtr() != nullptr)
            {
                expectEquals (reg.getTypefaceName(), reg.getTypefacePtr()->getName());
                expectEquals (med.getTypefaceName(), med.getTypefacePtr()->getName());
            }
            expectWithinAbsoluteError (reg.getHeight(), 15.0f, 0.001f);
            expectWithinAbsoluteError (med.getHeight(), 15.0f, 0.001f);
            expect (reg.getPreferredFallbackFamilies().contains (juce::String (AbcTrainFonts::Family::cyrBody)));
            expect (med.getTypefaceStyle().isNotEmpty());
        }

        beginTest ("semiCondensed Medium and condensed SemiBold/Bold keep exact weights and families");
        {
            const auto scMed = AbcTrainFonts::semiCondensed (14.0f, "Medium");
            const auto scReg = AbcTrainFonts::semiCondensed (14.0f, "Regular");
            const auto cSb = AbcTrainFonts::condensed (22.0f, "SemiBold");
            const auto cBold = AbcTrainFonts::condensed (22.0f, "Bold");

            expect (scMed.getTypefacePtr() != nullptr);
            expect (scReg.getTypefacePtr() != nullptr);
            expect (cSb.getTypefacePtr() != nullptr);
            expect (cBold.getTypefacePtr() != nullptr);

            expect (scMed.getTypefacePtr() != scReg.getTypefacePtr());
            expect (cSb.getTypefacePtr() != cBold.getTypefacePtr());

            if (scMed.getTypefacePtr() != nullptr)
                expectEquals (scMed.getTypefaceName(), scMed.getTypefacePtr()->getName());
            if (cSb.getTypefacePtr() != nullptr)
                expectEquals (cSb.getTypefaceName(), cSb.getTypefacePtr()->getName());

            expectWithinAbsoluteError (cBold.getHeight(), 22.0f, 0.001f);
            expect (cBold.getPreferredFallbackFamilies().contains (juce::String (AbcTrainFonts::Family::cyrCondensed)));
        }
    }
};

static FontRegistrationTest fontRegistrationTest;
