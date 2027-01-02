#include "PluginEditor.h"
#include <cstdio>
#include <typeinfo>

namespace
{
    // ABC_TOUCH_LOG=1: every press and release the app receives, with what
    // was under it - to find where a tap went (debugging only).
    struct TouchLog : public juce::MouseListener
    {
        void mouseDown (const juce::MouseEvent& e) override { log ("down", e); }
        void mouseUp (const juce::MouseEvent& e) override   { log ("up", e); }
        static void log (const char* what, const juce::MouseEvent& e)
        {
            juce::String chain;
            for (auto* c = e.eventComponent; c != nullptr; c = c->getParentComponent())
                chain << typeid (*c).name() << (c->isVisible() ? "" : "(hidden)") << " " << c->getBounds().toString() << " < ";

            juce::String top;
            if (auto* editor = e.eventComponent->getTopLevelComponent())
                for (int i = 0; i < editor->getNumChildComponents(); ++i)
                    if (auto* child = editor->getChildComponent (i); child->isVisible()
                        && child->getScreenBounds().contains (e.getScreenPosition()))
                        top << i << ":" << typeid (*child).name() << child->getBounds().toString() << " ";

            std::fprintf (stderr, "TOUCH %s %.3f at %d,%d\n   chain %s\n   under %s\n", what,
                          juce::Time::getMillisecondCounterHiRes() / 1000.0,
                          e.getScreenX(), e.getScreenY(), chain.toRawUTF8(), top.toRawUTF8());
        }
    };
}

#include "Haptics.h"
#include "BattleShare.h"
#include "shared/ui/CommunityLink.h"
#include "shared/audio/GainMatch.h"
#include "PerceptualModel.h"
#include "Games/ReverbGame.h"
#include "shared/ui/WindowFit.h"
#include "shared/audio/InstrumentLabel.h"
#include <algorithm>
#include "shared/updates/UpdatePrompt.h"
#include "Achievements.h"
#include "shared/updates/Version.h"
#include <array>
#include <memory>
#include <map>

#if JucePlugin_Build_Standalone
 #include <juce_audio_utils/juce_audio_utils.h>
 #include <juce_audio_plugin_client/juce_audio_plugin_client.h>
 #include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#endif

namespace
{
    // Every caption the update window shows, localised here because shared
    // code keeps no LocalisationManager of its own - the same shape as
    // UpdatePrompt's strings and ModuleScreenComponent's.
    UpdateWindow::Strings updateWindowStrings (const LocalisationManager& loc)
    {
        UpdateWindow::Strings s;
        s.title          = loc.getText ("upd.title");
        s.body           = loc.getText ("upd.body");
        s.installedHere  = loc.getText ("upd.installedHere");
        s.nothingFound   = loc.getText ("upd.nothingFound");
        s.noAsset        = loc.getText ("upd.noAsset");
        s.install        = loc.getText ("upd.install");
        s.later          = loc.getText ("upd.later");
        s.cancel         = loc.getText ("upd.cancel");
        s.openPage       = loc.getText ("upd.openPage");
        s.downloading    = loc.getText ("upd.downloading");
        s.opening        = loc.getText ("upd.opening");
        s.failed         = loc.getText ("upd.failed");
        s.finishedPlugin = loc.getText ("upd.finishedPlugin");
        s.finishedApp    = loc.getText ("upd.finishedApp");
        s.versionUnknown = loc.getText ("upd.versionUnknown");
        return s;
    }
}

namespace
{
}

namespace
{
    // The key the light/dark choice is stored under, in the same shared
    // "abcTrain" PropertiesFile the language preference already uses.
    constexpr const char* themeModeKey = "themeMode";
    // The window's last size in screen points (ADR 042) - not a scale: the
    // scale follows from the size.
    constexpr const char* windowWidthKey = "windowWidth";
    constexpr const char* windowHeightKey = "windowHeight";
    constexpr const char* outputGainKey = "outputGainDb";
    // Not "have you seen the welcome screen" any more - that shows every
    // launch now, by request. This only remembers whether the walkthrough
    // has been offered, which is a question worth asking exactly once.
    constexpr const char* tourOfferedKey = "tourOffered";

    // Whether the one support ask has already happened. Not "how many
    // times" - there is only ever one.
    constexpr const char* supportAskedKey = "supportAsked";

    // Five hours inside exercises. Chosen because it is long enough that
    // the product has demonstrably given the person something, which is
    // the only condition under which asking is reasonable.
    constexpr int secondsBeforeSupportAsk = 5 * 60 * 60;

    // Maps each game's English getName()/getInstructions() text to its
    // i18n key, so the editor can show a localised name/instructions
    // without the Game interface itself (or any of the 9 game classes)
    // needing to know about LocalisationManager. A game not in this
    // table (e.g. a new one added later, before its i18n keys exist)
    // just falls back to its raw English text - see
    // translateGameName()/translateGameInstructions() below.
    struct GameI18nKeys
    {
        const char* englishName;
        const char* nameKey;
        const char* instructionsKey;
        const char* benefitKey;   // "what this training gives you"
    };

    const std::array<GameI18nKeys, 9> gameI18nKeys {{
        { "Guess the Band",             "game.eq.name",             "game.eq.instructions", "game.eq.benefit" },
        { "Guess the Compression",      "game.compression.name",    "game.compression.instructions", "game.compression.benefit" },
        { "Guess the Reverb",           "game.reverb.name",         "game.reverb.instructions", "game.reverb.benefit" },
        { "Guess the Pan Position",     "game.pan.name",            "game.pan.instructions", "game.pan.benefit" },
        { "Guess the Delay Time",       "game.delay.name",          "game.delay.instructions", "game.delay.benefit" },
        { "Guess the Distortion",       "game.distortion.name",     "game.distortion.instructions", "game.distortion.benefit" },
        { "Guess the Stereo Width",     "game.stereowidth.name",    "game.stereowidth.instructions", "game.stereowidth.benefit" },
        { "Guess the Gain Change",      "game.db.name",             "game.db.instructions", "game.db.benefit" },
        { "Name the Range",             "game.frequencyrange.name", "game.frequencyrange.instructions", "game.frequencyrange.benefit" }
    }};

    // A colour per exercise, so each training reads as its own room -
    // the thing the reference trainers get from a whole different
    // background per game. Grouped by category, so the four families stay
    // legible as families rather than nine unrelated hues.
    juce::Colour tintForGame (const juce::String& englishName)
    {
        using Family = AbcTrainTheme::Family;

        if (englishName == "Guess the Band" || englishName == "Name the Range")
            return AbcTrainTheme::accentFor (Family::frequency);

        if (englishName == "Guess the Compression" || englishName == "Guess the Gain Change")
            return AbcTrainTheme::accentFor (Family::dynamics);

        if (englishName == "Guess the Reverb" || englishName == "Guess the Pan Position"
            || englishName == "Guess the Delay Time" || englishName == "Guess the Stereo Width")
            return AbcTrainTheme::accentFor (Family::space);

        return AbcTrainTheme::accentFor (Family::character);
    }

    // Which skill each exercise builds. Grouping by this rather than by
    // registration order is the whole point of the home screen: nine flat
    // entries are a list, four labelled groups are a map of the subject.
    const char* categoryForGame (const juce::String& englishName)
    {
        if (englishName == "Guess the Band" || englishName == "Name the Range")
            return "home.category.frequency";

        if (englishName == "Guess the Compression" || englishName == "Guess the Gain Change")
            return "home.category.dynamics";

        if (englishName == "Guess the Reverb" || englishName == "Guess the Pan Position"
            || englishName == "Guess the Delay Time" || englishName == "Guess the Stereo Width")
            return "home.category.space";

        return "home.category.character";
    }

    // The A/B button captions. Each Game returns its own English pair (see
    // Game::getBeforeLabel); this maps them to i18n keys, the same shape
    // as translateGameName below - a game whose label isn't listed falls
    // back to its raw English, so adding one is never a crash.
    // One sentence per named alternative, saying what it sounds like.
    //
    // Keyed on the option's own English name rather than on (game, index),
    // so "Plate" is described once and every exercise that offers it gets
    // the same sentence - and adding an exercise that reuses a name needs
    // no edit here at all. A name with no entry falls through to nothing,
    // and the card simply draws without a description.
    juce::String describeChoice (const juce::String& englishName, const LocalisationManager& loc)
    {
        if (englishName.isEmpty())
            return {};

        auto key = englishName.toLowerCase().removeCharacters (" -/");
        key = "choice." + key;

        auto text = loc.getText (key);

        // getText returns the key itself when nothing is found, which is
        // the one thing that must never reach a card.
        return text == key ? juce::String() : text;
    }

    juce::String translateAbLabel (const juce::String& englishLabel, const LocalisationManager& loc)
    {
        static const std::array<std::pair<const char*, const char*>, 12> table {{
            { "A",            "ab.a" },
            { "B",            "ab.b" },
            { "EQ Off",       "ab.eqOff" },
            { "EQ On",        "ab.eqOn" },
            { "Comp Off",     "ab.compOff" },
            { "Comp On",      "ab.compOn" },
            { "Clean",        "ab.clean" },
            { "Driven",       "ab.driven" },
            { "Centred",      "ab.centred" },
            { "Panned",       "ab.panned" },
            { "Before Gain",  "ab.beforeGain" },
            { "After Gain",   "ab.afterGain" }
        }};

        for (const auto& entry : table)
            if (englishLabel == entry.first)
                return loc.getText (entry.second);

        if (englishLabel == "Flat")     return loc.getText ("ab.flat");
        if (englishLabel == "Filtered") return loc.getText ("ab.filtered");

        return englishLabel;
    }

    // The names a categorical game offers as answers.
    //
    // **Most of them deliberately have no key.** Room, Chamber, Hall,
    // Plate, Spring, the four distortion types and the seven frequency
    // ranges are the words printed on every real plugin and in every
    // manual - they are the vocabulary this exercise exists to teach.
    // Rendering "Plate" as "Пластина" teaches a word no plugin will ever
    // show you, which is the opposite of the point. A Russian engineer
    // says "поставь plate": the sentence is Russian, the term is not.
    //
    // What *is* translated is what this project invented for itself -
    // compression's Weak/Medium/Strong and the four width names appear on
    // no real control, so they are descriptions rather than terminology.
    // A label with no key falls through unchanged, which is also what a
    // future game gets for free.
    juce::String translateChoiceLabel (const juce::String& englishLabel, const LocalisationManager& loc)
    {
        // "choiceLabel.", not "choice.": describeChoice builds its keys as
        // "choice." + the lower-cased English name, so "choice.weak" was
        // *both* this label and that description - and the description
        // won. Every non-English build printed "A couple of dB of gain
        // reduction..." at 52px where the word "Weak" belonged.
        static const std::array<std::pair<const char*, const char*>, 7> table {{
            { "Weak",       "choiceLabel.weak" },
            { "Medium",     "choiceLabel.medium" },
            { "Strong",     "choiceLabel.strong" },
            { "Narrow",     "choiceLabel.narrow" },
            { "Normal",     "choiceLabel.normal" },
            { "Wide",       "choiceLabel.wide" },
            { "Extra Wide", "choiceLabel.extraWide" }
        }};

        for (const auto& entry : table)
            if (englishLabel == entry.first)
                return loc.getText (entry.second);

        return englishLabel;
    }

    // A decimal in the player's own convention - "0,35" in the languages
    // that write it that way. A threshold is a number people quote, and a
    // full stop in a Russian number reads as a typo.
    juce::String localDecimal (float value, int decimals, const LocalisationManager& loc)
    {
        auto text = juce::String (value, decimals);

        // Trailing zeros say nothing: 1.0 dB is 1 dB.
        if (text.containsChar ('.'))
            text = text.trimCharactersAtEnd ("0").trimCharactersAtEnd (".");

        const auto lang = loc.getCurrentLanguage();
        const auto dotLanguages = lang.startsWith ("en") || lang.startsWith ("ja")
                                  || lang.startsWith ("ko") || lang.startsWith ("zh");
        return dotLanguages ? text : text.replaceCharacter ('.', ',');
    }

    // A value the game wrote in English - "632 Hz", "1.4kHz", "-3.5 dB",
    // "120 ms" - in this language's units and decimal mark. The games
    // format their own axes (they own the mapping), so the translation
    // happens here, once, on the way to the screen.
    juce::String localiseValueText (const juce::String& english, const LocalisationManager& loc)
    {
        const auto unit = [&loc] (const char* key, const char* fallback)
        {
            const auto t = loc.getText (key);
            return t == key ? juce::String (fallback) : t;
        };

        const auto lang = loc.getCurrentLanguage();
        const auto dot = lang.startsWith ("en") || lang.startsWith ("ja")
                      || lang.startsWith ("ko") || lang.startsWith ("zh");

        juce::String out;
        const auto n = english.length();

        for (int i = 0; i < n; ++i)
        {
            const auto c = english[i];

            // A decimal point only between two digits: "L50" and "C" stay.
            if (c == '.' && ! dot && i > 0 && i + 1 < n
                && juce::CharacterFunctions::isDigit ((juce::juce_wchar) english[i - 1])
                && juce::CharacterFunctions::isDigit ((juce::juce_wchar) english[i + 1]))
            {
                out << ',';
                continue;
            }

            out << c;
        }

        // Longest first, and only whole unit tokens after a number.
        struct Swap { const char* en; const char* key; };
        static const Swap swaps[] = { { "kHz", "unit.kHz" }, { "Hz", "unit.Hz" },
                                      { "ms", "unit.ms" }, { "dB", "unit.dB" } };

        for (const auto& s : swaps)
        {
            const auto local = unit (s.key, s.en);

            if (local == s.en)
                continue;

            juce::String rebuilt;
            int from = 0;

            for (;;)
            {
                const auto at = out.indexOf (from, s.en);

                if (at < 0)
                    break;

                const juce::juce_wchar before = at > 0 ? out[at - 1] : (juce::juce_wchar) ' ';
                const auto afterIndex = at + (int) strlen (s.en);
                const juce::juce_wchar after = afterIndex < out.length() ? out[afterIndex] : (juce::juce_wchar) ' ';
                const auto numberBefore = juce::CharacterFunctions::isDigit (before) || before == ' ';
                const auto tokenEnds = ! juce::CharacterFunctions::isLetter (after);

                rebuilt << out.substring (from, at);

                if (numberBefore && tokenEnds && ! (juce::String (s.en) == "Hz" && at > 0 && out[at - 1] == 'k'))
                {
                    // "1.4kHz" reads better as "1,4 кГц" once it is Cyrillic.
                    if (juce::CharacterFunctions::isDigit (before))
                        rebuilt << ' ';

                    rebuilt << local;
                }
                else
                {
                    rebuilt << s.en;
                }

                from = afterIndex;
            }

            rebuilt << out.substring (from);
            out = rebuilt;
        }

        return out;
    }

    // What a level means in this exercise, as a sound engineer would say
    // it: "±0,35 oct", "±1,2 dB", or the closest pair the level can offer
    // (ADR 035). The number is the level; "level 7" is only its index.
    juce::String formatLevel (const Game& game, int level, const LocalisationManager& loc)
    {
        using Unit = Game::LevelMeaning::Unit;
        const auto meaning = game.describeLevel (level);

        switch (meaning.unit)
        {
            case Unit::octaves:
                return loc.getText ("unit.octaves", { { "v", localDecimal (meaning.tolerance, 2, loc) } });
            case Unit::decibels:
                return loc.getText ("unit.decibels", { { "v", localDecimal (meaning.tolerance, 1, loc) } });
            case Unit::percent:
                return loc.getText ("unit.percent", { { "v", juce::String (juce::roundToInt (meaning.tolerance)) } });
            case Unit::none:
            default:
                break;
        }

        if (meaning.closerA.isNotEmpty())
            return loc.getText ("unit.pair", { { "a", translateChoiceLabel (meaning.closerA, loc) },
                                               { "b", translateChoiceLabel (meaning.closerB, loc) } });

        return loc.getText ("ui.levelNumber", { { "level", juce::String (level) } });
    }

    // Five names for the ladder, two steps each, and every one of them a
    // description of what the player *can* do - there is no rung called
    // "beginner". The last is the top of this app's ladder, not a claim
    // about anybody's career.
    juce::String rankFor (int level, const LocalisationManager& loc)
    {
        const auto rung = juce::jlimit (1, 5, (juce::jlimit (1, 10, level) + 1) / 2);
        return loc.getText ("rank." + juce::String (rung));
    }

    // An achievement's name and description with its numbers filled in:
    // "300 rounds", "«Guess the Reverb»", "threshold ±0,35 oct in ...".
    // The rules are generated per exercise (Achievements.cpp), so the
    // wording has to be too.
    juce::String translateGameName (const juce::String& englishName, const LocalisationManager& loc);

    juce::String achievementText (const char* key, const Achievements::Definition& definition,
                                  GameManager& gameManager, const LocalisationManager& loc)
    {
        std::map<juce::String, juce::String> fields { { "n", juce::String (definition.threshold) } };

        if (definition.gameIndex >= 0 && definition.gameIndex < gameManager.getNumGames())
        {
            auto& game = gameManager.getGame (definition.gameIndex);
            fields["game"] = translateGameName (game.getName(), loc);
            fields["level"] = formatLevel (game, definition.threshold, loc);
        }

        return loc.getText (key, fields);
    }

    // The verdict line, composed here from localised parts instead of
    // shown as the game's own English getFeedbackText(). The game
    // supplies only what the editor cannot derive - a boost/cut
    // direction and a numbers-only detail (Game::getAnswerDirection/
    // getAnswerDetail); the winning name or value comes off the same
    // interface everything else already uses.
    juce::String localisedFeedback (Game& game, const LocalisationManager& loc)
    {
        const auto prefix = loc.getText (game.wasLastAnswerCorrect() ? "ui.fbCorrect" : "ui.fbWrong");

        auto answer = game.usesContinuousScale()
                        ? localiseValueText (game.formatNormalisedValue (game.getCorrectNormalised()), loc)
                        : translateChoiceLabel (game.getChoiceLabel (game.getCorrectChoiceIndex()), loc);

        const auto detail = localiseValueText (game.getAnswerDetail(), loc);
        const auto direction = game.getAnswerDirection();

        // With a direction, the number is the subject and the name is the
        // aside - "Boosted at 412 Hz (Bass)". Without one, the name leads
        // - "It was Strong (5:1 · -20 dB)".
        if (detail.isNotEmpty())
            answer = direction != 0 ? detail + " (" + answer + ")"
                                    : answer + " (" + detail + ")";

        const auto sentenceKey = direction > 0 ? "ui.fbItWasBoosted"
                               : direction < 0 ? "ui.fbItWasCut"
                                               : "ui.fbItWas";

        return prefix + " " + loc.getText (sentenceKey, { { "answer", answer } });
    }

    juce::String translateGameName (const juce::String& englishName, const LocalisationManager& loc)
    {
        for (const auto& entry : gameI18nKeys)
            if (englishName == entry.englishName)
                return loc.getText (entry.nameKey);
        return englishName;
    }

    juce::String translateGameInstructions (const juce::String& englishName, const juce::String& englishInstructions, const LocalisationManager& loc)
    {
        for (const auto& entry : gameI18nKeys)
            if (englishName == entry.englishName)
                return loc.getText (entry.instructionsKey);
        return englishInstructions;
    }

    // Empty for a game with no benefit string yet, rather than the raw key
    // - the picker card just leaves that line blank in that case, same
    // graceful-degradation shape as the other two lookups above.
    juce::String translateGameBenefit (const juce::String& englishName, const LocalisationManager& loc)
    {
        for (const auto& entry : gameI18nKeys)
            if (englishName == entry.englishName)
            {
                const auto text = loc.getText (entry.benefitKey);
                return text == entry.benefitKey ? juce::String() : text;
            }
        return {};
    }
}

