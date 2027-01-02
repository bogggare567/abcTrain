#pragma once

#include "SplashOverlay.h"
#include "StartSheetComponent.h"
#include "ProfileScreenComponent.h"
#include "LearnerVerb/Source/EchogramView.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include "shared/updates/UpdateWindow.h"
#include <juce_animation/juce_animation.h>
#include "PluginProcessor.h"
#include "ChoiceSliderComponent.h"
#include "TrainingSoundsComponent.h"
#include "HomeScreenComponent.h"
#include "SupportScreenComponent.h"
#include "SettingsScreenComponent.h"
#include "HearingTestScreen.h"
#include "StudioScreenComponent.h"
#include "LiveScreenComponent.h"
#include "OnlineBattle.h"
#include "BattlePlayersStrip.h"
#include "HintPlaceholder.h"
#include "Hotkeys.h"
#include "OwnPlugins/OwnPluginsPanel.h"
#include "RunResultsComponent.h"
#include "TopNavComponent.h"
#include "AchievementsScreenComponent.h"
#include "shared/ui/TourOverlay.h"
#include "shared/ui/IdleScreensaver.h"
#include "SessionManager.h"
#include "TrainerSettings.h"
#include "HearingGuard.h"
#include "HearingNotice.h"
#include "AchievementToast.h"
#include "shared/updates/UpdateChecker.h"
#include "shared/ui/AbcTrainLookAndFeel.h"
#include "shared/ui/CompactSelector.h"
#include "shared/ui/AppIcons.h"
#include "shared/analysis/Vectorscope.h"
#include "shared/analysis/WaveformDisplay.h"
#include "shared/analysis/SpectrumAnalyzer.h"
#include "shared/i18n/LocalisationManager.h"
#include "LessonsPanel.h"
#include <cmath>

