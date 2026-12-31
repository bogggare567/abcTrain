#include "shared/learning/PracticeSourceSelector.h"

juce::String PracticeSourceSelector::labelKeyForBuiltInCategory (const juce::String& categoryName)
{
    if (categoryName == "Built-in Percussive")   return "src.cat.percussive";
    if (categoryName == "Built-in Sustained")    return "src.cat.sustained";
    if (categoryName == "Built-in Loops")        return "src.cat.loops";
    if (categoryName == "Built-in Voice")        return "src.cat.voice";
    if (categoryName == "Built-in Drums")        return "src.cat.drums";
    if (categoryName == "Built-in Instruments")  return "src.cat.instruments";
    return {};
}

juce::String PracticeSourceSelector::shortLabelFor (const juce::String& categoryName) const
{
    const auto key = labelKeyForBuiltInCategory (categoryName);

    if (key.isNotEmpty())
    {
        if (labelTranslator != nullptr)
        {
            const auto translated = labelTranslator (key);
            if (translated.isNotEmpty())
                return translated;
        }

        // Known built-in names start with "Built-in "; drop only that common prefix.
        return categoryName.trim().substring (9);
    }

    // User folders and packs keep their own name in full, without "..." cuts.
    return categoryName.trim();
}

PracticeSourceSelector::PracticeSourceSelector (ReferenceAudioLibrary& libraryToUse,
                                                PracticeAudioSource& sourceToDrive,
                                                juce::PropertiesFile& propertiesFile,
                                                std::function<double()> sampleRateProvider)
    : library (libraryToUse), source (sourceToDrive), properties (propertiesFile),
      getSampleRate (std::move (sampleRateProvider))
{
    selector.setCaption (captionText);
    selector.onChange = [this] { applySelection (true); };
    addAndMakeVisible (selector);

    refresh();
}

void PracticeSourceSelector::refresh()
{
    library.rescan();

    selector.clearItems();
    selector.addItem (hostText, 1, hostShortText);
    shortLabels.clearQuick();
    shortLabels.add (hostShortText);

    const auto& categories = library.getCategories();

    for (int i = 0; i < categories.size(); ++i)
    {
        const auto label = shortLabelFor (categories[i].name);
        const auto menuName = labelKeyForBuiltInCategory (categories[i].name).isNotEmpty() ? label : categories[i].name;
        selector.addItem (menuName + " (" + juce::String (categories[i].files.size()) + ")", i + 2, label);
        shortLabels.add (label);
    }

    // Restore by *name*, not by index: the list is rebuilt from whatever
    // folders exist, so an index saved last week can point at a different
    // category this week - or at nothing.
    const auto saved = properties.containsKey (selectedCategoryKey) ? properties.getValue (selectedCategoryKey)
                                                                    : defaultCategory;
    auto restoredId = 1;

    if (saved.isNotEmpty())
        for (int i = 0; i < categories.size(); ++i)
            if (categories[i].name == saved)
                restoredId = i + 2;

    selector.setSelectedId (restoredId, juce::dontSendNotification);
    applySelection (false);   // a restore is not a choice: nothing is saved

    if (onListChanged != nullptr)
        onListChanged();
}

void PracticeSourceSelector::applySelection (bool remember)
{
    const auto id = selector.getSelectedId();
    const auto& categories = library.getCategories();
    const auto index = id - 2;

    if (index < 0 || index >= categories.size())
    {
        source.setEnabled (false);
        if (remember)
        {
            properties.setValue (selectedCategoryKey, juce::String());
            properties.saveIfNeeded();
        }
        return;
    }

    const auto sampleRate = getSampleRate != nullptr ? getSampleRate() : 0.0;

    // A host that has not called prepareToPlay yet reports 0, and loading
    // at that rate would resample the clip into nothing. Enable anyway and
    // let prepareToPlay's own load pick it up: the alternative is a control
    // that silently does nothing when pressed before playback starts.
    library.setActiveCategory (categories[index].name, sampleRate > 0.0 ? sampleRate : 44100.0);
    source.setEnabled (true);

    if (remember)
    {
        properties.setValue (selectedCategoryKey, categories[index].name);
        properties.saveIfNeeded();
    }
}

void PracticeSourceSelector::resized()
{
    selector.setBounds (getLocalBounds());
}