EarTrainerEditor::EarTrainerEditor (EarTrainerProcessor& p)
    : AudioProcessorEditor (&p),
      localisationProperties (LocalisationManager::makeDefaultOptions()),
      localisation (localisationProperties),
      processor (p),
      trainingSounds (p)
{
    // Restore the persisted light/dark choice *before* the LookAndFeel
    // reads the palette, so the very first paint is already in the right
    // mode rather than flashing dark and correcting itself.
    AbcTrainTheme::setMode (localisationProperties.getValue (themeModeKey, "dark") == "light"
                                ? AbcTrainTheme::Mode::light
                                : AbcTrainTheme::Mode::dark);
    lookAndFeel.refreshFromTheme();

    // Restore the stored appearance before anything paints: a saved text
    // scale or wallpaper that only appeared after visiting Settings would
    // look like it had not been saved at all.
    AbcTrainLookAndFeel::setTextScale ((float) localisationProperties.getDoubleValue (
                                            SettingsScreenComponent::textScaleKey, 1.0));
    SettingsScreenComponent::applyStoredBackground (localisationProperties);
    SettingsScreenComponent::applyStoredTypeface (localisationProperties);

    setLookAndFeel (&lookAndFeel);

    // The title is drawn by paint() with letter-spacing rather than by a
    // Label, since JUCE offers no tracking control on Label - see
    // AbcTrainLookAndFeel::drawTrackedText.
    titleLabel.setFont (AbcTrainLookAndFeel::titleFont());
    titleLabel.setJustificationType (juce::Justification::centredLeft);
    titleLabel.setVisible (false);


    // Output level. The range stops at +6 rather than 0 because the games
    // deliberately run well below full scale to leave the treated side
    // headroom, so a laptop at low volume genuinely needs to go up.
    volumeSlider.setRange (EarTrainerProcessor::minOutputGainDb,
                            EarTrainerProcessor::maxOutputGainDb, 0.5);
    volumeSlider.setSkewFactorFromMidPoint (-12.0);
    volumeSlider.setDoubleClickReturnValue (true, 0.0);
    volumeSlider.setTooltip (localisation.getText ("ui.volume"));
    volumeSlider.onValueChange = [this] { applyVolumeFromSlider(); };
    addChildComponent (volumeSlider);   // hidden: see resized()

    // Not Icon::sound - that is the speaker already used two slots along
    // for "which sounds you train on", and two identical glyphs meaning
    // different things is the confusion this control was meant to end.
    // The level arrow reads as amount, and it is sitting against a
    // horizontal slider, which is itself the universal shape for volume.
    volumeIcon.setIcon (AppIcons::Icon::gain);
    volumeIcon.setIconColour (AbcTrainTheme::current().textDim);
    addAndMakeVisible (volumeIcon);


    // Added before the training children and every overlay, so it sits
    // behind all of them: the rail is the floor of the window, not a
    // thing that covers other things.
    topNav.onItemChosen = [this] (TopNavComponent::Item item)
    {
        // Exactly one of the three pages is ever visible, and picking any
        // tab closes the other two.
        //
        // They used to be shown and never hidden: each was a full-window
        // overlay with its own "Close", so the bar was underneath it and
        // the question could not come up. Now that they are pages under a
        // bar that stays live, leaving one visible would make the next tab
        // you press look broken - it would do its work behind a page still
        // covering the content.
        const auto onStudio       = (item == TopNavComponent::Item::studio);
        const auto onAchievements = (item == TopNavComponent::Item::achievements);
        const auto onSounds       = (item == TopNavComponent::Item::sounds);
        const auto onSettings     = (item == TopNavComponent::Item::settings);
        const auto onLive         = (item == TopNavComponent::Item::live);
        const auto onProfile      = (item == TopNavComponent::Item::profile);

        // The hearing test is a page of Settings: any tab leaves it, and
        // leaving stops the tone.
        hearingTestScreen.abort();
        hearingTestScreen.setVisible (false);

        liveScreen.setVisible (onLive);
        profileScreen.setVisible (onProfile);

        if (onProfile)
        {
            refreshProfile();
            profileScreen.showSupportPage (false);
            profileScreen.toFront (false);
            refreshMyRatings();
        }

        if (onLive)
            liveScreen.toFront (false);

        achievementsScreen.setVisible (onAchievements);
        trainingSounds.setVisible (onSounds);
        settingsScreen.setVisible (onSettings);
        studioScreen.setVisible (onStudio);

        // The Studio makes sound, so leaving it has to stop it - not just
        // hide it. Opening it starts the chosen processor.
        if (onStudio)
        {
            studioScreen.open();
            studioScreen.toFront (false);
        }
        else
        {
            studioScreen.close();
        }

        if (onAchievements)
            showAchievementsScreen();

        if (onSounds)
        {
            trainingSounds.refresh();
            trainingSounds.toFront (false);
        }

        if (onSettings)
        {
            settingsScreen.toFront (false);
            settingsScreen.refresh();
        }

        if (item == TopNavComponent::Item::trainings)
            showScreen (Screen::home);
        else
            hideContentUnderNavPage();

        refreshRailStatus();
        resized();
        repaint();
    };
    // Named so tools/ClickMap can see it: it handles its own mouse rather
    // than holding Buttons, and an unnamed component that answers clicks
    // is invisible to a check that only knows about widgets.
    topNav.setComponentID ("topNav");
    // Its background runs on under the home indicator (or the notch, on
    // its side) so the two read as one strip; the tabs themselves stay in
    // the safe area. tools/ClickMap checks everything else against it.
    topNav.getProperties().set ("extendsUnderSystemBars", true);
    addAndMakeVisible (topNav);

    // Behind every other child. The rail is added late in this
    // constructor - after the theme button, the volume slider and the rest
    // were already added - and a later child paints over an earlier one,
    // so without this the rail's own background covered the very controls
    // it is supposed to be holding. Found by rendering it: the update
    // button was there and the theme toggle beside it was not, because one
    // was added after the rail and one before.
    topNav.toBack();

    addAndMakeVisible (gameIcon);

    auto& gameManager = processor.getGameManager();

    currentGameLabel.setJustificationType (juce::Justification::centredLeft);
    // The exercise's name is the title of this screen now that the app's
    // own name lives in the bar above, so it is sized like one.
    currentGameLabel.setFont (AbcTrainLookAndFeel::titleFont());
    addAndMakeVisible (currentGameLabel);


    homeScreen.onGameChosen = [this] (int index)
    {
        auto& gm = processor.getGameManager();

        if (index != gm.getActiveGameIndex())
        {
            gm.getActiveGame().removeChangeListener (this);
            gm.setActiveGameIndex (index);
            gm.getActiveGame().addChangeListener (this);
            rebuildChoiceSlider();
        }

        // The mode belongs to the exercise, not to the app. Restore what
        // this one was last left in before starting anything - otherwise a
        // Blitz you ran somewhere else follows you here and you get a
        // 3-2-1 into a timed run on a skill you have only ever practised.
        applyStoredModeForGame (index);

        // Picking a training asks one thing first: which mode, this time
        // (ADR 061) - with last time's already chosen, so it is one tap
        // when nothing changes. Start goes through the countdown path.
        openStartSheet (index);
    };

    homeScreen.onFavouriteToggled = [this] (int index, bool shouldBeFavourite)
    {
        processor.getProgressManager().setFavouriteGame (index, shouldBeFavourite);
        rebuildHomeSections();
    };

    supportScreen.onDismissed = [this]
    {
        localisationProperties.setValue (tourOfferedKey, true);
        localisationProperties.saveIfNeeded();
        showScreen (Screen::home);
    };

    supportScreen.onTourRequested = [this]
    {
        localisationProperties.setValue (tourOfferedKey, true);
        localisationProperties.saveIfNeeded();
        startTour();
    };
    addChildComponent (supportScreen);

    // No Viewport any more: the grid is sized to fit whatever room there
    // is, so there is nothing left to scroll.
    addAndMakeVisible (homeScreen);

    // Left, like every other line on this screen. A centred paragraph in
    // a left-aligned layout reads as a different document.
    instructionLabel.setJustificationType (juce::Justification::topLeft);
    addAndMakeVisible (instructionLabel);


    restartButton.onClick = [this] { beginRunWithCountdown(); };
    addChildComponent (restartButton);

    // The run HUD lives in the control row; the countdown sits over the
    // answer section (added later than the slider, so it paints above the
    // thing it is covering, but before the results/toast overlays, which
    // must stay on top of everything).
    addChildComponent (runHud);
    addChildComponent (battleStrip);
    addChildComponent (runCountdown);

    // The way out of a live run.
    //
    // Hiding the mode pills during a run was right - a run you can
    // silently re-mode halfway through is a setting, not a run - but it
    // left Home as the only exit, and Home leaves the exercise entirely.
    // Somebody two minutes into a Blitz who just wants to stop is not
    // asking to leave the exercise. Ending the run shows the results,
    // which is also where "again" lives.
    endRunButton.onClick = [this]
    {
        ++pendingAdvanceId;
        runCountdown.cancel();

        const auto score = session.getRunScore();
        session.endRun();
        runStarted = false;

        showRunResults (score);
        refreshRunStatus();
        refreshFromGameState();
        resized();
    };
    addChildComponent (endRunButton);

    beforeButton.onClick = [this] { setPlayProcessed (false); };
    afterButton.onClick = [this] { setPlayProcessed (true); };
    beforeButton.setClickingTogglesState (false);
    afterButton.setClickingTogglesState (false);
    addAndMakeVisible (beforeButton);
    addAndMakeVisible (afterButton);

    // ...which is only reachable if the editor can hold focus.
    setWantsKeyboardFocus (true);

    hintButton.onClick = [this] { requestHint(); };
    addAndMakeVisible (hintButton);

    // The price stays as text beside the icon: an icon alone cannot say
    // "this costs you a life", and a cost you discover after paying is
    // exactly the thing decisions/014 was written about.

    processor.setVectorscope (&vectorscope);
    processor.setSpectrumAnalyzer (&hintSpectrum);
    processor.setWaveformDisplay (&hintWaveform);
    addChildComponent (vectorscope);
    addChildComponent (hintSpectrum);
    addChildComponent (hintWaveform);
    addChildComponent (hintEcho);
    addChildComponent (hintPlaceholder);
    hintPlaceholder.toBack();

    // On the page, not in wells: the hint shares the answer section and
    // the page may be the player's own picture (see resized()).
    vectorscope.setBackdropVisible (false);
    hintSpectrum.setBackdropVisible (false);
    hintSpectrum.setAutoRange (true);
    hintWaveform.setBackdropVisible (false);
    hintEcho.setBackdropVisible (false);

    // Three pills, always all visible. setClickingTogglesState makes JUCE
    // draw the active one with buttonOnColourId, which the shared theme
    // already fills - so "which mode am I in" is answered by looking,
    // never by opening anything.
    {
        auto index = 1;

        for (auto* button : { &practiceButton, (juce::TextButton*) &survivalButton, (juce::TextButton*) &blitzButton })
        {
            button->setClickingTogglesState (true);
            button->setRadioGroupId (modeRadioGroup);
            button->setConnectedEdges (index == 1 ? juce::Button::ConnectedOnRight
                                                  : (index == 3 ? juce::Button::ConnectedOnLeft
                                                                : juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight));
            button->onClick = [this] { modeSelected(); };
            addAndMakeVisible (button);
            ++index;
        }

        practiceButton.setToggleState (true, juce::dontSendNotification);
    }

    runStatusLabel.setJustificationType (juce::Justification::centredRight);
    runStatusLabel.setFont (AbcTrainLookAndFeel::monoFont());
    addAndMakeVisible (runStatusLabel);

    session.onRunEnded = [this] (int finalScore)
    {
        auto& progress = processor.getProgressManager();
        const auto gameIndex = processor.getGameManager().getActiveGameIndex();

        // The record is read *before* it is updated, so the results screen
        // can say "personal best" rather than comparing a number against
        // itself.
        const auto previousBest = session.getMode() == SessionManager::Mode::survival ? progress.getStatsForGame (gameIndex).bestSurvivalScore
                                : session.getMode() == SessionManager::Mode::blitz    ? progress.getStatsForGame (gameIndex).bestBlitzScore
                                                                                      : session.getOpponentScore();

        if (session.getMode() == SessionManager::Mode::survival)
            progress.recordSurvivalScore (gameIndex, finalScore);
        else if (session.getMode() == SessionManager::Mode::blitz)
            progress.recordBlitzScore (gameIndex, finalScore);

        pendingPreviousBest = previousBest;
        showRunResults (finalScore);
    };

    // 1 Hz is all the Blitz clock needs, and it's the only thing on this
    // timer - no reason to run the whole editor at animation rate.
    // Absolutely last, so it covers every other overlay. An update is the
    // one thing that should never be behind something else.
    addChildComponent (updateWindow);
    updateWindow.onClosed = [this] { resized(); repaint(); };

    startTimerHz (1);

    if (std::getenv ("ABC_TOUCH_LOG") != nullptr)
    {
        static TouchLog touchLog;
        juce::Desktop::getInstance().addGlobalMouseListener (&touchLog);
    }

    // And soon after the window appears, not a whole second later: see
    // relayoutIfSafeAreaChanged.
    for (const auto delayMs : { 100, 600 })
        juce::Timer::callAfterDelay (delayMs, [safe = juce::Component::SafePointer<EarTrainerEditor> (this)]
        {
            if (safe != nullptr)
                safe->relayoutIfSafeAreaChanged();
        });

    scoreLabel.setJustificationType (juce::Justification::centredLeft);
    scoreLabel.setFont (AbcTrainLookAndFeel::monoFont().withHeight (12.0f));
    scoreLabel.setMinimumHorizontalScale (1.0f);

    levelProgressLabel.setJustificationType (juce::Justification::centredRight);
    // The threshold is the number this screen is about now (ADR 035), so
    // it is set at heading size, not as a caption in the corner.
    levelProgressLabel.setFont (AbcTrainLookAndFeel::headingFont());
    addAndMakeVisible (levelProgressLabel);
    addAndMakeVisible (scoreLabel);

    feedbackLabel.setJustificationType (juce::Justification::centred);
    feedbackLabel.setFont (AbcTrainLookAndFeel::headingFont());
    addAndMakeVisible (feedbackLabel);




    streakLabel.setJustificationType (juce::Justification::centredRight);
    streakLabel.setFont (AbcTrainLookAndFeel::monoFont());
    // Not added to the editor: it is now the source of the banner's
    // localised streak string, not a widget of its own.
    addChildComponent (focusBand);

    continueButton.onClick = [this]
    {
        // Whatever today's challenge is about. It is the one button on the
        // home screen that does not need you to have decided anything, so
        // it goes through the same path a click on that exercise's card
        // would - including restoring the mode that exercise was last left
        // in, which is the whole reason not to reimplement it here.
        if (homeScreen.onGameChosen != nullptr)
            homeScreen.onGameChosen (processor.getProgressManager().getDailyChallengeGameIndex());
    };
    AbcTrainLookAndFeel::makePrimary (continueButton);
    addChildComponent (continueButton);
    donateLink.setJustificationType (juce::Justification::centredRight);
    // The footer link opens the support page now (ADR 061), which says
    // what the money is for before asking for any.
    donateLink.setURL ({});
    donateLink.onClick = [this] { openSupportPage(); };
    addChildComponent (donateLink);

    dailyChallengeLabel.setJustificationType (juce::Justification::centredLeft);



    // Earning one is the only thing that puts it on screen, and only for
    // as long as it takes to read - the training screen has no permanent
    // progress furniture any more.
    processor.getProgressManager().onAchievementEarned =
        [safeThis = juce::Component::SafePointer<EarTrainerEditor> (this)] (const juce::String& id)
        {
            if (safeThis != nullptr)
                safeThis->showAchievementToast (id);
        };

    // The moment of answer (ADR 029, stage 2): what it earned, whether the
    // promotion test moved, whether a level was taken. Same SafePointer
    // shape as the achievement callback above, for the same reason.
    processor.getProgressManager().onAnswerScored =
        [safeThis = juce::Component::SafePointer<EarTrainerEditor> (this)]
        (int scoredGameIndex, const ProgressManager::AnswerOutcome& outcome)
        {
            if (safeThis != nullptr)
                safeThis->handleAnswerScored (scoredGameIndex, outcome);
        };

    addChildComponent (pointsFlyup);
    addChildComponent (promotionPips);

    instructionsButton.onClick = [this]
    {
        // The exercise's paragraph, in a callout under "?": read it when
        // you want it, and the screen does not move (2026-10-24).
        struct Callout : public juce::Component
        {
            juce::String text;
            void paint (juce::Graphics& g) override
            {
                g.setColour (AbcTrainTheme::current().text);
                g.setFont (AbcTrainLookAndFeel::bodyFont());
                AbcTrainLookAndFeel::fitLines (g, text, getLocalBounds().reduced (6), juce::Justification::topLeft, 8, 1.0f);
            }
        };

        auto callout = std::make_unique<Callout>();
        callout->text = instructionLabel.getText();
        const auto lines = juce::jlimit (2, 8, callout->text.length() / 52 + 1);
        callout->setSize (440, lines * 22 + 16);
        juce::CallOutBox::launchAsynchronously (std::move (callout), instructionsButton.getScreenBounds(), nullptr);
    };
    addChildComponent (instructionsButton);

    gameManager.getActiveGame().addChangeListener (this);
    processor.getProgressManager().addChangeListener (this);
    localisation.addChangeListener (this);



    soundkorbLink.setFont (AbcTrainLookAndFeel::monoFont().withHeight (13.0f), false,
                            juce::Justification::centredRight);
    addAndMakeVisible (soundkorbLink);

    choiceSlider.onChoiceSelected = [this] (int choiceIndex) { choiceButtonClicked (choiceIndex); };

    choiceSlider.onContinuousChoice = [this] (float normalised)
    {
        if (! session.isRunActive())
            return;

        auto& game = processor.getGameManager().getActiveGame();
        game.submitNormalisedAnswer (normalised);
        afterAnswer (game.wasLastAnswerCorrect());
    };
    addAndMakeVisible (choiceSlider);

    // Added last so it paints on top of every other child, same as
    // shared/LessonController's integration in the Learner editors - JUCE
    // paints child components in the order they were added, and this
    // overlay needs to cover the choice slider/instructions/etc. whenever
    // it's shown. A real bug, found by actually running the app: adding
    // this earlier (before choiceSlider) left the slider painting on top
    // of the "closed" overlay instead of the other way around.

    settingsScreen.onClosed = [this] { resized(); repaint(); };
    settingsScreen.onSettingsChanged = [this]
    {
        applyWindowPrefs();
        // A text-scale change alters how much room every label needs, so
        // the layout has to be redone rather than merely repainted.
        resized();
        repaint();
    };
    settingsScreen.onTrainerSettingsChanged = [this] { applyTrainerSettings(); };

    // What the top bar's right corner used to hold (ADR 042).
    settingsScreen.onThemeChosen = [this] (bool dark)
    {
        setThemeMode (dark ? AbcTrainTheme::Mode::dark : AbcTrainTheme::Mode::light);
    };
    settingsScreen.onLanguageChosen = [this] (juce::String code) { chooseLanguage (code); };
    settingsScreen.onCheckForUpdates = [this] { checkForUpdates (false); };

   #if JucePlugin_Build_Standalone
    // The audio device used to be behind JUCE's "Options" button in the
    // drawn title bar, which the native one does not have.
    settingsScreen.onAudioDevice = []
    {
        if (auto* holder = juce::StandalonePluginHolder::getInstance())
            holder->showAudioSettingsDialog();
    };
   #endif

    // The foot of the settings page: where the sound goes, at what rate
    // and buffer, and the latency that buffer costs.
    settingsScreen.outputSummary = [this]
    {
        juce::String device;
       #if JucePlugin_Build_Standalone
        if (auto* holder = juce::StandalonePluginHolder::getInstance())
            if (auto* d = holder->deviceManager.getCurrentAudioDevice())
                device = d->getName();
       #endif
        const auto rate = processor.getSampleRate();
        const auto block = processor.getBlockSize();

        if (rate <= 0.0)
            return localisation.getText ("set.footer.noOutput");

        return localisation.getText ("set.footer.output", { { "device", device.isNotEmpty() ? device : juce::String ("-") } })
             + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (rate / 1000.0, 1) + " kHz"
             + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (block) + " smp"
             + juce::String::fromUTF8 (" \xc2\xb7 ") + juce::String (1000.0 * block / rate, 1) + " ms";
    };

    settingsScreen.onCalibrationNoise = [this] (bool play) { processor.setCalibrationNoise (play); };
    settingsScreen.onAddExposure = [this] (double hours, double levelDbA)
    {
        hearingGuard.addExposure (hours, levelDbA, HearingGuard::dayNumber (juce::Time::getCurrentTime()));
        refreshHearingIndicator();
    };
    settingsScreen.soundCredits = [this]
    {
        const auto credits = processor.getGameManager().getReferenceAudioLibrary().getCredits();

        juce::String text;
        text << AbcTrainLookAndFeel::toCaps (localisation.getText ("ui.credits")) << "\n"
             << localisation.getText ("ui.creditsIntro") << "\n\n";

        for (const auto& c : credits)
        {
            text << c.author;
            if (c.title.isNotEmpty()) text << " - " << c.title;
            text << "  ·  " << c.license;
            if (c.url.isNotEmpty()) text << "  ·  " << c.url;
            text << "\n";
        }

        return text;
    };
    settingsScreen.hearingStatus = [this]
    {
        const auto& config = hearingGuard.getConfig();

        if (! config.enabled)
            return localisation.getText ("hear.status.off");

        const auto minutes = juce::String (hearingGuard.continuousSeconds() / 60);

        if (! hearingGuard.isCalibrated())
            return localisation.getText ("hear.status.uncalibrated", { { "min", minutes } });

        const auto day = HearingGuard::dayNumber (juce::Time::getCurrentTime());
        const auto percent = juce::String (juce::roundToInt (hearingGuard.weeklyFraction (day) * 100.0));
        const auto level = hearingGuard.lastLevelDbA();

        auto text = localisation.getText ("hear.status.week", { { "pct", percent }, { "min", minutes } });

        // The level only while something is playing: "now - dB" said
        // nothing and looked broken.
        if (level > 0.0)
            text << " " << juce::String (juce::CharPointer_UTF8 ("\xc2\xb7")) << " "
                 << localisation.getText ("hear.status.now", { { "db", juce::String (juce::roundToInt (level)) } });

        return text;
    };
    addChildComponent (settingsScreen);
    addChildComponent (hearingTestScreen);

    settingsScreen.setHearingProfiles (&processor.getHearingProfiles());
    settingsScreen.onHearingTest = [this] { openHearingTest(); };
    settingsScreen.onHearingProfileChanged = [this] { processor.applyHearingProfile(); };
    addChildComponent (studioScreen);
    studioScreen.setRotatePromptAllowed (isPhone());
    studioScreen.onLessons = [this] { openLessons(); };
    addChildComponent (liveScreen);

    addChildComponent (profileScreen);
    profileScreen.onPeriodChosen = [this] (int period)
    {
        profilePeriod = period;
        refreshProfile();
    };
    profileScreen.onAchievements = [this]
    {
        if (topNav.onItemChosen != nullptr)
            topNav.onItemChosen (TopNavComponent::Item::achievements);
    };
    profileScreen.onSettings = [this]
    {
        if (topNav.onItemChosen != nullptr)
            topNav.onItemChosen (TopNavComponent::Item::settings);
    };
    profileScreen.onDonate = [] { juce::URL ("https://www.donationalerts.com/r/bogdankorablev").launchInDefaultBrowser(); };
    profileScreen.onFreeItem = [this] (int index)
    {
        // Star on GitHub, tell a friend (the site's address, copied),
        // write what to improve.
        if (index == 0)
            juce::URL ("https://github.com/bogggare567/abcTrain").launchInDefaultBrowser();
        else if (index == 1)
        {
            juce::SystemClipboard::copyTextToClipboard ("https://soundkorb.ru");
            achievementToast.show (localisation.getText ("support.copied"), "soundkorb.ru");
            achievementToast.toFront (false);
        }
        else
            SettingsScreenComponent::feedbackUrl (CurrentVersion::string,
                                                  juce::SystemStats::getOperatingSystemName()).launchInDefaultBrowser();
    };
    liveScreen.setAccount (&processor.getLiveAccount());
    createSeminarHost();
    liveScreen.onStartBotBattle = [this] (BotListener::Bot bot, int family) { startBotBattle (bot, family); };

    // A battle with a person (ADR 048).
    liveScreen.onFindOpponent = [this] (int family, bool casual)
    {
        static const char* families[] { "freq", "dyn", "space", "char" };
        onlineBattle.search (families[juce::jlimit (0, 3, family)], casual);
    };
    liveScreen.setBattleRecords (&battleRecords);
    liveScreen.gameNameOf = [this] (int index)
    {
        auto& gm = processor.getGameManager();
        return index >= 0 && index < gm.getNumGames() ? translateGameName (gm.getGame (index).getName(), localisation) : juce::String();
    };
    liveScreen.hotkeyLabel = [this] (const char* id) { return Hotkeys::Map::label (hotkeys.get (id, 0)); };
    liveScreen.onCancelSearch = [this] { onlineBattle.cancel(); };
    liveScreen.onAcceptMatch = [this] (bool yes) { onlineBattle.accept (yes); };
    liveScreen.onBattleTabShown = [this] { refreshMyRatings(); };
    onlineBattle.onChanged = [this] { handleOnlineBattle(); };

    // Live can be switched off in Settings (ADR 042's offline rule: off,
    // the app does not even know the server's address).
    topNav.setItemHidden (TopNavComponent::Item::live,
                          ! localisationProperties.getBoolValue (SettingsScreenComponent::liveTabKey, true));
    settingsScreen.onDailyMinutesChanged = [this] { refreshToday(); };
    // The next round is measured the new way; the one playing keeps its gain.
    settingsScreen.onLoudnessMatchChanged = [] (int choice) { GainMatch::mode = choice; };
    GainMatch::mode = localisationProperties.getIntValue (SettingsScreenComponent::loudnessMatchKey, 0);
    settingsScreen.onUiSoundsChanged = [this] (int choice)
    {
        auto& ui = processor.getUiSounds();
        ui.enabled = choice > 0;
        ui.levelDb = SettingsScreenComponent::uiSoundsDb (choice);
        if (choice > 0)
            ui.trigger (UiSounds::Event::wrong);     // so the level is heard
    };
    {
        const auto choice = localisationProperties.getIntValue (SettingsScreenComponent::uiSoundsKey, 2);
        processor.getUiSounds().enabled = choice > 0;
        processor.getUiSounds().levelDb = SettingsScreenComponent::uiSoundsDb (choice);
    }
    settingsScreen.onLiveTabChanged = [this] (bool on)
    {
        topNav.setItemHidden (TopNavComponent::Item::live, ! on);
    };
    settingsScreen.onSignIn = [this]
    {
        if (topNav.onItemChosen != nullptr)
            topNav.onItemChosen (TopNavComponent::Item::live);

        liveScreen.openSignIn();
    };

    settingsScreen.onSignOut = [this] { processor.getLiveAccount().signOut(); };
    settingsScreen.onSyncNow = [this] { processor.getLiveAccount().syncNow(); };
    settingsScreen.onSyncChanged = [this] (bool on) { processor.getLiveAccount().setSyncEnabled (on); };
    processor.getLiveAccount().onChanged = [this] { refreshAccountState(); };
    refreshAccountState();

    // The hearing strip. "Break" goes home, which is also what silences
    // the signal; "later" moves the reminder on by fifteen minutes.
    addChildComponent (hearingNotice);
    hearingNotice.onShown = [this] { resized(); };
    hearingNotice.onDismissed = [this] { resized(); };

    addChildComponent (trainingSounds);

    // Last of all, so it paints over the training screen and both
    // overlays. It never takes mouse events (see AchievementToast).
    runResults.onPlayAgain = [this]
    {
        runResults.setVisible (false);
        beginRunWithCountdown();
    };

    runResults.onGoHome = [this]
    {
        runResults.setVisible (false);
        showScreen (Screen::home);
    };

    runResults.onOpenCommunity = [] { CommunityLink::open(); };

    runResults.onModeChosen = [this] (int mode)
    {
        runResults.setVisible (false);

        // The pills follow, so the row still says which mode is live -
        // choosing here and leaving them stale would be two sources of
        // truth for one thing.
        practiceButton.setToggleState (mode == 0, juce::dontSendNotification);
        survivalButton.setToggleState (mode == 1, juce::dontSendNotification);
        blitzButton.setToggleState (mode == 2, juce::dontSendNotification);

        session.setMode (mode == 1 ? SessionManager::Mode::survival
                         : mode == 2 ? SessionManager::Mode::blitz
                                     : SessionManager::Mode::practice);
        beginRunWithCountdown();
    };

    addChildComponent (runResults);

    achievementsScreen.onClosed = [this] { resized(); repaint(); };
    addChildComponent (achievementsScreen);

    // Added after every other child: it dims the window and cuts a hole,
    // which only works if it is on top of what it is dimming.
    tour.onFinished = [this] { repaint(); };
    addChildComponent (tour);

    // Idle only counts while nothing is playing and no overlay is open -
    // otherwise it would appear over a round somebody is in the middle of.
    screensaver.isBusy = [this]
    {
        return processor.isSignalEnabled()
               || tour.isRunning()
               || trainingSounds.isVisible()
               || settingsScreen.isVisible()
               || hearingTestScreen.isVisible()
               || liveScreen.isVisible()
               || studioScreen.isOpen();
    };

    screensaver.onDismissed = [this] { repaint(); };
    screensaver.setIdleSeconds (localisationProperties.getIntValue (
        IdleScreensaver::idleSecondsKey, IdleScreensaver::defaultIdleSeconds));

    addChildComponent (screensaver);

    // A phone opens on the wordmark rather than on black (ADR 060); the
    // tools that render screens never see it.
    addChildComponent (splash);
    splash.setTexts ({ localisation.getText ("brand.a"), localisation.getText ("brand.b"), localisation.getText ("brand.c") },
                     localisation.getText ("splash.preparing"), localisation.getText ("ui.headphoneNotePhone"));
   #if JUCE_IOS || JUCE_ANDROID
    if (! WindowFit::fittingDisabled())
        splash.start();
   #endif

    // The start sheet, over everything but the splash (ADR 061).
    addChildComponent (startSheet);
    startSheet.onStart = [this] (int mode)
    {
        const auto index = processor.getGameManager().getActiveGameIndex();
        processor.getProgressManager().setPreferredModeForGame (index, mode);
        applyStoredModeForGame (index);

        showScreen (Screen::training);
        beginRunWithCountdown();

        // No hearing profile yet: offer the test, on a strip that leaves
        // the round alone (ADR 051).
        offerHearingTestIfDue();
    };
    startSheet.onLockedPressed = [this] (int)
    {
        achievementToast.show (
            localisation.getText ("ui.modesLockedCaption",
                                   { { "count", juce::String (ProgressManager::streakToUnlockModes) } }),
            localisation.getText ("ui.modesLockedTitle"));
        achievementToast.toFront (false);
    };
    startSheet.onSound = [this]
    {
        // The sound is chosen on its own page; the exercise stays the
        // active one, and the sheet comes back with the next tap on it.
        if (topNav.onItemChosen != nullptr)
            topNav.onItemChosen (TopNavComponent::Item::sounds);
    };

    // Answer (ADR 062): sends what the finger placed on the scale.
    answerButton.setComponentID ("training.answer");
    answerButton.onClick = [this] { choiceSlider.commitPendingAnswer(); };
    // Dimmed until something is placed: a filled button that does
    // nothing reads as broken.
    answerButton.setEnabled (false);
    answerButton.setDimmed (0.4f);
    AbcTrainLookAndFeel::makePrimary (answerButton);
    addChildComponent (answerButton);
    choiceSlider.onPendingChanged = [this] (bool placed)
    {
        answerButton.setEnabled (placed);
        answerButton.setDimmed (placed ? 1.0f : 0.4f);
    };
    choiceSlider.onStepCrossed = [this]
    {
        Haptics::tick (localisationProperties.getIntValue (SettingsScreenComponent::hapticsKey,
                                                           SettingsScreenComponent::hapticsDefault));
    };

    modeButton.setComponentID ("training.mode");
    modeButton.onClick = [this] { openStartSheet (processor.getGameManager().getActiveGameIndex()); };
    addChildComponent (modeButton);

    homeScreen.onBadgeStripClicked = [this] { showAchievementsScreen(); };

    addChildComponent (achievementToast);
    trainingSounds.onClosed = [this] { resized(); };

    // A window like any other (ADR 042): dragged by its edges, no corner
    // grip, no ceiling. The floor is the smallest layout the screens are
    // built for; in screen points it is lower still, because the scale
    // follows the window down to 0.8.
    setResizable (true, false);
    setResizeLimits (floorWidth, floorHeight, 16000, 16000);

    // Open at the size it was closed at, or - the first time - at most of
    // the screen it appears on. No fixed pixel size: the scale is derived
    // from whatever size that turns out to be.
    if (WindowFit::fittingDisabled())
    {
        setUiScale (1.0f);
        setSize (logicalWidth, logicalBaseHeight);
    }
    else
    {
        const auto area = WindowFit::usableArea();
        auto w = localisationProperties.getIntValue (windowWidthKey, 0);
        auto h = localisationProperties.getIntValue (windowHeightKey, 0);

        if (w <= 0 || h <= 0)
        {
            h = juce::roundToInt (area.getHeight() * 0.88);
            w = juce::jmin (juce::roundToInt (area.getWidth() * 0.88), juce::roundToInt (h * 1.5));
        }

       #if JUCE_IOS || JUCE_ANDROID
        // Always the whole screen: there is no window to remember the size
        // of, and 88% of a phone left black bars round the app.
        w = area.getWidth();
        h = area.getHeight();
       #endif

        w = juce::jlimit (juce::jmin (minLogicalWidth, area.getWidth()), juce::jmax (minLogicalWidth, area.getWidth()), w);
        h = juce::jlimit (juce::jmin (minLogicalHeight, area.getHeight()), juce::jmax (minLogicalHeight, area.getHeight()), h);

        const auto scale = scaleForWindow (w, h);
        setUiScale (scale);
        setSize (juce::jmax (floorWidth, juce::roundToInt ((float) w / scale)),
                 juce::jmax (floorHeight, juce::roundToInt ((float) h / scale)));
    }

    // Updates on their own, when the player left that on (ADR 042) - a
    // few seconds after launch, so the first screen is never waiting on
    // the network, and never in the tools that render screens.
    if (! WindowFit::fittingDisabled()
        && localisationProperties.getBoolValue (SettingsScreenComponent::autoUpdateKey, true))
    {
        juce::Component::SafePointer<EarTrainerEditor> safeThis (this);
        juce::Timer::callAfterDelay (4000, [safeThis]
        {
            if (safeThis != nullptr)
                safeThis->checkForUpdates (true);
        });
    }
    // Unity, always. The slider left the bar (ADR 035); a level saved by
    // it earlier must not keep the app quiet with no control left to undo
    // it.
    volumeSlider.setValue (0.0, juce::dontSendNotification);
    applyVolumeFromSlider();

    applyTheme();
    applyTrainerSettings();
    session.startRun();
    refreshHintButton();
    rebuildChoiceSlider();
    refreshFromGameState();
    refreshFromProgressState();
    refreshLocalisedText();

    // First launch gets the support screen once; after that, straight to
    // Home. Never mid-exercise.
    // Once on the first run, and once more after five hours of practice.
    // Not every launch.
    //
    // It used to open every time, on the reasoning that it is the front
    // door and costs one click to pass. The trouble is what the door is
    // asking for: the two prominent buttons are "support the project" and
    // "star it on GitHub", so the first thing anybody meets in a product
    // about listening is a request. Seen twice it is a request; seen two
    // hundred times it is furniture, and the genuinely useful line on that
    // screen - use headphones, laptop speakers hide both ends of the
    // spectrum - stops being read along with it.
    //
    // One ask, after the product has actually given somebody five hours of
    // something, works better for them and better for the person asking.
    const auto firstRun = ! localisationProperties.getBoolValue (tourOfferedKey, false);

    if (firstRun)
        supportScreen.setTourOffer (localisation.getText ("tour.offer"),
                                     localisation.getText ("tour.accept"),
                                     localisation.getText ("tour.decline"));

    showScreen (firstRun ? Screen::support : Screen::home);
}

LessonsPanel::Host EarTrainerEditor::makeLessonsHost()
{
    LessonsPanel::Host h;

    // A lesson turns a Studio plugin's knobs: the Studio comes up on that
    // plugin behind the window, playing, as if chosen by hand.
    h.showEffect = [this] (int effect) -> juce::AudioProcessor&
    {
        if (! studioScreen.isVisible())
            topNav.onItemChosen (TopNavComponent::Item::studio);
        studioScreen.select ((StudioScreenComponent::Effect) juce::jlimit (0, 2, effect));
        return processor.getStudioProcessor (juce::jlimit (0, 2, effect));
    };
    h.currentEditor = [this] { return studioScreen.getEditor(); };
    h.text = [this] (const juce::String& key) { return localisation.getText (key); };
    h.textWith = [this] (const juce::String& key, const std::map<juce::String, juce::String>& values)
    {
        return localisation.getText (key, values);
    };
    h.language = localisation.getCurrentLanguage();
    h.properties = &localisationProperties;
    h.lookAndFeel = &lookAndFeel;
    return h;
}

void EarTrainerEditor::openLessons()
{
    if (lessonsWindow == nullptr)
    {
        lessonsWindow = std::make_unique<LessonsWindow> (localisation.getText ("lessons.window"), makeLessonsHost());
        lessonsWindow->centreWithSize (1000, 660);
    }

    // Side by side, never on top of each other (the author, 2026-10-24:
    // "уроки и приложение на одном экране не помещаются"). A lesson turns
    // the Studio's knobs and the player watches them move, so the app keeps
    // the left of the screen and the lessons take a column on the right;
    // the app is narrowed only if the two do not fit as they are.
   #if ! JUCE_IOS
    if (auto* top = getTopLevelComponent(); top != nullptr && top != this)
        if (const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect (top->getScreenBounds()))
        {
            auto screen = display->userArea.reduced (6);
            const auto lessonsWidth = juce::jlimit (560, 820, screen.getWidth() * 2 / 5);
            auto column = screen.removeFromRight (lessonsWidth);
            lessonsWindow->setBounds (column);

            auto app = top->getBounds();
            if (app.getRight() > screen.getRight() || app.getX() < screen.getX())
            {
                app.setX (screen.getX());
                app.setWidth (juce::jmin (app.getWidth(), screen.getWidth() - 6));
                app.setY (juce::jlimit (screen.getY(), screen.getBottom() - juce::jmin (app.getHeight(), screen.getHeight()), app.getY()));
                app.setHeight (juce::jmin (app.getHeight(), screen.getHeight()));
                top->setBounds (app);
            }
        }
   #endif

    processor.getUiSounds().trigger (UiSounds::Event::open);
    lessonsWindow->setVisible (true);
    lessonsWindow->toFront (true);
}

void EarTrainerEditor::countPracticeSecond()
{
    // Only while a round is actually sounding. Time with the window open
    // is not time spent practising, and a plugin loaded in a project all
    // day has not earned the right to ask for anything.
    if (currentScreen != Screen::training || ! processor.isSignalEnabled())
        return;

    auto& progress = processor.getProgressManager();
    progress.addPracticeSecond();

    // The day's dose (t02): the bar counts minutes; the second the dose is
    // reached says so once - and says that more is optional, because
    // spaced short sessions teach more than one long one.
    {
        const auto goal = juce::jmax (1, localisationProperties.getIntValue (SettingsScreenComponent::dailyMinutesKey, 15)) * 60;
        const auto today = progress.getPracticeSecondsToday();
        if (today % 60 == 0)
            refreshToday();
        if (today == goal)
        {
            processor.getUiSounds().trigger (UiSounds::Event::achievement);
            achievementToast.show (localisation.getText ("dose.doneCaption"),
                                   localisation.getText ("dose.done", { { "n", juce::String (goal / 60) } }));
        }
    }

    if (progress.getPracticeSeconds() < secondsBeforeSupportAsk
        || localisationProperties.getBoolValue (supportAskedKey, false))
        return;

    // Never mid-round. The one moment this must not interrupt is the one
    // it would otherwise land in.
    if (session.isRunActive() && isRunHudActive())
        return;

    localisationProperties.setValue (supportAskedKey, true);
    localisationProperties.saveIfNeeded();
    showScreen (Screen::support);
}

void EarTrainerEditor::refreshToday()
{
    const auto goal = juce::jmax (1, localisationProperties.getIntValue (SettingsScreenComponent::dailyMinutesKey, 15));
    const auto minutes = processor.getProgressManager().getPracticeSecondsToday() / 60;
    topNav.setToday (minutes >= goal ? localisation.getText ("dose.todayDone", { { "n", juce::String (minutes) } })
                                     : localisation.getText ("dose.today", { { "n", juce::String (minutes) }, { "goal", juce::String (goal) } }));
}

void EarTrainerEditor::applyTheme()
{
    const auto& theme = AbcTrainTheme::current();

    // Widgets that set their own colours can't be reached by the
    // LookAndFeel's colour scheme, so they're refreshed here instead - and
    // every one of them now reads the palette rather than a literal, which
    // is what makes the light theme possible at all.
    instructionLabel.setColour (juce::Label::textColourId, theme.textDim);
    levelProgressLabel.setColour (juce::Label::textColourId, theme.text);
    scoreLabel.setColour (juce::Label::textColourId, theme.text);
    streakLabel.setColour (juce::Label::textColourId, theme.accentWarm);
    soundkorbLink.setColour (juce::HyperlinkButton::textColourId, theme.accent);
    donateLink.setColour (juce::HyperlinkButton::textColourId, theme.accentWarm);


    currentGameLabel.setColour (juce::Label::textColourId, theme.textBright);
    feedbackLabel.setColour (juce::Label::textColourId, theme.text);
    runStatusLabel.setColour (juce::Label::textColourId, theme.text);

    // These are re-coloured per answer/run/progress state, so let the
    // normal refresh paths reapply them from the new palette - including
    // refreshRunStatus, which was missing and left the lives/clock in the
    // previous theme's colour.
    refreshFromGameState();
    refreshFromProgressState();
    refreshRunStatus();
    refreshBeforeAfter();
    settingsScreen.refresh();
    hearingTestScreen.refreshText();

    repaint();
}

void EarTrainerEditor::setThemeMode (AbcTrainTheme::Mode newMode)
{
    if (newMode == AbcTrainTheme::getMode())
        return;

    AbcTrainTheme::setMode (newMode);
    localisationProperties.setValue (themeModeKey,
                                      newMode == AbcTrainTheme::Mode::light ? "light" : "dark");

    lookAndFeel.refreshFromTheme();
    applyTheme();

    // The LookAndFeel's colour scheme feeds widgets at paint time, so a
    // repaint of the whole tree is all that's needed - no rebuild.
    for (auto* child : getChildren())
        child->repaint();
}