// Generic multiple-choice UI driven entirely by the active Game's
// interface (name/instructions/choice count/labels/feedback). Adding a
// new game to GameManager needs no changes here.
class EarTrainerEditor : public juce::AudioProcessorEditor,
                          private juce::ChangeListener,
                          private juce::Timer
{
public:
    explicit EarTrainerEditor (EarTrainerProcessor&);
    ~EarTrainerEditor() override;

    // For tools/EditorSnapshots only - see SupportScreenComponent::
    // completeReveal for why a rendered still needs this.
    void completeWelcomeReveal() { supportScreen.completeReveal(); }

    // Also for tools/EditorSnapshots: opens a training so the screenshot
    // tool can photograph it. There is no other way in from outside - the
    // only route is a mouse click on a home-screen tile - and a product
    // gallery that cannot show the screen people spend all their time on
    // is not much of a gallery.
    // Opens the training-sounds window for the screenshot tool, for the
    // same reason as the training screen: it is a whole screen the gallery
    // could not otherwise show.
    // For tools/EditorSnapshots: a run-results screen with plausible
    // numbers in it, since there is no way to lose a Survival run from
    // outside and this is a whole screen the gallery could not show.
    void showRunResultsForSnapshot()
    {
        session.setMode (SessionManager::Mode::survival);
        showScreen (Screen::training);

        for (int i = 0; i < 14; ++i)
            session.registerAnswer (i % 4 != 3, 0.45f + 0.1f * (float) (i % 5));

        // Twelve rounds of a run, as the round-by-round strip draws them:
        // one miss in the mids, the rest inside the band at varying depth.
        runMarks.clear();
        runStartLevel = juce::jmax (1, processor.getProgressManager().getLevelForGame (
                                           processor.getGameManager().getActiveGameIndex()) - 1);
        {
            const float quality[] = { 0.82f, 0.71f, 0.46f, 0.9f, 0.0f, 0.55f, 0.77f, 0.2f, 0.62f, 0.85f, 0.4f, 0.58f };

            for (int i = 0; i < 12; ++i)
            {
                RunResultsComponent::Summary::RoundMark mark;
                mark.correct = i != 4;
                mark.quality = quality[i];
                mark.target = "1.00 kHz";
                mark.answer = "1.60 kHz";
                runMarks.push_back (mark);
            }
        }

        // Seed the miss map through the real counter, not by writing the
        // summary. An empty map is a legitimate state - it is what a fresh
        // profile sees - but it is not the state worth looking at on a
        // contact sheet, and rendering only the empty one is how a feature
        // ships looking like it does nothing. Weighted so the misses pile
        // up in the mids, which is both realistic and the case the verdict
        // sentence exists for.
        {
            auto& progress = processor.getProgressManager();
            const auto index = processor.getGameManager().getActiveGameIndex();
            const int attempts[] = { 6, 9, 12, 22, 18, 8, 5 };
            const int misses[]   = { 1, 2,  4, 13,  9, 2, 1 };

            for (int b = 0; b < 7; ++b)
                for (int i = 0; i < attempts[b]; ++i)
                    progress.registerAnswer (index, i >= misses[b], 1.0f, b);
        }

        pendingPreviousBest = 9;
        showRunResults (11);
        runResults.completeAnimation();
    }

    void openAchievementsForSnapshot()
    {
        showScreen (Screen::home);
        showAchievementsScreen();
        hideContentUnderNavPage();
    }

    // The screen a player lands on after the welcome, and - until this
    // was added - the only screen in the product with no snapshot at all.
    // Everything else had one, so the one screen that decides whether
    // anybody starts a session was the one nobody was looking at.
    void openHomeForSnapshot()
    {
        showScreen (Screen::home);
    }

    // The safe area as the layout sees it, for tools/ClickMap.
    juce::Rectangle<int> safeBoundsForTools() const { return safeBounds(); }

    void offerTourForSnapshot()
    {
        supportScreen.setTourOffer (localisation.getText ("tour.offer"),
                                     localisation.getText ("tour.accept"),
                                     localisation.getText ("tour.decline"));
        showScreen (Screen::support);
    }

    void openWelcomeAccountForSnapshot()
    {
        showScreen (Screen::support);
        supportScreen.showStep (1);
    }

    void openScreensaverForSnapshot()
    {
        screensaver.setVisible (true);
        screensaver.toFront (false);
    }

    void openTourForSnapshot()
    {
        startTour();
        tour.completeAnimation();
    }

    // Home first, in every one of these. The snapshot tool runs against a
    // fresh settings file, so the editor opens on the welcome screen -
    // where the navigation bar is deliberately hidden. Photographing a
    // page that sits *under* that bar with the bar not there showed a
    // layout the player never sees, which is the one thing a contact
    // sheet must not do.
    // Snapshot and ClickMap seam: the switch pressed the way a player
    // presses it, after the page is already open.
    bool isStudioShowingEditorForSnapshot() const { return studioScreen.isOpen(); }

    // Live, for tools/EditorSnapshots: 0 seminar, 1 battle, 2 rating;
    // 3 a local room open, 4 the list and codes, 5 sign-in.
    void openLiveForSnapshot (int view)
    {
        showScreen (Screen::home);

        if (topNav.onItemChosen != nullptr)
            topNav.onItemChosen (TopNavComponent::Item::live);

        // A fixed connection, not the rendering machine's: online with a
        // Wi-Fi address, except for the two views that show a problem.
        liveScreen.setLinkForSnapshot (view == 6 ? LiveLink::State::noInternet : LiveLink::State::online, view != 7);

        switch (view)
        {
            case 6: liveScreen.showTab (LiveScreenComponent::Tab::battle); return;   // no internet
            case 7: liveScreen.showTab (LiveScreenComponent::Tab::seminar); return;  // local room, no network
            case 1: liveScreen.showTab (LiveScreenComponent::Tab::battle); break;
            case 2: liveScreen.showTab (LiveScreenComponent::Tab::rating); break;
            case 3: liveScreen.openRoomForSnapshot (true); break;
            case 8: liveScreen.openRoomForSnapshot (false); break;
            case 4: liveScreen.openInvitesForSnapshot(); break;
            case 5: liveScreen.openSignIn(); break;
            case 9: liveScreen.runRoundForSnapshot (false); break;
            case 10: liveScreen.runRoundForSnapshot (true); break;
            default: liveScreen.showTab (LiveScreenComponent::Tab::seminar); break;
        }
    }
    bool isSignalEnabledForSnapshot() const { return processor.isSignalEnabled(); }
    void openSoundsFromTrainingForSnapshot() { topNav.onItemChosen (TopNavComponent::Item::sounds); }

    void switchStudioForSnapshot (StudioScreenComponent::Effect effect)
    {
        studioScreen.select (effect);
        resized();
    }

    // «Свой плагин» with a list and an answered round, no plugin loaded
    // (EditorSnapshots "EarTrainer-StudioOwnPlugin").
    void openOwnPluginLessonForSnapshot()
    {
        openOwnPluginForSnapshot (true);
       #if JUCE_PLUGINHOST_VST3 || JUCE_PLUGINHOST_AU
        if (auto* own = dynamic_cast<OwnPluginsPanel*> (studioScreen.getOwnPluginPanel()))
            own->showLessonForSnapshot();
       #endif
        resized();
    }

    void openOwnPluginForSnapshot (bool learning = false)
    {
        openStudioForSnapshot (StudioScreenComponent::Effect::eq);
        studioScreen.selectOwnPlugin();
       #if JUCE_PLUGINHOST_VST3 || JUCE_PLUGINHOST_AU
        if (auto* own = dynamic_cast<OwnPluginsPanel*> (studioScreen.getOwnPluginPanel()))
            own->showForSnapshot (learning);
       #else
        juce::ignoreUnused (learning);
       #endif
        resized();
    }

    // Opens the real OwnPluginsPanel (no mock/frozen flag) so its async
    // background scan, real rows and live teardown run in ClickMap.
    void openOwnPluginLiveForSnapshot()
    {
        openStudioForSnapshot (StudioScreenComponent::Effect::eq);
        studioScreen.selectOwnPlugin();
        resized();
    }

    void openStudioForSnapshot (StudioScreenComponent::Effect effect)
    {
        showScreen (Screen::home);
        studioScreen.select (effect);
        studioScreen.setVisible (true);
        studioScreen.open();
        studioScreen.toFront (false);
        hideContentUnderNavPage();
        refreshRailStatus();
        resized();
    }

    // The profile, its support page and the start sheet, for the
    // snapshot tool (ADR 061). Ratings and a fortnight of history are
    // made up here - a fresh profile has none, and an empty chart is not
    // a picture of the page.
    void openProfileForSnapshot (bool support)
    {
        if (topNav.onItemChosen != nullptr)
            topNav.onItemChosen (TopNavComponent::Item::profile);
        topNav.setActiveItem (TopNavComponent::Item::profile);

        // Never written to the settings file: the tool runs on the
        // player's own, and a made-up history would stay in it.
        snapshotHistory.clear();
        for (int d = 0; d < 14; ++d)
            snapshotHistory.push_back ({ 1500 + d * 6, 1500 + (d % 5) * 4, 1490 + d, 1500 + (d % 3) * 5 });
        lastRatings = { 1584, 1516, 1503, 1510 };

        refreshProfile();
        profileScreen.showSupportPage (support);
        resized();
    }

    void showSplashForSnapshot()
    {
        splash.setBounds (getLocalBounds());
        splash.showFrame (900.0);
    }

    void openStartSheetForSnapshot (int gameIndex)
    {
        showScreen (Screen::home);
        openStartSheet (gameIndex);
    }

    void openSettingsForSnapshot()
    {
        showScreen (Screen::home);
        settingsScreen.setVisible (true);
        settingsScreen.refresh();
        settingsScreen.toFront (false);
        hideContentUnderNavPage();
        refreshRailStatus();
    }

    // One shot per settings page worth seeing (ADR 036): the training rules
    // in Beginner (greyed, at their defaults) and in Pro, and the hearing
    // page calibrated with a week under way.
    void openSettingsPageForSnapshot (SettingsScreenComponent::Page page, bool pro, bool calibrated = false)
    {
        trainerSettings.setMode (pro ? TrainerSettings::Mode::pro : TrainerSettings::Mode::beginner);

        if (calibrated)
        {
            trainerSettings.set (TrainerSettings::Id::calibrationDb, 78);
            applyTrainerSettings();

            const auto today = HearingGuard::dayNumber (juce::Time::getCurrentTime());

            if (hearingGuard.weeklyFraction (today) <= 0.0)
                hearingGuard.addExposure (9.0, 82.0, today);
        }

        applyTrainerSettings();
        openSettingsForSnapshot();
        settingsScreen.openPage (page);
        refreshHearingIndicator();
    }

    // The strip under the bar, as it looks an hour into a session.
    void showHearingNoticeForSnapshot()
    {
        openTrainingForSnapshot (0);
        showHearingEvents ({ HearingGuard::Event::breakDue });
        resized();
    }

    // The hearing calibration page: 0 the form, 1 the test answering,
    // 2 the result of HearingTestScreen::exampleProfile().
    void openHearingTestForSnapshot (int view)
    {
        showScreen (Screen::home);
        openHearingTest();

        if (view == 1)
            hearingTestScreen.showTestForSnapshot();
        else if (view == 2)
            hearingTestScreen.showResultForSnapshot (HearingTestScreen::exampleProfile());
    }

    // The offer strip before an exercise, as somebody with no profile sees it.
    void offerHearingTestForSnapshot()
    {
        hearingOfferShown = false;
        openTrainingForSnapshot (0);
        offerHearingTestIfDue (true);
        resized();
    }

    void openSoundsForSnapshot()
    {
        showScreen (Screen::home);
        trainingSounds.setVisible (true);
        trainingSounds.refresh();
        trainingSounds.toFront (false);
        hideContentUnderNavPage();
        refreshRailStatus();
    }

    // Sounds with a library that has something in it: the player's own
    // instrument folders and a pack split by instrument. view 0 browse,
    // 1 a selection on the waveform, 2 "delete?", 3 a whole track to cut from.
    void openSoundsLibraryForSnapshot (const juce::File& root, const juce::File& track,
                                       const juce::String& category, int view)
    {
        processor.getGameManager().getReferenceAudioLibrary().setRootFolder (root);
        openSoundsForSnapshot();

        if (view == 3)
        {
            trainingSounds.openTrackForSnapshot (track);
            return;
        }

        trainingSounds.browseForSnapshot (category, 0);

        if (view == 1) trainingSounds.selectForSnapshot (0.22f, 0.61f);
        if (view == 2) trainingSounds.askDeleteForSnapshot (1);
        if (view == 4) trainingSounds.checkForSnapshot ({ 0, 2 });
    }

    // The projector window's content, off-screen at the projector's usual
    // 1280x720: after openLiveForSnapshot (3, 9 or 10), which opened the room.
    // The lessons window's content on a lesson and step, for a picture
    // (ADR 052); the Studio opens behind it as it would for a person.
    juce::Component& lessonsForSnapshot (const juce::String& lessonId, int step)
    {
        // The panel without its desktop window: a native window is the one
        // thing a headless render cannot make.
        snapshotLessons = std::make_unique<LessonsPanel> (makeLessonsHost());
        auto& panel = *snapshotLessons;
        panel.setSize (1000, 660);
        if (lessonId.isNotEmpty())
        {
            panel.openLesson (lessonId);
            panel.goToStep (step);
            panel.finishGlide();

            // The plugin's knobs follow their parameters asynchronously, and
            // a render has no message loop to deliver that: a fresh editor
            // reads the values the lesson set. Then the step again, for the
            // highlight the old editor took with it.
            studioScreen.close();
            studioScreen.open();
            panel.goToStep (step);
            panel.finishGlide();
            resized();
        }
        return panel;
    }

    juce::Component* projectorForSnapshot()
    {
        if (seminarHost == nullptr)
            return nullptr;

        snapshotProjector = std::make_unique<ProjectorView> (*seminarHost, [] { return juce::String ("192.168.1.24:8930"); });
        snapshotProjector->setStrings (liveScreen.getStrings().projectorText);
        snapshotProjector->setSize (1280, 720);
        return snapshotProjector.get();
    }
    std::unique_ptr<ProjectorView> snapshotProjector;

    // The course lessons (ADR 052): a window of its own, made the first
    // time it is asked for and kept, so a lesson left open is still there.
    std::unique_ptr<LessonsWindow> lessonsWindow;
    std::unique_ptr<LessonsPanel> snapshotLessons;
    void openLessons();
    LessonsPanel::Host makeLessonsHost();

    void openSoundClipsForSnapshot()
    {
        openSoundsForSnapshot();
        trainingSounds.browseForSnapshot ("Built-in Sustained", 1);
    }

    // Snapshot seam: the hint costs points, so there is no way to
    // photograph it from outside - and "the hint now matches the
    // exercise" is a claim about three different pictures.
    void revealHintForSnapshot()
    {
        // Through requestHint(), not by setting the flag.
        //
        // It used to set hintRevealed directly, which was fine while a
        // hint was purely a panel becoming visible. It is not any more -
        // on a ruler exercise a hint narrows the scale, and that region is
        // computed where the hint is bought. Setting the flag by hand
        // produced a contact sheet showing "hint bought" with no hint in
        // it, which is a bug in the seam pretending to be a bug in the
        // product. Practice never refuses, so this always succeeds.
        requestHint();
        applyWindowSize();
    }

    void openTrainingForSnapshot (int gameIndex)
    {
        processor.getGameManager().setActiveGameIndex (gameIndex);
        showScreen (Screen::training);
        refreshFromGameState();

        // The A/B captions belong to the *game*, and this seam skipped
        // them - so the contact sheet showed "EQ off / EQ on" over a
        // reverb exercise. The real app refreshes them inside
        // startNewRun(); a snapshot never starts a run.
        refreshBeforeAfter();
    }

    // Snapshot seam for the answered state - the moment stage 2 of ADR
    // 029 exists for, so it must be photographable. Submits a deliberate
    // near-miss so the shot shows the guess, the target *and* the band
    // between them; the tool never pumps a message loop, so the async
    // ProgressManager listener never fires and no real progress is
    // written.
    void answerForSnapshot()
    {
        auto& game = processor.getGameManager().getActiveGame();
        game.newRound();

        // Refresh *before* answering. In the real app a new round arrives
        // through the async ChangeBroadcaster, so the panel has already
        // been rebuilt by the time anyone can click; here the two ran back
        // to back and refreshFromGameState() deliberately skips a rebuild
        // once the round has been answered, so the shot showed the
        // previous round's two names beside this round's verdict.
        refreshFromGameState();

        if (game.usesContinuousScale())
            game.submitNormalisedAnswer (juce::jlimit (0.0f, 1.0f, game.getCorrectNormalised() + 0.18f));
        else
            game.submitAnswer (0);

        refreshFromGameState();
        choiceSlider.completeAnimation();
    }

    // Snapshot seam for a Survival run in progress: the HUD replaces the
    // mode pills, so it is a different screen and needs its own shot.
    // Started directly rather than through beginRunWithCountdown(), since
    // the countdown needs a message loop the snapshot tool never pumps.
    // A battle with the Cat: three rounds in (HUD with both HP bars), or
    // all played (the results screen says who won).
    void duelForSnapshot (bool finished)
    {
        for (auto* pill : { &practiceButton, (juce::TextButton*) &survivalButton, (juce::TextButton*) &blitzButton })
            pill->setToggleState (false, juce::dontSendNotification);

        session.setOpponent (BotListener::Bot::cat);
        session.setMode (SessionManager::Mode::duel);
        runStarted = true;
        beginRunLog();
        startNewRun();

        // Relative errors (ADR 049): near misses, a couple of wild ones.
        const float player[] { 0.3f, 0.8f, 1.6f, 0.2f, 0.5f, 2.2f, 0.4f, 0.9f, 0.3f, 0.6f };
        const float bot[]    { 0.6f, 1.9f, 0.4f, 1.2f, 2.5f, 1.8f, 0.7f, 0.5f, 2.0f, 1.1f };
        runMarks.clear();

        for (int i = 0; i < (finished ? SessionManager::duelRounds : 3) && session.isRunActive(); ++i)
        {
            RunResultsComponent::Summary::RoundMark mark;
            mark.correct = player[i] <= 1.0f;
            mark.quality = mark.correct ? 1.0f - 0.5f * player[i] : 0.0f;
            runMarks.push_back (mark);
            session.registerBattleRound (player[i], bot[i], -1.0f);   // the last ends the run: results
        }

        if (finished)
            runResults.completeAnimation();

        refreshRunStatus();
        resized();
    }

    // A six-player room mid-battle: the strip's two-row shape, one player
    // gone (EditorSnapshots "EarTrainer-BattleRoom").
    void battleRoomForSnapshot (int players)
    {
        std::vector<BattlePlayersStrip::Player> room {
            { "bogggare", 88.0f, true, false, false }, { "nyak", 71.0f, false, false, true },
            { "den4ik", 41.0f, false, true, false },   { "sound_k", 92.0f, false, false, true },
            { "marina", 30.0f, false, false, false },  { "ilya_m", 54.0f, false, false, false } };
        room.resize ((size_t) juce::jlimit (2, 6, players));
        snapshotRoom = room;
        duelForSnapshot (false);
    }

    void startRunForSnapshot (SessionManager::Mode mode)
    {
        // Through the pills, not around them. Setting the session's mode
        // directly left the row still saying "Practice" during a Survival
        // run - which was only ever true in a snapshot, and is exactly the
        // sort of thing a snapshot exists to catch: two sources of truth
        // for one fact, and the picture showing the wrong one.
        practiceButton.setToggleState (mode == SessionManager::Mode::practice, juce::dontSendNotification);
        survivalButton.setToggleState (mode == SessionManager::Mode::survival, juce::dontSendNotification);
        blitzButton.setToggleState (mode == SessionManager::Mode::blitz, juce::dontSendNotification);

        session.setMode (mode);
        runStarted = true;
        beginRunLog();
        startNewRun();
        session.registerAnswer (true);
        session.registerAnswer (false);   // one heart gone, so the HUD shows both states
        refreshRunStatus();
        resized();
    }

    void paint (juce::Graphics&) override;
    void resized() override;

    // Space flips A/B. It is the control a player touches most - once or
    // twice every round, every round - and reaching for the mouse to do it
    // breaks the one thing the screen is for, which is listening.
    bool keyPressed (const juce::KeyPress&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void paintOverChildren (juce::Graphics&) override;

    // Where update progress and outcomes go on this editor: the status
    // line under "Check now" on Settings -> About.
    void showUpdateOutcome (const juce::String& text);

private:
    // Plain filled-rectangle progress bar, its fill now eased via JUCE's
    // own juce_animation module (Animator/ValueAnimatorBuilder) instead
    // of snapping straight to the new value - the first step of the
    // phased animation pass described in decisions/013-ui-libraries.md.
    // Also "breathes" continuously - a slow, low-amplitude glow pulse at
    // the leading edge of the fill via a plain Timer, independent of the
    // eased fill-transition Animator above (see decisions/018).
    class LevelProgressBar : public juce::Component,
                              private juce::Timer
    {
    public:
        LevelProgressBar() { startTimerHz (30); }
        ~LevelProgressBar() override { stopTimer(); }

        void setProgress (float newProgress) noexcept
        {
            const auto target = juce::jlimit (0.0f, 1.0f, newProgress);
            if (juce::approximatelyEqual (target, targetProgress))
                return;

            targetProgress = target;

            // Where the bar actually *is* right now - read before the
            // complete() below, which jumps the outgoing animation to its
            // own end value. Reading it afterwards meant a retarget while
            // one was still running snapped the fill to the previous
            // target and only then eased to the new one: a visible jump
            // in the middle of what should be one continuous move. It
            // only shows up when two answers land inside 400 ms, which is
            // routine in Blitz and rare enough elsewhere to have hidden.
            const auto startValue = displayedProgress;

            // Fast-track any still-running animation to completion, so its
            // own onComplete callback removes *itself* from `updater`
            // before `currentAnimator` gets reassigned below - otherwise
            // that callback (which reads the member by name, not by
            // captured value) would end up removing the new animator
            // instead of the one it actually belongs to.
            if (! currentAnimator.isComplete())
                currentAnimator.complete();

            const auto endValue = target;

            currentAnimator = juce::ValueAnimatorBuilder{}
                                   .withEasing (juce::Easings::createEaseOut())
                                   .withDurationMs (400.0)
                                   .withValueChangedCallback ([this, startValue, endValue] (float t)
                                   {
                                       displayedProgress = startValue + (endValue - startValue) * t;
                                       repaint();
                                   })
                                   .build();

            updater.addAnimator (currentAnimator, [this] { updater.removeAnimator (currentAnimator); });
            currentAnimator.start();
        }

        void paint (juce::Graphics& g) override
        {
            const auto& theme = AbcTrainTheme::current();
            auto bounds = getLocalBounds().toFloat();
            const auto radius = bounds.getHeight() * 0.5f;

            // Recessed groove, same treatment as the choice slider's track
            // and the linear sliders - one consistent idea of what "a
            // channel something sits in" looks like across the whole UI.
            juce::ColourGradient trackGradient (theme.displayBackground.darker (0.12f), bounds.getX(), bounds.getY(),
                                                 theme.widgetBackground, bounds.getX(), bounds.getBottom(), false);
            g.setGradientFill (trackGradient);
            g.fillRoundedRectangle (bounds, radius);
            g.setColour (theme.outline.withAlpha (0.6f));
            g.drawRoundedRectangle (bounds, radius, 1.0f);

            if (displayedProgress <= 0.001f)
                return;

            // The fill can never be narrower than its own corner radius or
            // it stops being a rounded shape - so the first few percent
            // are shown by fading a minimum-width pill in rather than
            // popping one into existence at full opacity.
            const auto minWidth = bounds.getHeight();
            const auto naturalWidth = bounds.getWidth() * displayedProgress;
            auto fillBounds = bounds.withWidth (juce::jmax (minWidth, naturalWidth));
            const auto emergence = juce::jlimit (0.0f, 1.0f, naturalWidth / minWidth);

            juce::ColourGradient fillGradient (theme.accent.darker (0.1f), fillBounds.getX(), fillBounds.getY(),
                                                theme.accent.brighter (0.2f), fillBounds.getRight(), fillBounds.getY(),
                                                false);
            g.setGradientFill (fillGradient);
            g.setOpacity (AbcTrainTheme::Ease::out (emergence));
            g.fillRoundedRectangle (fillBounds, radius);
            g.setOpacity (1.0f);

            // The "breathing" glow: a soft, slowly-pulsing highlight right
            // at the leading edge of the fill - only drawn once there's
            // real progress to show, so an empty bar at level 1 doesn't
            // pulse for no reason.
            if (displayedProgress > 0.02f)
            {
                // Faded in over the same first stretch as the fill, so the
                // glow doesn't switch on the instant progress crosses 2%.
                const auto glowFade = juce::jlimit (0.0f, 1.0f, (displayedProgress - 0.02f) * 25.0f);
                const auto glowAlpha = glowFade * (0.10f + 0.12f * (0.5f + 0.5f * std::sin (breathPhase)));
                const auto glowWidth = juce::jmin (20.0f, fillBounds.getWidth());
                auto glowBounds = fillBounds.removeFromRight (glowWidth);
                g.setColour (theme.textBright.withAlpha (glowAlpha));
                g.fillRoundedRectangle (glowBounds, radius);
            }
        }

    private:
        void timerCallback() override
        {
            // A full slow cycle roughly every ~3.4s (2*pi / 0.03 rad per
            // 33ms tick at 30Hz) - unhurried, "calm" pacing rather than a
            // nervous flicker.
            breathPhase += 0.03f;
            if (breathPhase > juce::MathConstants<float>::twoPi)
                breathPhase -= juce::MathConstants<float>::twoPi;

            // Nothing breathes on an empty bar, so nothing needs
            // repainting either - this timer used to redraw the widget
            // 30 times a second for a picture that never changed.
            if (displayedProgress > 0.02f)
                repaint();
        }

        float targetProgress = 0.0f;
        float displayedProgress = 0.0f;
        float breathPhase = 0.0f;

        // Animator has no default constructor (only explicit
        // Animator(shared_ptr<Impl>)) - this placeholder is never
        // started, just a valid object to overwrite the first time
        // setProgress() actually runs.
        juce::Animator currentAnimator = juce::ValueAnimatorBuilder{}.build();
        juce::VBlankAnimatorUpdater updater { this };
    };

    // "+12" that leaps from the answer and drifts upward as it fades: the
    // one place in the loop where earned points should feel *gained*
    // rather than bookkept. Until this existed, the only trace of an
    // answer's worth was a label quietly holding a different number.
    // Non-interactive; a new award landing mid-flight simply restarts it -
    // the newest number is the one that matters, same rule as the toast.
    class PointsFlyup : public juce::Component
    {
    public:
        PointsFlyup() { setInterceptsMouseClicks (false, false); }

        void show (const juce::String& newText, juce::Colour newColour)
        {
            text = newText;
            colour = newColour;

            if (! animator.isComplete())
                animator.complete();

            animator = juce::ValueAnimatorBuilder{}
                           .withEasing (juce::Easings::createEaseOut())
                           .withDurationMs (1050.0)
                           .withValueChangedCallback ([this] (float t)
                           {
                               progress = t;
                               repaint();
                           })
                           .build();

            updater.addAnimator (animator, [this]
            {
                updater.removeAnimator (animator);
                setVisible (false);
            });

            setVisible (true);
            toFront (false);
            animator.start();
        }

        void paint (juce::Graphics& g) override
        {
            if (text.isEmpty())
                return;

            // Rises through the component; fades only over the last part,
            // so the number is readable for most of the flight.
            const auto travel = (float) getHeight() - 26.0f;
            const auto y = travel * (1.0f - progress);
            const auto alpha = progress < 0.6f ? 1.0f
                                               : juce::jmax (0.0f, 1.0f - (progress - 0.6f) / 0.4f);

            g.setColour (colour.withAlpha (alpha));
            g.setFont (AbcTrainLookAndFeel::titleFont());
            AbcTrainLookAndFeel::fitText (g, text,
                        juce::Rectangle<float> (0.0f, y, (float) getWidth(), 26.0f),
                        juce::Justification::centred, false);
        }

    private:
        juce::String text;
        juce::Colour colour;
        float progress = 0.0f;
        juce::Animator animator = juce::ValueAnimatorBuilder{}.build();
        juce::VBlankAnimatorUpdater updater { this };
    };

    // The 3-2-1 before a Survival/Blitz run. A run used to start the
    // instant a pill was clicked, which is how a checkbox behaves, not how
    // an event begins - there was no moment where you gather yourself, so
    // a run never felt like something you *entered*. Covers the answer
    // area (and swallows its clicks) for under two seconds; Practice
    // never sees it, because Practice is the mode without pressure.
    class RunCountdown : public juce::Component,
                          private juce::Timer
    {
    public:
        RunCountdown() { setInterceptsMouseClicks (true, true); }
        ~RunCountdown() override { stopTimer(); }

        void start (const juce::String& newCaption, std::function<void()> newOnDone)
        {
            caption = newCaption;
            onDone = std::move (newOnDone);
            elapsedMs = 0.0;
            setVisible (true);
            toFront (false);
            startTimerHz (30);
            repaint();
        }

        // Screen changes mid-countdown abandon the run start entirely -
        // firing onDone into a screen the player has left would begin a
        // run nobody is looking at.
        void cancel()
        {
            stopTimer();
            onDone = nullptr;
            setVisible (false);
        }

        void paint (juce::Graphics& g) override
        {
            const auto& theme = AbcTrainTheme::current();

            g.setColour (theme.windowBackground.withAlpha (0.72f));
            g.fillRoundedRectangle (getLocalBounds().toFloat(), AbcTrainTheme::Radius::panel);

            const auto step = (int) (elapsedMs / stepMs);           // 0,1,2
            const auto digit = juce::jmax (1, 3 - step);
            const auto within = (float) (elapsedMs - (double) step * stepMs) / (float) stepMs;

            // Each digit lands (scales down into place) then holds; the
            // fade-out belongs to the next digit's arrival, not to it.
            const auto eased = AbcTrainTheme::Ease::out (juce::jlimit (0.0f, 1.0f, within * 2.2f));
            const auto scale = 1.35f - 0.35f * eased;

            g.setColour (theme.textDim);
            g.setFont (AbcTrainLookAndFeel::headingFont());
            AbcTrainLookAndFeel::fitText (g, caption,
                        getLocalBounds().toFloat().withTrimmedTop ((float) getHeight() * 0.22f)
                                                   .withHeight (20.0f),
                        juce::Justification::centred, false);

            auto digitFont = AbcTrainLookAndFeel::displayFont();
            digitFont = digitFont.withHeight (digitFont.getHeight() * 2.2f * scale);
            g.setColour (theme.textBright.withAlpha (0.35f + 0.65f * eased));
            g.setFont (digitFont);
            AbcTrainLookAndFeel::fitText (g, juce::String (digit), getLocalBounds().toFloat(),
                        juce::Justification::centred, false);
        }

    private:
        void timerCallback() override
        {
            elapsedMs += 1000.0 / 30.0;

            if (elapsedMs >= stepMs * 3.0)
            {
                stopTimer();
                setVisible (false);

                // Moved off before calling: onDone may restart this very
                // countdown (play-again flows), and a callback that
                // clears itself mid-call is a callback that vanishes
                // under its own feet.
                auto done = std::move (onDone);
                onDone = nullptr;
                if (done != nullptr)
                    done();
                return;
            }

            repaint();
        }

        static constexpr double stepMs = 600.0;
        juce::String caption;
        std::function<void()> onDone;
        double elapsedMs = 0.0;
    };

    // Lives, clock and run score while a Survival/Blitz run is live -
    // *instead of* the mode pills, not beside them. A run you can silently
    // re-mode mid-flight is a setting; hiding the pills for the duration
    // is what makes a run something you finish (or walk out of via Home).
    class RunHud : public juce::Component
    {
    public:
        void set (SessionManager::Mode newMode, int newLives, int newSeconds, int newScore,
                  int newMaxLives = SessionManager::survivalLives)
        {
            maxLives = newMaxLives;

            if (newLives < lives && lives >= 0)
                flashLostLife();

            mode = newMode;
            lives = newLives;
            seconds = newSeconds;
            score = newScore;
            repaint();
        }

        // A battle: the bot's score and name, and which round of how many.
        void setDuel (int newOpponentScore, juce::String newOpponentName, int newRound, int newRounds)
        {
            opponentScore = newOpponentScore;
            opponentName = std::move (newOpponentName);
            round = newRound;
            rounds = newRounds;
            repaint();
        }

        // With the players strip on screen (BattlePlayersStrip) the HP
        // bars would say the same thing twice: the HUD then shows only
        // which round of how many, as segments.
        void setPlayersShownElsewhere (bool shown)
        {
            if (shown != playersElsewhere) { playersElsewhere = shown; repaint(); }
        }

        // ... and both sides' HP (ADR 049).
        void setDuelHp (float newPlayerHp, float newOpponentHp)
        {
            if (std::abs (newPlayerHp - playerHp) + std::abs (newOpponentHp - opponentHp) < 0.01f)
                return;
            playerHp = newPlayerHp;
            opponentHp = newOpponentHp;
            repaint();
        }

        // The run's points as the player reads them, "14,3" - set after
        // set(), which keeps the count for the lives/clock logic.
        void setScoreText (juce::String text)
        {
            if (text != scoreText) { scoreText = std::move (text); repaint(); }
        }

        void paint (juce::Graphics& g) override
        {
            const auto& theme = AbcTrainTheme::current();
            auto area = getLocalBounds().toFloat();

            // A battle is about HP (ADR 049): two bars facing each other,
            // yours in the accent, the opponent's warm, then who and which
            // round. Drawn instead of the run score.
            if (mode == SessionManager::Mode::duel && playersElsewhere)
            {
                const auto n = juce::jmax (1, rounds);
                const auto current = juce::jlimit (1, n, round);
                auto row = area.withSizeKeepingCentre (area.getWidth(), 8.0f);
                auto label = row.removeFromRight (48.0f);
                const auto gap = 3.0f;
                const auto w = (row.getWidth() - gap * (float) (n - 1)) / (float) n;
                for (int i = 1; i <= n; ++i)
                {
                    const auto seg = juce::Rectangle<float> (row.getX() + (float) (i - 1) * (w + gap), row.getY(), w, row.getHeight());
                    g.setColour (i < current ? theme.accent : i == current ? theme.accentWarm : theme.displayBackground);
                    g.fillRect (seg);
                }
                g.setColour (theme.text);
                g.setFont (AbcTrainLookAndFeel::monoFont().withHeight (AbcTrainLookAndFeel::monoFontHeight
                                                                     * AbcTrainLookAndFeel::getTextScale() * 1.1f));
                AbcTrainLookAndFeel::fitText (g, juce::String (current) + "/" + juce::String (n),
                                              label.withHeight (area.getHeight()).withY (area.getY()),
                                              juce::Justification::centredRight, false);
                return;
            }

            if (mode == SessionManager::Mode::duel)
            {
                const auto barH = 8.0f;
                const auto hpW = 32.0f;
                const auto barW = juce::jlimit (40.0f, 84.0f, (area.getWidth() - 2.0f * hpW - 22.0f - 104.0f) * 0.5f);
                const auto cy = area.getCentreY();

                const auto bar = [&] (juce::Rectangle<float> r, float hp, juce::Colour c, bool fromRight)
                {
                    g.setColour (theme.displayBackground);
                    g.fillRect (r);
                    const auto w = r.getWidth() * juce::jlimit (0.0f, 1.0f, hp / SessionManager::startHp);
                    g.setColour (hp < 30.0f ? theme.negative : c);
                    g.fillRect (fromRight ? r.withLeft (r.getRight() - w) : r.withWidth (w));
                };

                g.setFont (AbcTrainLookAndFeel::monoFont().withHeight (AbcTrainLookAndFeel::monoFontHeight
                                                                     * AbcTrainLookAndFeel::getTextScale() * 1.2f));
                g.setColour (theme.textBright);
                AbcTrainLookAndFeel::fitText (g, juce::String (juce::roundToInt (playerHp)), area.removeFromLeft (hpW),
                                              juce::Justification::centredLeft, false);
                bar (area.removeFromLeft (barW).withSizeKeepingCentre (barW, barH).withY (cy - barH * 0.5f), playerHp, theme.accent, true);
                g.setColour (theme.textDim);
                AbcTrainLookAndFeel::fitText (g, "vs", area.removeFromLeft (22.0f), juce::Justification::centred, false);
                bar (area.removeFromLeft (barW).withSizeKeepingCentre (barW, barH).withY (cy - barH * 0.5f), opponentHp, theme.accentWarm, false);
                g.setColour (theme.accentWarm);
                AbcTrainLookAndFeel::fitText (g, juce::String (juce::roundToInt (opponentHp)), area.removeFromLeft (hpW).withTrimmedLeft (6.0f),
                                              juce::Justification::centredLeft, false);
                g.setColour (theme.text);
                g.setFont (AbcTrainLookAndFeel::labelFont());
                AbcTrainLookAndFeel::fitText (g, opponentName + " · " + juce::String (juce::jmin (round, rounds)) + "/" + juce::String (rounds),
                                              area.withTrimmedLeft (8.0f), juce::Justification::centredLeft, true);
                return;
            }

            // Run score first: it is the number the run is *about*.
            g.setColour (theme.textBright);
            g.setFont (AbcTrainLookAndFeel::titleFont());
            const auto scoreBox = area.removeFromLeft (52.0f);
            AbcTrainLookAndFeel::fitText (g, scoreText.isNotEmpty() ? scoreText : juce::String (score), scoreBox,
                                          juce::Justification::centredLeft, false);

            if (mode == SessionManager::Mode::survival)
            {
                // Hearts, drawn - the vocabulary every game player already
                // reads. The most recently lost one flashes out.
                const auto r = 9.0f;
                auto x = area.getX() + r;
                const auto cy = area.getCentreY();

                for (int i = 0; i < maxLives; ++i)
                {
                    const auto alive = i < lives;
                    const auto justLost = (i == lives) && flash > 0.001f;

                    auto heart = heartPath (x, cy, r * (justLost ? 1.0f + 0.6f * flash : 1.0f));

                    if (alive)
                    {
                        g.setColour (theme.negative);
                        g.fillPath (heart);
                    }
                    else if (justLost)
                    {
                        g.setColour (theme.negative.withAlpha (flash * 0.9f));
                        g.fillPath (heart);
                    }
                    else
                    {
                        g.setColour (theme.outline);
                        g.strokePath (heart, juce::PathStrokeType (1.4f));
                    }

                    x += r * 2.0f + 7.0f;
                }
            }
            else if (mode == SessionManager::Mode::blitz)
            {
                const auto urgent = seconds <= 15;
                g.setColour (urgent ? theme.negative : theme.text);
                g.setFont (AbcTrainLookAndFeel::monoFont().withHeight (
                    AbcTrainLookAndFeel::monoFontHeight * AbcTrainLookAndFeel::getTextScale() * 1.35f));
                AbcTrainLookAndFeel::fitText (g, juce::String::formatted ("%d:%02d", seconds / 60, seconds % 60),
                            area, juce::Justification::centredLeft, false);
            }
        }

    private:
        bool playersElsewhere = false;

        void flashLostLife()
        {
            if (! flashAnimator.isComplete())
                flashAnimator.complete();

            flashAnimator = juce::ValueAnimatorBuilder{}
                                .withEasing (juce::Easings::createEaseOut())
                                .withDurationMs (450.0)
                                .withValueChangedCallback ([this] (float t)
                                {
                                    flash = 1.0f - t;
                                    repaint();
                                })
                                .build();
            updater.addAnimator (flashAnimator, [this] { updater.removeAnimator (flashAnimator); });
            flashAnimator.start();
        }

        static juce::Path heartPath (float cx, float cy, float r)
        {
            juce::Path p;
            p.startNewSubPath (cx, cy + r * 0.95f);
            p.cubicTo (cx - r * 1.6f, cy - r * 0.1f, cx - r * 0.9f, cy - r * 1.1f, cx, cy - r * 0.35f);
            p.cubicTo (cx + r * 0.9f, cy - r * 1.1f, cx + r * 1.6f, cy - r * 0.1f, cx, cy + r * 0.95f);
            p.closeSubPath();
            return p;
        }

        SessionManager::Mode mode = SessionManager::Mode::practice;
        int lives = -1, seconds = 0, score = 0, maxLives = SessionManager::survivalLives;
        int opponentScore = 0, round = 0, rounds = SessionManager::duelRounds;
        float playerHp = SessionManager::startHp, opponentHp = SessionManager::startHp;
        juce::String opponentName;
        juce::String scoreText;
        float flash = 0.0f;
        juce::Animator flashAnimator = juce::ValueAnimatorBuilder{}.build();
        juce::VBlankAnimatorUpdater updater { this };
    };

    // The two reasons to come back tomorrow, on the screen you plan from.
    //
    // Both existed before this and both were a line of 12px text above the
    // grid: "Today: 5 in a row on X" and "7-day streak". That is a
    // footnote reporting the two things the whole return loop rests on.
    // Here the streak is a row of days you can see accumulating - the
    // point of a streak is the visible cost of breaking it - and the
    // challenge is progress toward a reward rather than a fact that flips
    // at the end.
    //
    // Deliberately not a "goal for today" or a nag: nothing here asks for
    // anything, it only shows where you already are.
    // The focus band: the one thing worth doing today, how far into it you
    // are, and the way back into it.
    //
    // It used to be a 52px strip carrying a sentence and two rows of dots
    // - true, but small enough that it read as a status line rather than
    // as the day's suggestion. At 120px with a real headline it is the
    // first thing on the page, which is what it should be: somebody
    // opening this app has already decided to practise, and the only open
    // question is *what*.
    //
    // Split in two by a hairline: the left half is today, the right half
    // is the standing total and the button that starts. Two different
    // timescales, so they do not share a cell.
    class FocusBand : public juce::Component
    {
    public:
        struct State
        {
            juce::String kicker;             // "YOUR FOCUS - TODAY"
            juce::String challengeLine;      // "5 in a row on Guess the Reverb"
            juce::String rewardLine;         // "+50 points for the task"
            juce::String progressCaption;    // "3 of 5"
            juce::String levelCaption;       // "YOUR THRESHOLD"
            juce::String levelText;          // "±0,35 oct"
            int challengeDone = 0;
            int challengeTarget = 0;
            bool challengeComplete = false;
            juce::Colour challengeAccent;
        };

        void setState (State s)
        {
            state = std::move (s);
            repaint();
        }

        // Where the editor puts the button that starts today's exercise.
        // Same division of labour as the nav bar: this paints, the editor
        // owns the widget - see TopNavComponent for why.
        // A phone's width: the button goes under the headline, full width,
        // and the threshold column is dropped - each tile shows it anyway.
        bool compact() const { return getWidth() < 520; }

        // What the task pays sits at the end of the progress row when it
        // fits there, and on the kicker row when it does not (a phone, a
        // phone on its side): measured, not guessed from the width.
        bool rewardOnKickerRow() const
        {
            if (compact())
                return true;

            const auto font = AbcTrainLookAndFeel::labelFont();
            const auto caption = state.progressCaption.isEmpty()
                                     ? 0.0f
                                     : juce::GlyphArrangement::getStringWidth (font, state.progressCaption) + 14.0f;
            const auto showLevel = getWidth() >= 640;
            const auto rightWidth = showLevel ? juce::jlimit ((float) getWidth() * 0.32f, (float) getWidth() * 0.46f,
                                                              190.0f + 14.0f + 210.0f + 2.0f * AbcTrainTheme::Spacing::large)
                                              : 190.0f + 2.0f * AbcTrainTheme::Spacing::large;
            const auto row = (float) getWidth() - rightWidth - 2.0f * AbcTrainTheme::Spacing::large;
            // The bar takes up to 200 of the row before anything else.
            const auto bar = juce::jmax (60.0f, juce::jmin (200.0f, row - caption));
            return bar + caption + 8.0f + juce::GlyphArrangement::getStringWidth (font, state.rewardLine) > row;
        }

        juce::Rectangle<int> getActionSlot() const
        {
            if (compact())
                return { AbcTrainTheme::Spacing::large, getHeight() - 44 - 14,
                         getWidth() - 2 * AbcTrainTheme::Spacing::large, 44 };

            return juce::Rectangle<int> (getWidth() - 190 - AbcTrainTheme::Spacing::large,
                                          (getHeight() - 44) / 2, 190, 44);
        }

        void paint (juce::Graphics& g) override
        {
            const auto& theme = AbcTrainTheme::current();
            auto area = getLocalBounds().toFloat();

            // A surface, not a card: no border, no shadow, no marks. The
            // band is a stripe across the page rather than an object
            // sitting on it, and giving it a frame would make it compete
            // with the exercise cards below, which *are* objects.
            g.setColour (theme.panelBackground);
            g.fillRect (area);

            // The right side holds the threshold and the 190px button, and
            // needs room for both: a fixed 32% of a 940px window left the
            // threshold 86px and cut "Low-mids vs Presence" to "Low-m...".
            // Too narrow for both (a small phone on its side): the button
            // alone - each tile shows its threshold anyway.
            const auto showLevel = getWidth() >= 640;
            const auto rightWidth = showLevel
                ? juce::jlimit (area.getWidth() * 0.32f, area.getWidth() * 0.46f,
                                190.0f + 14.0f + 210.0f + 2.0f * AbcTrainTheme::Spacing::large)
                : 190.0f + 2.0f * AbcTrainTheme::Spacing::large;
            const auto splitX = compact() ? area.getRight() : area.getRight() - rightWidth;

            if (! compact())
            {
                g.setColour (theme.divider);
                g.fillRect (splitX, area.getY() + 14.0f, 1.0f, area.getHeight() - 28.0f);
            }

            auto left = area.withRight (splitX).reduced ((float) AbcTrainTheme::Spacing::large, compact() ? 14.0f : 18.0f);

            // --- the kicker ------------------------------------------------
            // On a phone what the task pays goes up here, right-aligned: on
            // the progress row it got whatever the bar and the caption left,
            // which at 393 points was 23 of the 184 it needs.
            {
                auto kickerRow = left.removeFromTop (16.0f);

                if (rewardOnKickerRow() && state.rewardLine.isNotEmpty())
                {
                    const auto font = AbcTrainLookAndFeel::labelFont();
                    const auto width = juce::jmin (kickerRow.getWidth() * 0.6f,
                                                   juce::GlyphArrangement::getStringWidth (font, state.rewardLine) + 2.0f);
                    g.setColour (state.challengeComplete ? theme.positive : theme.accentWarm);
                    g.setFont (font);
                    AbcTrainLookAndFeel::fitText (g, state.rewardLine, kickerRow.removeFromRight (width).toNearestInt(),
                                                  juce::Justification::centredRight, false);
                    kickerRow.removeFromRight (10.0f);
                }

                AbcTrainLookAndFeel::drawTrackedText (
                    g, AbcTrainLookAndFeel::toCaps (state.kicker),
                    kickerRow, AbcTrainLookAndFeel::labelFont(),
                    theme.textDim, 2.6f, juce::Justification::centredLeft);
            }

            left.removeFromTop (10.0f);

            // --- the headline, and what it pays -----------------------------
            {
                auto line = left.removeFromTop (32.0f);
                const auto font = AbcTrainLookAndFeel::displayFont()
                                      .withHeight (AbcTrainLookAndFeel::displayFontHeight
                                                     * AbcTrainLookAndFeel::getTextScale() * 0.8f);

                // What it pays moved down to the progress row: beside the
                // headline, a longer translation ran the two into one
                // line ("...Bereich“Aufgabe für...").
                g.setColour (state.challengeComplete ? theme.positive : theme.textBright);
                g.setFont (font);
                AbcTrainLookAndFeel::fitText (g, state.challengeLine, line.toNearestInt(),
                             juce::Justification::centredLeft, true);
            }

            left.removeFromTop (10.0f);

            // --- how far in, as segments ------------------------------------
            {
                auto row = left.removeFromTop (16.0f);
                const auto target = juce::jmax (1, state.challengeTarget);
                const auto captionWidth = state.progressCaption.isEmpty()
                                              ? 0.0f
                                              : juce::GlyphArrangement::getStringWidth (
                                                    AbcTrainLookAndFeel::labelFont(),
                                                    state.progressCaption) + 14.0f;

                auto bar = row.removeFromLeft (juce::jmax (60.0f, juce::jmin (200.0f,
                                                    row.getWidth() - captionWidth)));

                AbcTrainLookAndFeel::drawSegmentedBar (
                    g, bar.withSizeKeepingCentre (bar.getWidth(), 4.0f), target,
                    state.challengeComplete ? 1.0f
                                            : (float) state.challengeDone / (float) target,
                    state.challengeComplete ? theme.positive : state.challengeAccent,
                    theme.outline, 5.0f);

                if (captionWidth > 0.0f)
                {
                    g.setColour (theme.textDim);
                    g.setFont (AbcTrainLookAndFeel::labelFont());
                    AbcTrainLookAndFeel::fitText (g, state.progressCaption,
                                 row.withTrimmedLeft (14.0f).withWidth (captionWidth).toNearestInt(),
                                 juce::Justification::centredLeft, false);
                    row.removeFromLeft (captionWidth + 14.0f);
                }

                if (state.rewardLine.isNotEmpty() && ! rewardOnKickerRow())
                {
                    g.setColour (state.challengeComplete ? theme.positive : theme.accentWarm);
                    g.setFont (AbcTrainLookAndFeel::labelFont());
                    AbcTrainLookAndFeel::fitText (g, state.rewardLine, row.withTrimmedLeft (8.0f).toNearestInt(),
                                 juce::Justification::centredRight, false);
                }
            }

            // --- the standing total -----------------------------------------
            if (! compact() && showLevel)
            {
                auto right = area.withLeft (splitX + 1.0f)
                                 .reduced ((float) AbcTrainTheme::Spacing::large, 0.0f);
                right = right.removeFromLeft (right.getWidth() - 190.0f - 14.0f);

                auto stack = right.withSizeKeepingCentre (right.getWidth(), 44.0f);

                AbcTrainLookAndFeel::drawTrackedText (
                    g, AbcTrainLookAndFeel::toCaps (state.levelCaption),
                    stack.removeFromTop (16.0f), AbcTrainLookAndFeel::microFont(),
                    theme.textDim, 1.68f, juce::Justification::centredLeft);

                g.setColour (theme.textBright);
                g.setFont (AbcTrainLookAndFeel::displayFont()
                               .withHeight (AbcTrainLookAndFeel::displayFontHeight
                                              * AbcTrainLookAndFeel::getTextScale() * 0.72f));
                AbcTrainLookAndFeel::fitLines (g, state.levelText, stack.toNearestInt(),
                                   juce::Justification::centredLeft, 1, 0.6f);
            }
        }

    private:
        State state;
    };

    // The staircase, visible: one square per correct answer toward the
    // next step (ADR 035). Two lit of three reads without a word - one
    // more right and it gets harder - which a line of text never did.
    class PromotionPips : public juce::Component
    {
    public:
        void set (int newFilled, int newTotal)
        {
            if (newFilled == filled && newTotal == total)
                return;

            const auto gained = newFilled > filled;
            filled = newFilled;
            total = newTotal;

            // Pop the newest pip in; a reset (wrong answer during the
            // test) just repaints - the emptying itself is the message.
            if (gained)
            {
                if (! popAnimator.isComplete())
                    popAnimator.complete();

                popAnimator = juce::ValueAnimatorBuilder{}
                                  .withEasing (juce::Easings::createEaseOutBack())
                                  .withDurationMs (260.0)
                                  .withValueChangedCallback ([this] (float t)
                                  {
                                      pop = t;
                                      repaint();
                                  })
                                  .build();
                updater.addAnimator (popAnimator, [this] { updater.removeAnimator (popAnimator); });
                popAnimator.start();
            }

            repaint();
        }

        void paint (juce::Graphics& g) override
        {
            if (total <= 0)
                return;

            const auto& theme = AbcTrainTheme::current();
            const auto size = 11.0f;
            const auto gap = 5.0f;
            const auto span = (float) total * size + (float) (total - 1) * gap;
            auto x = (float) getWidth() - span;   // right-aligned, beside the verdict
            const auto y = ((float) getHeight() - size) * 0.5f;

            for (int i = 0; i < total; ++i)
            {
                const auto isNewest = (i == filled - 1);
                const auto scale = isNewest ? 0.6f + 0.4f * pop : 1.0f;
                const auto cell = juce::Rectangle<float> (x, y, size, size);

                // Squares, not dots: every mark in this design is square,
                // and a filled square next to an empty frame is the same
                // grammar as a filled button next to a quiet one.
                if (i < filled)
                {
                    g.setColour (theme.positive.withAlpha (juce::jlimit (0.0f, 1.0f, isNewest ? pop : 1.0f)));
                    g.fillRect (cell.withSizeKeepingCentre (size * scale, size * scale));
                }
                else
                {
                    g.setColour (theme.positive.withAlpha (0.55f));
                    g.drawRect (cell, 1.0f);
                }

                x += size + gap;
            }
        }

    private:
        int filled = 0, total = 0;
        float pop = 1.0f;
        juce::Animator popAnimator = juce::ValueAnimatorBuilder{}.build();
        juce::VBlankAnimatorUpdater updater { this };
    };

    void changeListenerCallback (juce::ChangeBroadcaster*) override;

    // Pushes the active palette into every widget that sets its own colours
    // explicitly (the LookAndFeel can't reach those). Called at construction
    // and again whenever the theme is toggled.
    void applyTheme();
    void setThemeMode (AbcTrainTheme::Mode);

    void timerCallback() override;          // 1 Hz, drives the Blitz clock

    void modeSelected();
    void startNewRun();
    void refreshRunStatus();

    void refreshFromGameState();
    void refreshFromProgressState();
    void refreshLocalisedText();
    void rebuildGameSelectorItems();
    // Home <-> Training. The editor used to be one flat panel with a
    // picker overlay dropped on top; these are real screens now, and
    // exactly one is visible at a time.
    enum class Screen { support, home, training };
    void showScreen (Screen);
    void rebuildHomeSections();

    // Hides everything a nav page covers; see the definition.
    void hideContentUnderNavPage();
    bool choiceSliderMatchesGame (Game& game) const;
    void rebuildChoiceSlider();
    void choiceButtonClicked (int choiceIndex);

    // Shared tail of both answer paths (discrete index and continuous
    // value): scoring, run state, and scheduling the auto-advance.
    void afterAnswer (bool wasCorrect);

    // Buys and reveals the scope hint, or explains why it can't be
    // afforded. See SessionManager::spendHint for the price per mode.
    void requestHint();
    void refreshHintButton();

    // Closes the room while a Survival or Blitz run is live: everything
    // that would let you change the terms of a run you are already being
    // scored on stops responding. See the definition for the four things
    // that deliberately stay live.
    void applyRunLock();

    // Puts the hint back behind its price. Called from every path that
    // starts a round, including the auto-advance - which is why it is its
    // own method rather than a few lines inside startNewRun().
    void clearHint();
    void chooseLanguage (const juce::String& code);

    // Declared first so it's constructed before, and destroyed after,
    // every other Component below that might still reference it during
    // teardown - see the class comment on AbcTrainLookAndFeel.
    AbcTrainLookAndFeel lookAndFeel;

    // Also declared early, before any Component that reads localised
    // text during construction. localisationProperties must outlive
    // localisation (which holds a reference to it), hence that order.
    juce::PropertiesFile localisationProperties;
    LocalisationManager localisation;

    // Beginner/Pro and every rule it governs, and the ears' own clock
    // (ADR 036). Both read and write the same settings file.
    TrainerSettings trainerSettings { localisationProperties };
    Hotkeys::Map hotkeys { localisationProperties };
    BattleRecords battleRecords { localisationProperties };   // the bot ladder, the bot of the day, the last battles   // Settings > Keys writes the same file
    bool runTrainingHotkey (const juce::String& actionId);
    HearingGuard hearingGuard { localisationProperties };

    // Reads TrainerSettings into the session, the staircase and the guard.
    // Called at start-up and whenever the Settings page changes anything.
    void applyTrainerSettings();

    // Shows what HearingGuard just said, one strip at a time.
    void showHearingEvents (const std::vector<HearingGuard::Event>&);

    // Hearing calibration (ADR 051).
    void openHearingTest();
    void openSettingsHearingPage();
    void saveHearingProfile (const HearingProfile&);
    void offerHearingTestIfDue (bool force = false);   // force: the snapshot tools, past every rule
    bool hearingOfferShown = false;   // once per launch, at most
    void refreshHearingIndicator();
    HearingNotice hearingNotice;

    EarTrainerProcessor& processor;

    juce::Label titleLabel;
    // Icon for whichever game is currently selected (see AppIcons) - kept
    // in sync with the active game in refreshFromGameState(), so a pick
    // from the card grid or a difficulty-driven change both update it.
    AppIconComponent gameIcon;

    // Opens the card grid. Replaces the plain ComboBox list of nine game
    // names, which told a player nothing about what each exercise was for
    // or how they were doing at it - see GamePickerComponent.
    // Back to Home from the training screen.
    // A labelled button, not a house glyph: "how do I get back" is the
    // question a lost player asks, and an icon they have to decode is the
    // wrong shape for the answer.
    juce::Label currentGameLabel;
    juce::Label instructionLabel;
    juce::Label scoreLabel;

    // "До уровня 2: 20 / 100". Lives up in the exercise header rather than
    // in the crowded bottom row, where it had 84px and wrapped onto three
    // clipped lines - a progress readout that will not tell you the
    // progress. It also belongs beside the exercise's name: it is a fact
    // about this exercise, not about the run.
    juce::Label levelProgressLabel;
    juce::Label feedbackLabel;

    // The moment of answer, made visible (stage 2 of ADR 029): what the
    // answer earned, and how far into the promotion test this exercise is.
    PointsFlyup pointsFlyup;
    PromotionPips promotionPips;
    void handleAnswerScored (int gameIndex, const ProgressManager::AnswerOutcome&);

    // Collapses the instruction paragraph once an exercise is familiar
    // (a handful of lifetime correct answers), reclaiming the space for
    // the answer scale; the "?" button brings it back for re-reading.
    // Session-scoped on purpose - "show me again" is a moment, not a
    // setting.
    IconButton instructionsButton { AppIcons::Icon::help };
    bool instructionsPinnedOpen = false;
    bool shouldShowInstructions() const;
    // No "New Round" button: rounds advance on their own, and a button
    // that only duplicates something automatic is a button to remove.
    // This one exists *only* while a Survival/Blitz run is over, which is
    // the one moment nothing advances by itself.
    juce::TextButton restartButton;

    // The scope hint: a vectorscope (where it sits in the stereo field,
    // and whether it's in phase) over a spectrum (where the energy is).
    // Hidden until bought, and reset on every new round so the previous
    // round's picture can't linger into the next one.
    // A/B: the untreated signal against the treated one. Two buttons
    // rather than one toggle, so both states are always named and which
    // one you're hearing is readable without interpreting a label that
    // changes.
    juce::TextButton beforeButton, afterButton;
    void setPlayProcessed (bool);
    void refreshBeforeAfter();

    // One labelled button carrying its own price, rather than a bare glyph
    // plus a caption beside it.
    juce::TextButton hintButton;
    static constexpr int modeRadioGroup = 8201;
    Vectorscope vectorscope;
    SpectrumAnalyzerComponent hintSpectrum;
    WaveformDisplay hintWaveform;
    EchogramView hintEcho;
    HintPlaceholder hintPlaceholder;   // the picture's room before it is bought
    bool hintRevealed = false;
    bool hintPictureRoom() const;      // this round has a picture to make room for
    void placeHintPlaceholder (juce::Rectangle<int>, bool withButton);

    // Which of the three the active exercise wants. One place, because
    // resized() and the visibility pass both need the same answer and two
    // copies of that switch would eventually disagree.
    Game::HintView activeHintView() const;

    // The hint panel does not exist until it is bought, and the window
    // grows to make room for it.
    //
    // It used to be reserved permanently - laid out on every round,
    // dimmed and captioned "not bought yet" - specifically so revealing a
    // hint could never resize the window under the player. That trade was
    // wrong: a training screen should hold the thing you are answering
    // with and nothing else, and a strip of grey placeholder sitting
    // there every round is worse than a window that changes size on the
    // rare occasions you actually buy one.
    static constexpr int hintRowHeight = 82;
    static constexpr int hintPanelHeight = hintRowHeight + AbcTrainTheme::Spacing::large * 2;

    // The *starting* logical size, and the floor the layout is designed
    // against - not a fixed size any more. The window is resizable, and
    // resized() spends whatever it is given rather than assuming this.
    //
    // uiScale still multiplies on top through a transform, because that is
    // a different question: "this window is small on a 4K display" is
    // answered by scaling the whole design, "I want to see more at once" by
    // dragging the corner.
    //
    // 1180 x 880 is the size the design mockup is drawn at, and it is not
    // a round number somebody liked: it is what the content needs once the
    // navigation is a bar across the top rather than a rail down the side.
    // Four exercise cards fit on a row at 276 each, the training screen's
    // control row gets its five groups side by side instead of stacked,
    // and the scale gets the full width - which is the one measurement in
    // this app where width *is* resolution, since the whole answer is
    // "where along this line".
    //
    // Still resizable, and uiScale still multiplies on top, for the
    // laptop screen where 880 is most of the height there is.
    static constexpr int logicalWidth = 1180;
    static constexpr int logicalBaseHeight = 880;

    // The smallest window the layout is built to work at (ADR 038): a
    // 13-inch laptop at 100% text. The design size above is what a window
    // prefers; this is what it may shrink to.
    static constexpr int minLogicalWidth = 940;
    static constexpr int minLogicalHeight = 620;

    // The size the window may not go below. On a desktop the floor of the
    // desktop layout; on a phone or tablet the screen is the window, and
    // the layout adapts to it (ADR 060) instead of hanging off its edge.
   #if JUCE_IOS || JUCE_ANDROID
    static constexpr int floorWidth = 300, floorHeight = 300;
   #else
    static constexpr int floorWidth = minLogicalWidth, floorHeight = minLogicalHeight;
   #endif

    // Wider than it was, because the rail takes 156 from the left and the
    // training screen's control row genuinely needs about 640: pills,
    // session tally, the A/B pair and the hint button, side by side. 840
    // is not an arbitrary bump - it is what LearnerComp already opens at,
    // so the four plugins now agree about how wide a window of theirs is.

    // Constant. The window does not change size when a hint appears.
    //
    // It used to grow by exactly the hint panel and shrink back again,
    // which is a defensible trade on paper and a bad one in a DAW: a
    // plugin window that jumps 122px while you are looking at it makes
    // every other window on the screen move, and it happens at the moment
    // the player has just spent something and is trying to read a picture.
    // The height is reserved instead, and the answer section - the only
    // thing here that genuinely benefits from more room and does not
    // suffer from less - is what lends it.
    int getLogicalHeight() const noexcept { return logicalBaseHeight; }

    void applyWindowSize();

    // The height the window has *without* the hint panel - either the
    // design height or whatever it was dragged to.
    //
    // Needed because two requirements collide: a manual resize must
    // survive, and the window must shrink again when the hint closes. The
    // first version satisfied only the first, with jmax(needed, current) -
    // which grows for the panel and then can never come back down, because
    // the current height *is* the grown one. Remembering the height
    // separately is what lets both be true.
    int heightWithoutHint = minLogicalHeight;

    // The whole design drawn through one transform, and the factor chosen
    // from the window's own size rather than from a picker (ADR 042): drag
    // the corner and the layout gets more room *and* bigger text, in the
    // proportion that keeps it at or above the size it was drawn for.
    void setUiScale (float newScale);
    float uiScale = 1.0f;
    static float scaleForWindow (int physicalWidth, int physicalHeight) noexcept;
    void adaptScaleToWindow();
    bool adaptPending = false;

    // Once, when the editor lands in its standalone window: the system's
    // own title bar (traffic lights on the left, where a Mac user looks
    // for them) instead of JUCE's drawn one with the close button on the
    // right, and without the "Options" button that bar carried.
    void adoptNativeWindow();
    bool nativeWindowAdopted = false;
    void parentHierarchyChanged() override;

    // Automatic update check (ADR 042), and the one Settings asks for.
    // Silent: only a newer release is worth interrupting for.
    void checkForUpdates (bool silent);

    // Output level. Deliberately a plain slider rather than a
    // CompactSelector: volume is the one control here you want to nudge
    // and hear, and a popup menu of fixed steps is the wrong shape for
    // that. The processor applies it after everything, smoothed - see
    // EarTrainerProcessor::setOutputGainDb for why "after everything"
    // matters to the exercises.
    juce::Slider volumeSlider { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    AppIconComponent volumeIcon;
    void applyVolumeFromSlider();

    // Navigation across the top, permanently. See TopNavComponent for why
    // it moved off the left edge, and why the bottom of a window was the
    // wrong place for it before that.
    TopNavComponent topNav;
    void refreshRailStatus();

    // One second of real practice, and the one place the support ask can
    // ever be triggered from.
    void countPracticeSecond();

    // True where a bought hint shades the ruler rather than opening an
    // analyser - i.e. every exercise answered on a scale.
    bool hintNarrowsTheScale() const
    {
        return processor.getGameManager().getActiveGame().getHintHalfWidthNormalised() > 0.0f;
    }

    juce::Random hintRandom;
    float hintCentreForRound = 0.0f;

    // The bar is on for the two screens you navigate between and off for
    // the welcome screen, which is a single thing with one button.
    bool railIsVisible() const noexcept { return currentScreen != Screen::support; }

    // Everything the bar does not occupy. Overlays deliberately keep
    // using getLocalBounds(): a dialog that stopped short of the top edge
    // would look like it had failed to load.
    juce::Rectangle<int> contentBounds() const
    {
        // A phone has the bar along the bottom (ADR 060), everything else
        // along the top. The hearing strip, when showing, pushes the page
        // down rather than covering its top row - it is information, not
        // an overlay.
        auto b = safeBounds();

        if (railIsVisible())
        {
            if (sideways())
                b.removeFromLeft (TopNavComponent::railWidth);
            else if (compactLayout())
                b.removeFromBottom (TopNavComponent::compactHeight);
            else
                b.removeFromTop (TopNavComponent::preferredHeight);
        }

        return b.withTrimmedTop (hearingNotice.isVisible() ? HearingNotice::height : 0);
    }

    // Phones (ADR 060): below this width the screens lay themselves out
    // in one column and the bar moves to the bottom. 600 is wider than any
    // phone held upright and narrower than any iPad, Split View aside.
    static constexpr int compactWidth = 600;
    bool compactLayout() const noexcept { return getWidth() < compactWidth; }

    // A phone held sideways: wide enough for the desktop screens but too
    // short for a bar across the top. The tabs go down the left edge and
    // the training screen lays out in two columns (ADR 060).
    static constexpr int sidewaysHeight = 500;
    bool sideways() const noexcept { return ! compactLayout() && getHeight() < sidewaysHeight; }
    void layoutTraining (juce::Rectangle<int> area);
    void layoutTrainingSideways (juce::Rectangle<int> area);
    void placeHintPicture (juce::Rectangle<int> row);
    void layoutThumbRows (juce::Rectangle<int> rows, int pairHeight, int answerHeight, int actionsHeight);

    // Touch first (ADR 062): a phone or a tablet - or the snapshot tool
    // pretending to be one. The scale then places the answer and the
    // Answer button sends it.
    bool answerByButton() const
    {
       #if JUCE_IOS || JUCE_ANDROID
        return false;   // a phone already answers with its own button
       #else
        return localisationProperties.getIntValue (SettingsScreenComponent::answerByButtonKey, 0) == 1;
       #endif
    }

    // "Keep the window above other apps" (Settings > Appearance).
    void applyWindowPrefs()
    {
       #if ! (JUCE_IOS || JUCE_ANDROID)
        if (auto* top = getTopLevelComponent())
            if (top != this)
                top->setAlwaysOnTop (localisationProperties.getBoolValue (SettingsScreenComponent::alwaysOnTopKey, false));
       #endif
    }

    static bool touchFirst()
    {
       #if JUCE_IOS || JUCE_ANDROID
        return true;
       #else
        return std::getenv ("SNAP_SAFE") != nullptr;
       #endif
    }
    DimmableTextButton answerButton;

    // During a round on a phone the status bar - clock, battery - goes
    // (ADR 062), and the run's own status takes the strip beside the notch
    // or the Dynamic Island: the mode and the clock on the left, the
    // staircase's squares on the right.
    void updateStatusBar();
    bool statusBarHidden = false;
    juce::Rectangle<int> islandLeft, islandRight;   // empty unless in use

    // The window minus what the system draws over it on a phone: the
    // status bar and the Dynamic Island, the home indicator, the rounded
    // corners in landscape. In this component's own (scaled) units. Zero on
    // a desktop - and set by SNAP_SAFE=top,left,bottom,right in the tools
    // that render screens, so a phone can be checked without a phone.
    juce::BorderSize<int> safeInsets() const;
    static bool isPhone();
    void placeHelpButton (juce::Rectangle<int> slot);
    void relayoutIfSafeAreaChanged();
    bool navPageOpen() const;
    juce::BorderSize<int> lastSafeInsets;
    juce::Rectangle<int> safeBounds() const { return safeInsets().subtractedFrom (getLocalBounds()); }

    // Puts the session and the three pills into whatever mode this
    // exercise was last left in, falling back to Practice when the timed
    // modes are not open for it yet. Called on every switch, so a mode set
    // in one exercise never follows you into another.
    void applyStoredModeForGame (int gameIndex);

    // Practice / Survival / Blitz. A run in the latter two ends on its
    // own terms (lives or clock) and posts a score against the exercise;
    // see SessionManager.
    SessionManager session;

    // Stage 3 of ADR 029: a run begins with a countdown and is played
    // under a HUD, not next to a row of mode pills.
    RunCountdown runCountdown;
    RunHud runHud;
    BattlePlayersStrip battleStrip;          // who is in a battle, above the exercise
    std::vector<BattlePlayersStrip::Player> snapshotRoom;   // EditorSnapshots only
    void refreshBattleStrip();
    bool battleStripShown() const;

    // Ends a live run without leaving the exercise - see the handler.
    juce::TextButton endRunButton;

    // True while a Survival/Blitz run is being played (not merely armed):
    // the pills and session score hide, the HUD shows. One predicate so
    // resized() and refreshRunStatus() can never disagree about it.
    bool isRunHudActive() const noexcept
    {
        return session.getMode() != SessionManager::Mode::practice
               && session.isRunActive() && runStarted;
    }

    // setMode()/startRun() arm a run; the countdown finishing is what
    // *starts* it. Without this flag the HUD appeared (and the pills
    // vanished) the moment a pill was clicked, while the countdown was
    // still saying "get ready".
    bool runStarted = false;

    // This run, round by round, for the results card.
    std::vector<RunResultsComponent::Summary::RoundMark> runMarks;
    int runStartLevel = 1;
    void beginRunLog();
    void logRoundForRun (bool correct);

    void beginRunWithCountdown();
    // Three pills, one visibly on. A ComboBox meant the current mode was a
    // word in a well and the other two were behind a popup - so "what are
    // my options" cost a click, and the answer appeared as an OS menu that
    // belongs to no theme at all.
    juce::TextButton practiceButton;
    DimmableTextButton survivalButton, blitzButton;

    // The mode is asked at the door (ADR 061): one button on the training
    // screen says which it is and opens the start sheet to change it. The
    // three pills above still carry the state - every path that set the
    // mode keeps working - but take no room and are never seen.
    juce::TextButton modeButton;
    StartSheetComponent startSheet;
    void openStartSheet (int gameIndex);
    void refreshModeButton();
    void collapseModePills();
    juce::Label runStatusLabel;

    // Kept so an auto-advance already in flight can be cancelled if the
    // player switches game/mode before it fires - otherwise a queued
    // newRound() would land on the exercise they just left.
    int pendingAdvanceId = 0;
    // Drag-to-select slider replacing the old row of separate choice
    // buttons - see decisions/015-choice-slider-and-training-sounds.md.
    ChoiceSliderComponent choiceSlider;

    // Lets a player jump straight to any level (1-10) instead of only
    // ever reaching it by accumulating points - "progress you can see
    // and control", not just a passive auto-scaling number. Still backed
    // by the same points system underneath (see
    // ProgressManager::setLevelManually), so the two never disagree.
    // Kept as the source of the localised strings the banner draws, but no
    // longer added to the editor: two 12px labels were what made the
    // return loop look like a footnote.
    juce::Label streakLabel;
    juce::Label dailyChallengeLabel;
    FocusBand focusBand;

    // The way back into today's exercise, right beside the sentence that
    // names it. Before this the band told you what to do and then made you
    // find it yourself in the grid below - which is a suggestion with
    // homework attached.
    juce::TextButton continueButton;

    // How many of Achievements::all() have been earned. Home screen only.

    // Height of the home screen's daily banner: a line of text over a row
    // of day/progress dots, with card padding around both. It was 20 - one
    // line of small text - when the streak and the challenge were labels.
    static constexpr int homeStatusHeight = 120;
    static constexpr int homeStatusHeightCompact = 166;

    void showAchievementToast (const juce::String& achievementId);

    // Theme, language and updates used to sit in the top bar's right
    // corner. They are settings, chosen once, and live on the Settings
    // pages now (Appearance, About) - the corner is empty on purpose.

    // Section backdrops, computed in resized() and drawn in paint(). Held
    // as members because JUCE gives paint() no access to the layout pass,
    // and recomputing the same rectangles in both places is exactly how
    // a panel and its contents drift apart.
    juce::Rectangle<int> exerciseSection;
    juce::Rectangle<int> answerSection;

    // The heading row's left half - "YOUR ANSWER - DRAG THE SCALE" - and
    // the bar of controls along the bottom. Both painted rather than built
    // from widgets: one is a tracked caption, the other is a hairline.
    juce::Rectangle<int> answerHeadingRow;
    juce::String answerHeadingText;
    juce::Rectangle<int> controlBar;
    juce::Rectangle<int> levelProgressBarArea;
    static constexpr int controlBarHeight = 70;
    static constexpr int controlBarHeightCompact = 44 * 2 + 8 * 3;
    juce::Rectangle<int> progressSection;
    juce::Rectangle<int> hintSection;

    // Overlay screen for picking which of the user's own reference-audio
    // folders (if any) the games should train on instead of pink noise -
    // see TrainingSoundsComponent/ReferenceAudioLibrary and decisions/015.
    // Has no default constructor (needs the processor), so it's
    // initialised in the constructor's member-init-list, after `processor`.
    // Declared here, but addChildComponent()'d last in the constructor so
    // it paints over everything - the same z-order rule the lesson and
    // training-sounds overlays already had to learn (decisions/015, 017).
    // Shown when a Survival or Blitz run ends. Added before the toast so
    // an achievement earned on the final answer still lands on top of it.
    RunResultsComponent runResults;

    // The full shelf, opened from the home screen's badge strip.
    AchievementsScreenComponent achievementsScreen;

    // The first-run walkthrough. Points at the real controls on the
    // training screen, so it can only run once one is open.
    TourOverlay tour;
    void startTour();

    // The DVD screensaver. Last child of all, and the only thing allowed
    // to cover the tour.
    IdleScreensaver screensaver;
    SplashOverlay splash;
    AbcTrainLookAndFeel::PanelBackgroundCache backgroundCache;

    // A screen change fades rather than cuts. 180ms of eased alpha on the
    // arriving screen: long enough that the eye registers a transition and
    // does not have to re-find everything from scratch, short enough that
    // nobody waiting to answer a round notices it happened.
    // Driven by juce_animation on the display's own frame rate, not by the
    // editor's refresh Timer - that one runs at **1 Hz**, and stepping an
    // alpha by 0.16 per tick against it gave a six-second blackout advancing
    // one frame a second. Which is exactly what it looked like.
    float screenFade = 1.0f;
    juce::Animator screenFadeAnimator = juce::ValueAnimatorBuilder{}.build();
    juce::VBlankAnimatorUpdater screenFadeUpdater { this };
    void beginScreenFade();

    // The first screen is not a transition, it is an arrival. Without this
    // the editor opened behind a full-strength wash and waited for a timer
    // tick to reveal itself - which is invisible in the running app and
    // fatal to tools/EditorSnapshots, where no timer ever fires.
    bool hasShownAScreen = false;

public:
    // Jumps the transition wash to done. The snapshot tool deliberately
    // never pumps a message loop, so an eased value that starts at "hide
    // everything" stays there - it rendered every EarTrainer screenshot as
    // a flat rectangle of background, and I shipped that before looking.
    void completeScreenFade() { screenFade = 1.0f; }

private:
    void showAchievementsScreen();

    void showRunResults (int finalScore);

    // Read before ProgressManager is told about the run, so the results
    // screen can say "personal best" instead of comparing the new record
    // against itself.
    int pendingPreviousBest = 0;

    AchievementToast achievementToast;

    // Theme, window size, text size, wallpaper - the settings that are set
    // once. Added after trainingSounds so it paints over it, and before
    // the toast, which paints over everything.
    SettingsScreenComponent settingsScreen { localisation, localisationProperties };

    // A page of its own under the bar, lit as Settings (where it is
    // reached from). Leaving it any way stops the probe.
    HearingTestScreen hearingTestScreen { localisation, processor.getHearingProfiles(), HearingTestScreen::Host {
        [this] (bool active) { processor.setHearingTest (active); },
        [this] (int channel, float freq, float db, double delay, bool silent)
        { processor.getProbeTone().present (channel, freq, db, delay, silent); },
        [this] { processor.getProbeTone().stop(); },
        [this] (const HearingProfile& profile) { saveHearingProfile (profile); },
        [this] { openSettingsHearingPage(); } } };

    // Seminars, battles, the rating - the screens and buttons, no network
    // yet (LiveScreenComponent.h).
    // The local seminar (LocalRoom + SeminarHost): created before the page
    // that runs it, so it outlives the page's projector window.
    std::unique_ptr<SeminarHost> seminarHost;
    LiveScreenComponent liveScreen;

    // The player's own page and "support the project" (ADR 061).
    ProfileScreenComponent profileScreen;
    void refreshProfile();
    void openSupportPage();

    // Decibelo per family, one entry a day, kept on this computer so the
    // profile can draw how it moved - the server keeps only today's.
    void recordRatingSnapshot (const std::array<int, 4>&);
    std::vector<std::array<int, 4>> ratingHistory (int lastDays) const;
    int profilePeriod = 1;   // 0 week, 1 month, 2 all

    // The activity feed: one entry per finished run or battle.
    void recordActivity (const juce::String& entry);
    juce::StringArray activityLines (int count) const;
    static constexpr const char* activityKey = "activityLog";
    std::array<int, 4> lastRatings {};
    std::vector<std::array<int, 4>> snapshotHistory;   // the snapshot tool's, see openProfileForSnapshot
    static constexpr const char* ratingHistoryKey = "ratingHistory";
    void refreshLiveStrings();
    void createSeminarHost();
    void refreshAccountState();
public:
    // For tools/EditorSnapshots.
    LiveScreenComponent& getLiveScreenForSnapshot() noexcept { return liveScreen; }
private:

    // A battle with a bot, started from Live (ADR 046).
    void startBotBattle (BotListener::Bot, int family);
    juce::String botName (BotListener::Bot) const;
    juce::Random duelRandom;

    // A battle with a person over soundkorb.ru (ADR 048). The same duel run
    // as with a bot; the opponent's answers and the rounds come from the
    // server instead of BotListener and duelRandom.
    OnlineBattle onlineBattle { [this] (const juce::String& method, const juce::String& path,
                                        const juce::var& body, OnlineBattle::Done done)
                                { processor.getLiveAccount().battleCall (method, path, body, std::move (done)); } };
    bool onlineRun = false;              // the trainer is running a server battle
    int onlineRegistered = 0;            // server results already counted as duel rounds
    int onlineStartedRound = -1;         // the server round on screen
    int onlineScheduledRound = -1;       // a round waiting for its start time
    juce::String onlineOpponent;         // for the HUD and the result, after the state is gone
    juce::String onlineResultNote;       // "Decibelo +16 -> 1516"
    bool onlineBattleLogged = false;     // put into BattleRecords' last battles once
    bool readyCheckShown = false;        // the window was brought up for this room
    struct SavedClip { juce::File file; juce::String category; bool pinned = false; } onlineSavedClip;

    void handleOnlineBattle();
    void startOnlineBattle();
    void startOnlineRoundIfDue();
    void registerOnlineResults();
    void endOnlineBattle();
    void refreshMyRatings();
    void refreshToday();   // the day's dose in the top bar (t02)
    juce::String opponentName() const;

    // Learner EQ / Comp / Verb inside the app (ADR 041). The processors
    // live in EarTrainerProcessor; this page owns only the editor on show.
    StudioScreenComponent studioScreen { StudioScreenComponent::Host {
        [this] (int index) { processor.setStudioEffect (index); },
        [this] (int index) -> juce::AudioProcessor& { return processor.getStudioProcessor (index); },
        // The companion window's "Hearing today", from the app's own guard.
        [this]
        {
            CompanionHearing h;
            const auto& config = hearingGuard.getConfig();
            h.sessionMinutes = hearingGuard.sessionSeconds() / 60;
            h.levelDbA = hearingGuard.lastLevelDbA();
            h.calibrated = config.enabled && hearingGuard.isCalibrated();
            h.weekFraction = hearingGuard.weeklyFraction (HearingGuard::dayNumber (juce::Time::getCurrentTime()));

            if (config.enabled && config.breakMinutes > 0)
                h.minutesUntilBreak = juce::jmax (0, config.breakMinutes - hearingGuard.continuousSeconds() / 60);

            return h;
        },
        // «Свой плагин» (ADR 065): only where the app can host plugins.
       #if JUCE_PLUGINHOST_VST3 || JUCE_PLUGINHOST_AU
        [this]() -> std::unique_ptr<juce::Component>
        {
            auto panel = std::make_unique<OwnPluginsPanel> (processor.getOwnPluginPlayer());
            panel->setStrings (ownPluginStrings());
            // A lesson is done once, here or in the Studio's lessons window.
            panel->isLessonDone = [this] (const juce::String& id)
            {
                return juce::StringArray::fromTokens (localisationProperties.getValue (LessonsPanel::doneKey), ",", "").contains (id);
            };
            panel->markLessonDone = [this] (const juce::String& id)
            {
                auto done = juce::StringArray::fromTokens (localisationProperties.getValue (LessonsPanel::doneKey), ",", "");
                done.addIfNotAlreadyThere (id);
                done.removeEmptyStrings();
                localisationProperties.setValue (LessonsPanel::doneKey, done.joinIntoString (","));
                localisationProperties.saveIfNeeded();
            };
            panel->scanIfNeeded();
            return panel;
        },
       #else
        nullptr,
       #endif
        [this] (bool active) { processor.setOwnPluginActive (active); } } };

    OwnPluginsPanel::Strings ownPluginStrings() const;

    TrainingSoundsComponent trainingSounds;
    // The home screen lives inside a Viewport: nine trainings across four
    // categories already exceed the window, and the catalogue only grows.
    HomeScreenComponent homeScreen;

    // First launch only, and it blocks nothing - see the class comment.
    SupportScreenComponent supportScreen { localisation };
    Screen currentScreen = Screen::home;

    // Product site link, shown in a corner of every one of the four
    // editors (see decisions/016) - a dedicated page for the plugins
    // themselves is planned there later, this just points at the site
    // that exists today.
    juce::HyperlinkButton soundkorbLink { "soundkorb.ru", juce::URL ("https://soundkorb.ru") };

    // Asking, once, where somebody is already deciding what to do next -
    // not on the training screen, where it would be interrupting the one
    // thing this app is for. Home only.
    juce::HyperlinkButton donateLink { "Support the project",
                                        juce::URL ("https://www.donationalerts.com/r/bogdankorablev") };

    // The update, as something you can watch. Added last of all the
    // children so it paints over everything, including the lesson
    // overlays - an update is the one thing that should not be behind
    // anything.
    UpdateWindow updateWindow;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EarTrainerEditor)
};