void EarTrainerEditor::checkForUpdates (bool silent)
{
    // Every asked-for check ends in *some* visible outcome - "checking",
    // then the update window, "up to date" or "couldn't check" - because
    // checkForUpdatesAsync's callback never fires on failure (ADR 007) and
    // a button that does nothing reads as broken. The automatic one says
    // nothing unless there is something newer.
    juce::Component::SafePointer<EarTrainerEditor> safeThis (this);
    auto handled = std::make_shared<bool> (false);

    if (! silent)
        showUpdateOutcome (localisation.getText ("ui.checkingForUpdates"));

    // Captured now, not read inside the callbacks, which may run after the
    // editor is gone; safeThis guards every use of the editor itself.
    const auto upToDateText = localisation.getText ("ui.upToDate");
    const auto checkFailedText = localisation.getText ("ui.checkFailed");

    const auto channel = UpdateChecker::channelFor (CurrentVersion::string,
                                                    localisationProperties.getBoolValue (UpdateChecker::betaOptInKey, false));

    UpdateChecker::checkForUpdatesAsync (CurrentVersion::string, channel,
        [safeThis, handled, silent, upToDateText] (bool foundNewer, UpdateChecker::ReleaseInfo release)
    {
        if (safeThis == nullptr || *handled)
            return;
        *handled = true;

        if (! foundNewer)
        {
            if (! silent)
                safeThis->showUpdateOutcome (upToDateText);
            return;
        }

        safeThis->showUpdateOutcome ({});
        safeThis->updateWindow.setStrings (updateWindowStrings (safeThis->localisation));
        safeThis->updateWindow.show (release, juce::JUCEApplicationBase::isStandaloneApp());
    });

    // 6 s outlasts the network call's own 5 s timeout.
    juce::Timer::callAfterDelay (6000, [safeThis, handled, silent, checkFailedText]
    {
        if (safeThis == nullptr || *handled)
            return;
        *handled = true;

        if (! silent)
            safeThis->showUpdateOutcome (checkFailedText);
    });
}

void EarTrainerEditor::placeHelpButton (juce::Rectangle<int> slot)
{
    // Drawn 22 points square wherever it is; on a touch screen the part a
    // finger can hit grows to 44 around the same centre (tools/ClickMap
    // flagged the 22-point target on every phone size).
    const auto target = touchFirst() ? 44 : 22;
    instructionsButton.setVisualSize (22.0f);
    instructionsButton.setBounds (slot.withSizeKeepingCentre (target, target));
}

bool EarTrainerEditor::isPhone()
{
    // Pretending to be one: the snapshot tool's phone sizes.
    if (std::getenv ("SNAP_SAFE") != nullptr)
        return true;

   #if JUCE_IOS || JUCE_ANDROID
    if (const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
        return juce::jmin (display->totalArea.getWidth(), display->totalArea.getHeight()) < 600;
   #endif

    return false;
}

juce::BorderSize<int> EarTrainerEditor::safeInsets() const
{
    juce::BorderSize<int> physical;

   #if JUCE_IOS || JUCE_ANDROID
    if (const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
        physical = display->safeAreaInsets;
   #endif

    if (const auto* fake = std::getenv ("SNAP_SAFE"))
    {
        const auto v = juce::StringArray::fromTokens (fake, ",", "");

        if (v.size() == 4)
            physical = { v[0].getIntValue(), v[1].getIntValue(), v[2].getIntValue(), v[3].getIntValue() };
    }

    const auto scale = juce::jmax (0.1f, uiScale);
    const auto logical = [scale] (int points) { return (int) std::ceil ((float) points / scale); };
    return { logical (physical.getTop()), logical (physical.getLeft()),
             logical (physical.getBottom()), logical (physical.getRight()) };
}

float EarTrainerEditor::scaleForWindow (int physicalWidth, int physicalHeight) noexcept
{
    // The reference is a size between the layout's floor (940 x 620) and
    // the size it was drawn at (1180 x 880). Taking the smaller of the two
    // ratios means the layout always gets at least the reference in both
    // directions - the other one gets more room rather than stretched text.
    // So a wide window shows more, a big one shows everything bigger, and
    // nothing is ever squeezed below what the screens were built for.
   #if JUCE_IOS || JUCE_ANDROID
    // A phone's points are already sized for an eye at arm's length and a
    // finger: drawn 1:1, laid out compact (ADR 060). Scaling the desktop
    // design down to fit is what made every control too small to press.
    if (juce::jmin (physicalWidth, physicalHeight) < 600)
        return 1.0f;
   #endif

    constexpr float referenceWidth = 1100.0f, referenceHeight = 780.0f;
    const auto s = juce::jmin ((float) physicalWidth / referenceWidth,
                               (float) physicalHeight / referenceHeight);

    // Steps of 1/40, so a drag does not re-lay text out at every pixel.
    return juce::jlimit (0.8f, 2.4f, std::round (s * 40.0f) / 40.0f);
}

void EarTrainerEditor::adaptScaleToWindow()
{
    adaptPending = false;

    if (WindowFit::fittingDisabled() || getWidth() <= 0 || getHeight() <= 0)
        return;

    const auto physicalWidth = juce::roundToInt ((float) getWidth() * uiScale);
    const auto physicalHeight = juce::roundToInt ((float) getHeight() * uiScale);

    localisationProperties.setValue (windowWidthKey, physicalWidth);
    localisationProperties.setValue (windowHeightKey, physicalHeight);

    const auto wanted = scaleForWindow (physicalWidth, physicalHeight);

    if (std::abs (wanted - uiScale) < 0.005f)
        return;

    // Same size on screen, new scale: the logical size is what changes.
    setUiScale (wanted);
    setSize (juce::jmax (floorWidth, juce::roundToInt ((float) physicalWidth / wanted)),
             juce::jmax (floorHeight, juce::roundToInt ((float) physicalHeight / wanted)));
}

void EarTrainerEditor::parentHierarchyChanged()
{
    AudioProcessorEditor::parentHierarchyChanged();
    applyWindowPrefs();   // the window now exists: keep it on top if asked

    if (nativeWindowAdopted || WindowFit::fittingDisabled())
        return;

    juce::Component::SafePointer<EarTrainerEditor> safeThis (this);
    juce::MessageManager::callAsync ([safeThis]
    {
        if (safeThis != nullptr)
            safeThis->adoptNativeWindow();
    });
}

void EarTrainerEditor::adoptNativeWindow()
{
   #if JucePlugin_Build_Standalone && ! (JUCE_IOS || JUCE_ANDROID)
    if (nativeWindowAdopted)
        return;

    auto* window = findParentComponentOfClass<juce::DocumentWindow>();

    if (window == nullptr)
        return;

    nativeWindowAdopted = true;

    // JUCE's standalone window draws its own title bar - close and
    // minimise on the right, an "Options" button on the left - which on a
    // Mac looks like nothing else on the screen. The system's own bar has
    // the traffic lights where they belong, full-screen and the usual
    // edge resizing. The audio device the Options menu offered is on
    // Settings -> Hearing now.
    window->setUsingNativeTitleBar (true);
    window->setResizable (true, false);

    for (auto* child : window->getChildren())
        if (dynamic_cast<juce::Button*> (child) != nullptr)
            child->setVisible (false);
   #endif
}

EarTrainerEditor::~EarTrainerEditor()
{
    processor.getLiveAccount().onChanged = nullptr;

    // A seminar still open: close the room (phones get "connection lost",
    // not a server that half-answers) before the page that shows it goes.
    liveScreen.setSeminarHost (nullptr);
    if (seminarHost != nullptr)
        seminarHost->getRoom().close();

    // Silence, then deregister.
    //
    // This said `true`, which is the opposite of what closing a window
    // should do: shutting the editor in a host - or just minimising it -
    // destroys the editor, and the trainer was left generating noise into
    // the session with nothing left on screen to stop it. Reported as
    // "I minimise it in the DAW and it starts making noise", which is
    // precisely what it did.
    //
    // The deregistrations have to follow, and have to happen at all: the
    // audio thread writes into these every block and every one of them is
    // a member of this editor, so leaving one registered through teardown
    // is a use-after-free waiting for the next processBlock. The waveform
    // display was added for the per-exercise hint and missed here, which
    // was the same bug the comment above it already warned about.
    processor.setSignalEnabled (false);
    processor.setCalibrationNoise (false);
    processor.setHearingTest (false);
    processor.setVectorscope (nullptr);
    processor.setSpectrumAnalyzer (nullptr);
    processor.setWaveformDisplay (nullptr);

    processor.getGameManager().getActiveGame().removeChangeListener (this);
    processor.getProgressManager().removeChangeListener (this);
    localisation.removeChangeListener (this);
    setLookAndFeel (nullptr);
}

void EarTrainerEditor::paint (juce::Graphics& g)
{
    const auto& theme = AbcTrainTheme::current();

    // Each exercise gets its own room: the backdrop carries a hint of that
    // training's category colour while you're in it, and goes neutral on
    // the home screen where nine tints at once would be noise.
    backgroundCache.paint (
        g, getLocalBounds().toFloat(),
        currentScreen == Screen::training
            ? tintForGame (processor.getGameManager().getActiveGame().getName())
            : juce::Colours::transparentBlack);

    // Grouped sections behind the controls: related things now sit on a
    // shared surface with a caption, instead of floating loose on the
    // backdrop with only whitespace implying the grouping.
    if (currentScreen == Screen::training)
    {
        // No captioned rules. There were three - "EXERCISE", "YOUR ANSWER",
        // "WHAT THE SOUND LOOKS LIKE" - each a small-caps label with a
        // hairline running off to the right, and together they cut the
        // window into horizontal bands.
        //
        // Every reference worth copying groups with a *surface* and never
        // with a line: Baby Audio puts the group's name inside its own
        // rounded panel, Soundtoys puts controls on a physical plate,
        // FabFilter simply leaves space. A rule is what you reach for when
        // spacing has not been decided; three of them stacked down a
        // window is a form, not an instrument.
        //
        // The sections are still there - they are just separated by room
        // now, which is what the room was for.
    }

    // Two painted things on the training screen, both of which would be a
    // widget in a less careful codebase and are a rectangle here.
    if (currentScreen == Screen::training)
    {
        // The caption over the scale. It says what to *do*, not what the
        // thing is called, which is the difference between a label and an
        // instruction.
        // The caption over the scale ("two options, never a third", "drag
        // along the scale") is gone (the author, 2026-10-24): the scale says
        // it, and "?" has the paragraph.

        // How far into this exercise's level, as ten segments beside the
        // sentence that says the same thing in words. Ten, because the
        // sentence is already counting - "100 / 200" - and a smooth bar
        // beside a count is a picture of a different quantity.
        if (! levelProgressBarArea.isEmpty())
        {
            auto& progress = processor.getProgressManager();
            const auto index = processor.getGameManager().getActiveGameIndex();

            AbcTrainLookAndFeel::drawSegmentedBar (
                g, levelProgressBarArea.toFloat(), 10,
                progress.getLevelProgressForGame (index),
                tintForGame (processor.getGameManager().getActiveGame().getName()),
                // Outline, not divider. The training page carries a tint
                // of the exercise's family colour, and against that a
                // divider-coloured segment came out five values from the
                // background - drawn, and invisible. An empty segment has
                // to be *seen* to be empty; that is the whole difference
                // between "nothing yet" and "no bar here".
                theme.outline, 2.0f);
        }

        // A hairline over the control bar, and nothing else - no fill, no
        // panel. The bar is the bottom edge of the page rather than an
        // object resting on it.
        if (! controlBar.isEmpty())
        {
            g.setColour (theme.divider);
            g.fillRect (getLocalBounds().getX(), controlBar.getY() - AbcTrainTheme::Spacing::large,
                         getWidth(), 1);
        }
    }
}

void EarTrainerEditor::showUpdateOutcome (const juce::String& text)
{
    settingsScreen.setUpdateStatus (text);
}

void EarTrainerEditor::mouseMove (const juce::MouseEvent&)
{
    // The editor sees moves over its own background; child components eat
    // their own, which is why the screensaver also watches for a click and
    // a keypress. Between the three, anything a person does counts.
    screensaver.noteActivity();
}

bool EarTrainerEditor::keyPressed (const juce::KeyPress& key)
{
    screensaver.noteActivity();

    // Settings > Keys (Hotkeys). The Studio's own-plugin page first, when
    // it is in front; then the trainer's keys, which also run a battle
    // round (it is the trainer's own screen).
   #if JUCE_PLUGINHOST_VST3 || JUCE_PLUGINHOST_AU
    if (studioScreen.isVisible())
        if (auto* own = dynamic_cast<OwnPluginsPanel*> (studioScreen.getOwnPluginPanel()))
            if (own->isShowing())
                if (const auto id = hotkeys.actionFor (key, Hotkeys::Scope::studio); id.isNotEmpty())
                    return own->handleHotkey (id);
   #endif

    // The seminar's host screen: its own keys (a presenter's clicker sends
    // Page Down), whichever control has the focus.
    if (liveScreen.isShowing() && liveScreen.isHostingRoom())
        if (const auto id = hotkeys.actionFor (key, Hotkeys::Scope::seminar); id.isNotEmpty())
            if (liveScreen.runSeminarHotkey (id))
                return true;

    if (currentScreen == Screen::training && choiceSlider.isShowing())
        if (const auto id = hotkeys.actionFor (key, Hotkeys::Scope::training); id.isNotEmpty())
            return runTrainingHotkey (id);

    return false;
}

bool EarTrainerEditor::runTrainingHotkey (const juce::String& id)
{
    auto& game = processor.getGameManager().getActiveGame();
    const auto abShown = beforeButton.isVisible();

    if (id == "train.toggle" && abShown)  { setPlayProcessed (! game.isPlayingProcessed()); return true; }
    if (id == "train.a" && abShown)       { setPlayProcessed (false); return true; }
    if (id == "train.b" && abShown)       { setPlayProcessed (true); return true; }
    if (id == "train.left")               { choiceSlider.nudge (-1, false); return true; }
    if (id == "train.right")              { choiceSlider.nudge (1, false); return true; }
    if (id == "train.fineLeft")           { choiceSlider.nudge (-1, true); return true; }
    if (id == "train.fineRight")          { choiceSlider.nudge (1, true); return true; }
    if (id == "train.answer")             { choiceSlider.commitFromKeyboard(); return true; }

    if (id == "train.hint")
    {
        if (hintButton.isVisible() && hintButton.isEnabled())
            hintButton.triggerClick();
        return true;
    }

    if (id == "train.help")
    {
        if (instructionsButton.isVisible())
            instructionsButton.triggerClick();
        return true;
    }

    return false;
}

void EarTrainerEditor::resized()
{
    // The answer heading and the level bar are painted by the editor itself,
    // not by child components. A layout pass called from code (a round
    // starting, the hint appearing) moves children - which repaint their
    // own old and new places - but nothing repainted the old place of
    // these two, so the heading was left behind as a half-covered ghost
    // under the answer cards (the author's screenshot, 2026-09-24). Any of
    // them that moves repaints where it was and where it went.
    struct RepaintMovedRects
    {
        EarTrainerEditor& editor;
        const juce::Rectangle<int> heading = editor.answerHeadingRow, level = editor.levelProgressBarArea;

        ~RepaintMovedRects()
        {
            if (heading != editor.answerHeadingRow)
                editor.repaint (heading.getUnion (editor.answerHeadingRow));

            if (level != editor.levelProgressBarArea)
                editor.repaint (level.getUnion (editor.levelProgressBarArea));
        }
    } repaintMovedRects { *this };

    // The window was dragged: pick the scale for its new size once the
    // drag's own resize has finished, not in the middle of it.
    if (! adaptPending && ! WindowFit::fittingDisabled())
    {
        adaptPending = true;
        juce::Component::SafePointer<EarTrainerEditor> safeThis (this);
        juce::MessageManager::callAsync ([safeThis]
        {
            if (safeThis != nullptr)
                safeThis->adaptScaleToWindow();
        });
    }

    updateWindow.setBounds (safeBounds());

    // The welcome follows the window. It used to be sized only when shown,
    // so a window resized while it was up - or opened at one size and
    // fitted to the screen a moment later - drew it for the old size.
    supportScreen.setBounds (safeBounds());

    using namespace AbcTrainTheme;

    // Anything that changes the height while the hint is closed is a drag,
    // a scale change, or the initial size - all of them the height to come
    // back to when the hint closes again.
    if (! hintRevealed)
        heightWithoutHint = juce::jmax (minLogicalHeight, getHeight());

    // The home screen owns everything under the title row; the training
    // screen's own layout below only runs when it's the visible one.
    // Below the title row, above the footer link.
    // One line of context above the grid - the streak and today's
    // challenge. The level lives on each tile now, because that is where
    // it is actually true.
    // On a phone the page starts under the notch, not under a bar.
    const auto homeTop = (compactLayout() || sideways()) ? contentBounds().getY() + Spacing::medium
                                         : Spacing::large + 32 + Spacing::small;
    {
        const auto statusHeight = compactLayout() ? homeStatusHeightCompact : homeStatusHeight;
        auto statusRow = contentBounds().reduced (Spacing::large, 0)
                             .withTop (homeTop)
                             .withHeight (statusHeight);

        focusBand.setBounds (statusRow);
        continueButton.setBounds (focusBand.getActionSlot() + statusRow.getPosition());
    }

    homeScreen.setBounds (contentBounds()
                              .reduced (Spacing::large, 0)
                              .withTop (homeTop
                                         + (compactLayout() ? homeStatusHeightCompact : homeStatusHeight)
                                         + Spacing::small)
                              .withTrimmedBottom ((compactLayout() || sideways()) ? Spacing::small
                                                                  : Spacing::large + 30 + Spacing::small));

    // No title row any more. The app's name is the wordmark in the bar
    // above, and the *exercise*'s name is the first thing in the row
    // below - so the 60px this used to reserve was reserving it for a
    // third copy of one of those two.
    auto area = contentBounds().reduced (compactLayout() ? Spacing::medium : Spacing::large, Spacing::medium);

    // --- the tool bar, bottom left ---------------------------------------
    {
        // The bar is the window's top edge, edge to edge. Settings and
        // Training Sounds are tabs in it, so their buttons are gone rather
        // than hidden - two ways to reach one screen is two things to keep
        // in step.
        // On a phone the bar is the bottom edge, and its bounds run on
        // down through the home indicator's strip so the two read as one.
        const auto compact = compactLayout();
        const auto onItsSide = sideways();
        topNav.setCompact (compact || onItsSide, onItsSide, onItsSide ? safeInsets().getLeft() : 0);

        if (onItsSide)
        {
            // A phone on its side: the tabs as a column down the left edge,
            // running through the notch's strip so the two read as one.
            const auto insets = safeInsets();
            topNav.setBounds (getLocalBounds().removeFromLeft (railIsVisible() ? insets.getLeft() + TopNavComponent::railWidth
                                                                               : 0));
            hearingNotice.setBounds (safeBounds().withTrimmedLeft (railIsVisible() ? TopNavComponent::railWidth : 0)
                                                 .removeFromTop (HearingNotice::height));
        }
        else if (compact)
        {
            const auto insets = safeInsets();
            topNav.setBounds (getLocalBounds().withTrimmedLeft (insets.getLeft())
                                              .withTrimmedRight (insets.getRight())
                                              .removeFromBottom (railIsVisible() ? TopNavComponent::compactHeight
                                                                                    + insets.getBottom()
                                                                                 : 0));
            hearingNotice.setBounds (safeBounds().removeFromTop (HearingNotice::height));
        }
        else
        {
            const auto navHeight = railIsVisible() ? TopNavComponent::preferredHeight : 0;
            topNav.setBounds (safeBounds().removeFromTop (navHeight));
            hearingNotice.setBounds (safeBounds().withTrimmedTop (railIsVisible() ? navHeight : 0)
                                                 .removeFromTop (HearingNotice::height));
        }

        // Theme, updates and the output level live *on* the bar but stay
        // the editor's own widgets - see TopNavComponent for why moving
        // ownership was not worth it. Their slots come from the bar, so
        // its painted background and the controls on it cannot drift.
        volumeSlider.setBounds ({});
        volumeSlider.setVisible (false);
        volumeIcon.setBounds ({});   // the bar captions this itself


        // What is left in the content area: the two links, and nothing
        // else. Ten things became two.
        auto bar = contentBounds().reduced (Spacing::large)
                       .removeFromBottom (22);

        // A phone has no footer: the strip goes to the content, and the
        // site is one tap away in Settings > About (ADR 060). An iOS build
        // never shows the donation link at all - App Store rule 3.1.1.
       #if JUCE_IOS
        constexpr auto donationAllowed = false;
       #else
        constexpr auto donationAllowed = true;
       #endif

        if (compactLayout() || sideways())
        {
            soundkorbLink.setBounds ({});
            donateLink.setBounds ({});
        }
        else
        {
            soundkorbLink.setBounds (bar.removeFromRight (130).withSizeKeepingCentre (130, 18));
            bar.removeFromRight (Spacing::medium);
            donateLink.setBounds (donationAllowed ? bar.removeFromRight (150).withSizeKeepingCentre (150, 18)
                                                  : juce::Rectangle<int>());
        }
    }

    if (sideways())
        layoutTrainingSideways (area);
    else
        layoutTraining (area);
    collapseModePills();
    choiceSlider.setConfirmMode ((touchFirst() && (compactLayout() || sideways())) || answerByButton());

    // The strip beside the notch: only a phone held upright that has one
    // (an SE's 20-point status bar is no room for a clock).
    islandLeft = islandRight = {};
    if (compactLayout() && navPageOpen())
        promotionPips.setBounds ({});   // the round's squares stay with the round, not on the page over it
    else if (compactLayout() && currentScreen == Screen::training && safeInsets().getTop() >= 40)
    {
        auto strip = getLocalBounds().removeFromTop (safeInsets().getTop()).reduced (Spacing::large, 6);
        const auto island = juce::jmin (130, strip.getWidth() / 3);
        islandLeft = strip.removeFromLeft ((strip.getWidth() - island) / 2);
        islandRight = strip.removeFromRight (islandLeft.getWidth());

        if (isRunHudActive())
            runHud.setBounds (islandLeft.withSizeKeepingCentre (islandLeft.getWidth(), 30));
        promotionPips.setBounds (islandRight.removeFromRight (52).withSizeKeepingCentre (52, 30));
    }

    updateStatusBar();
    area.removeFromTop (Spacing::large);

    // The progress section used to live here - level, a bar, streak and
    // the daily challenge, on screen through every round. It has moved to
    // the home screen. A bar answers "how far to the next level", which is
    // a question about the app rather than about hearing, and a training
    // screen should hold the thing you are answering with and nothing
    // else. What replaces it *during* a run is a toast: nothing until you
    // earn something, then a moment of it. See decisions/024.
    progressSection = {};

    // Unconditional, same as shared/LessonController's integration in the
    // Learner editors - whether or not they're currently visible.
    //
    // The three reached from a tab get the area *under* the bar, and fill
    // it: they are places you navigate to, and the bar you navigated with
    // has to stay visible and clickable above them. Covering the whole
    // window made each one a dialogue with its own way out - which is why
    // every one of them used to need a "Close" button to undo a click on a
    // tab.
    trainingSounds.setBounds (contentBounds());
    profileScreen.setBounds (contentBounds());
    settingsScreen.setBounds (contentBounds());
    hearingTestScreen.setBounds (contentBounds());
    achievementsScreen.setBounds (contentBounds());
    studioScreen.setBounds (contentBounds());
    liveScreen.setBounds (contentBounds());

    // The run result still covers everything: it is not a destination, it
    // is what a finished run leaves on the screen.
    runResults.setBounds (safeBounds());
    tour.setBounds (safeBounds());
    screensaver.setBounds (getLocalBounds());
    splash.setBounds (getLocalBounds());
    startSheet.setBounds (safeBounds());

    if (startSheet.isVisible())
        startSheet.toFront (true);

    if (splash.isVisible())
        splash.toFront (false);

    achievementToast.setBounds (safeBounds().withTrimmedTop (Spacing::large + 34)
                                                 .withHeight (52)
                                                 .withSizeKeepingCentre (
                                                     juce::jmin (getWidth() - Spacing::large * 2, 360), 52)
                                                 .withY (Spacing::large + 34));
}

void EarTrainerEditor::layoutTraining (juce::Rectangle<int> area)
{
    using namespace AbcTrainTheme;
    const auto phone = compactLayout();

    // --- exercise section: which game, and what you're listening for ---
    // Collapses to just the name row once the exercise is familiar (see
    // shouldShowInstructions); the freed height flows to the answer
    // section below, which is the part that improves by being taller.
    // One height in every exercise: the name row (and on a phone the
    // level/HUD row under it). In a battle the players' strip adds its
    // own row - a battle is its own screen, steady through all its rounds.
    const auto stripHeight = battleStripShown()
                                 ? BattlePlayersStrip::preferredHeight ((int) battleStrip.getPlayers().size(), phone) + Spacing::small
                                 : 0;
    exerciseSection = area.removeFromTop (Spacing::large + 30 + Spacing::small
                                          + (phone ? 30 + Spacing::tight : 0) + stripHeight);
    {
        auto inner = exerciseSection;
        inner.removeFromTop (Spacing::large);   // clear the section heading

        // "Home" as a word, not a 28px house. A labelled button is the
        // one control on this screen a lost player is looking for, and an
        // icon they have to decode is exactly the wrong shape for that.
        auto gameRow = inner.removeFromTop (30);
        gameIcon.setBounds (gameRow.removeFromLeft (26).withSizeKeepingCentre (26, 26));
        gameRow.removeFromLeft (Spacing::small);
        placeHelpButton (gameRow.removeFromRight (24));
        gameRow.removeFromRight (Spacing::tight);

        // Lives and the clock live up here during a run, in the slot the
        // level readout uses the rest of the time.
        //
        // They used to sit in the control row *instead of* the mode pills,
        // which is what made a run feel like a trap: start Survival and the
        // three buttons you arrived by vanish, leaving one 74px "End run"
        // among six other controls. Status belongs beside the question;
        // the pills are navigation and should never disappear. And during
        // a run "how many lives are left" genuinely outranks "how far to
        // the next level".
        {
            auto slot = phone ? juce::Rectangle<int>() : gameRow.removeFromRight (360);

            if (phone)
            {
                currentGameLabel.setBounds (gameRow);
                inner.removeFromTop (Spacing::tight);
                gameRow = {};
                slot = inner.removeFromTop (30);
            }

            const auto running = isRunHudActive();
            // A battle shows two HP bars and a name: it takes the whole slot.
            const auto hudWidth = session.getMode() == SessionManager::Mode::duel ? 330 : 210;
            runHud.setBounds (running ? (phone ? slot.withWidth (juce::jmin (hudWidth, slot.getWidth()))
                                               : slot.withSizeKeepingCentre (hudWidth, 30))
                                      : juce::Rectangle<int>());

            // The bar takes the right end of the slot and the sentence the
            // rest, so "100 / 200 to level 3" has a picture of itself
            // beside it. Both go away during a run, where lives and a
            // clock matter more than distance to the next level.
            // The staircase's three squares at the right end, the
            // threshold they move beside them (ADR 035). Both stay during a
            // run: the staircase keeps climbing in Survival and Blitz too.
            levelProgressBarArea = {};
            promotionPips.setBounds (slot.removeFromRight (52));
            slot.removeFromRight (Spacing::small);
            levelProgressLabel.setBounds (running ? juce::Rectangle<int>() : slot);
        }

        if (! phone)
            currentGameLabel.setBounds (gameRow);

        inner.removeFromTop (Spacing::small);

        // In a battle the instruction's place holds the players instead:
        // same height, so the answer section below keeps its frame.
        instructionLabel.setBounds ({});
        battleStrip.setBounds (battleStripShown() ? inner.withHeight (juce::jmin (inner.getHeight(),
                                   BattlePlayersStrip::preferredHeight ((int) battleStrip.getPlayers().size(), phone)))
                                                  : juce::Rectangle<int>());
    }

    area.removeFromTop (Spacing::large);

    // --- the hint ---------------------------------------------------------
    //
    // It used to take a band from the top of the answer section, so buying
    // a hint pushed the heading, the A/B pair and the answers down the
    // screen - the author's word for it was "ужасно". Its place now is the
    // free band under the answers (laid out below, once the answers have
    // taken what they need), so a hint adds a picture without moving
    // anything you were already looking at.
    hintSection = {};
    hintPlaceholder.setVisible (false);

    {
        const auto showing = hintRevealed && ! hintNarrowsTheScale()
                                 && currentScreen == Screen::training;
        const auto view = activeHintView();

        vectorscope.setVisible (showing && view == Game::HintView::stereo);
        hintSpectrum.setVisible (showing && view == Game::HintView::spectrum);
        hintWaveform.setVisible (showing && view == Game::HintView::envelope);
        hintEcho.setVisible (showing && view == Game::HintView::reflections);
    }

    // --- answer section: feedback, the slider itself, score/new round ---
    // 20 heading + 24 feedback + 4 + 186 scale + 12 + 30 A/B + 8 + 34 row.
    // Everything left over goes here, floored at the height its own rows
    // need. This is the section that *should* grow: a taller answer scale is
    // a more precise answer scale, while a taller exercise heading is just a
    // heading with air above it.
    //
    // Floored rather than divided, because removeFromTop clamps instead of
    // overflowing - a floor below the content height does not warn, it
    // silently shrinks whatever is last inside (three times in this
    // codebase now).
    // Everything left over *except* the tool bar's strip along the bottom.
    // That bar is positioned from getLocalBounds() rather than from `area`,
    // so taking the full remaining height here put the mode pills straight
    // on top of it - visible the moment the window was rendered at any size
    // other than the one it was designed at, and invisible before that.
    // Matches the strip below exactly. It was 30 when that strip held six
    // icons; the icons went to the rail and the strip is 22 now, and a
    // reserve that no longer matches what it is reserving for is how the
    // soundkorb link ended up drawn across the hint button.
    // Matches the footer strip below exactly. It was 30 when that strip
    // held six icons; the icons went to the navigation bar and the strip
    // is 22 now, and a reserve that no longer matches what it is reserving
    // for is how the soundkorb link ended up drawn across the hint button.
    constexpr int toolBarReserve = 22 + Spacing::medium;

    // --- the control bar, along the bottom -------------------------------
    //
    // Everything about *how this round is being played*, on one line with
    // a hairline over it: the modes, the tally, the hint, and the action.
    // It is taken off the bottom before anything else is measured, so the
    // scale above can then have every pixel between - which is the whole
    // point of the rearrangement. Laying this out top-down with fixed
    // heights is what left a tall window with a strip of controls and a
    // field of nothing under it.
    // A phone has no footer under the bar, and the bar is two rows of
    // thumb-sized buttons: the modes across the width, then the tally and
    // the action.
    const auto barReserve = phone ? 0 : toolBarReserve;
    const auto confirm = touchFirst();

    // On a phone the whole bottom is the thumb's (ADR 062), the same three
    // rows in every exercise: A | B | the exercise's own action, then
    // Answer, then the mode, the tally and "again".
    const auto phoneBarHeight = 46 + 44 + (confirm ? 50 + Spacing::small : 0) + Spacing::small * 3;
    controlBar = area.removeFromBottom ((phone ? phoneBarHeight : controlBarHeight) + barReserve)
                     .withTrimmedBottom (barReserve);

    if (phone)
    {
        auto rows = controlBar.reduced (0, Spacing::small);
        layoutThumbRows (rows, 46, confirm ? 50 : 0, 44);
    }
    else
    {
        auto controlRow = controlBar.reduced (0, (controlBarHeight - 34) / 2);

        // Modes left, quiet: chosen once a session. The action right, where
        // the thing you press to move on belongs. Everything in between is
        // status.
        //
        // Each pill is measured from its own tracked capitals rather than
        // given a fixed width. A fixed 84 fits "PRACTICE" and clips
        // "ВЫЖИВАНИЕ" - which is not a Russian problem, it is what a fixed
        // width does to any language that is not the one it was measured
        // in, and this app ships twelve.
        for (auto* pill : { &practiceButton, (juce::TextButton*) &survivalButton, (juce::TextButton*) &blitzButton })
        {
            const auto width = (int) std::ceil (AbcTrainLookAndFeel::trackedTextWidth (
                                   AbcTrainLookAndFeel::toCaps (pill->getButtonText()),
                                   AbcTrainLookAndFeel::labelFont(), 1.4f)) + 34;

            pill->setBounds (controlRow.removeFromLeft (width)
                                 .withSizeKeepingCentre (width, 34));
            controlRow.removeFromLeft (Spacing::hairline);
        }

        controlRow.removeFromLeft (Spacing::large);

        // One slot, two tenants: the session tally when nothing is
        // running, the way out while something is.
        {
            auto slot = controlRow.removeFromLeft (110);
            const auto running = isRunHudActive();
            endRunButton.setBounds (running ? slot.withSizeKeepingCentre (100, 30)
                                            : juce::Rectangle<int>());
            scoreLabel.setBounds (running ? juce::Rectangle<int>() : slot);
        }

        // Only reserve width for the lives/clock readout when there is
        // one. In Practice there is nothing to report, and holding 86px
        // for an empty label is what pushed the other groups into each
        // other at the design width.
        runStatusLabel.setBounds (runStatusLabel.getText().isNotEmpty()
                                      ? controlRow.removeFromLeft (90)
                                      : juce::Rectangle<int>());

        // The action, on the right, as the one solid block on the screen.
        // Between rounds that is "new round"; there is only ever one of
        // them visible, so they share the slot rather than reserving two.
        {
            auto slot = controlRow.removeFromRight (168).withSizeKeepingCentre (168, 38);
            restartButton.setBounds (slot);
        }

        // The hint button moved up beside A/B (see the answer section).
    }

    // --- answer section: the caption, the A/B pair, and the scale -------
    //
    // Everything that is left, and that is deliberate: this is the control
    // the screen exists for. A taller scale is a more precise scale, and
    // nothing else here improves by being taller.
    answerSection = area;
    {
        auto inner = answerSection;

        // The heading row carries the A/B pair on its right.
        //
        // A/B used to sit on its own row under the scale and the mode
        // pills on another, which made five levels of importance on a
        // screen that should have four. Up here it is beside the sentence
        // that tells you what to do with the scale, which is when you
        // reach for it - and the row it vacated became scale.
        if (phone)
        {
            // Only the caption up here; A, B and the hint are in the
            // thumb's rows at the bottom.
            answerHeadingRow = {};   // no caption any more: the row went to the scale
        }
        else
        {
            auto headingRow = inner.removeFromTop (34);

            auto pair = headingRow.removeFromRight (
                juce::jmin (240, headingRow.getWidth() / 3)).withSizeKeepingCentre (
                    juce::jmin (240, headingRow.getWidth() / 3), 34);

            const auto half = (pair.getWidth() - Spacing::hairline) / 2;
            beforeButton.setBounds (pair.removeFromLeft (half));
            pair.removeFromLeft (Spacing::hairline);
            afterButton.setBounds (pair);

            // The hint beside the A/B pair, level with it (the author's
            // request): it is a way of listening to this round, like A/B,
            // not a way of playing the run like the mode pills it sat
            // among at the bottom.
            headingRow.removeFromRight (Spacing::medium);

            // "Answer" beside A/B when the player chose to answer by button
            // (Settings > Exercises): place the answer, listen again, send.
            if (answerByButton())
            {
                answerButton.setBounds (headingRow.removeFromRight (170).withSizeKeepingCentre (170, 34));
                headingRow.removeFromRight (Spacing::medium);
            }

            hintButton.setBounds (headingRow.removeFromRight (176).withSizeKeepingCentre (176, 34));
            headingRow.removeFromRight (Spacing::medium);

            answerHeadingRow = headingRow;
        }

        inner.removeFromTop (Spacing::small);

        // The verdict, over the scale rather than above the heading: it is
        // about the answer, so it belongs with the answer.
        auto feedbackRow = inner.removeFromTop (24);
        // Up to 90 either side is the points flyup's corridor; on a narrow
        // phone the verdict ("Не совсем. Подъём на 2,1k Гц.", ~210) gets
        // 300 first. Not measured from the text: it changes after layout.
        {
            const auto side = juce::jlimit (0, 90, (feedbackRow.getWidth() - 300) / 2);
            feedbackRow.removeFromRight (side);
            feedbackRow.removeFromLeft (side);
        }
        feedbackLabel.setBounds (feedbackRow);
        inner.removeFromTop (Spacing::tight);

        // A corridor for the points flyup: rises from the verdict line up
        // through the exercise section's lower edge.
        pointsFlyup.setBounds (juce::Rectangle<int> (answerSection.getCentreX() - 70,
                                                     juce::jmax (0, answerSection.getY() - 34),
                                                     140, 88));

        // The countdown covers the whole answer section: the numbers land
        // where the question is about to be.
        runCountdown.setBounds (answerSection);

        // Named alternatives and a ruler want different amounts of room.
        // A ruler earns height - it is a value read off a scale, and a
        // taller scale is a more precise one. Two words do not: past about
        // 190px the cards stop being buttons and become walls, so the rest
        // becomes air around them instead of more of them.
        // Both are capped, and the render is what settled the numbers.
        //
        // Uncapped, this section swallowed every spare pixel of an 880px
        // window: two panels 600px tall holding a name and one sentence in
        // their top third, and a ruler 500px tall that is empty by
        // definition - a horizontal scale gains resolution from width, not
        // from height. Both read as a screen that failed to finish
        // loading, which is the opposite of what the extra room was spent
        // on. The caps are the mockup's own proportions.
        //
        // What is left over stays plain background. That is deliberate and
        // is the same call the hint section above makes: an empty stretch
        // of background reads as space, where a drawn frame around nothing
        // reads as a broken element.
        // One height for rulers and cards alike: switching exercises must
        // not move the scale's frame (stable windows, 2026-10-24).
        constexpr int naturalHeight = 420;
        // Top-anchored, not centred. Centring split the slack into a gap
        // above and a gap below, and the one above sat between the
        // heading and the thing the heading names - which reads as
        // something missing between them. Below, the same slack is the
        // margin over the control bar.
        // A bought hint's picture shares the answer section with the
        // answers, full width, drawn straight onto the page with no box of
        // its own. It used to be a boxed strip in the bottom-right corner of
        // whatever was left under the cards - a separate row, most of it
        // empty, that looked like a leftover rather than part of the round.
        // Now the two cards give up height (their lower half was air
        // anyway) and the picture takes the rest, across the whole width.
        //
        // The room is kept whether or not the hint has been bought: taking
        // it only when the hint appeared made the cards shrink and the
        // screen jump up at the moment of buying (the author: "начал
        // скакать экран"). Nothing moves now; the picture fills a space
        // that was already there.
        // 2026-10-24: the room is kept only where there is a picture to
        // put in it. Where the hint narrows the scale (Guess the Band), on
        // the panorama's dial, in a duel and with hints switched off, the
        // scale takes all of it - an empty band under the scale read as
        // a screen that had not finished loading ("пустота смущает").
        // Where there is a picture, the room is all that is left under the
        // scale, and before buying it holds a locked sketch of the picture
        // with the buy button, so it never reads as empty either.
        const auto room = hintPictureRoom();
        auto sliderHeight = inner.getHeight();

        if (room)
        {
            constexpr int cardsFloor = 166;
            const auto pictureHeight = juce::jmax (120, (inner.getHeight() - Spacing::medium) * 42 / 100);
            sliderHeight = juce::jmax (cardsFloor, juce::jmin (naturalHeight, inner.getHeight() - pictureHeight - Spacing::medium));
        }

        choiceSlider.setBounds (inner.removeFromTop (sliderHeight));

        if (room)
        {
            inner.removeFromTop (Spacing::medium);
            hintSection = inner;

            if (hintRevealed)
                placeHintPicture (hintSection);
            else
                placeHintPlaceholder (hintSection, ! phone);
        }
    }

}

void EarTrainerEditor::updateStatusBar()
{
   #if JUCE_IOS
    // Not under a page from the bar: Profile or Live over a paused round
    // is not a round, and kept the status bar hidden and the round's
    // squares beside the island.
    const auto hide = compactLayout() && currentScreen == Screen::training && isVisible() && ! navPageOpen();

    if (hide == statusBarHidden)
        return;

    statusBarHidden = hide;
    auto* top = getTopLevelComponent();

    if (top == nullptr)
        return;

    // Kiosk mode is what hides the status bar on iOS; leaving it makes the
    // window un-full-screen itself, so it is put back.
    juce::Desktop::getInstance().setKioskModeComponent (hide ? top : nullptr, false);

    // JUCE's standalone window starts in kiosk mode on iOS, where it has no
    // border. Out of kiosk mode a ResizableWindow without a native title bar
    // keeps a 1-point border even full-screen, so after the first round the
    // whole app sat at (1, 1) inside a thin frame (found in the simulator).
    // A "native title bar" draws nothing on iOS and removes that border.
    if (! hide)
    {
        if (auto* window = dynamic_cast<juce::ResizableWindow*> (top))
        {
            if (! window->isUsingNativeTitleBar())
                window->setUsingNativeTitleBar (true);

            window->setFullScreen (true);
        }
        else if (auto* peer = top->getPeer())
        {
            peer->setFullScreen (true);
        }
    }
   #endif
}

void EarTrainerEditor::layoutThumbRows (juce::Rectangle<int> rows, int pairHeight, int answerHeight, int actionsHeight)
{
    using namespace AbcTrainTheme;

    // A | B | the exercise's action: "narrow the scale", "show the sound".
    {
        auto row = rows.removeFromTop (pairHeight);
        const auto third = (row.getWidth() - 2 * Spacing::hairline) / 3;
        beforeButton.setBounds (row.removeFromLeft (third));
        row.removeFromLeft (Spacing::hairline);
        afterButton.setBounds (row.removeFromLeft (third));
        row.removeFromLeft (Spacing::hairline);
        hintButton.setBounds (row);
        rows.removeFromTop (Spacing::small);
    }

    // Answer: what a finger lifting off the scale no longer does by itself.
    if (answerHeight > 0)
    {
        answerButton.setBounds (rows.removeFromTop (answerHeight));
        rows.removeFromTop (Spacing::small);
    }
    else
    {
        answerButton.setBounds ({});
    }

    // The mode, the tally or the way out, and "again".
    auto actions = rows.removeFromTop (actionsHeight);
    const auto modeRect = actions.removeFromLeft (actions.getWidth() * 2 / 5);
    practiceButton.setBounds (modeRect);
    survivalButton.setBounds ({});
    blitzButton.setBounds (modeRect);   // collapseModePills() puts the one button here
    actions.removeFromLeft (Spacing::small);

    restartButton.setBounds (actions.removeFromRight (juce::jmin (150, actions.getWidth() / 2)));
    actions.removeFromRight (Spacing::small);

    const auto running = isRunHudActive();
    endRunButton.setBounds (running ? actions : juce::Rectangle<int>());
    scoreLabel.setBounds (running ? juce::Rectangle<int>() : actions);
    runStatusLabel.setBounds ({});
}

void EarTrainerEditor::placeHintPicture (juce::Rectangle<int> hintRow)
{
    switch (activeHintView())
    {
        case Game::HintView::stereo:
            // Only the vectorscope: width *is* the shape of the
            // cloud, and a spectrum beside it said nothing about it.
            vectorscope.setBounds (hintRow.withSizeKeepingCentre (hintRow.getHeight(), hintRow.getHeight()));
            break;

        case Game::HintView::envelope:
            hintWaveform.setBounds (hintRow);
            break;

        case Game::HintView::reflections:
            hintEcho.setBounds (hintRow);
            break;

        case Game::HintView::spectrum:
        default:
            hintSpectrum.setBounds (hintRow);
            break;
    }
}

bool EarTrainerEditor::hintPictureRoom() const
{
    return currentScreen == Screen::training
        && session.areHintsAllowed()
        && ! hintNarrowsTheScale()
        && ! choiceSlider.showsDial();
}

void EarTrainerEditor::placeHintPlaceholder (juce::Rectangle<int> room, bool withButton)
{
    juce::String key;

    switch (activeHintView())
    {
        case Game::HintView::stereo:      key = "ui.hintView.stereo"; break;
        case Game::HintView::envelope:    key = "ui.hintView.envelope"; break;
        case Game::HintView::reflections: key = "ui.hintView.reflections"; break;
        case Game::HintView::spectrum:
        default:                          key = "ui.hintView.spectrum"; break;
    }

    hintPlaceholder.setView (activeHintView(), localisation.getText (key));
    hintPlaceholder.setButtonShown (withButton);
    hintPlaceholder.setBounds (room);
    hintPlaceholder.setVisible (true);

    // The buy button moves into the frame it opens: "here is a picture,
    // press to see it" in one place, instead of a button up by A/B and a
    // locked frame down here.
    if (withButton)
        hintButton.setBounds (hintPlaceholder.buttonArea());
}

void EarTrainerEditor::layoutTrainingSideways (juce::Rectangle<int> area)
{
    using namespace AbcTrainTheme;

    // A phone held sideways (ADR 060): the controls in a column on the
    // left, in the order a round is played from top to bottom - what the
    // exercise is, A and B, how this run is played - and the scale with
    // every pixel of height there is on the right. Nothing appears or
    // goes as a round moves on, so nothing jumps.
    const auto column = area.removeFromLeft (juce::jlimit (260, 340, area.getWidth() * 40 / 100));
    area.removeFromLeft (Spacing::large);

    exerciseSection = column;
    controlBar = {};
    levelProgressBarArea = {};

    auto left = column;

    {
        auto gameRow = left.removeFromTop (30);
        gameIcon.setBounds (gameRow.removeFromLeft (26).withSizeKeepingCentre (26, 26));
        gameRow.removeFromLeft (Spacing::small);
        placeHelpButton (gameRow.removeFromRight (24));
        gameRow.removeFromRight (Spacing::tight);
        currentGameLabel.setBounds (gameRow);
    }

    left.removeFromTop (Spacing::tight);

    {
        auto slot = left.removeFromTop (28);
        const auto running = isRunHudActive();
        const auto hudWidth = session.getMode() == SessionManager::Mode::duel ? 330 : 210;
        runHud.setBounds (running ? slot.withWidth (juce::jmin (hudWidth, slot.getWidth())) : juce::Rectangle<int>());
        promotionPips.setBounds (slot.removeFromRight (52));
        slot.removeFromRight (Spacing::small);
        levelProgressLabel.setBounds (running ? juce::Rectangle<int>() : slot);
    }

    // The bottom of the column first, so whatever height the phone has
    // left over goes to the instruction.
    {
        // The same thumb rows as upright (ADR 062), at the foot of the
        // column. The caption "drag along the scale" is left out: the
        // scale beside the column says it.
        const auto confirm = touchFirst();
        const auto rowsHeight = 46 + 40 + (confirm ? 44 + Spacing::small : 0) + Spacing::small;
        layoutThumbRows (left.removeFromBottom (rowsHeight), 46, confirm ? 44 : 0, 40);
        left.removeFromBottom (Spacing::small);
        answerHeadingRow = {};
    }

    // The instruction takes what is left - on a short phone, possibly
    // nothing; the "?" still opens it.
    if (battleStripShown())
    {
        instructionLabel.setBounds ({});
        battleStrip.setBounds (left.withTrimmedTop (Spacing::small)
                                   .withHeight (juce::jmin (left.getHeight() - Spacing::small,
                                                            BattlePlayersStrip::preferredHeight ((int) battleStrip.getPlayers().size(), true))));
    }
    else
    {
        battleStrip.setBounds ({});
        instructionLabel.setBounds (shouldShowInstructions() && left.getHeight() >= 36 ? left.withTrimmedTop (Spacing::small)
                                                                                       : juce::Rectangle<int>());
    }

    // --- the right: verdict, scale, and a bought hint's picture ---------
    hintSection = {};
    hintPlaceholder.setVisible (false);
    {
        const auto showing = hintRevealed && ! hintNarrowsTheScale() && currentScreen == Screen::training;
        const auto view = activeHintView();
        vectorscope.setVisible (showing && view == Game::HintView::stereo);
        hintSpectrum.setVisible (showing && view == Game::HintView::spectrum);
        hintWaveform.setVisible (showing && view == Game::HintView::envelope);
        hintEcho.setVisible (showing && view == Game::HintView::reflections);
    }

    answerSection = area;
    auto inner = area;
    feedbackLabel.setBounds (inner.removeFromTop (24));
    inner.removeFromTop (Spacing::tight);

    pointsFlyup.setBounds (juce::Rectangle<int> (answerSection.getCentreX() - 70, answerSection.getY(), 140, 88));
    runCountdown.setBounds (answerSection);

    // The hint's room is kept whether or not it is bought, as in the
    // upright layout, so buying it moves nothing.
    const auto room = hintPictureRoom();   // see layoutTraining
    auto sliderHeight = inner.getHeight();

    if (room)
        sliderHeight = juce::jmax (150, inner.getHeight() * 62 / 100);

    choiceSlider.setBounds (inner.removeFromTop (sliderHeight));

    if (room)
    {
        inner.removeFromTop (Spacing::small);
        hintSection = inner;

        if (hintRevealed)
            placeHintPicture (hintSection);
        else
            placeHintPlaceholder (hintSection, false);
    }
}

void EarTrainerEditor::startTour()
{
    // It points at real widgets, so the screen holding them has to be up
    // first. Exercise 0 in Practice: no lives, no clock, nothing that could
    // end while somebody is reading.
    openTrainingForSnapshot (0);

    tour.clearSteps();
    tour.setStrings (localisation.getText ("tour.next"),
                      localisation.getText ("tour.skip"),
                      localisation.getText ("tour.done"));

    tour.addStep (&instructionLabel, localisation.getText ("tour.step.instruction"));
    tour.addStep (&afterButton,      localisation.getText ("tour.step.ab"));
    tour.addStep (&choiceSlider,     localisation.getText ("tour.step.answer"));
    tour.addStep (&levelProgressLabel, localisation.getText ("tour.step.level"));

    tour.start();
}

void EarTrainerEditor::showAchievementsScreen()
{
    auto& progress = processor.getProgressManager();
    auto& gameManager = processor.getGameManager();

    const auto snapshot = progress.makeAchievementSnapshot();
    std::vector<AchievementsScreenComponent::Entry> entries;

    int milestonesEarned = 0, milestonesTotal = 0, stampsEarned = 0, stampsTotal = 0;

    for (const auto& definition : Achievements::all())
    {
        AchievementsScreenComponent::Entry entry;
        entry.name = achievementText (definition.nameKey, definition, gameManager, localisation);
        entry.description = achievementText (definition.descriptionKey, definition, gameManager, localisation);
        entry.earned = progress.hasAchievement (definition.id);
        entry.progress = Achievements::progressTowards (definition, snapshot);
        entry.milestone = definition.layer == Achievements::Layer::milestone;

        const auto hasGame = definition.gameIndex >= 0 && definition.gameIndex < gameManager.getNumGames();

        if (entry.milestone)
        {
            using Art = AchievementsScreenComponent::Art;
            entry.art = hasGame ? (Art) definition.gameIndex
                      : definition.kind == Achievements::Kind::dayStreak ? Art::month
                      : definition.threshold >= 9 ? Art::allNine : Art::allFive;

            // An exercise's milestone wears its family's colour; the three
            // whole-ladder ones wear their metal.
            entry.tint = hasGame ? tintForGame (gameManager.getGame (definition.gameIndex).getName())
                                 : Achievements::colourForTier (definition.tier);
            ++milestonesTotal;
            if (entry.earned) ++milestonesEarned;
        }
        else
        {
            entry.icon = hasGame ? AppIcons::iconForGameName (gameManager.getGame (definition.gameIndex).getName())
                                 : AppIcons::Icon::award;
            entry.tint = hasGame ? tintForGame (gameManager.getGame (definition.gameIndex).getName())
                                 : Achievements::colourForTier (definition.tier);
            ++stampsTotal;
            if (entry.earned) ++stampsEarned;
        }

        entries.push_back (std::move (entry));
    }

    achievementsScreen.setStrings (
        localisation.getText ("ui.achievements"),
        localisation.getText ("ui.achievementsSummary",
                               { { "ms", juce::String (milestonesEarned) },
                                 { "msTotal", juce::String (milestonesTotal) },
                                 { "st", juce::String (stampsEarned) },
                                 { "stTotal", juce::String (stampsTotal) } }),
        localisation.getText ("ui.milestones"),
        localisation.getText ("ui.stamps"));

    achievementsScreen.setEntries (std::move (entries));
    achievementsScreen.setVisible (true);
    achievementsScreen.toFront (false);
    refreshRailStatus();
}

// The Live family an exercise belongs to (the battle families, ADR 050):
// 0 frequency, 1 dynamics, 2 space, 3 character.
static int liveFamilyOfGame (int gameIndex)
{
    switch (gameIndex)
    {
        case 0: case 8:                 return 0;
        case 1: case 7:                 return 1;
        case 2: case 3: case 4: case 6: return 2;
        default:                        return 3;
    }
}

void EarTrainerEditor::showRunResults (int finalScore)
{
    auto& progress = processor.getProgressManager();
    auto& gameManager = processor.getGameManager();

    const auto gameIndex = gameManager.getActiveGameIndex();
    const auto englishName = gameManager.getGame (gameIndex).getName();
    const auto stats = progress.getStatsForGame (gameIndex);

    RunResultsComponent::Summary summary;
    summary.exerciseName = translateGameName (englishName, localisation);
    const auto duel = session.getMode() == SessionManager::Mode::duel;

    processor.getUiSounds().trigger (! duel ? UiSounds::Event::runEnd
                                     : session.getDuelOutcome() == SessionManager::Outcome::lost ? UiSounds::Event::battleLost
                                                                                                 : UiSounds::Event::battleWon);
    summary.modeName = duel ? localisation.getText ("bots.battleWith").replace ("{{bot}}", opponentName())
                            : localisation.getText (session.getMode() == SessionManager::Mode::survival
                                                        ? "ui.modeSurvival" : "ui.modeBlitz");

    summary.score = finalScore;
    summary.pointsText = localDecimal (session.getRunPoints(), 1, localisation);
    summary.rounds = stats.roundsPlayed;
    summary.bestStreakThisRun = session.getBestStreakThisRun();
    summary.previousBest = pendingPreviousBest;
    summary.isNewBest = ! duel && finalScore > pendingPreviousBest;

    // The profile's activity feed (ADR 062): what this run was, kept as
    // facts, worded when shown so a language change rewords it.
    {
        const auto kind = ! duel ? (session.getMode() == SessionManager::Mode::survival ? "survival" : "blitz")
                        : session.getDuelOutcome() == SessionManager::Outcome::won  ? "won"
                        : session.getDuelOutcome() == SessionManager::Outcome::lost ? "lost" : "draw";
        recordActivity (juce::String (gameIndex) + "|" + kind + "|" + juce::String (finalScore) + "|"
                        + (duel ? opponentName().replaceCharacter ('|', '/').replaceCharacter (';', ',')
                                : juce::String (summary.isNewBest ? "best" : "")));
    }
    if (duel)
        summary.pointsNote = localisation.getText ("bots.score")
                                 .replace ("{{you}}", juce::String (finalScore))
                                 .replace ("{{them}}", juce::String (session.getOpponentScore()))
                                 .replace ("{{bot}}", opponentName());
    if (duel)
    {
        summary.hpYou = session.getPlayerHpHistory();
        summary.hpThem = session.getOpponentHpHistory();
        summary.youLabel = localisation.getText ("ui.res.you");
        summary.themLabel = opponentName();
    }
    if (duel)
        summary.pointsNote << "   HP " << juce::roundToInt (session.getPlayerHp()) << " : " << juce::roundToInt (session.getOpponentHp());
    if (duel && onlineResultNote.isNotEmpty())
        summary.pointsNote << "\n" << onlineResultNote;

    // A bot battle goes on the ladder: wins, losses, a flawless win - and
    // a star earned says so on the card.
    if (duel && onlineOpponent.isEmpty())
    {
        // Given up before the end counts as lost, whatever the HP said then.
        const auto complete = session.getRoundsThisRun() >= SessionManager::duelRounds
                           || session.getPlayerHp() <= 0.0f || session.getOpponentHp() <= 0.0f;
        const auto won = complete && session.getDuelOutcome() == SessionManager::Outcome::won;
        const auto flawless = won && std::all_of (runMarks.begin(), runMarks.end(), [] (const auto& m) { return m.correct; });
        const auto bot = session.getOpponent();
        const auto added = battleRecords.recordBotBattle (bot, won, flawless, liveFamilyOfGame (gameIndex), juce::Time::getCurrentTime());

        if (added > 0)
            summary.badge = localisation.getText ("bots.starEarned")
                                .replace ("{{bot}}", opponentName())
                                .replace ("{{n}}", juce::String (battleRecords.stars (bot)));
        liveScreen.refreshLadderFromOutside();
    }

    // The battle as text for the community chat (ADR 053): only what the
    // battle produced - names, outcome, HP, rounds, the Decibelo change.
    if (duel)
    {
        BattleShare::Result r;
        r.exercise = summary.exerciseName;
        auto& account = processor.getLiveAccount();
        r.you = account.isSignedIn() && account.getNick().isNotEmpty() ? account.getNick()
                                                                         : localisation.getText ("ui.res.you");
        r.them = opponentName();
        r.themBot = onlineOpponent.isEmpty() ? juce::String (BotListener::idOf (session.getOpponent())) : juce::String();
        const auto outcome = session.getDuelOutcome();
        r.outcome = outcome == SessionManager::Outcome::won ? BattleShare::Outcome::won
                  : outcome == SessionManager::Outcome::lost ? BattleShare::Outcome::lost
                                                             : BattleShare::Outcome::draw;
        r.hpYou = juce::roundToInt (session.getPlayerHp());
        r.hpThem = juce::roundToInt (session.getOpponentHp());
        r.scoreYou = finalScore;
        r.scoreThem = session.getOpponentScore();
        r.rounds = localisation.getText ("share.rounds", { { "n", juce::String (session.getRoundsThisRun()) } });
        r.notes = juce::StringArray::fromLines (onlineResultNote);

        BattleShare::Words w;
        w.won = localisation.getText ("share.won");
        w.lost = localisation.getText ("share.lost");
        w.draw = localisation.getText ("share.draw");
        summary.shareText = BattleShare::format (r, w);
    }

    const auto roundsThisRun = juce::jmax (1, session.getRoundsThisRun());
    summary.runAccuracy = (float) finalScore / (float) roundsThisRun;
    summary.lifetimeAccuracy = stats.getAccuracy();

    // One standing per family, taken from the exercise the player has the
    // highest level in - "where am I strong" rather than "here are nine
    // more numbers".
    for (const char* categoryKey : { "home.category.frequency", "home.category.dynamics",
                                      "home.category.space", "home.category.character" })
    {
        RunResultsComponent::SkillStanding standing;
        standing.name = localisation.getText (categoryKey);

        for (int i = 0; i < gameManager.getNumGames(); ++i)
        {
            const auto name = gameManager.getGame (i).getName();

            if (juce::String (categoryForGame (name)) != categoryKey)
                continue;

            const auto level = progress.getLevelForGame (i);

            if (level >= standing.level)
            {
                standing.level = level;
                standing.levelProgress = progress.getLevelProgressForGame (i);
                standing.icon = AppIcons::iconForGameName (name);
            }

            if (i == gameIndex)
                standing.isCurrent = true;
        }

        summary.skills.push_back (std::move (standing));
    }

    // --- where this exercise's misses land -------------------------------
    {
        auto& game = processor.getGameManager().getActiveGame();
        const auto numBuckets = juce::jmin (game.getNumSkillBuckets(),
                                             ProgressManager::maxSkillBuckets);

        for (int b = 0; b < numBuckets; ++b)
        {
            RunResultsComponent::Summary::MissBucket bucket;
            bucket.label = translateChoiceLabel (game.getSkillBucketLabel (b), localisation);
            bucket.attempts = progress.getBucketAttempts (gameIndex, b);
            bucket.misses = progress.getBucketMisses (gameIndex, b);
            summary.buckets.push_back (std::move (bucket));
        }

        // Name the worst one or two, and only from buckets with enough
        // rounds behind them to be a pattern rather than a bad night.
        // Saying nothing is a real option here: a sentence invented from
        // four rounds would be worse than the blank space it fills.
        std::vector<int> ranked;

        for (int b = 0; b < (int) summary.buckets.size(); ++b)
            if (summary.buckets[(size_t) b].attempts >= 3
                && summary.buckets[(size_t) b].misses > 0)
                ranked.push_back (b);

        std::sort (ranked.begin(), ranked.end(), [&] (int x, int y)
        {
            return summary.buckets[(size_t) x].missRate() > summary.buckets[(size_t) y].missRate();
        });

        if (! ranked.empty())
        {
            const auto worstRate = summary.buckets[(size_t) ranked.front()].missRate();

            juce::StringArray named;
            named.add (summary.buckets[(size_t) ranked.front()].label);

            // A close second gets named too - "Mids and High-mids" is a
            // place to go and listen, where one bucket on its own can be
            // an accident of which rounds came up.
            if (ranked.size() > 1
                && summary.buckets[(size_t) ranked[1]].missRate() > worstRate * 0.8f)
                named.add (summary.buckets[(size_t) ranked[1]].label);

            summary.missVerdict = localisation.getText (
                "ui.missVerdict",
                { { "where", named.joinIntoString (localisation.getText ("ui.missJoin")) } });
        }
    }

    // "Run over" is the right heading for a run that ran out, and the wrong
    // one for a run that beat everything before it. Same screen, two
    // different things to say.
    // A battle has a winner, and the "record" slot shows the bot's score.
    juce::String heading = localisation.getText (summary.isNewBest ? "ui.runResultsBest" : "ui.runResults");
    juce::String bestCaption = localisation.getText ("ui.personalBest");

    if (duel)
    {
        const auto outcome = session.getDuelOutcome();
        heading = localisation.getText (outcome == SessionManager::Outcome::won ? "bots.won"
                                        : outcome == SessionManager::Outcome::lost ? "bots.lost" : "bots.draw")
                      .replace ("{{bot}}", opponentName());
        bestCaption = opponentName();
    }

    runResults.setStrings (heading,
                            localisation.getText ("ui.playAgain"),
                            localisation.getText ("ui.back"),
                            localisation.getText ("ui.score.caption"),
                            localisation.getText ("ui.accuracy"),
                            localisation.getText ("ui.bestStreak"),
                            bestCaption,
                            localisation.getText ("ui.newBest"),
                            localisation.getText ("ui.whereYouStand"));

    // Offer the other two, but only for an exercise whose timed modes are
    // open at all - otherwise the results of a Practice run would offer
    // something the training screen still hides.
    if (progress.areModesUnlockedForGame (gameIndex) && ! duel)
    {
        runResults.setModeOffer (localisation.getText ("ui.tryAnotherMode"),
                                  { practiceButton.getButtonText(),
                                    survivalButton.getButtonText(),
                                    blitzButton.getButtonText() },
                                  session.getMode() == SessionManager::Mode::survival ? 1
                                  : session.getMode() == SessionManager::Mode::blitz  ? 2 : 0);
    }
    else
    {
        runResults.setModeOffer ({}, {}, 0);
    }

    summary.marks = runMarks;
    {
        auto& game = gameManager.getActiveGame();
        const auto levelNow = progress.getLevelForGame (gameIndex);
        summary.levelBefore = formatLevel (game, runStartLevel, localisation);
        summary.levelAfter = formatLevel (game, levelNow, localisation);
        summary.levelDelta = levelNow - runStartLevel;
    }

    {
        RunResultsComponent::DetailStrings d;
        d.rounds = localisation.getText ("ui.res.rounds");
        d.ofInBand = localisation.getText ("ui.res.ofInBand");
        d.points = localisation.getText ("ui.res.points");
        d.pointsNote = localisation.getText ("ui.res.pointsNote");
        d.precision = localisation.getText ("ui.res.precision");
        d.precisionNote = localisation.getText ("ui.res.precisionNote");
        d.threshold = localisation.getText ("ui.res.threshold");
        d.narrower = localisation.getText ("ui.res.narrower");
        d.wider = localisation.getText ("ui.res.wider");
        d.unchanged = localisation.getText ("ui.res.unchanged");
        d.roundByRound = localisation.getText ("ui.res.roundByRound");
        d.byRange = localisation.getText ("ui.res.byRange");
        d.lastMiss = localisation.getText ("ui.res.lastMiss");
        d.damageTaken = localisation.getText ("ui.res.damageTaken");
        d.damageDealt = localisation.getText ("ui.res.damageDealt");
        runResults.setDetailStrings (std::move (d));
        runResults.setShareStrings (localisation.getText ("share.button"),
                                    localisation.getText ("share.copied"),
                                    localisation.getText ("community.open"));
    }

    runResults.show (std::move (summary));
}

void EarTrainerEditor::showAchievementToast (const juce::String& achievementId)
{
    if (Achievements::find (achievementId) != nullptr)
        processor.getUiSounds().trigger (UiSounds::Event::achievement);
    if (const auto* definition = Achievements::find (achievementId))
        achievementToast.show (localisation.getText (definition->layer == Achievements::Layer::milestone
                                                         ? "ui.milestones" : "ui.achievementEarned"),
                                achievementText (definition->nameKey, *definition,
                                                 processor.getGameManager(), localisation));

    // An id this build doesn't define (a save from a newer version) shows
    // nothing rather than an empty card - same graceful-miss rule as the
    // icon and i18n lookups.
}

bool EarTrainerEditor::shouldShowInstructions() const
{
    // Never on the screen: the paragraph opens from "?" as a callout
    // (the author, 2026-10-24: a squeezed sentence under the title "does
    // not look good"). It used to collapse after three correct answers,
    // which moved the whole answer section mid-session; with it gone for
    // good the exercise section has one height in every exercise.
    return false;
}

void EarTrainerEditor::beginRunLog()
{
    runMarks.clear();
    auto& gameManager = processor.getGameManager();
    runStartLevel = processor.getProgressManager().getLevelForGame (gameManager.getActiveGameIndex());
}

void EarTrainerEditor::logRoundForRun (bool correct)
{
    // What the results card shows round by round: right or wrong, how
    // close, and - for a miss - what was answered for what, in the
    // exercise's own words ("1.6 kHz for 1.0 kHz", "Hall for Room").
    auto& game = processor.getGameManager().getActiveGame();
    RunResultsComponent::Summary::RoundMark mark;
    mark.correct = correct;
    mark.quality = game.getAnswerQuality();

    if (game.usesContinuousScale())
    {
        mark.target = game.formatNormalisedValue (game.getCorrectNormalised());
        mark.answer = game.formatNormalisedValue (game.getChosenNormalised());
    }
    else if (game.getCorrectChoiceIndex() >= 0 && game.getChosenChoiceIndex() >= 0)
    {
        mark.target = translateChoiceLabel (game.getChoiceLabel (game.getCorrectChoiceIndex()), localisation);
        mark.answer = translateChoiceLabel (game.getChoiceLabel (game.getChosenChoiceIndex()), localisation);
    }

    runMarks.push_back (std::move (mark));
}

void EarTrainerEditor::handleAnswerScored (int scoredGameIndex, const ProgressManager::AnswerOutcome& outcome)
{
    // Answers land from the active game's own change broadcast, so a
    // different index here would mean a stale callback - drop it.
    if (scoredGameIndex != processor.getGameManager().getActiveGameIndex()
        || currentScreen != Screen::training)
        return;

    if (isRunHudActive())
        logRoundForRun (outcome.wasCorrect);

    // The app's own cue for the answer (ADR 054): a step up or a record
    // says more than "right", so it takes the place of it.
    {
        // A record or a step up is its own moment; otherwise the answer cue,
        // as chosen in Settings: none, only a wrong answer (the rim), both.
        using E = UiSounds::Event;
        const auto answerSound = localisationProperties.getIntValue (SettingsScreenComponent::answerSoundKey,
                                                                     SettingsScreenComponent::answerSoundDefault);
        if (outcome.newBest)
            processor.getUiSounds().trigger (E::newRecord);
        else if (outcome.leveledUp)
            processor.getUiSounds().trigger (E::stepUp);
        else if (! outcome.wasCorrect && answerSound >= 1)
            processor.getUiSounds().trigger (E::wrong);
        else if (outcome.wasCorrect && answerSound >= 2)
            processor.getUiSounds().trigger (E::correct);
    }

    // Not in a duel: the round segments sit there, and the staircase is not
    // what a battle is played for.
    promotionPips.setVisible (session.getMode() != SessionManager::Mode::duel);
    promotionPips.set (outcome.stepRun, processor.getProgressManager().getStepUpAfter());

    showHearingEvents (hearingGuard.noteAnswer (scoredGameIndex, outcome.level));

    // The one answer that opens the timed modes. Announced through the
    // same toast achievements use - one vocabulary for "something was
    // earned" - and only on the answer that crosses the line, because
    // areModesUnlockedForGame stays true from then on.
    {
        auto& progress = processor.getProgressManager();
        const auto streak = progress.getConsecutiveCorrectForGame (scoredGameIndex);

        if (outcome.wasCorrect && streak == ProgressManager::streakToUnlockModes)
        {
            achievementToast.show (localisation.getText ("ui.modesUnlockedCaption"),
                                    localisation.getText ("ui.modesUnlockedTitle"));
            refreshRunStatus();
            resized();
        }
    }

    // Only a new record is announced. An ordinary step either way shows
    // itself - the accept band narrows or widens on the scale - and a toast
    // for stepping *down* would be the one negative verdict this design
    // refuses to give (ADR 035).
    if (outcome.newBest)
    {
        auto& game = processor.getGameManager().getActiveGame();
        achievementToast.show (localisation.getText ("ui.newRecord"),
                                translateGameName (game.getName(), localisation)
                                    + "  \u00b7  " + formatLevel (game, outcome.bestLevel, localisation));
    }
}

void EarTrainerEditor::chooseLanguage (const juce::String& code)
{
    if (! LocalisationManager::getSupportedLanguageCodes().contains (code))
        return;

    localisation.setLanguage (code);
    refreshLocalisedText();
}


void EarTrainerEditor::rebuildGameSelectorItems()
{
    // The nine-name ComboBox is gone (see GamePickerComponent); what's
    // left in the title area is the *current* exercise's name plus a
    // button that opens the card grid.
    auto& gameManager = processor.getGameManager();
    currentGameLabel.setText (translateGameName (gameManager.getActiveGame().getName(), localisation),
                               juce::dontSendNotification);

}

void EarTrainerEditor::relayoutIfSafeAreaChanged()
{
    // iOS reports the notch / Dynamic Island / home-bar insets only once
    // the window is on screen, after the first layout - and again on every
    // rotation. Nothing laid the screens out again when they arrived, so
    // the welcome's "abcTrain" sat under the Dynamic Island on an iPhone 17
    // (found in the simulator, not by any tool: the tools fake the insets
    // from the start).
    const auto now = safeInsets();
    if (now != lastSafeInsets)
    {
        lastSafeInsets = now;
        resized();
        repaint();
    }
}

void EarTrainerEditor::timerCallback()
{
    relayoutIfSafeAreaChanged();
    countPracticeSecond();

    // The ears' clock. Runs on every screen: time on the menus is quiet
    // time, and a break taken there has to count as one.
    {
        const auto reading = processor.drainOutputLevel();
        hearingGuard.setReferenceMeanSquare (processor.getCalibrationReferenceMeanSquare());
        showHearingEvents (hearingGuard.tick (reading.seconds, reading.meanSquare,
                                              HearingGuard::dayNumber (juce::Time::getCurrentTime())));
        refreshHearingIndicator();
    }

    if (session.getMode() != SessionManager::Mode::blitz || ! session.isRunActive())
        return;

    if (session.tickOneSecond())
    {
        refreshFromGameState();   // the clock just ended the run
        refreshBeforeAfter();
    }

    refreshRunStatus();
}

void EarTrainerEditor::applyStoredModeForGame (int gameIndex)
{
    auto& progress = processor.getProgressManager();

    auto wanted = (SessionManager::Mode) juce::jlimit (0, 2, progress.getPreferredModeForGame (gameIndex));

    // A remembered timed mode is not a licence to skip the unlock. The
    // stats that open Survival and Blitz are per exercise too, so a mode
    // saved before a reset - or restored onto a fresh profile - has to be
    // checked rather than trusted.
    if (wanted != SessionManager::Mode::practice && ! progress.areModesUnlockedForGame (gameIndex))
        wanted = SessionManager::Mode::practice;

    practiceButton.setToggleState (wanted == SessionManager::Mode::practice, juce::dontSendNotification);
    survivalButton.setToggleState (wanted == SessionManager::Mode::survival, juce::dontSendNotification);
    blitzButton.setToggleState (wanted == SessionManager::Mode::blitz, juce::dontSendNotification);

    session.setMode (wanted);
    refreshModeButton();
}

void EarTrainerEditor::refreshModeButton()
{
    const auto mode = session.getMode();
    modeButton.setButtonText (localisation.getText (mode == SessionManager::Mode::survival ? "ui.modeSurvival"
                                                  : mode == SessionManager::Mode::blitz    ? "ui.modeBlitz"
                                                                                           : "ui.modePractice")
                              + juce::String::fromUTF8 ("  \xe2\x96\xbe"));
    modeButton.setTooltip (localisation.getText ("start.changeMode"));
}

void EarTrainerEditor::collapseModePills()
{
    // Where the three pills were laid out, one button; the pills keep
    // their state and give up their room.
    modeButton.setBounds (practiceButton.getBounds().getUnion (blitzButton.getBounds()));

    for (auto* pill : { &practiceButton, (juce::TextButton*) &survivalButton, (juce::TextButton*) &blitzButton })
        pill->setBounds ({});
}

void EarTrainerEditor::openStartSheet (int gameIndex)
{
    auto& gameManager = processor.getGameManager();
    auto& progress = processor.getProgressManager();
    auto& game = gameManager.getGame (gameIndex);
    const auto englishName = game.getName();
    const auto stats = progress.getStatsForGame (gameIndex);
    const auto unlocked = progress.areModesUnlockedForGame (gameIndex);

    StartSheetComponent::Content c;
    c.title = translateGameName (englishName, localisation);
    c.family = localisation.getText (categoryForGame (englishName));
    c.description = translateGameInstructions (englishName, game.getInstructions(), localisation);
    c.icon = AppIcons::iconForGameName (englishName);
    c.accent = tintForGame (englishName);

    const auto shownLevel = progress.hasThresholdForGame (gameIndex)
                                ? juce::jlimit (1, ProgressManager::maxLevel,
                                                juce::roundToInt (progress.getThresholdLevelForGame (gameIndex)))
                                : progress.getBestLevelForGame (gameIndex);
    c.levelCaption = localisation.getText ("start.level");
    c.levelText = formatLevel (game, shownLevel, localisation);
    c.levelSteps = progress.getLevelForGame (gameIndex);
    c.levelOf = ProgressManager::maxLevel;

    c.chooseCaption = localisation.getText ("start.choose");
    const auto locked = localisation.getText ("ui.modesLockedCaption",
                                              { { "count", juce::String (ProgressManager::streakToUnlockModes) } });

    c.modes[0] = { localisation.getText ("ui.modePractice"),
                   stats.roundsPlayed > 0 ? localisation.getText ("start.practiceDetail", { { "rounds", juce::String (stats.roundsPlayed) } })
                                          : localisation.getText ("start.practiceNew"),
                   false };
    c.modes[1] = { localisation.getText ("ui.modeSurvival"),
                   unlocked ? localisation.getText ("start.survivalDetail",
                                                    { { "lives", juce::String (session.getRules().survivalLives) },
                                                      { "best", juce::String (stats.bestSurvivalScore) } })
                            : locked,
                   ! unlocked };
    c.modes[2] = { localisation.getText ("ui.modeBlitz"),
                   unlocked ? localisation.getText ("start.blitzDetail",
                                                    { { "seconds", juce::String (session.getRules().blitzSeconds) },
                                                      { "best", juce::String (stats.bestBlitzScore) } })
                            : locked,
                   ! unlocked };

    c.soundCaption = localisation.getText ("start.sound");
    c.soundValue = trainingSounds.sourceName();
    c.startText = localisation.getText ("start.go");

    const auto mode = juce::jlimit (0, 2, progress.getPreferredModeForGame (gameIndex));
    startSheet.setBounds (safeBounds());
    startSheet.show (std::move (c), mode);
    startSheet.grabKeyboardFocus();
}

void EarTrainerEditor::modeSelected()
{
    const auto wanted = survivalButton.getToggleState() ? SessionManager::Mode::survival
                        : blitzButton.getToggleState()   ? SessionManager::Mode::blitz
                                                         : SessionManager::Mode::practice;

    // A timed mode this exercise has not opened yet: say what opens it and
    // put the selection back. Silently ignoring the press would leave a
    // button that looks pressable and does nothing, which is the same
    // failure as hiding it - just quieter.
    if (wanted != SessionManager::Mode::practice
        && ! processor.getProgressManager()
                 .areModesUnlockedForGame (processor.getGameManager().getActiveGameIndex()))
    {
        achievementToast.show (
            localisation.getText ("ui.modesLockedCaption",
                                   { { "count", juce::String (ProgressManager::streakToUnlockModes) } }),
            localisation.getText ("ui.modesLockedTitle"));

        practiceButton.setToggleState (true, juce::dontSendNotification);
        return;
    }

    // Switching mode while a run is live throws that run away - setMode
    // calls startRun() and nothing fires onRunEnded. That was invisible
    // while the pills were hidden mid-run; now that they are the way out,
    // it has to be said out loud, or a Blitz score just evaporates.
    //
    // Deliberately a toast and not the results screen: pressing "Practice"
    // is a request to leave, not a request to be shown a scoreboard. The
    // full results are what "End run" is for.
    const auto abandoned = isRunHudActive() ? session.getRunScore() : -1;

    // setMode() starts a fresh run itself, so this is one call, not two.
    // The price changes with the mode, so the button's label must too.
    session.setMode (wanted);

    processor.getProgressManager()
        .setPreferredModeForGame (processor.getGameManager().getActiveGameIndex(), (int) wanted);

    if (abandoned >= 0)
        achievementToast.show (localisation.getText ("ui.runAbandonedCaption",
                                                      { { "score", juce::String (abandoned) } }),
                                localisation.getText ("ui.runAbandonedTitle"));

    beginRunWithCountdown();
}

void EarTrainerEditor::beginRunWithCountdown()
{
    // Practice starts instantly: it is the mode without pressure, and a
    // countdown before a pressureless run is theatre.
    if (session.getMode() == SessionManager::Mode::practice)
    {
        runStarted = false;
        startNewRun();
        return;
    }

    // Anything still in flight belongs to whatever this replaces.
    ++pendingAdvanceId;
    runStarted = false;

    // Quiet while the numbers fall - the run's first sound should be the
    // run's first question.
    processor.setSignalEnabled (false);
    refreshRunStatus();
    resized();

    const auto caption = session.getMode() == SessionManager::Mode::survival ? survivalButton.getButtonText()
                       : session.getMode() == SessionManager::Mode::duel     ? localisation.getText ("bots.battleWith").replace ("{{bot}}", opponentName())
                                                                             : blitzButton.getButtonText();

    // Capturing `this` raw is safe here: runCountdown is a member, its
    // timer stops in its own destructor, and the editor outlives it.
    runCountdown.setBounds (answerSection);
    runCountdown.start (caption, [this]
    {
        runStarted = true;
        beginRunLog();
        processor.setSignalEnabled (currentScreen == Screen::training);
        startNewRun();
        resized();
    });
}

void EarTrainerEditor::startNewRun()
{
    // Any auto-advance still in flight belongs to the run being replaced.
    ++pendingAdvanceId;

    if (! session.isRunActive())
        session.startRun();

    // A battle with a person: the round comes from the server, when it says.
    if (onlineRun)
    {
        clearHint();
        refreshRunStatus();
        startOnlineRoundIfDue();
        return;
    }

    clearHint();

    // Each round starts *unprocessed*: you hear the clean reference
    // first, then switch to hear what changed. That's the order an
    // engineer A/Bs in, and it stops the treated version being the only
    // thing ever heard.
    processor.getGameManager().getActiveGame().setPlayProcessed (false);
    refreshBeforeAfter();

    // A different clip from the chosen category each round, so a folder of
    // twenty loops is twenty loops rather than the one that came up first.
    // Before newRound(), not after: the frequency exercises ask only about
    // ranges the clip has sound in, so they must see the clip that will
    // actually play.
    processor.getGameManager().getReferenceAudioLibrary()
        .advanceToRandomClip (processor.getSampleRate());

    processor.getGameManager().getActiveGame().newRound();
    refreshRunStatus();
}

void EarTrainerEditor::applyVolumeFromSlider()
{
    const auto db = (float) volumeSlider.getValue();
    processor.setOutputGainDb (db);
    localisationProperties.setValue (outputGainKey, (double) db);
    localisationProperties.saveIfNeeded();
}

void EarTrainerEditor::setUiScale (float newScale)
{
    uiScale = newScale;

    // One layout, drawn through a transform - rather than several sets of
    // hand-tuned sizes that would drift apart. Everything stays exactly
    // the same design at every size.
    setTransform (juce::AffineTransform::scale (uiScale));
}

void EarTrainerEditor::applyWindowSize()
{
    // The height a hint is showing and the height it is not are the same
    // height. Only the width floor and whatever the player has dragged to
    // are honoured here.
    setSize (juce::jmax (floorWidth, getWidth()),
              juce::jmax (floorHeight, getHeight()));
    resized();
    repaint();
}

void EarTrainerEditor::clearHint()
{
    if (! hintRevealed)
        return;

    hintRevealed = false;
    choiceSlider.clearHintRegion();
    vectorscope.setVisible (false);
    hintSpectrum.setVisible (false);
    hintWaveform.setVisible (false);
    hintEcho.setVisible (false);
    vectorscope.reset();
    refreshHintButton();

    // The window shrinks back to the training screen's own height.
    applyWindowSize();
}

void EarTrainerEditor::applyTrainerSettings()
{
    using Id = TrainerSettings::Id;
    const auto get = [this] (Id id) { return trainerSettings.get (id); };

    SessionManager::Rules rules;
    rules.survivalLives = get (Id::survivalLives);
    rules.blitzSeconds = get (Id::blitzSeconds);
    rules.blitzPenaltySeconds = get (Id::blitzPenalty);
    const float pauses[] { 0.6f, 1.0f, 1.7f };
    rules.answerPauseScale = pauses[juce::jlimit (0, 2, get (Id::answerPause))];
    rules.hintsAllowed = get (Id::hints) == 1;
    session.setRules (rules);

    // Practice has no score to protect, so its rules can change at once;
    // a timed run keeps the ones it started with.
    if (session.getMode() == SessionManager::Mode::practice)
        session.startRun();

    auto& progress = processor.getProgressManager();
    progress.setStepUpAfter (get (Id::stepRule));
    progress.setAllModesOpen (get (Id::allModesOpen) == 1);

    HearingGuard::Config config;
    config.enabled = get (Id::hearingOn) == 1;
    config.breakMinutes = get (Id::breakReminderMinutes);
    config.fatigueHint = get (Id::fatigueHint) == 1;
    config.weeklyLimitDb = get (Id::weeklyLimit) == 1 ? 75 : 80;
    config.calibrationDb = get (Id::calibrationDb);
    hearingGuard.setConfig (config);
    hearingGuard.setReferenceMeanSquare (processor.getCalibrationReferenceMeanSquare());

    if (! config.enabled && hearingNotice.isVisible())
        hearingNotice.dismiss();

    refreshHearingIndicator();
    refreshHintButton();
    refreshRunStatus();
    refreshRailStatus();
}

void EarTrainerEditor::refreshHearingIndicator()
{
    const auto day = HearingGuard::dayNumber (juce::Time::getCurrentTime());
    const auto fraction = hearingGuard.weeklyFraction (day);
    const auto show = hearingGuard.getConfig().enabled && (hearingGuard.isCalibrated() || fraction > 0.0);

    topNav.setHearing ((float) fraction, show,
                       localisation.getText ("nav.hearing", { { "pct", juce::String (juce::roundToInt (fraction * 100.0)) } }));
}

void EarTrainerEditor::showHearingEvents (const std::vector<HearingGuard::Event>& events)
{
    if (events.empty() || currentScreen == Screen::support)
        return;

    // The most serious one wins when two arrive together.
    auto event = events.front();

    for (auto e : events)
        if ((int) e > (int) event)
            event = e;

    const auto limit = juce::String (hearingGuard.getConfig().weeklyLimitDb);
    hearingNotice.setLabel (localisation.getText ("nav.hearingLabel"));

    const auto takeBreak = [this]
    {
        // Home is where the signal stops.
        if (currentScreen == Screen::training && ! isRunHudActive())
            showScreen (Screen::home);
    };

    switch (event)
    {
        case HearingGuard::Event::breakDue:
            hearingNotice.onPrimary = takeBreak;
            hearingNotice.onSecondary = [this] { hearingGuard.snoozeBreak (15); };
            hearingNotice.show (localisation.getText ("hear.break.text",
                                                      { { "min", juce::String (hearingGuard.getConfig().breakMinutes) } }),
                                localisation.getText ("hear.takeBreak"), localisation.getText ("hear.later"));
            break;

        case HearingGuard::Event::fatigue:
            hearingNotice.onPrimary = takeBreak;
            hearingNotice.onSecondary = nullptr;
            hearingNotice.show (localisation.getText ("hear.fatigue.text"),
                                localisation.getText ("hear.takeBreak"), localisation.getText ("hear.continue"));
            break;

        case HearingGuard::Event::doseHalf:
            hearingNotice.onPrimary = nullptr;
            hearingNotice.onSecondary = nullptr;
            hearingNotice.show (localisation.getText ("hear.half.text", { { "limit", limit } }),
                                localisation.getText ("hear.ok"));
            break;

        case HearingGuard::Event::doseFull:
            hearingNotice.onPrimary = takeBreak;
            hearingNotice.onSecondary = nullptr;
            hearingNotice.show (localisation.getText ("hear.full.text", { { "limit", limit } }),
                                localisation.getText ("hear.takeBreak"), localisation.getText ("hear.ok"), true);
            break;
    }
}

void EarTrainerEditor::openHearingTest()
{
    // Over whatever was showing, as a Settings page.
    achievementsScreen.setVisible (false);
    trainingSounds.setVisible (false);
    liveScreen.setVisible (false);
    settingsScreen.setVisible (false);
    studioScreen.setVisible (false);
    studioScreen.close();

    hearingTestScreen.openSetup();
    hearingTestScreen.setVisible (true);
    hearingTestScreen.toFront (false);
    hideContentUnderNavPage();
    refreshRailStatus();
    resized();
    repaint();
}

void EarTrainerEditor::openSettingsHearingPage()
{
    hearingTestScreen.abort();
    hearingTestScreen.setVisible (false);

    if (topNav.onItemChosen != nullptr)
        topNav.onItemChosen (TopNavComponent::Item::settings);

    settingsScreen.openPage (SettingsScreenComponent::Page::hearing);
}

void EarTrainerEditor::saveHearingProfile (const HearingProfile& profile)
{
    processor.getHearingProfiles().save (profile);
    processor.applyHearingProfile();
    openSettingsHearingPage();
}

void EarTrainerEditor::offerHearingTestIfDue (bool force)
{
    // Before an exercise, when there is no profile yet: once per launch,
    // never over another hearing message, and "Not now" holds for a week
    // (HearingProfileStore::offerSnoozeDays). It never blocks the round -
    // the strip only offers.
    auto& store = processor.getHearingProfiles();
    const auto now = juce::Time::getCurrentTime();

    // Not into a Survival or Blitz run either: "Take it" leaves the
    // screen, and a run is a closed room (applyRunLock).
    if (! force && (hearingOfferShown || hearingNotice.isVisible()
                    || session.getMode() != SessionManager::Mode::practice))
        return;

    if (! force && ! store.shouldOffer (now))
        return;

    hearingOfferShown = true;
    hearingNotice.setLabel (localisation.getText ("nav.hearingLabel"));
    hearingNotice.onPrimary = [this] { openHearingTest(); };
    hearingNotice.onSecondary = [this] { processor.getHearingProfiles().declineOffer (juce::Time::getCurrentTime()); };
    hearingNotice.show (localisation.getText ("hp.offer.text"),
                        localisation.getText ("hp.offer.go"), localisation.getText ("hp.offer.later"));
}

void EarTrainerEditor::refreshRailStatus()
{
    auto& progress = processor.getProgressManager();

    topNav.setStatus (progress.getStreakDays());
    refreshToday();

    // The lit tab follows the page actually showing. It used to be forced
    // back to "Trainings" here, so any refresh (a streak tick, a language
    // change) left the achievements or settings page under a bar that
    // said you were somewhere else.
    auto active = TopNavComponent::Item::trainings;
    if (studioScreen.isVisible())         active = TopNavComponent::Item::studio;
    else if (achievementsScreen.isVisible()) active = TopNavComponent::Item::achievements;
    else if (trainingSounds.isVisible())  active = TopNavComponent::Item::sounds;
    else if (settingsScreen.isVisible()
             || hearingTestScreen.isVisible()) active = TopNavComponent::Item::settings;
    else if (liveScreen.isVisible())      active = TopNavComponent::Item::live;
    else if (profileScreen.isVisible())   active = TopNavComponent::Item::profile;   // was missing: Profile lit "Trainings"

    // A phone's bar has four tabs. Achievements and Settings are reached
    // from Profile there, and Sounds from an exercise: light the tab they
    // belong to rather than none at all.
    if (compactLayout() || sideways())
    {
        if (active == TopNavComponent::Item::achievements || active == TopNavComponent::Item::settings)
            active = TopNavComponent::Item::profile;
        else if (active == TopNavComponent::Item::sounds)
            active = TopNavComponent::Item::trainings;
    }

    topNav.setActiveItem (active);
    topNav.setVisible (railIsVisible());
}

// While a run is live, the only thing you can press is the answer.
//
// Survival spends lives and Blitz spends seconds, and a run that costs
// something has to be a closed room: if you can change mode, change level,
// ask for a hint or walk to Settings in the middle of it, the score it
// posts is not a score, it is a note about how much you fiddled. That was
// the rule before any of the layout work and it stayed the rule; what the
// layout work quietly lost was the *enforcement*, because the controls
// that used to be out of reach were moved somewhere they are always
// reachable.
//
// Four things stay live, and each is here because locking it would make
// the run broken rather than hard:
//
//   - the A/B audition, which is not a way out of the round, it is how you
//     hear the round at all;
//   - the hint, because it already *has* a price - a life in Survival,
//     seconds in Blitz. Something you pay for out of the same pot the run
//     is scored from is a move inside the run, not an escape from it, and
//     it is disabled outside a run for exactly that reason;
//   - "End run", which is the one door - a room with no door is a trap,
//     and a player who wants out will get out by closing the window, which
//     loses the run *and* the session;
//   - the volume, because somebody reaching for it is protecting their
//     ears, and no scoring rule outranks that.
//
// Everything else - navigation, the mode pills, the instructions, the
// language, the theme, the window size, the update check - is dark for the
// duration.
void EarTrainerEditor::applyRunLock()
{
    const auto locked = currentScreen == Screen::training && isRunHudActive();

    // Disabling a parent disables what it contains, so the whole nav bar
    // is one call rather than four.
    //
    // The dimming is the whole bar drawn at 40%, not an opacity set
    // inside paint(): setOpacity only tints the colour that happens to be
    // current, and every subsequent setColour throws it away - so the
    // first version of this looked completely untouched while being
    // genuinely dead, which is the exact failure it was meant to prevent.
    // Found by rendering it. Nor is it Component::setAlpha any more, which
    // looked right and cost a window-sized layer every frame on a phone
    // (shared/ui/Dimming.h).
    topNav.setEnabled (! locked);
    topNav.setDimmed (locked ? 0.4f : 1.0f);

    for (auto* c : { (juce::Component*) &practiceButton, (juce::Component*) &survivalButton,
                     (juce::Component*) &blitzButton,    (juce::Component*) &instructionsButton,
                     (juce::Component*) &soundkorbLink,  (juce::Component*) &modeButton })
    {
        c->setEnabled (! locked);
    }

}

void EarTrainerEditor::refreshRunStatus()
{
    // The HUD replaces the pills, the session score and the status label
    // while a run is being played - a run you can silently re-mode
    // mid-flight is a setting, not an event. Visibility is decided here
    // (the one place run state changes funnel through); bounds in
    // resized().
    {
        const auto onTraining = currentScreen == Screen::training;
        const auto hudNow = isRunHudActive();
        const auto hudWasVisible = runHud.isVisible();

        runHud.setVisible (onTraining && hudNow);
        endRunButton.setVisible (onTraining && hudNow);

        // Practice is where every exercise starts, and the timed modes
        // appear once you have shown you can hear the thing at all - see
        // ProgressManager::areModesUnlockedForGame. Practice itself stays
        // on screen throughout, so the row never empties.
        const auto unlocked = processor.getProgressManager()
                                  .areModesUnlockedForGame (processor.getGameManager().getActiveGameIndex());

        // Visible throughout, including mid-run. Hiding the way you came in
        // is what made a timed mode feel like something you were stuck in.
        // Visible is not the same as live, though - see applyRunLock().
        practiceButton.setVisible (onTraining);
        modeButton.setVisible (onTraining && session.getMode() != SessionManager::Mode::duel);
        refreshModeButton();
        // Practice has no run, so "Score 0 / 0" there counted nothing.
        scoreLabel.setVisible (onTraining && ! hudNow
                               && session.getMode() != SessionManager::Mode::practice);
        levelProgressLabel.setVisible (onTraining && ! hudNow);

        // Locked modes are *shown*, dimmed - not hidden.
        //
        // Hiding them was worse than the problem it solved. A control that
        // is simply absent is indistinguishable from one that is broken:
        // it was reported as "the mode buttons are missing in delay,
        // distortion and range", which is exactly what it looks like when
        // three exercises have the row and three do not. And an unlock
        // nobody can see is not a goal, it is a surprise - so it was also
        // failing at the one job it had.
        //
        // Dimmed and still clickable: pressing one says what earns it.
        for (auto* pill : { &survivalButton, &blitzButton })
        {
            pill->setVisible (onTraining);
            pill->setDimmed (unlocked ? 1.0f : 0.45f);
        }

        if (hudNow)
        {
            runHud.set (session.getMode(), session.getLivesRemaining(),
                        session.getSecondsRemaining(), session.getRunScore(),
                        session.getRules().survivalLives);
            runHud.setScoreText (localDecimal (session.getRunPoints(), 1, localisation));

            if (session.getMode() == SessionManager::Mode::duel)
            {
                runHud.setScoreText (juce::String (session.getRunScore()));
                runHud.setDuel (session.getOpponentScore(), opponentName(),
                                session.getRoundsThisRun() + 1, SessionManager::duelRounds);
                runHud.setDuelHp (session.getPlayerHp(), session.getOpponentHp());
            }
        }

        const auto stripWasVisible = battleStrip.isVisible();
        refreshBattleStrip();
        battleStrip.setVisible (battleStripShown());
        runHud.setPlayersShownElsewhere (battleStripShown());
        instructionLabel.setVisible (! battleStripShown() && shouldShowInstructions());

        if (hudWasVisible != (onTraining && hudNow) || stripWasVisible != battleStrip.isVisible())
            resized();

        applyRunLock();
    }

    // Whether this label has text decides whether the control row reserves
    // width for it, so a mode change has to re-lay the row out. Without
    // this, switching to Survival wrote "3 lives" into a zero-width box.
    const auto hadText = runStatusLabel.getText().isNotEmpty();

    const auto mode = session.getMode();

    const auto& theme = AbcTrainTheme::current();

    if (mode == SessionManager::Mode::practice)
    {
        runStatusLabel.setText ({}, juce::dontSendNotification);
        runStatusLabel.setColour (juce::Label::textColourId, theme.text);

        if (hadText)
            resized();

        return;
    }

    if (! session.isRunActive())
    {
        runStatusLabel.setText (localisation.getText ("ui.runOver") + "  "
                                     + juce::String (session.getRunScore()),
                                 juce::dontSendNotification);
        runStatusLabel.setColour (juce::Label::textColourId, theme.negative);
        return;
    }

    // While the run is actually being played, the HUD (above) carries the
    // lives/clock/score - the old text readout would say the same thing
    // twice, in a smaller voice. It also stays empty during the countdown,
    // when the run is armed but not yet anything to report on.
    runStatusLabel.setText ({}, juce::dontSendNotification);
    if (hadText)
        resized();
}

void EarTrainerEditor::paintOverChildren (juce::Graphics& g)
{
    if (screenFade >= 1.0f)
        return;

    // A veil that lifts, not a blackout that clears. The first version went
    // to full opacity, so a screen change read as the window blinking off
    // and back on rather than as one screen replacing another. Forty per
    // cent is enough to register as a transition and little enough that the
    // arriving screen is legible the whole way through.
    constexpr float veil = 0.4f;

    g.setColour (AbcTrainTheme::current().windowBackground
                     .withAlpha (veil * (1.0f - screenFade)));
    g.fillAll();
}

void EarTrainerEditor::beginScreenFade()
{
    screenFadeUpdater.removeAnimator (screenFadeAnimator);

    screenFade = 0.0f;

    screenFadeAnimator = juce::ValueAnimatorBuilder{}
                             .withEasing (juce::Easings::createEaseOut())
                             .withDurationMs (AbcTrainTheme::Duration::transition)
                             .withValueChangedCallback ([this] (float t)
                             {
                                 screenFade = t;
                                 repaint();
                             })
                             .build();

    screenFadeUpdater.addAnimator (screenFadeAnimator);
    screenFadeAnimator.start();
}

void EarTrainerEditor::showScreen (Screen screen)
{
    if (screen != currentScreen && hasShownAScreen)
        beginScreenFade();

    hasShownAScreen = true;
    currentScreen = screen;

    // Any auto-advance in flight belongs to a round the player is
    // leaving; cancel it so it can't fire into the home screen.
    ++pendingAdvanceId;

    const auto onHome = (screen == Screen::home);
    const auto onSupport = (screen == Screen::support);
    const auto onTraining = (screen == Screen::training);

    if (onHome)
        rebuildHomeSections();

    supportScreen.setVisible (onSupport);
    supportScreen.setBounds (safeBounds());
    homeScreen.setVisible (onHome);

    // Nothing to listen for outside a training.
    processor.setSignalEnabled (onTraining);
    topNav.setVisible (railIsVisible());

    // Everything that belongs to the training screen.
    // The title-row controls belong to Home and Training, not the
    // one-time support screen.
    soundkorbLink.setVisible (! onSupport);

    for (auto* c : { (juce::Component*) &gameIcon,
                     (juce::Component*) &currentGameLabel, (juce::Component*) &instructionLabel,
                     (juce::Component*) &feedbackLabel, (juce::Component*) &choiceSlider,
                     (juce::Component*) &practiceButton, (juce::Component*) &survivalButton,
                     (juce::Component*) &blitzButton,   (juce::Component*) &modeButton,
                     (juce::Component*) &answerButton,
                     (juce::Component*) &hintButton,
                     (juce::Component*) &beforeButton, (juce::Component*) &afterButton,
                     (juce::Component*) &runStatusLabel, (juce::Component*) &scoreLabel,
                     (juce::Component*) &levelProgressLabel,
                     (juce::Component*) &instructionsButton })
    {
        c->setVisible (onTraining);
    }

    // The instruction label additionally collapses once the exercise is
    // familiar; the flyup and pips manage their own visibility (the flyup
    // is only ever shown by an answer, the pips only by a live test), but
    // both must vanish when the screen does. A countdown mid-flight is
    // abandoned outright - starting a run into a screen the player just
    // left would be worse than not starting it.
    if (onTraining)
        instructionLabel.setVisible (shouldShowInstructions());

    // Hints switched off in the Pro settings: the button goes, rather than
    // staying as a control that always says no.
    if (onTraining && ! session.areHintsAllowed())
        hintButton.setVisible (false);

    if (! onTraining)
    {
        hintPlaceholder.setVisible (false);
        pointsFlyup.setVisible (false);
        promotionPips.setVisible (false);
        runCountdown.cancel();
    }

    // Pills vs. HUD is run state, and refreshRunStatus() is where run
    // state funnels; without this, returning to Training mid-run showed
    // the pills for a frame (or forever, if nothing else refreshed).
    refreshRunStatus();

    // Level, streak and the daily challenge belong to the screen you plan
    // from, not the one you answer on.
    focusBand.setVisible (onHome);
    continueButton.setVisible (onHome);
    donateLink.setVisible (onHome);
    soundkorbLink.setVisible (! onSupport);

    // Leaving for a screen closes whichever page was open over it.
    hearingTestScreen.abort();
    hearingTestScreen.setVisible (false);
    settingsScreen.setVisible (false);
    liveScreen.setVisible (false);
    trainingSounds.setVisible (false);
    achievementsScreen.setVisible (false);
    studioScreen.setVisible (false);
    studioScreen.close();

    resized();
    repaint();
}

void EarTrainerEditor::recordRatingSnapshot (const std::array<int, 4>& ratings)
{
    lastRatings = ratings;

    if (ratings == std::array<int, 4> {})
        return;

    // "2026-10-19:1580,1524,1503,1515;..." - today's entry replaced, the
    // oldest dropped past a year.
    const auto today = juce::Time::getCurrentTime().formatted ("%Y-%m-%d");
    auto entries = juce::StringArray::fromTokens (localisationProperties.getValue (ratingHistoryKey), ";", "");
    entries.removeEmptyStrings();

    if (! entries.isEmpty() && entries[entries.size() - 1].startsWith (today))
        entries.remove (entries.size() - 1);

    entries.add (today + ":" + juce::String (ratings[0]) + "," + juce::String (ratings[1]) + ","
                 + juce::String (ratings[2]) + "," + juce::String (ratings[3]));

    while (entries.size() > 365)
        entries.remove (0);

    localisationProperties.setValue (ratingHistoryKey, entries.joinIntoString (";"));
    localisationProperties.saveIfNeeded();
}

std::vector<std::array<int, 4>> EarTrainerEditor::ratingHistory (int lastDays) const
{
    if (! snapshotHistory.empty())
        return { snapshotHistory.end() - juce::jmin ((int) snapshotHistory.size(), lastDays), snapshotHistory.end() };

    std::vector<std::array<int, 4>> days;

    for (const auto& entry : juce::StringArray::fromTokens (localisationProperties.getValue (ratingHistoryKey), ";", ""))
    {
        const auto values = juce::StringArray::fromTokens (entry.fromFirstOccurrenceOf (":", false, false), ",", "");
        if (values.size() != 4)
            continue;

        std::array<int, 4> day {};
        for (int i = 0; i < 4; ++i)
            day[(size_t) i] = values[i].getIntValue();
        days.push_back (day);
    }

    if ((int) days.size() > lastDays)
        days.erase (days.begin(), days.end() - lastDays);

    return days;
}

void EarTrainerEditor::recordActivity (const juce::String& entry)
{
    auto entries = juce::StringArray::fromTokens (localisationProperties.getValue (activityKey), ";", "");
    entries.removeEmptyStrings();
    entries.add (juce::Time::getCurrentTime().formatted ("%Y-%m-%d") + "|" + entry);

    while (entries.size() > 40)
        entries.remove (0);

    localisationProperties.setValue (activityKey, entries.joinIntoString (";"));
    localisationProperties.saveIfNeeded();
}

juce::StringArray EarTrainerEditor::activityLines (int count) const
{
    juce::StringArray lines;
    auto entries = juce::StringArray::fromTokens (localisationProperties.getValue (activityKey), ";", "");
    entries.removeEmptyStrings();

    const auto today = juce::Time::getCurrentTime();
    const auto todayIso = today.formatted ("%Y-%m-%d");
    const auto yesterdayIso = (today - juce::RelativeTime::days (1)).formatted ("%Y-%m-%d");

    for (int i = entries.size() - 1; i >= 0 && lines.size() < count; --i)
    {
        const auto f = juce::StringArray::fromTokens (entries[i], "|", "");
        if (f.size() < 5)
            continue;

        const auto day = f[0] == todayIso ? localisation.getText ("profile.dayToday")
                       : f[0] == yesterdayIso ? localisation.getText ("profile.dayYesterday")
                       : f[0].substring (8, 10) + "." + f[0].substring (5, 7);
        auto& gm = processor.getGameManager();
        const auto gameIndex = f[1].getIntValue();
        const auto game = gameIndex >= 0 && gameIndex < gm.getNumGames() ? translateGameName (gm.getGame (gameIndex).getName(), localisation)
                                                                         : juce::String();
        const auto kind = f[2];
        juce::String what;

        if (kind == "survival" || kind == "blitz")
            what = localisation.getText (kind == "survival" ? "profile.feedSurvival" : "profile.feedBlitz",
                                         { { "game", game }, { "score", f[3] } })
                 + (f[4] == "best" ? localisation.getText ("profile.feedRecord") : juce::String());
        else
            what = localisation.getText (kind == "won" ? "profile.feedWon" : kind == "lost" ? "profile.feedLost" : "profile.feedDraw",
                                         { { "who", f[4] }, { "game", game } });

        lines.add (day + juce::String::fromUTF8 (" \xc2\xb7 ") + what);
    }

    return lines;
}

void EarTrainerEditor::openSupportPage()
{
    if (topNav.onItemChosen != nullptr)
        topNav.onItemChosen (TopNavComponent::Item::profile);

    topNav.setActiveItem (TopNavComponent::Item::profile);
    profileScreen.showSupportPage (true);
}

void EarTrainerEditor::refreshProfile()
{
    auto& progress = processor.getProgressManager();
    auto& gameManager = processor.getGameManager();
    auto& account = processor.getLiveAccount();
    const auto& theme = AbcTrainTheme::current();

    ProfileScreenComponent::Content c;
    c.name = account.isSignedIn() && account.getNick().isNotEmpty() ? account.getNick()
                                                                    : localisation.getText ("profile.you");
    c.subtitle = account.isSignedIn() ? localisation.getText ("profile.signedIn")
                                      : localisation.getText ("profile.offline");

    // --- the three totals --------------------------------------------------
    int rounds = 0, correct = 0;
    std::array<int, 4> familyRounds {}, familyGames {};
    static const std::array<const char*, 4> familyKeys {{ "home.category.frequency", "home.category.dynamics",
                                                          "home.category.space", "home.category.character" }};
    int bestIndex = -1, weakIndex = -1;
    float bestAccuracy = -1.0f, weakAccuracy = 2.0f;

    for (int i = 0; i < gameManager.getNumGames(); ++i)
    {
        const auto stats = progress.getStatsForGame (i);
        rounds += stats.roundsPlayed;
        correct += stats.correctAnswers;

        const juce::String key (categoryForGame (gameManager.getGame (i).getName()));
        for (size_t f = 0; f < 4; ++f)
            if (key == familyKeys[f])
            {
                familyRounds[f] += stats.roundsPlayed;
                ++familyGames[f];
            }

        if (stats.roundsPlayed >= 20)
        {
            if (stats.getAccuracy() > bestAccuracy) { bestAccuracy = stats.getAccuracy(); bestIndex = i; }
            if (stats.getAccuracy() < weakAccuracy) { weakAccuracy = stats.getAccuracy(); weakIndex = i; }
        }
    }

    const auto seconds = progress.getPracticeSeconds();
    c.totals[0] = { juce::String (rounds), localisation.getText ("profile.rounds"), {} };
    c.totals[1] = { localisation.getText ("profile.daysValue", { { "n", juce::String (progress.getStreakDays()) } }),
                    localisation.getText ("profile.streak"), theme.accentWarm };
    c.totals[2] = { seconds >= 3600 ? localisation.getText ("profile.hoursValue", { { "h", juce::String (seconds / 3600) },
                                                                                    { "m", juce::String ((seconds % 3600) / 60) } })
                                    : localisation.getText ("profile.minutesValue", { { "m", juce::String (seconds / 60) } }),
                    localisation.getText ("profile.time"), {} };

    // --- Decibelo ------------------------------------------------------------
    c.periods = { localisation.getText ("profile.week"), localisation.getText ("profile.month"),
                  localisation.getText ("profile.all") };
    c.period = profilePeriod;
    c.history = ratingHistory (profilePeriod == 0 ? 7 : profilePeriod == 1 ? 30 : 365);
    c.historyCaption = localisation.getText ("profile.history");
    c.historyEmpty = account.isSignedIn() ? localisation.getText ("profile.historyStarts")
                                          : localisation.getText ("profile.historyNeedsAccount");

    const std::array<AbcTrainTheme::Family, 4> families {{ AbcTrainTheme::Family::frequency, AbcTrainTheme::Family::dynamics,
                                                           AbcTrainTheme::Family::space, AbcTrainTheme::Family::character }};
    c.familiesCaption = localisation.getText ("profile.families");

    for (size_t f = 0; f < 4; ++f)
    {
        c.familyColours[f] = AbcTrainTheme::accentFor (families[f]);

        ProfileScreenComponent::FamilyRow row;
        row.name = localisation.getText (familyKeys[f]);
        row.colour = c.familyColours[f];
        row.detail = localisation.getText ("profile.familyDetail", { { "rounds", juce::String (familyRounds[f]) },
                                                                    { "games", juce::String (familyGames[f]) } });
        const auto now = lastRatings[f];
        row.rating = now > 0 ? juce::String (now) : juce::String::fromUTF8 ("\xe2\x80\x94");

        // How far it moved over the days the chart shows.
        if (now > 0 && c.history.size() >= 2)
            for (const auto& day : c.history)
                if (day[f] > 0)
                {
                    const auto delta = now - day[f];
                    if (delta != 0)
                    {
                        row.delta = (delta > 0 ? "+" : juce::String::fromUTF8 ("\xe2\x88\x92")) + juce::String (std::abs (delta));
                        row.deltaUp = delta > 0;
                    }
                    break;
                }

        c.families.push_back (row);
    }

    // --- today and what to work on ------------------------------------------
    c.activityCaption = localisation.getText ("profile.activity");
    c.activity.add (localisation.getText ("profile.today", { { "m", juce::String (progress.getPracticeSecondsToday() / 60) } }));

    if (rounds > 0)
        c.activity.add (localisation.getText ("profile.accuracy", { { "p", juce::String (juce::roundToInt (100.0f * (float) correct / (float) rounds)) } }));

    if (bestIndex >= 0)
        c.activity.add (localisation.getText ("profile.strongest", { { "name", translateGameName (gameManager.getGame (bestIndex).getName(), localisation) } }));

    if (weakIndex >= 0 && weakIndex != bestIndex)
        c.activity.add (localisation.getText ("profile.weakest", { { "name", translateGameName (gameManager.getGame (weakIndex).getName(), localisation) } }));

    c.activity.addArray (activityLines (5));

    // --- the ways on ------------------------------------------------------------
    c.showPageLinks = compactLayout() || sideways();
    c.achievementsTitle = localisation.getText ("ui.achievements");
    c.achievementsDetail = localisation.getText ("profile.achievementsDetail",
                                                 { { "n", juce::String (progress.getNumAchievementsEarned()) } });
    c.settingsTitle = localisation.getText ("ui.settings");
    c.settingsDetail = localisation.getText ("profile.settingsDetail");
    c.supportTitle = localisation.getText ("support.title");
    c.supportDetail = localisation.getText ("support.detail");

    c.backLabel = localisation.getText ("ui.profile");
    c.supportPageTitle = localisation.getText ("support.title");
    c.supportBody = localisation.getText ("support.body");

    // No money in an iOS build: App Store rule 3.1.1 allows it only
    // through the store's own purchases, which come later.
   #if JUCE_IOS
    c.donationAllowed = false;
   #endif
    c.donateCaption = localisation.getText ("support.donateCaption");
    c.donateButton = localisation.getText ("support.donate");
    c.donateNote = localisation.getText ("support.donateNote");
    c.freeCaption = localisation.getText ("support.freeCaption");
    c.freeItems.add (localisation.getText ("support.star"));
    c.freeItems.add (localisation.getText ("support.share"));
    c.freeItems.add (localisation.getText ("support.feedback"));

    profileScreen.setContent (std::move (c));
}

void EarTrainerEditor::hideContentUnderNavPage()
{
    // A page under the bar covers the content but does not replace it, so
    // everything it covers has to be hidden as well as painted over.
    //
    // tools/ClickMap is what found this. With Settings open, the home
    // screen's "Continue" and both footer links were still live under the
    // page - invisible, full-size, and answering clicks aimed at a page
    // that had every right to expect them. A control you cannot see but
    // can still press is worse than one that is simply broken, because
    // nothing on screen explains what just happened.
    //
    // The same goes for sound. The exercise under the page used to keep
    // playing: open Training Sounds from a round and the round's clip ran
    // on under a page whose whole job is choosing what you hear.
    processor.setSignalEnabled (false);

    homeScreen.setVisible (false);
    focusBand.setVisible (false);
    continueButton.setVisible (false);
    donateLink.setVisible (false);
    soundkorbLink.setVisible (false);

    for (auto* c : { (juce::Component*) &gameIcon,
                     (juce::Component*) &currentGameLabel, (juce::Component*) &instructionLabel,
                     (juce::Component*) &feedbackLabel, (juce::Component*) &choiceSlider,
                     (juce::Component*) &practiceButton, (juce::Component*) &survivalButton,
                     (juce::Component*) &blitzButton,   (juce::Component*) &modeButton,
                     (juce::Component*) &answerButton,
                     (juce::Component*) &hintButton,
                     (juce::Component*) &beforeButton, (juce::Component*) &afterButton,
                     (juce::Component*) &runStatusLabel, (juce::Component*) &scoreLabel,
                     (juce::Component*) &levelProgressLabel,
                     (juce::Component*) &instructionsButton })
    {
        c->setVisible (false);
    }
}

void EarTrainerEditor::rebuildHomeSections()
{
    auto& gameManager = processor.getGameManager();
    auto& progress = processor.getProgressManager();

    const auto makeCard = [&] (int i)
    {
        const auto englishName = gameManager.getGame (i).getName();

        HomeScreenComponent::CardInfo card;
        card.gameIndex = i;
        card.name = translateGameName (englishName, localisation);
        // The English name sits under the translated one so somebody
        // learning this in Russian can still read an English plugin
        // manual. In English that makes every card say its own name
        // twice, which is noise wearing the costume of a subtitle.
        card.englishName = localisation.getCurrentLanguage().startsWithIgnoreCase ("en")
                               ? juce::String()
                               : juce::String (englishName);
        card.benefit = translateGameBenefit (englishName, localisation);
        card.icon = AppIcons::iconForGameName (englishName);
        card.isCurrent = (i == gameManager.getActiveGameIndex());
        card.isFavourite = progress.isFavouriteGame (i);

        card.level = progress.getLevelForGame (i);
        card.bestLevel = progress.getBestLevelForGame (i);

        // The number on the right is the *measured* threshold (the mean of
        // the staircase's recent turning points, ADR 040) once there are
        // enough of them; before that, the record. The ruler's fill stays
        // the record either way.
        const auto shownLevel = progress.hasThresholdForGame (i)
                                    ? juce::jlimit (1, ProgressManager::maxLevel,
                                                    juce::roundToInt (progress.getThresholdLevelForGame (i)))
                                    : card.bestLevel;
        card.levelText = formatLevel (gameManager.getGame (i), shownLevel, localisation);
        card.rankText = rankFor (shownLevel, localisation);
        card.levelIsNumber = gameManager.getGame (i).describeLevel (shownLevel).unit
                                 != Game::LevelMeaning::Unit::none;
        card.accent = tintForGame (englishName);

        const auto stats = progress.getStatsForGame (i);
        // Spelled out. "10%  ·  29" made the reader work out which number
        // was which and what either measured.
        // Never blank. An untouched exercise used to leave this line
        // empty, which turned two thirds of a fresh install's home screen
        // into outlined boxes with a name in the corner - the app looking
        // unfinished on the one screen everybody sees first.
        card.statsLine = stats.roundsPlayed == 0
                             ? localisation.getText ("ui.tileNotStarted")
                             : localisation.getText ("ui.tileStats",
                                                      { { "accuracy", juce::String (juce::roundToInt (stats.getAccuracy() * 100.0f)) },
                                                        { "rounds", juce::String (stats.roundsPlayed) } });

        return card;
    };

    // Grouped by the *skill* each exercise builds, because that is the
    // question somebody arriving actually has - "I cannot hear where
    // things sit in the stereo field" is a family, not an exercise. A flat
    // grid answered a different question ("what is there"), which is only
    // interesting on the first day.
    //
    // Starred exercises come first, in a family of their own, so caring
    // about something moves it to the top of the page rather than
    // duplicating it into a second copy further down.
    static const std::array<const char*, 4> familyOrder {{
        "home.category.frequency", "home.category.dynamics",
        "home.category.space", "home.category.character"
    }};

    // The English family name, always shown under the translated one: it
    // is what the rest of the industry calls this, and somebody learning
    // the subject in Russian still has to read English plugin manuals.
    const auto englishFamilyName = [] (const juce::String& key) -> const char*
    {
        if (key == "home.category.frequency") return "Frequency";
        if (key == "home.category.dynamics")  return "Dynamics";
        if (key == "home.category.space")     return "Space";
        return "Character";
    };

    // The English name under the translated one earns its line in the
    // eleven languages that are not English. In English it is the same
    // word twice, and "SPACE & STEREO  SPACE" is worse than twice.
    const auto showEnglishSecondName = ! localisation.getCurrentLanguage().startsWithIgnoreCase ("en");

    const auto secondName = [showEnglishSecondName] (const juce::String& english) -> juce::String
    {
        return showEnglishSecondName ? english : juce::String();
    };

    std::vector<HomeScreenComponent::CardInfo> cards;

    for (int i = 0; i < gameManager.getNumGames(); ++i)
        if (progress.isFavouriteGame (i))
        {
            auto card = makeCard (i);
            card.sectionTitle = localisation.getText ("home.yourFocus");
            card.sectionSubtitle = secondName ("Your focus");
            cards.push_back (std::move (card));
        }

    for (const auto* familyKey : familyOrder)
        for (int i = 0; i < gameManager.getNumGames(); ++i)
        {
            if (progress.isFavouriteGame (i))
                continue;

            const auto name = gameManager.getGame (i).getName();

            if (juce::String (categoryForGame (name)) != familyKey)
                continue;

            auto card = makeCard (i);
            card.sectionTitle = localisation.getText (familyKey);
            card.sectionSubtitle = secondName (englishFamilyName (familyKey));
            cards.push_back (std::move (card));
        }

    // How many exercises each family holds, worded once and written onto
    // every card of that family - the view starts a new section when the
    // title changes and reads the heading fields off the first card.
    {
        std::map<juce::String, int> perFamily;
        for (const auto& card : cards)
            ++perFamily[card.sectionTitle];

        for (auto& card : cards)
            card.sectionCount = localisation.getText (
                "ui.familyCount", { { "count", juce::String (perFamily[card.sectionTitle]) } });
    }

    homeScreen.setLevelCaption (localisation.getText ("ui.levelWord"));
    homeScreen.setCards (std::move (cards));

    // No badge strip any more: achievements have their own page (ADR 035).
}

void EarTrainerEditor::refreshLocalisedText()
{
    supportScreen.refresh();
    settingsScreen.refresh();
    hearingTestScreen.refreshText();
    instructionsButton.setTooltip (localisation.getText ("ui.showInstructions"));
    donateLink.setButtonText (localisation.getText ("ui.support"));
    endRunButton.setButtonText (localisation.getText ("ui.endRun"));

    {
        TrainingSoundsComponent::Strings sounds;
        sounds.title              = localisation.getText ("ui.trainingSounds");
        sounds.sourceSection      = localisation.getText ("ui.soundsSource");
        sounds.trainOnSection     = localisation.getText ("ui.soundsTrainOn");
        sounds.chooseFolder       = localisation.getText ("ui.chooseFolder");
        sounds.openFolder         = localisation.getText ("ui.openFolder");
        sounds.pinkNoise          = localisation.getText ("ui.pinkNoise");
        sounds.close              = localisation.getText ("ui.close");
        sounds.empty              = localisation.getText ("ui.soundsEmpty");
        sounds.pickCategory       = localisation.getText ("ui.soundsPickCategory");
        sounds.clipsHeading       = localisation.getText ("ui.soundsClips");
        sounds.importAndSort      = localisation.getText ("ui.importAndSort");
        sounds.importing          = localisation.getText ("ui.importing");
        sounds.importedClips      = localisation.getText ("ui.importedClips");
        sounds.importedNothing    = localisation.getText ("ui.importedNothing");
        sounds.importHint         = localisation.getText ("ui.importHint");
        sounds.packs              = localisation.getText ("sounds.packs");
        sounds.packsLoading       = localisation.getText ("sounds.packsLoading");
        sounds.packsNone          = localisation.getText ("sounds.packsNone");
        sounds.packsOffline       = localisation.getText ("sounds.packsOffline");
        sounds.packsDownloading   = localisation.getText ("sounds.packsDownloading");
        sounds.trainingOnPinkNoise= localisation.getText ("ui.soundsOnPinkNoise");
        sounds.trainingOnFile     = localisation.getText ("ui.soundsOnFile");
        sounds.shuffling          = localisation.getText ("ui.soundsShuffling");
        sounds.builtInPercussive  = localisation.getText ("ui.soundsBuiltInPercussive");
        sounds.builtInSustained   = localisation.getText ("ui.soundsBuiltInSustained");
        sounds.builtInLoops       = localisation.getText ("ui.soundsBuiltInLoops");
        sounds.builtInDrums       = localisation.getText ("ui.soundsBuiltInDrums");
        sounds.builtInInstruments = localisation.getText ("ui.soundsBuiltInInstruments");
        sounds.builtInVoice       = localisation.getText ("ui.soundsBuiltInVoice");
        sounds.exerciseSound      = localisation.getText ("ui.soundsExercise");
        sounds.trainingOnExerciseSound = localisation.getText ("ui.soundsOnExercise");
        sounds.credits            = localisation.getText ("ui.credits");
        sounds.clipsCaption       = localisation.getText ("ui.sounds.clipsCaption");
        sounds.allClips           = localisation.getText ("ui.sounds.allClips");
        sounds.thisClip           = localisation.getText ("ui.sounds.thisClip");

        for (int i = 0; i < InstrumentLabel::numInstruments; ++i)
            sounds.instrumentNames.add (localisation.getText (InstrumentLabel::nameKeyFor ((InstrumentLabel::Instrument) i)));

        sounds.mySounds           = localisation.getText ("ui.sounds.mySounds");
        sounds.fragmentFromTrack  = localisation.getText ("ui.sounds.fragmentFromTrack");
        sounds.selectHint         = localisation.getText ("ui.sounds.selectHint");
        sounds.trackHint          = localisation.getText ("ui.sounds.trackHint");
        sounds.saveFragment       = localisation.getText ("ui.sounds.saveFragment");
        sounds.cancelSelection    = localisation.getText ("ui.sounds.cancelSelection");
        sounds.fragmentOnGrid     = localisation.getText ("ui.sounds.fragmentOnGrid");
        sounds.fragmentOnBeats    = localisation.getText ("ui.sounds.fragmentOnBeats");
        sounds.fragmentFree       = localisation.getText ("ui.sounds.fragmentFree");
        sounds.fragmentSaved      = localisation.getText ("ui.sounds.fragmentSaved");
        sounds.fragmentTooShort   = localisation.getText ("ui.sounds.fragmentTooShort");
        sounds.deleteClip         = localisation.getText ("ui.sounds.deleteClip");
        sounds.deleteConfirm      = localisation.getText ("ui.sounds.deleteConfirm");
        sounds.deleteYes          = localisation.getText ("ui.sounds.deleteYes");
        sounds.deleteNo           = localisation.getText ("ui.sounds.deleteNo");
        sounds.deleted            = localisation.getText ("ui.sounds.deleted");
        sounds.selectAll          = localisation.getText ("ui.sounds.selectAll");
        sounds.clearChecked       = localisation.getText ("ui.sounds.clearChecked");
        sounds.deleteChecked      = localisation.getText ("ui.sounds.deleteChecked");
        sounds.checkedCount       = localisation.getText ("ui.sounds.checkedCount");
        sounds.bulkConfirm        = localisation.getText ("ui.sounds.bulkConfirm");
        sounds.bulkDeleted        = localisation.getText ("ui.sounds.bulkDeleted");
        sounds.checkHint          = localisation.getText ("ui.sounds.checkHint");
        sounds.languageCode       = localisation.getCurrentLanguage();

        trainingSounds.setStrings (std::move (sounds));
    }

    titleLabel.setText (localisation.getText ("app.eartrainer.name"), juce::dontSendNotification);
    studioScreen.setOwnPluginLabel (localisation.getText ("own.button"));
    if (auto* own = dynamic_cast<OwnPluginsPanel*> (studioScreen.getOwnPluginPanel()))
        own->setStrings (ownPluginStrings());
    studioScreen.setLabels (localisation.getText ("ui.studio.caption"), localisation.getText ("lessons.open"),
                            localisation.getText ("studio.rotate"));
    lessonsWindow.reset();   // its words are in the old language; made again when asked
    refreshLiveStrings();
    topNav.setLabels ({ localisation.getText ("ui.trainings"),
                        localisation.getText ("ui.studio"),
                        localisation.getText ("ui.achievements"),
                        localisation.getText ("ui.trainingSounds"),
                        localisation.getText ("ui.settings"),
                        localisation.getText ("ui.live"),
                        localisation.getText ("ui.profile") },
                      localisation.getText ("ui.streak"));


    {
        continueButton.setButtonText (localisation.getText ("ui.continue"));
        practiceButton.setButtonText (localisation.getText ("ui.modePractice"));
        survivalButton.setButtonText (localisation.getText ("ui.modeSurvival"));
        blitzButton.setButtonText (localisation.getText ("ui.modeBlitz"));
        answerButton.setButtonText (localisation.getText ("training.answer"));
    }

    // Three strings that a language change was leaving in the old
    // language, caught by recording the switch and watching it happen.
    //
    // The A/B captions and the hint's price are written by their own
    // refreshers, which nothing here was calling; and the answer panel's
    // placeholder is only written when the panel is *rebuilt*, which a
    // language change does not trigger for the four scale exercises -
    // their choice labels are grid marks and do not translate, so
    // choiceSliderMatchesGame correctly sees no change and correctly does
    // nothing. Correct, and still the wrong outcome for the one string
    // that did need writing.
    refreshBeforeAfter();
    refreshHintButton();
    // A ruler has no zones to click. One key served both modes, so the
    // four scale exercises told you to "click a zone to answer" beside a
    // continuous axis that has none.
    {
        const auto onRuler = processor.getGameManager().getActiveGame().usesContinuousScale();
        const auto how = localisation.getText (onRuler ? "ui.dragOnScale" : "ui.dragToChoose");

        choiceSlider.setPlaceholderText (how);

        // The same sentence, once, over the scale rather than inside it -
        // where it was the placeholder text of the control it describes,
        // and so disappeared the moment anybody used the control.
        answerHeadingText = localisation.getText ("ui.yourAnswer") + "  \u00b7  " + how;
    }

    rebuildGameSelectorItems();
    rebuildHomeSections();
    refreshFromGameState();
    refreshFromProgressState();

    // The screen title is *drawn*, not a Label, so nothing above repaints
    // it. Without this the language changed everywhere except the one
    // word at the top left, which is the first thing anybody looks at.
    repaint();
}

bool EarTrainerEditor::choiceSliderMatchesGame (Game& game) const
{
    // A continuous game has no named choices at all - its ruler is the
    // grid marks, which don't move between rounds - so comparing labels
    // there would rebuild the scale every single round for nothing.
    //
    // The tolerance still has to be compared, though. It is the one thing
    // on this screen that says out loud what a level *is*, and it only
    // changes when the player earns a level - at which point the count
    // this used to compare on its own has not moved, so the band kept the
    // previous level's width until the player left the exercise and came
    // back. The reward for passing a five-in-a-row promotion was invisible
    // in the exact place it should have been most visible.
    if (game.usesContinuousScale())
        return choiceSlider.getNumChoices() == game.getNumChoices()
                && std::abs (choiceSlider.getToleranceNormalised()
                              - game.getToleranceNormalised()) < 1.0e-6f;

    const auto& shown = choiceSlider.getChoiceLabels();

    if (shown.size() != game.getNumChoices())
        return false;

    for (int i = 0; i < shown.size(); ++i)
        if (shown[i] != translateChoiceLabel (game.getChoiceLabel (i), localisation))
            return false;

    return true;
}

void EarTrainerEditor::rebuildChoiceSlider()
{
    // A new exercise may hint differently (narrow the scale / show the
    // sound), and the button says which.
    if (! hintRevealed)
        refreshHintButton();

    auto& game = processor.getGameManager().getActiveGame();

    juce::StringArray labels;
    for (int i = 0; i < game.getNumChoices(); ++i)
        labels.add (translateChoiceLabel (game.getChoiceLabel (i), localisation));

    // setChoices() itself resets to an unanswered/no-preview state - unlike
    // the old per-choice TextButtons (see decisions/014's fadeIn-collapse
    // bug), this is one persistent Component whose bounds resized() has
    // already assigned, so there's no destroy/recreate-before-layout
    // ordering hazard here to begin with.
    choiceSlider.setChoices (labels);

    // What each option sounds like, beside the name. Only on the
    // categorical exercises: a ruler's "options" are every value on an
    // axis, and there is nothing to say about 1.1 kHz that the number does
    // not already say.
    if (! game.usesContinuousScale())
    {
        juce::StringArray notes;
        auto anyNote = false;

        for (int i = 0; i < game.getNumChoices(); ++i)
        {
            notes.add (describeChoice (game.getChoiceKey (i), localisation));
            anyNote = anyNote || notes[i].isNotEmpty();
        }

        choiceSlider.setOptionNotes (anyNote ? notes : juce::StringArray(),
                                      anyNote ? localisation.getText ("ui.optionNumber")
                                              : juce::String());
    }
    else
    {
        choiceSlider.setOptionNotes ({}, {});
    }

    if (game.usesContinuousScale())
    {
        // The ruler and its tolerance both come from the game, so the
        // widget needs no idea what a frequency or a decibel is.
        // The game writes its axis in English; the scale shows it in the
        // player's units ("632 Гц", "1,4 кГц").
        auto marks = game.getGridMarks();

        for (auto& mark : marks)
            mark.label = localiseValueText (mark.label, localisation);

        choiceSlider.setContinuousScale (std::move (marks),
                                          game.getToleranceNormalised(),
                                          [&game, this] (float t)
                                          { return localiseValueText (game.formatNormalisedValue (t), localisation); });
        choiceSlider.setIllustration (game.getScaleIllustration(), game.getScaleOctaves());
        choiceSlider.setShowsGrip (touchFirst());
    }
    else
    {
        choiceSlider.setDiscreteScale();
        choiceSlider.setIllustration (Game::ScaleIllustration::none, 0.0f);
    }

    // No axis caption on either scale. It used to read "< first - last >"
    // to say which way the scale ran, which earned its place back when a
    // discrete game showed up to nine small labels in two staggered rows.
    // Now every categorical game offers exactly two, each written large
    // across its own half of the panel, so the caption was repeating the
    // only two words already on screen - and doing it in the strip the
    // panel had grown into.
    choiceSlider.setAxisCaption ({});

    // A ruler has no zones to click. One key served both modes, so the
    // four scale exercises told you to "click a zone to answer" beside a
    // continuous axis that has none.
    {
        const auto onRuler = processor.getGameManager().getActiveGame().usesContinuousScale();
        const auto how = localisation.getText (onRuler ? "ui.dragOnScale" : "ui.dragToChoose");

        choiceSlider.setPlaceholderText (how);
        answerHeadingText = localisation.getText ("ui.yourAnswer") + "  \u00b7  " + how;
    }
}

void EarTrainerEditor::choiceButtonClicked (int choiceIndex)
{
    if (! session.isRunActive())
        return;   // survival/blitz run is over - the answer would score nothing

    auto& game = processor.getGameManager().getActiveGame();
    game.submitAnswer (choiceIndex);
    afterAnswer (game.wasLastAnswerCorrect());
}

void EarTrainerEditor::setPlayProcessed (bool shouldPlayProcessed)
{
    processor.getGameManager().getActiveGame().setPlayProcessed (shouldPlayProcessed);
    refreshBeforeAfter();
}

void EarTrainerEditor::refreshBeforeAfter()
{
    auto& game = processor.getGameManager().getActiveGame();
    const auto onTraining = (currentScreen == Screen::training);
    const auto runOver = ! session.isRunActive();

    // When a run has ended, the restart button takes the A/B row's place:
    // comparing before and after is pointless once there's nothing left
    // to answer, and the one thing you *do* want is another go.
    restartButton.setVisible (onTraining && runOver);
    restartButton.setButtonText (localisation.getText ("ui.startAgain"));

    const auto supported = game.supportsBeforeAfter() && ! runOver;

    beforeButton.setVisible (supported && onTraining);
    afterButton.setVisible (supported && onTraining);

    if (! supported)
        return;

    beforeButton.setButtonText (translateAbLabel (game.getBeforeLabel(), localisation));
    afterButton.setButtonText (translateAbLabel (game.getAfterLabel(), localisation));

    // The active side is coloured; the other is left plain. Two buttons
    // where one is lit says "you are hearing this one" without asking the
    // player to read.
    const auto& theme = AbcTrainTheme::current();
    const auto processed = game.isPlayingProcessed();

    beforeButton.setColour (juce::TextButton::buttonColourId,
                             processed ? theme.widgetBackground : theme.accent.withAlpha (0.55f));
    afterButton.setColour (juce::TextButton::buttonColourId,
                            processed ? theme.accent.withAlpha (0.55f) : theme.widgetBackground);
}

void EarTrainerEditor::requestHint()
{
    if (hintRevealed)
        return;

    if (! session.spendHint())
    {
        // Refused - say why rather than doing nothing, the same rule the
        // "Updates" button had to learn (see decisions/014).
        hintButton.setButtonText (localisation.getText ("ui.hintTooExpensive"));

        juce::Component::SafePointer<EarTrainerEditor> safeThis (this);
        juce::Timer::callAfterDelay (2000, [safeThis]
        {
            if (safeThis == nullptr)
                return;

            safeThis->refreshHintButton();
        });
        return;
    }

    hintRevealed = true;

    auto& game = processor.getGameManager().getActiveGame();
    const auto halfWidth = game.getHintHalfWidthNormalised();

    if (halfWidth > 0.0f)
    {
        // Deliberately not centred on the answer. A region whose middle is
        // the answer is the answer with extra steps - you would click the
        // centre without listening and be right every time. Offsetting it
        // keeps the whole region live: the answer is somewhere in here and
        // you still have to find it.
        hintCentreForRound = Game::hintCentreFor (game.getCorrectNormalised(), halfWidth,
                                                   hintRandom.nextFloat());
        choiceSlider.setHintCaption (localisation.getText ("ui.hintRegion"));
        choiceSlider.setHintRegion (hintCentreForRound, halfWidth);
    }
    else
    {
        vectorscope.reset();
        hintWaveform.reset();
        hintWaveform.setTrainerMode (true, localisation.getText ("ui.crestCaption"));
        hintWaveform.setAccentColour (AbcTrainTheme::accentFor (AbcTrainTheme::Family::dynamics));
        hintSpectrum.setSampleRate (processor.getSampleRate() > 0.0 ? processor.getSampleRate() : 44100.0);

        if (auto* reverb = dynamic_cast<ReverbGame*> (&game))
        {
            hintEcho.setStrings ({ localisation.getText ("lp.echo.dry"), localisation.getText ("lp.echo.first"),
                                   localisation.getText ("lp.echo.tail"), localisation.getText ("unit.s") });
            hintEcho.setAccentColour (AbcTrainTheme::accentFor (AbcTrainTheme::Family::space));
            hintEcho.setDecimalSeparator (localDecimal (0.5f, 1, localisation).containsChar (',') ? "," : ".");
            hintEcho.update (reverb->getRoundSetting(), true);
        }
    }

    refreshRunStatus();
    refreshHintButton();

    // The panel does not exist in the layout until now, so the window has
    // to grow to make room for it - resized() sets the scopes' bounds and
    // visibility from hintRevealed.
    applyWindowSize();
}

void EarTrainerEditor::refreshHintButton()
{
    // The price goes on the button, not next to it. A caption beside a
    // glyph made you read two things to answer one question, and made the
    // glyph itself look like a decoration rather than the control.
    if (hintRevealed)
    {
        hintButton.setEnabled (false);
        hintButton.setButtonText (localisation.getText ("ui.hintShown"));
        return;
    }

    hintButton.setEnabled (session.isRunActive());

    // Say what the hint will do. On a ruler exercise it narrows the scale -
    // there is no picture of the sound - and a button promising "show the
    // sound" that then only shaded the scale read as a hint that did
    // nothing (reported on Guess the Band).
    const auto narrows = processor.getGameManager().getActiveGame().getHintHalfWidthNormalised() > 0.0f;
    const juce::String stem = narrows ? "ui.hintNarrow" : "ui.hint";

    switch (session.getMode())
    {
        case SessionManager::Mode::survival:
            hintButton.setButtonText (localisation.getText (stem + "CostLife"));
            break;
        case SessionManager::Mode::blitz:
            hintButton.setButtonText (localisation.getText (stem + "CostSeconds",
                                                            { { "seconds", juce::String (SessionManager::blitzHintSeconds) } }));
            break;
        default:
            hintButton.setButtonText (localisation.getText (stem + "Free"));
            break;
    }
}

void EarTrainerEditor::afterAnswer (bool wasCorrect)
{
    // Precision counts (the author's call): on a ruler exercise a right
    // answer earns up to 0.9 more for how close it landed.
    const auto& game = processor.getGameManager().getActiveGame();
    const auto precision = game.usesContinuousScale() ? game.getAnswerQuality() : -1.0f;
    if (onlineRun)
    {
        // The server scores it (ADR 048): send what was chosen and what this
        // round says is right; the duel round is counted when the server
        // closes the round (registerOnlineResults), with the opponent's.
        auto* fields = new juce::DynamicObject();
        fields->setProperty ("continuous", game.usesContinuousScale());
        fields->setProperty ("chosen", game.getChosenChoiceIndex());
        fields->setProperty ("correct", game.getCorrectChoiceIndex());
        if (game.usesContinuousScale())
        {
            fields->setProperty ("chosenNorm", (double) game.getChosenNormalised());
            fields->setProperty ("correctNorm", (double) game.getCorrectNormalised());
            fields->setProperty ("tolerance", (double) game.getToleranceNormalised());
        }
        onlineBattle.answer (juce::var (fields));
        refreshRunStatus();
        return;
    }

    if (session.getMode() == SessionManager::Mode::duel)
    {
        // The bot hears the same round at the same level and answers with
        // an error drawn from its hearing profile (PerceptualModel, ADR 049);
        // both errors become damage.
        const auto index = processor.getGameManager().getActiveGameIndex();
        const auto level = processor.getProgressManager().getLevelForGame (index);
        const auto bot = makePerceptualModel (session.getOpponent())
                             ->answer ({ index, level, game.getSkillBucketForRound(), game.usesContinuousScale() }, duelRandom);
        session.registerBattleRound (game.answerErrorRelative(), bot.relativeError, precision);
    }
    else
    {
        session.registerAnswer (wasCorrect, precision);
    }

    if (wasCorrect && session.getLastPointsTenths() > 0)
        pointsFlyup.show ("+" + localDecimal ((float) session.getLastPointsTenths() / 10.0f, 1, localisation),
                          AbcTrainTheme::current().positive);
    refreshRunStatus();
    refreshBeforeAfter();

    // Auto-advance: the player shouldn't have to press a button between
    // every question. The delay is longer after a wrong answer (more to
    // read) and zero once a run has ended, so the final result stays on
    // screen instead of being replaced by another round.
    const auto delayMs = session.getAutoAdvanceDelayMs (wasCorrect);
    if (delayMs <= 0)
        return;

    const auto advanceId = ++pendingAdvanceId;
    juce::Component::SafePointer<EarTrainerEditor> safeThis (this);

    juce::Timer::callAfterDelay (delayMs, [safeThis, advanceId]
    {
        // Ignore if the editor closed, or if anything started a newer
        // round in the meantime (game switch, mode switch, manual New
        // Round) - otherwise a queued advance would land on a run the
        // player has already left.
        if (safeThis == nullptr || safeThis->pendingAdvanceId != advanceId)
            return;

        if (! safeThis->session.isRunActive())
            return;

        // A bought hint lasts one round. Without this it survived every
        // auto-advance, so one purchase quietly bought the rest of the
        // run - which is not what was paid for.
        safeThis->clearHint();
        safeThis->processor.getGameManager().getActiveGame().setPlayProcessed (false);
        safeThis->refreshBeforeAfter();
        safeThis->processor.getGameManager().getActiveGame().newRound();

        // The player may have left for a page from the bar while the
        // advance was pending: the new round is dealt, but the page stays
        // on top and silent - nothing of the round may come back under it.
        if (safeThis->navPageOpen())
            safeThis->hideContentUnderNavPage();
    });
}

bool EarTrainerEditor::navPageOpen() const
{
    return studioScreen.isVisible() || achievementsScreen.isVisible() || trainingSounds.isVisible()
        || settingsScreen.isVisible() || liveScreen.isVisible() || profileScreen.isVisible()
        || hearingTestScreen.isVisible();
}

void EarTrainerEditor::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    // A language change also needs the game-selector's item text and
    // title/button text rebuilt, which refreshFromGameState()/
    // refreshFromProgressState() alone don't cover - but rebuilding the
    // combo box's items on *every* game-answer/progress tick (not just a
    // language switch) would be wasteful and could visibly flicker it,
    // so only take that heavier path when LocalisationManager itself is
    // the broadcaster.
    if (source == &localisation)
    {
        refreshLocalisedText();
        return;
    }

    refreshFromGameState();
    refreshFromProgressState();
}

Game::HintView EarTrainerEditor::activeHintView() const
{
    return processor.getGameManager().getActiveGame().getHintView();
}

void EarTrainerEditor::refreshFromGameState()
{
    refreshRailStatus();

    auto& game = processor.getGameManager().getActiveGame();

    // The choices a round offers can change without the *count* changing.
    // This used to compare counts alone, which was true enough when a
    // game's labels were a fixed table and only ReverbGame's length moved
    // (on level-up). Now every categorical exercise offers exactly two,
    // redrawn each round from its family - so the count is permanently 2
    // and comparing it meant the panel kept last round's two names while
    // the verdict came from this round's. Caught by rendering an answered
    // zoned round: it read "It was Chamber reverb" over zones labelled
    // Hall and Room.
    //
    // Still only at the start of a fresh round, never mid-reveal, so the
    // names don't change out from under an answer being shown.
    if (! game.hasAnswered() && ! choiceSliderMatchesGame (game))
        rebuildChoiceSlider();

    gameIcon.setIcon (AppIcons::iconForGameName (game.getName()));

    // Must be refreshed here, not only in rebuildGameSelectorItems(): a
    // real bug caught by picking a card and watching the icon and
    // instructions change while the name above them kept showing the
    // previous exercise. rebuildGameSelectorItems() only runs on a
    // language change, which a game switch is not.
    currentGameLabel.setText (translateGameName (game.getName(), localisation),
                               juce::dontSendNotification);

    instructionLabel.setText (translateGameInstructions (game.getName(), game.getInstructions(), localisation),
                               juce::dontSendNotification);

    // The score line answers "am I getting better" - and now also "what
    // has to happen for the level to change", which nothing on screen
    // said before. Three states, because there are exactly three:
    // climbing toward the threshold, sitting the promotion test, or done.
    {
        auto& progress = processor.getProgressManager();
        const auto index = processor.getGameManager().getActiveGameIndex();

        const auto tally = localisation.getText ("ui.score",
                                                  { { "correct", juce::String (game.getScore()) },
                                                    { "total", juce::String (game.getRoundsPlayed()) } });

        // The threshold this step stands for, in the exercise's own
        // units - "threshold ±0,35 oct" - rather than points toward a
        // number (ADR 035).
        const auto levelLine = localisation.getText ("ui.thresholdCaption") + "  "
                                   + formatLevel (game, progress.getLevelForGame (index), localisation);

        // Two lines, not one: at 120px the pair was ellipsised down to
        // "До уровня 2: ..." - a progress readout that will not tell you
        // the progress.
        scoreLabel.setText (tally, juce::dontSendNotification);
        levelProgressLabel.setText (levelLine, juce::dontSendNotification);

        // Pips mirror whichever exercise is now active; the collapse rule
        // re-evaluates as answers accumulate, and a change of verdict
        // needs a re-layout since the exercise section's height depends
        // on it.
        if (currentScreen == Screen::training)
        {
            promotionPips.setVisible (session.getMode() != SessionManager::Mode::duel);
            promotionPips.set (progress.getStepRunForGame (index), progress.getStepUpAfter());

            const auto wantInstructions = shouldShowInstructions();
            if (instructionLabel.isVisible() != wantInstructions)
            {
                instructionLabel.setVisible (wantInstructions);
                resized();
            }
        }
    }

    if (game.hasAnswered())
    {
        if (game.usesContinuousScale())
        {
            choiceSlider.setIllustrationDirection (game.getAnswerDirection());
            choiceSlider.showContinuousAnswer (game.getChosenNormalised(),
                                                game.getCorrectNormalised(),
                                                game.wasLastAnswerCorrect());
        }
        else
            choiceSlider.showAnswer (game.getCorrectChoiceIndex(), game.getChosenChoiceIndex(), game.wasLastAnswerCorrect());

        feedbackLabel.setText (localisedFeedback (game, localisation), juce::dontSendNotification);
        feedbackLabel.setColour (juce::Label::textColourId, game.wasLastAnswerCorrect() ? AbcTrainTheme::current().positive : AbcTrainTheme::current().negative);
    }
    else
    {
        choiceSlider.resetForNewRound();
        feedbackLabel.setText ({}, juce::dontSendNotification);
        feedbackLabel.setColour (juce::Label::textColourId, AbcTrainTheme::current().text);
    }
}

void EarTrainerEditor::refreshFromProgressState()
{
    auto& progress = processor.getProgressManager();

    // Built here rather than in ProgressManager, so both the sentence and
    // the exercise name inside it are in the player's own language.
    const auto challengeIndex = progress.getDailyChallengeGameIndex();
    const auto challengeEnglishName = processor.getGameManager().getGame (challengeIndex).getName();

    FocusBand::State banner;
    banner.kicker = localisation.getText ("home.yourFocus") + "  \u00b7  "
                        + localisation.getText ("ui.today");
    banner.challengeLine = localisation.getText (
        progress.isDailyChallengeComplete() ? "ui.dailyDone" : "ui.daily",
        { { "count", juce::String (progress.getDailyChallengeTargetStreak()) },
          { "game", translateGameName (challengeEnglishName, localisation) } });

    banner.challengeTarget = progress.getDailyChallengeTargetStreak();
    // Capped at the target: the run that completes the challenge keeps
    // going, and a sixth filled segment on a five-segment bar would be a
    // bug on screen rather than a bonus.
    banner.challengeDone = juce::jmin (banner.challengeTarget,
                                        progress.getConsecutiveCorrectForGame (challengeIndex));

    // Why this exercise, not what it pays: it is the one with the lowest
    // record (ProgressManager::generateDailyChallengeForDate).
    banner.rewardLine = localisation.getText ("ui.dailyReward2");

    banner.progressCaption = localisation.getText ("ui.ofCount",
                                                    { { "done", juce::String (banner.challengeDone) },
                                                      { "total", juce::String (banner.challengeTarget) } });

    // The threshold on the exercise the task is about. "Overall level"
    // was the maximum across nine exercises, which read as a total and
    // made one well-drilled exercise look like the whole ladder done.
    banner.levelCaption = localisation.getText ("ui.thresholdCaption");
    banner.levelText = formatLevel (processor.getGameManager().getGame (challengeIndex),
                                    progress.getBestLevelForGame (challengeIndex), localisation);
    banner.challengeComplete = progress.isDailyChallengeComplete();
    banner.challengeAccent = tintForGame (challengeEnglishName);

    focusBand.setState (std::move (banner));
}

void EarTrainerEditor::refreshLiveStrings()
{
    LiveScreenComponent::Strings s;
    const auto g = [this] (const char* key, const juce::String& fallback)
    {
        const auto text = localisation.getText (key);
        return text == key || text.isEmpty() ? fallback : text;
    };

    s.seminar = g ("live.seminar", s.seminar);
    s.battle = g ("live.battle", s.battle);
    s.rating = g ("live.rating", s.rating);
    s.notSignedIn = g ("live.notSignedIn", s.notSignedIn);
    s.signIn = g ("live.signIn", s.signIn);
    s.signOut = g ("live.signOut", s.signOut);
    s.joinTitle = g ("live.joinTitle", s.joinTitle);
    s.joinHint = g ("live.joinHint", s.joinHint);
    s.joinCode = g ("live.joinCode", s.joinCode);
    s.join = g ("live.join", s.join);
    s.hostTitle = g ("live.hostTitle", s.hostTitle);
    s.where = g ("live.where", s.where);
    s.online = g ("live.online", s.online);
    s.local = g ("live.local", s.local);
    s.localHint = g ("live.localHint", s.localHint);
    s.onlineHint = g ("live.onlineHint", s.onlineHint);
    s.who = g ("live.who", s.who);
    s.anyone = g ("live.anyone", s.anyone);
    s.listOnly = g ("live.listOnly", s.listOnly);
    s.families = g ("live.families", s.families);
    s.rounds = g ("live.rounds", s.rounds);
    s.freq = g ("live.freq", s.freq);
    s.dyn = g ("live.dyn", s.dyn);
    s.space = g ("live.space", s.space);
    s.character = g ("live.character", s.character);
    s.invites = g ("live.invites", s.invites);
    s.openRoom = g ("live.openRoom", s.openRoom);
    s.roomOpenLocal = g ("live.roomOpenLocal", s.roomOpenLocal);
    s.roomOpenOnline = g ("live.roomOpenOnline", s.roomOpenOnline);
    s.typeAddress = g ("live.typeAddress", s.typeAddress);
    s.sameWifi = g ("live.sameWifi", s.sameWifi);
    s.joined = g ("live.joined", s.joined);
    s.projector = g ("live.projector", s.projector);
    s.start = g ("live.start", s.start);
    s.closeRoom = g ("live.closeRoom", s.closeRoom);
    s.resultsLocal = g ("live.resultsLocal", s.resultsLocal);
    s.invitesTitle = g ("live.invitesTitle", s.invitesTitle);
    s.invitesHint = g ("live.invitesHint", s.invitesHint);
    s.makeCodes = g ("live.makeCodes", s.makeCodes);
    s.printCodes = g ("live.printCodes", s.printCodes);
    s.mailCodes = g ("live.mailCodes", s.mailCodes);
    s.done = g ("live.done", s.done);
    s.localNoMail = g ("live.localNoMail", s.localNoMail);
    s.decibelo = g ("live.decibelo", s.decibelo);
    s.decibeloHint = g ("live.decibeloHint", s.decibeloHint);
    s.findTitle = g ("live.findTitle", s.findTitle);
    s.battleRules = g ("live.battleRules", s.battleRules);
    s.search = g ("live.search", s.search);
    s.challenge = g ("live.challenge", s.challenge);
    s.battleNeedsAccount = g ("live.battleNeedsAccount", s.battleNeedsAccount);
    s.fairPlay = g ("live.fairPlay", s.fairPlay);
    s.world = g ("live.world", s.world);
    s.country = g ("live.country", s.country);
    s.season = g ("live.season", s.season);
    s.allTime = g ("live.allTime", s.allTime);
    s.colRank = g ("live.colRank", s.colRank);
    s.colNick = g ("live.colNick", s.colNick);
    s.colCountry = g ("live.colCountry", s.colCountry);
    s.colRating = g ("live.colRating", s.colRating);
    s.colRecord = g ("live.colRecord", s.colRecord);
    s.ratingEmpty = g ("live.ratingEmpty", s.ratingEmpty);
    s.openOnSite = g ("live.openOnSite", s.openOnSite);
    s.communityHint = g ("community.battleHint", s.communityHint);
    s.communityFind = g ("community.findOpponent", s.communityFind);
    s.signInTitle = g ("live.signInTitle", s.signInTitle);
    s.signInSteps = g ("live.signInSteps", s.signInSteps);
    s.waiting = g ("live.waiting", s.waiting);
    s.openSite = g ("live.openSite", s.openSite);
    s.cancel = g ("live.cancel", s.cancel);
    s.noPasswords = g ("live.noPasswords", s.noPasswords);
    s.notYet = g ("live.notYet", s.notYet);
    s.linkChecking = g ("live.linkChecking", s.linkChecking);
    s.linkOnline = g ("live.linkOnline", s.linkOnline);
    s.linkNoNetwork = g ("live.linkNoNetwork", s.linkNoNetwork);
    s.linkNoInternet = g ("live.linkNoInternet", s.linkNoInternet);
    s.linkServerDown = g ("live.linkServerDown", s.linkServerDown);
    s.linkServerError = g ("live.linkServerError", s.linkServerError);
    s.linkAppTooOld = g ("live.linkAppTooOld", s.linkAppTooOld);
    s.checkAgain = g ("live.checkAgain", s.checkAgain);
    s.signedInAs = g ("live.signedInAs", s.signedInAs);
    s.signedInNoNick = g ("live.signedInNoNick", s.signedInNoNick);
    s.linkStarting = g ("live.linkStarting", s.linkStarting);
    s.linkFailed = g ("live.linkFailed", s.linkFailed);
    s.linkExpired = g ("live.linkExpired", s.linkExpired);
    s.newCode = g ("live.newCode", s.newCode);
    s.signedInDone = g ("live.signedInDone", s.signedInDone);
    s.serverInRussia = g ("live.serverInRussia", s.serverInRussia);
    s.ratingLoading = g ("live.ratingLoading", s.ratingLoading);
    s.ratingFailed = g ("live.ratingFailed", s.ratingFailed);
    s.battlesNext = g ("live.battlesNext", s.battlesNext);
    s.battleOnline = g ("live.battleOnline", s.battleOnline);
    s.searching = g ("live.searching", s.searching);
    s.cancelSearch = g ("live.cancelSearch", s.cancelSearch);
    s.nickRequired = g ("live.nickRequired", s.nickRequired);
    s.battleOffline = g ("live.battleOffline", s.battleOffline);
    s.accept = g ("live.accept", s.accept);
    s.decline = g ("live.decline", s.decline);
    s.hintNoNetwork = g ("live.hintNoNetwork", s.hintNoNetwork);
    s.hintNoInternet = g ("live.hintNoInternet", s.hintNoInternet);
    s.hintServerDown = g ("live.hintServerDown", s.hintServerDown);
    s.hintAppTooOld = g ("live.hintAppTooOld", s.hintAppTooOld);
    s.lanNone = g ("live.lanNone", s.lanNone);
    s.lanNoneHint = g ("live.lanNoneHint", s.lanNoneHint);
    s.lanLinkLocal = g ("live.lanLinkLocal", s.lanLinkLocal);
    s.lanTrouble = g ("live.lanTrouble", s.lanTrouble);
    s.botTitle = g ("live.botTitle", s.botTitle);
    s.botHint = g ("live.botHint", s.botHint);
    s.botStart = g ("live.botStart", s.botStart);
    s.botFamily = g ("live.botFamily", s.botFamily);
    s.botSpeedFast = g ("live.botSpeedFast", s.botSpeedFast);
    s.botSpeedSlow = g ("live.botSpeedSlow", s.botSpeedSlow);
    s.botDisclaimer = g ("live.botDisclaimer", s.botDisclaimer);
    s.humansTitle = g ("live.humansTitle", s.humansTitle);
    s.semNames = g ("live.semNames", s.semNames);
    s.semAnon = g ("live.semAnon", s.semAnon);
    s.semAnonHint = g ("live.semAnonHint", s.semAnonHint);
    s.semInRoom = g ("live.semInRoom", s.semInRoom);
    s.semAnswered = g ("live.semAnswered", s.semAnswered);
    s.semRounds = g ("live.semRounds", s.semRounds);
    s.semOneSound = g ("live.semOneSound", s.semOneSound);
    s.semSoundPerRound = g ("live.semSoundPerRound", s.semSoundPerRound);
    s.semNow = g ("live.semNow", s.semNow);
    s.semSilence = g ("live.semSilence", s.semSilence);
    s.semHallAnswers = g ("live.semHallAnswers", s.semHallAnswers);
    s.semRightOf = g ("live.semRightOf", s.semRightOf);
    s.semKeysHint = g ("live.semKeysHint", s.semKeysHint);
    s.semKeyNext = g ("live.semKeyNext", s.semKeyNext);
    s.semKeyReveal = g ("live.semKeyReveal", s.semKeyReveal);
    s.semKeyPlay = g ("live.semKeyPlay", s.semKeyPlay);
    s.semKeyProjector = g ("live.semKeyProjector", s.semKeyProjector);
    s.semPeopleRow = g ("live.semPeopleRow", s.semPeopleRow);
    s.semSoundRow = g ("live.semSoundRow", s.semSoundRow);
    s.archiveButton = g ("live.archiveButton", s.archiveButton);
    s.archiveTitle = g ("live.archiveTitle", s.archiveTitle);
    s.archiveBack = g ("live.archiveBack", s.archiveBack);
    s.archiveAll = g ("live.archiveAll", s.archiveAll);
    s.archiveErrors = g ("live.archiveErrors", s.archiveErrors);
    s.archiveExport = g ("live.archiveExport", s.archiveExport);
    s.archiveRepeat = g ("live.archiveRepeat", s.archiveRepeat);
    s.archiveRepeatSet = g ("live.archiveRepeatSet", s.archiveRepeatSet);
    s.archiveEmpty = g ("live.archiveEmpty", s.archiveEmpty);
    s.archiveStored = g ("live.archiveStored", s.archiveStored);
    s.archiveSummary = g ("live.archiveSummary", s.archiveSummary);
    s.colRoundAnswer = g ("live.colRoundAnswer", s.colRoundAnswer);
    s.colSound = g ("live.colSound", s.colSound);
    s.colGroup = g ("live.colGroup", s.colGroup);
    s.colMissed = g ("live.colMissed", s.colMissed);
    s.archiveNoMistakes = g ("live.archiveNoMistakes", s.archiveNoMistakes);
    s.archiveSaved = g ("live.archiveSaved", s.archiveSaved);
    s.battleRated = g ("live.battleRated", s.battleRated);
    s.battleFriendly = g ("live.battleFriendly", s.battleFriendly);
    s.ratedHint = g ("live.ratedHint", s.ratedHint);
    s.friendlyHint = g ("live.friendlyHint", s.friendlyHint);
    s.familiesCaption = g ("live.familiesCaption", s.familiesCaption);
    s.botsTitle = g ("live.botsTitle", s.botsTitle);
    s.botsSub = g ("live.botsSub", s.botsSub);
    s.botOfDay = g ("live.botOfDay", s.botOfDay);
    s.botDayLeft = g ("live.botDayLeft", s.botDayLeft);
    s.botDayWon = g ("live.botDayWon", s.botDayWon);
    s.acceptDay = g ("live.acceptDay", s.acceptDay);
    s.colBot = g ("live.colBot", s.colBot);
    s.colScore = g ("live.colScore", s.colScore);
    s.colStars = g ("live.colStars", s.colStars);
    s.colNext = g ("live.colNext", s.colNext);
    s.ladderPassed = g ("live.ladderPassed", s.ladderPassed);
    s.ladderFlawless = g ("live.ladderFlawless", s.ladderFlawless);
    s.ladderWins = g ("live.ladderWins", s.ladderWins);
    s.ladderOpen = g ("live.ladderOpen", s.ladderOpen);
    s.ladderLocked = g ("live.ladderLocked", s.ladderLocked);
    s.fight = g ("live.fight", s.fight);
    s.rematch = g ("live.rematch", s.rematch);
    s.recentTitle = g ("live.recentTitle", s.recentTitle);
    s.recentEmpty = g ("live.recentEmpty", s.recentEmpty);
    s.resWon = g ("live.resWon", s.resWon);
    s.resLost = g ("live.resLost", s.resLost);
    s.resDraw = g ("live.resDraw", s.resDraw);
    s.resPlace = g ("live.resPlace", s.resPlace);
    s.today = g ("live.today", s.today);
    s.yesterday = g ("live.yesterday", s.yesterday);
    s.botSuffix = g ("live.botSuffix", s.botSuffix);
    s.roomTitle = g ("live.roomTitle", s.roomTitle);
    s.scanToJoin = g ("live.scanToJoin", s.scanToJoin);
    s.roomCodeLabel = g ("live.roomCodeLabel", s.roomCodeLabel);
    s.playA = g ("live.playA", s.playA);
    s.playB = g ("live.playB", s.playB);
    s.stopSound = g ("live.stopSound", s.stopSound);
    s.showAnswer = g ("live.showAnswer", s.showAnswer);
    s.nextRound = g ("live.nextRound", s.nextRound);
    s.again = g ("live.again", s.again);
    s.results = g ("live.results", s.results);
    s.hostRound = g ("live.hostRound", s.hostRound);
    s.answeredOf = g ("live.answeredOf", s.answeredOf);
    s.rightOf = g ("live.rightOf", s.rightOf);
    s.theAnswer = g ("live.theAnswer", s.theAnswer);
    s.hostHint = g ("live.hostHint", s.hostHint);
    s.roomFailed = g ("live.roomFailed", s.roomFailed);
    s.needPeople = g ("live.needPeople", s.needPeople);
    s.pasteList = g ("live.pasteList", s.pasteList);
    s.listCount = g ("live.listCount", s.listCount);
    s.listPasteHint = g ("live.listPasteHint", s.listPasteHint);
    s.nameCol = g ("live.nameCol", s.nameCol);
    s.mailCol = g ("live.mailCol", s.mailCol);
    s.codeCol = g ("live.codeCol", s.codeCol);
    s.namePlaceholder = g ("live.namePlaceholder", s.namePlaceholder);
    s.mailPlaceholder = g ("live.mailPlaceholder", s.mailPlaceholder);
    s.scanToSignIn = g ("live.scanToSignIn", s.scanToSignIn);
    s.joinLocal = g ("live.joinLocal", s.joinLocal);
    s.openAddress = g ("live.openAddress", s.openAddress);
    s.onlineNotYet = g ("live.onlineNotYet", s.onlineNotYet);
    s.closeProjector = g ("live.closeProjector", s.closeProjector);
    s.nobodyYet = g ("live.nobodyYet", s.nobodyYet);

    // The projector window, the printed cards and the phone page.
    s.projectorText.scan = g ("proj.scan", s.projectorText.scan);
    s.projectorText.roomCode = g ("proj.roomCode", s.projectorText.roomCode);
    s.projectorText.personalCodes = g ("proj.personalCodes", s.projectorText.personalCodes);
    s.projectorText.joined = g ("proj.joined", s.projectorText.joined);
    s.projectorText.waitingForStart = g ("proj.waitingForStart", s.projectorText.waitingForStart);
    s.projectorText.round = g ("proj.round", s.projectorText.round);
    s.projectorText.answered = g ("proj.answered", s.projectorText.answered);
    s.projectorText.playingClean = g ("proj.playingClean", s.projectorText.playingClean);
    s.projectorText.playingProcessed = g ("proj.playingProcessed", s.projectorText.playingProcessed);
    s.projectorText.silent = g ("proj.silent", s.projectorText.silent);
    s.projectorText.theAnswer = g ("proj.theAnswer", s.projectorText.theAnswer);
    s.projectorText.rightCount = g ("proj.rightCount", s.projectorText.rightCount);
    s.projectorText.noVotes = g ("proj.noVotes", s.projectorText.noVotes);
    s.projectorText.finished = g ("proj.finished", s.projectorText.finished);
    s.projectorText.points = g ("proj.points", s.projectorText.points);
    s.projectorText.lateJoin = g ("proj.lateJoin", s.projectorText.lateJoin);
    s.projectorText.keys = g ("proj.keys", s.projectorText.keys);
    s.projectorText.showAnswer = g ("proj.showAnswer", s.projectorText.showAnswer);
    s.projectorText.next = g ("proj.next", s.projectorText.next);
    s.projectorText.again = g ("proj.again", s.projectorText.again);
    s.projectorText.start = g ("proj.start", s.projectorText.start);
    s.projectorText.fullScreen = g ("proj.fullScreen", s.projectorText.fullScreen);
    s.sheet.title = g ("sheet.title", s.sheet.title);
    s.sheet.howTo = g ("sheet.howTo", s.sheet.howTo);
    s.sheet.code = g ("sheet.code", s.sheet.code);
    s.sheet.print = g ("sheet.print", s.sheet.print);

    {
        auto* phoneTexts = new juce::DynamicObject();
        for (const auto* key : { "joinTitle", "yourName", "roomCode", "personalCode", "listHint", "join", "hello", "waiting", "headphones", "round", "tapHint", "dragHint", "sent", "answeredOf", "right", "wrong", "noVote", "answerWas", "yourVote", "points", "finished", "place", "offline", "footer", "err.badCode", "err.badRoom", "err.nameNeeded", "err.full", "err.tooManyTries", "err.x" })
            phoneTexts->setProperty (key, localisation.getText (juce::String ("phone.") + key));
        s.phone = juce::var (phoneTexts);
    }


    for (int i = 0; i < BotListener::numBots; ++i)
    {
        const auto id = juce::String (BotListener::idOf ((BotListener::Bot) i));
        s.botNames.set (i, botName ((BotListener::Bot) i));
        s.botSpecialty.set (i, g (("bots." + id + ".specialty").toRawUTF8(), s.botSpecialty[i]));
    }

    liveScreen.setStrings (std::move (s));
    liveScreen.setRadarStrings ({ localisation.getText ("live.radar.window"), localisation.getText ("live.radar.anyone"),
                                  localisation.getText ("live.radar.widening"), localisation.getText ("live.radar.queue"),
                                  localisation.getText ("live.radar.accept"), localisation.getText ("live.radar.accepted") });
}

void EarTrainerEditor::refreshAccountState()
{
    auto& account = processor.getLiveAccount();
    juce::String status;

    using R = LiveAccount::SyncResult;
    const auto last = account.getLastSyncTime();

    switch (account.getLastSyncResult())
    {
        case R::offline: status = localisation.getText ("set.sync.offline"); break;
        case R::error:   status = localisation.getText ("set.sync.error"); break;
        case R::none: case R::ok: case R::signedOut:
            status = last.toMilliseconds() > 0
                       ? localisation.getText ("set.sync.ok").replace ("{{time}}", last.formatted ("%d.%m %H:%M"))
                       : localisation.getText ("set.sync.never");
            break;
    }

    settingsScreen.setAccountState (account.isSignedIn(), account.getNick(), account.isSyncEnabled(), status);
}

// ---- a battle with a bot (ADR 046) ------------------------------------------------

juce::String EarTrainerEditor::botName (BotListener::Bot bot) const
{
    const auto key = juce::String ("bots.") + BotListener::idOf (bot) + ".name";
    const auto name = localisation.getText (key);
    return name == key ? juce::String (BotListener::idOf (bot)) : name;
}

void EarTrainerEditor::startBotBattle (BotListener::Bot bot, int family)
{
    // An exercise of the family, at random - a battle is about the family
    // the player picked, not one exercise they may have drilled to death.
    static const std::vector<int> gamesOf[] { { 0, 8 }, { 1, 7 }, { 2, 3, 4, 6 }, { 5 } };
    const auto& candidates = gamesOf[juce::jlimit (0, 3, family)];
    const auto index = candidates[(size_t) duelRandom.nextInt ((int) candidates.size())];

    auto& gm = processor.getGameManager();

    if (index != gm.getActiveGameIndex())
    {
        gm.getActiveGame().removeChangeListener (this);
        gm.setActiveGameIndex (index);
        gm.getActiveGame().addChangeListener (this);
        rebuildChoiceSlider();
    }

    for (auto* pill : { &practiceButton, (juce::TextButton*) &survivalButton, (juce::TextButton*) &blitzButton })
        pill->setToggleState (false, juce::dontSendNotification);

    onlineOpponent.clear();
    onlineResultNote.clear();
    onlineBattleLogged = false;
    session.setOpponent (bot);
    session.setMode (SessionManager::Mode::duel);
    session.startRun();   // a second battle in a row: setMode alone would not restart it

    showScreen (Screen::training);
    beginRunWithCountdown();
}

// ---- a battle with a person (ADR 048) ---------------------------------------------

OwnPluginsPanel::Strings EarTrainerEditor::ownPluginStrings() const
{
    OwnPluginsPanel::Strings t;
    const auto& L = localisation;
    t.title = L.getText ("own.title");          t.search = L.getText ("own.search");
    t.scan = L.getText ("own.scan");            t.scanning = L.getText ("own.scanning");
    t.found = L.getText ("own.found");          t.none = L.getText ("own.none");
    t.pick = L.getText ("own.pick");            t.loading = L.getText ("own.loading");
    t.failed = L.getText ("own.failed");        t.knobs = L.getText ("own.knobs");
    t.noKnobs = L.getText ("own.noKnobs");      t.options = L.getText ("own.options");
    t.yours = L.getText ("own.yours");          t.hidden = L.getText ("own.hidden");
    t.dry = L.getText ("own.dry");              t.start = L.getText ("own.start");
    t.next = L.getText ("own.next");            t.question = L.getText ("own.question");
    t.right = L.getText ("own.right");          t.wrong = L.getText ("own.wrong");
    t.tally = L.getText ("own.tally");          t.locked = L.getText ("own.locked");
    t.desktopOnly = L.getText ("own.desktopOnly");
    t.silent = L.getText ("own.silent");
    t.ownWindow = L.getText ("own.ownWindow");
    t.sortPurpose = L.getText ("own.sortPurpose");  t.sortName = L.getText ("own.sortName");
    t.sortVendor = L.getText ("own.sortVendor");
    t.categories = { L.getText ("own.cat.eq"), L.getText ("own.cat.dyn"), L.getText ("own.cat.space"),
                     L.getText ("own.cat.sat"), L.getText ("own.cat.mod"), L.getText ("own.cat.other"),
                     L.getText ("own.cat.rack") };
    t.quarantineSkipped = L.getText ("own.quarantineSkipped");
    t.knobsCount = L.getText ("own.knobsCount");
    t.learn = L.getText ("own.learn");              t.guess = L.getText ("own.guess");
    t.learnIntro = L.getText ("own.learnIntro");    t.guessIntro = L.getText ("own.guessIntro");
    t.low = L.getText ("own.low");                  t.high = L.getText ("own.high");
    t.mine = L.getText ("own.mine");                t.nextKnob = L.getText ("own.nextKnob");
    t.listenFor = L.getText ("own.listenFor");      t.noDescription = L.getText ("own.noDescription");
    t.unknownCaption = L.getText ("own.unknownCaption");
    t.heard = L.getText ("own.heard");
    t.sweep = L.getText ("own.sweep");              t.copies = L.getText ("own.copies");
    t.watch = L.getText ("own.watch");
    t.lessonsStep = L.getText ("own.lessonsStep");      t.lessonIntro = L.getText ("own.lessonIntro");
    t.noLessons = L.getText ("own.noLessons");          t.lessonMeta = L.getText ("own.lessonMeta");
    t.lessonStart = L.getText ("own.lessonStart");      t.lessonBack = L.getText ("own.lessonBack");
    t.lessonNext = L.getText ("own.lessonNext");        t.lessonDone = L.getText ("own.lessonDone");
    t.lessonDry = L.getText ("own.lessonDry");          t.lessonStepOf = L.getText ("own.lessonStepOf");
    t.lessonSources = L.getText ("own.lessonSources");  t.lessonFinished = L.getText ("own.lessonFinished");
    t.lessonReach = L.getText ("own.lessonReach");
    t.language = L.getCurrentLanguage();
    t.glossary = [this] (const juce::String& key) { return localisation.getText ("own.g." + key); };
    return t;
}

bool EarTrainerEditor::battleStripShown() const
{
    return currentScreen == Screen::training && isRunHudActive()
           && session.getMode() == SessionManager::Mode::duel;
}

void EarTrainerEditor::refreshBattleStrip()
{
    if (! snapshotRoom.empty())
    {
        battleStrip.setPlayers (snapshotRoom);
        return;
    }

    std::vector<BattlePlayersStrip::Player> room;
    const auto& st = onlineBattle.getState();
    const auto youLabel = processor.getLiveAccount().getNick().isNotEmpty() ? processor.getLiveAccount().getNick()
                                                                             : localisation.getText ("battle.you");

    if (st.stage == OnlineBattle::Stage::playing && ! st.players.empty())
    {
        // A room on the server: everyone in the server's order. Whether
        // the others have answered is only known as one flag, so it is
        // shown only when there is exactly one other player.
        for (size_t i = 0; i < st.players.size(); ++i)
        {
            const auto& p = st.players[i];
            BattlePlayersStrip::Player card;
            card.you = (int) i == st.you;
            card.name = card.you ? youLabel : p.nick;
            card.hp = card.you ? session.getPlayerHp() : p.hp;
            card.left = ! p.alive && p.hp > 0.0f;
            card.answered = card.you ? st.round.answered
                                     : (st.players.size() == 2 && st.round.opponentAnswered);
            room.push_back (card);
        }
    }
    else
    {
        // Against a bot: you and it.
        room.push_back ({ youLabel, session.getPlayerHp(), true, false, processor.getGameManager().getActiveGame().hasAnswered() });
        room.push_back ({ opponentName(), session.getOpponentHp(), false, false, false });
    }

    battleStrip.setPlayers (std::move (room));
}

juce::String EarTrainerEditor::opponentName() const
{
    return onlineOpponent.isNotEmpty() ? onlineOpponent : botName (session.getOpponent());
}

void EarTrainerEditor::refreshMyRatings()
{
    if (! processor.getLiveAccount().isSignedIn())
        return;

    juce::Component::SafePointer<EarTrainerEditor> safe (this);
    processor.getLiveAccount().battleCall ("GET", "/api/abctrain/battle/state", {}, [safe] (int status, const juce::var& json)
    {
        if (safe == nullptr || status != 200)
            return;

        static const char* families[] { "freq", "dyn", "space", "char" };
        std::array<int, 4> ratings {};
        for (int i = 0; i < 4; ++i)
        {
            const auto& r = json["ratings"][families[i]];
            ratings[(size_t) i] = (int) r["games"] > 0 ? (int) r["rating"] : 0;
        }
        safe->liveScreen.setMyRatings (ratings);
        safe->recordRatingSnapshot (ratings);

        if (safe->profileScreen.isVisible())
            safe->refreshProfile();
    });
}

void EarTrainerEditor::handleOnlineBattle()
{
    const auto& st = onlineBattle.getState();
    using Stage = OnlineBattle::Stage;

    // The Live page: the search as it goes.
    {
        juce::String line;
        if (st.stage == Stage::searching)
        {
            const auto seconds = st.waitingMs / 1000;
            line = liveScreen.getStrings().searching.replace ("{{time}}", juce::String (seconds / 60) + ":" + juce::String (seconds % 60).paddedLeft ('0', 2));
        }
        else if (st.stage == Stage::failed && ! onlineRun)
        {
            line = st.errorCode == "nick_required" ? liveScreen.getStrings().nickRequired
                 : st.errorText.isNotEmpty()       ? st.errorText
                                                   : liveScreen.getStrings().battleOffline;
        }
        if (st.stage == Stage::ready)
        {
            const auto seconds = (st.deadlineInMs + 999) / 1000;
            line = (st.youAccepted == 1 ? localisation.getText ("live.acceptedWaiting") + "  "
                                        : juce::String())
                 + localisation.getText ("live.matchFound")
                       .replace ("{{n}}", juce::String (st.members))
                       .replace ("{{max}}", juce::String (st.maxPlayers))
                       .replace ("{{accepted}}", juce::String (st.accepted))
                       .replace ("{{time}}", "0:" + juce::String (seconds).paddedLeft ('0', 2));
        }

        liveScreen.setOnlineStatus (st.stage == Stage::searching, line);
        liveScreen.setReadyCheck (st.stage == Stage::ready && st.youAccepted < 0);

        if (st.stage == Stage::searching)
            liveScreen.setSearchProgress (st.waitingMs, st.inQueue);
        else if (st.stage == Stage::ready)
            liveScreen.setReadyProgress (st.deadlineInMs, st.members, st.accepted);
        else
            liveScreen.clearSearchProgress();
    }

    // A room was found (like CS): bring the window up and the Live page with
    // its Accept button, wherever the player was while waiting.
    if (st.stage == Stage::ready && st.youAccepted < 0 && ! readyCheckShown)
    {
        readyCheckShown = true;
        if (auto* top = getTopLevelComponent())
            top->toFront (true);
        if (topNav.onItemChosen != nullptr)
            topNav.onItemChosen (TopNavComponent::Item::live);
        liveScreen.showBattleTab();
    }
    if (st.stage != Stage::ready)
        readyCheckShown = false;

    if (st.stage == Stage::playing && ! onlineRun)
    {
        startOnlineBattle();
        return;
    }

    if (! onlineRun)
        return;

    // A room: who to beat right now, and how many are still in.
    if (st.players.size() > 2)
        onlineOpponent = st.opponentNick + " · " + juce::String (st.aliveCount) + "/" + juce::String ((int) st.players.size());

    // Out of a room before it ends: the run ends here, with the place known
    // so far (everyone still in is ahead).
    if (st.stage == Stage::playing && ! st.history.empty() && st.history.back().hpYou <= 0.0f && onlineResultNote.isEmpty())
        onlineResultNote = localisation.getText ("live.eliminated").replace ("{{place}}", juce::String (st.aliveCount + 1));

    if (st.stage == Stage::finished)
    {
        const auto delta = juce::roundToInt (st.delta * 10.0) / 10.0;
        onlineResultNote = st.recorded ? localisation.getText ("live.decibeloResult")
                                             .replace ("{{delta}}", (delta >= 0 ? "+" : juce::String::fromUTF8 ("\xe2\x88\x92")) + juce::String (std::abs (delta), delta == std::floor (delta) ? 0 : 1))
                                             .replace ("{{rating}}", juce::String (st.rating))
                                       : juce::String();
        if (st.forfeit == "them")
            onlineResultNote = localisation.getText ("live.opponentLeft") + (onlineResultNote.isEmpty() ? "" : "\n" + onlineResultNote);
        // Into the last battles on the Live page, once.
        if (! onlineBattleLogged)
        {
            onlineBattleLogged = true;
            BattleRecords::Recent r;
            r.when = juce::Time::currentTimeMillis();
            juce::StringArray others;
            for (int i = 0; i < (int) st.players.size(); ++i)
                if (i != st.you)
                    others.add (st.players[(size_t) i].nick);
            r.who = others.joinIntoString (", ");
            r.place = st.players.size() > 2 ? st.place
                    : st.place == 1 ? 1 : st.place == 2 ? 0 : -1;
            r.rated = st.recorded;
            r.ratingDelta = juce::roundToInt (st.delta);
            battleRecords.addRecent (r);
            liveScreen.repaint();
        }

        if (st.players.size() > 2 && st.place > 0)
            onlineResultNote = localisation.getText ("live.place")
                                   .replace ("{{place}}", juce::String (st.place))
                                   .replace ("{{n}}", juce::String ((int) st.players.size()))
                             + (onlineResultNote.isEmpty() ? "" : "\n" + onlineResultNote);
    }

    registerOnlineResults();

    if (st.stage == Stage::playing)
    {
        startOnlineRoundIfDue();
        refreshRunStatus();
        return;
    }

    // Finished, given up by someone, or the connection is gone.
    if (session.isRunActive())
    {
        // The opponent gave up: the rounds left are won, as the server counts them.
        if (st.stage == Stage::finished && st.forfeit == "them")
            while (session.isRunActive() && session.registerDuelRound (true, false)) {}

        if (session.isRunActive())
        {
            if (st.stage == Stage::failed)
                onlineResultNote = localisation.getText ("live.battleAbandoned");
            session.endRun();
        }
    }

    endOnlineBattle();
    refreshRunStatus();
    refreshMyRatings();
}

void EarTrainerEditor::registerOnlineResults()
{
    const auto& st = onlineBattle.getState();

    while (onlineRegistered < (int) st.history.size() && session.isRunActive())
    {
        const auto& h = st.history[(size_t) onlineRegistered++];

        if (h.voided)
            pointsFlyup.show (localisation.getText ("live.roundVoided"), AbcTrainTheme::current().negative);

        session.registerExternalRound (h.youError, h.hpYou, h.hpThem, h.them);
    }
}

void EarTrainerEditor::startOnlineBattle()
{
    const auto& st = onlineBattle.getState();
    auto& gm = processor.getGameManager();
    const auto index = juce::jlimit (0, gm.getNumGames() - 1, st.game);

    // Keep the player's own sound choice to put back afterwards: a battle
    // plays built-in sounds only (both computers have them).
    auto& library = gm.getReferenceAudioLibrary();
    onlineSavedClip = { library.getSelectedFile(), library.getActiveCategory(), library.isPinned() };

    if (index != gm.getActiveGameIndex())
    {
        gm.getActiveGame().removeChangeListener (this);
        gm.setActiveGameIndex (index);
        gm.getActiveGame().addChangeListener (this);
        rebuildChoiceSlider();
    }

    gm.getActiveGame().setSeededRounds (true);

    onlineRun = true;
    onlineRegistered = 0;
    onlineStartedRound = -1;
    onlineScheduledRound = -1;
    onlineOpponent = st.opponentNick + " (" + juce::String (st.opponentRating) + ")";
    onlineResultNote.clear();
    onlineBattleLogged = false;

    for (auto* pill : { &practiceButton, (juce::TextButton*) &survivalButton, (juce::TextButton*) &blitzButton })
        pill->setToggleState (false, juce::dontSendNotification);

    session.setMode (SessionManager::Mode::duel);
    session.startRun();

    showScreen (Screen::training);
    beginRunWithCountdown();
}

void EarTrainerEditor::startOnlineRoundIfDue()
{
    const auto& st = onlineBattle.getState();

    if (! onlineRun || ! runStarted || st.stage != OnlineBattle::Stage::playing || ! session.isRunActive())
        return;

    const auto n = st.round.n;
    if (n <= onlineStartedRound || n != onlineRegistered)
        return;   // on screen already, or the last result is not in yet

    if (st.round.startsInMs > 0)
    {
        if (onlineScheduledRound == n)
            return;

        onlineScheduledRound = n;
        juce::Component::SafePointer<EarTrainerEditor> safe (this);
        juce::Timer::callAfterDelay (st.round.startsInMs, [safe, n]
        {
            if (safe != nullptr && safe->onlineRun && safe->onlineStartedRound < n)
            {
                safe->onlineScheduledRound = -1;
                safe->startOnlineRoundIfDue();
            }
        });
        return;
    }

    onlineStartedRound = n;
    ++pendingAdvanceId;
    clearHint();

    auto& game = processor.getGameManager().getActiveGame();
    game.setPlayProcessed (false);
    refreshBeforeAfter();
    processor.getGameManager().startSeededRound (game, st.round.level, st.round.seed, processor.getSampleRate());
    refreshRunStatus();
}

void EarTrainerEditor::endOnlineBattle()
{
    if (! onlineRun)
        return;

    onlineRun = false;
    auto& gm = processor.getGameManager();
    auto& game = gm.getActiveGame();
    game.setSeededRounds (false);
    game.setDifficulty (processor.getProgressManager().getLevelForGame (gm.getActiveGameIndex()));

    auto& library = gm.getReferenceAudioLibrary();
    if (onlineSavedClip.pinned && onlineSavedClip.file.existsAsFile())
        library.pinFile (onlineSavedClip.file, processor.getSampleRate());
    else if (onlineSavedClip.category.isNotEmpty())
        library.setActiveCategory (onlineSavedClip.category, processor.getSampleRate());
    else
        library.clearSelection();

    onlineBattle.reset();
    liveScreen.setOnlineStatus (false, {});
}

void EarTrainerEditor::createSeminarHost()
{
    SeminarHost::Hooks hooks;
    auto& gm = processor.getGameManager();

    hooks.activeGameIndex = [&gm] { return gm.getActiveGameIndex(); };
    hooks.game = [&gm] (int index) -> Game& { return gm.getGame (index); };

    hooks.selectGame = [this] (int index)
    {
        auto& manager = processor.getGameManager();
        manager.getActiveGame().removeChangeListener (this);
        manager.setActiveGameIndex (index);
        manager.getActiveGame().addChangeListener (this);
        rebuildChoiceSlider();
    };

    // A seminar round is the trainer's round without the player: the same
    // newRound(), a fresh clip, clean first. Nobody answers it here, so
    // the presenter's progress is untouched (ProgressManager scores answers).
    hooks.startRound = [this] (bool freshClip)
    {
        ++pendingAdvanceId;
        clearHint();
        auto& game = processor.getGameManager().getActiveGame();
        game.setPlayProcessed (false);
        refreshBeforeAfter();
        // The clip before newRound(), not after: the frequency exercises
        // ask only about ranges the clip has sound in.
        if (freshClip)
            processor.getGameManager().getReferenceAudioLibrary().advanceToRandomClip (processor.getSampleRate());
        game.newRound();
    };

    hooks.soundName = [this]
    {
        const auto file = processor.getGameManager().getReferenceAudioLibrary().getSelectedFile();
        return file.existsAsFile() ? file.getFileNameWithoutExtension() : juce::String();
    };

    hooks.setSound = [this] (bool play, bool processed)
    {
        processor.getGameManager().getActiveGame().setPlayProcessed (processed);
        processor.setSignalEnabled (play);
        refreshBeforeAfter();
    };

    hooks.localisedName = [this] (const Game& game) { return translateGameName (game.getName(), localisation); };
    hooks.localisedPrompt = [this] (const Game& game)
    {
        // The first sentence only - "listen, then ..." - the rest is advice
        // for someone alone at a desk, and a hall reads a line, not a paragraph.
        const auto full = translateGameInstructions (game.getName(), game.getInstructions(), localisation);

        for (const auto* stop : { ". ", "\xe3\x80\x82", "! ", "? " })
        {
            const auto mark = juce::String (juce::CharPointer_UTF8 (stop));
            const auto at = full.indexOf (mark);

            if (at > 20)
                return full.substring (0, at + (mark.trim().length()));
        }

        return full;
    };

    seminarHost = std::make_unique<SeminarHost> (std::move (hooks));
    liveScreen.setSeminarHost (seminarHost.get());

    // Every seminar held goes to the archive, for going over the mistakes.
    seminarHost->onFinished = [this] (const SeminarArchive::Session& session)
    {
        SeminarArchive::save (session);
        liveScreen.refreshArchive();
    };
}
