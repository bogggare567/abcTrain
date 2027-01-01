#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "shared/learning/EarSession.h"
#include "shared/ui/AbcTrainFonts.h"
#include "shared/ui/AbcTrainLookAndFeel.h"
#include "shared/ui/AbcTrainTheme.h"
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

namespace earmapui
{
    struct RoundedButton : public juce::TextButton
    {
        enum class Style { quiet, activeSoft, primary };
        Style style = Style::quiet;
        juce::Colour accentColour { juce::Colours::steelblue };
        float fontHeight = 14.0f;

        void paintButton (juce::Graphics& g, bool highlighted, bool down) override
        {
            const auto& theme = AbcTrainTheme::current();
            auto area = getLocalBounds().toFloat().reduced (1.0f);
            const auto radius = juce::jmin (10.0f, area.getHeight() * 0.3f);

            juce::Colour fill = theme.widgetBackground;
            juce::Colour border = theme.outline;
            float borderWidth = 1.0f;

            switch (style)
            {
                case Style::quiet:
                    if (down) fill = fill.darker (0.08f);
                    else if (highlighted) border = accentColour;
                    break;

                case Style::activeSoft:
                    fill = mixSolid (theme.widgetBackground, accentColour, 0.16f);
                    border = accentColour;
                    borderWidth = 1.6f;
                    break;

                case Style::primary:
                    fill = accentColour.brighter (highlighted ? 0.06f : 0.0f).darker (down ? 0.08f : 0.0f);
                    border = fill;
                    break;
            }

            g.setColour (fill);
            g.fillRoundedRectangle (area, radius);
            g.setColour (border);
            g.drawRoundedRectangle (area.reduced (0.5f), radius, borderWidth);

            const auto ink = style == Style::primary ? AbcTrainLookAndFeel::labelColourOn (fill) : theme.textBright;
            g.setColour (ink);
            g.setFont (AbcTrainFonts::body (fontHeight, "Medium"));
            AbcTrainLookAndFeel::fitText (g, getButtonText(), area.reduced (8.0f, 2.0f),
                                          juce::Justification::centred, false);
        }

        static juce::Colour mixSolid (juce::Colour a, juce::Colour b, float t)
        {
            return a.interpolatedWith (b, t).withAlpha (1.0f);
        }
    };

    inline juce::Colour mixOn (juce::Colour a, juce::Colour b, float t)
    {
        return RoundedButton::mixSolid (a, b, t);
    }
}

class EarLessonMapComponent : public juce::Component
{
public:
    struct Strings
    {
        juce::String title = "Lesson map and progress";
        juce::String subtitle = "All skills open - {{need}} right in a row narrow the band";
        juce::String back = "Back";
        juce::String focusLabel = "What we train now";
        juce::String start = "Train this";
        juce::String reasonReview = "Review needed: only {{passes}} of {{attempts}} right ({{pct}}%)";
        juce::String reasonNew = "New skill: no attempts here yet - a clean place to start";
        juce::String reasonClimb = "No misses so far · step {{level}} is climbing toward {{max}}";
        juce::String reasonTop = "Every skill is at the top step {{max}} - keep the precision";
        juce::String streakShort = "Streak {{s}}/{{n}}";
        juce::String correctShort = "{{p}}/{{a}} right";
        juce::String topShort = "Top step";
        juce::String summaryPasses = "{{p}} of {{a}} attempts right";
        juce::String summaryNone = "No attempts yet - pick any skill";
        juce::String summaryTop = "At top step {{max}}: {{k}} of {{n}}";
        juce::String notTried = "Not tried";
    };

    struct TileData
    {
        juce::String title, badgeText, leftMeta, rightMeta;
        int level = 1;
        bool isCurrent = false;
        bool isRecommended = false;
    };

    std::function<juce::String (const juce::String& key, const juce::String& fallback)> translateText;
    std::function<void()> onBack;
    std::function<void (int moduleIndex)> onChooseModule;

    EarLessonMapComponent (ModuleProgress& progressToUse, const EarSession& sessionToUse)
        : progress (progressToUse), session (sessionToUse)
    {
        backButton.style = earmapui::RoundedButton::Style::quiet;
        backButton.setComponentID ("ear-map-back");
        addAndMakeVisible (backButton);

        startButton.style = earmapui::RoundedButton::Style::primary;
        startButton.setComponentID ("ear-map-start");
        addAndMakeVisible (startButton);

        backButton.onClick = [this] { if (onBack != nullptr) onBack(); };
        startButton.onClick = [this] { if (onChooseModule != nullptr) onChooseModule (startTargetIndex); };
    }

    void setStrings (Strings newStrings)
    {
        strings = std::move (newStrings);
        refreshContent();
    }

    void setAccentColour (juce::Colour newAccent)
    {
        accent = newAccent;
        backButton.accentColour = newAccent;
        startButton.accentColour = newAccent;
        for (auto& t : tiles)
            t->setAccent (newAccent);
        repaint();
    }

    void setStringsOnlyLabels()
    {
        backButton.setButtonText (strings.back);
        startButton.setButtonText (strings.start);
    }

    void refreshContent()
    {
        setStringsOnlyLabels();

        subtitleText = strings.subtitle.replace ("{{need}}", juce::String (ModuleProgress::stepUpAfter));
        const auto pick = EarProgress::recommend (session, progress);
        startTargetIndex = juce::jlimit (0, juce::jmax (0, session.numModules() - 1), pick.index);

        recTitleText = skillTitleAt (startTargetIndex);

        switch (pick.reason)
        {
            case EarProgress::Reason::reviewMisses:
            {
                const auto st = progress.get (EarProgress::keyAt (session, startTargetIndex));
                recReasonText = strings.reasonReview
                                    .replace ("{{passes}}", juce::String (st.passes))
                                    .replace ("{{attempts}}", juce::String (st.attempts))
                                    .replace ("{{pct}}", juce::String (EarProgress::accuracyPercent (st.passes, st.attempts)));
                break;
            }
            case EarProgress::Reason::startUntried:
                recReasonText = strings.reasonNew;
                break;
            case EarProgress::Reason::climbClean:
            {
                const auto st = progress.get (EarProgress::keyAt (session, startTargetIndex));
                recReasonText = strings.reasonClimb
                                    .replace ("{{level}}", juce::String (st.level))
                                    .replace ("{{max}}", juce::String (ModuleProgress::maxLevel));
                break;
            }
            case EarProgress::Reason::allAtTop:
                recReasonText = strings.reasonTop.replace ("{{max}}", juce::String (ModuleProgress::maxLevel));
                break;
        }

        const auto totals = EarProgress::totalsFor (session, progress);
        sumLine1 = totals.attempts > 0
                       ? strings.summaryPasses.replace ("{{p}}", juce::String (totals.passes))
                                             .replace ("{{a}}", juce::String (totals.attempts))
                       : strings.summaryNone;
        sumLine2 = strings.summaryTop.replace ("{{max}}", juce::String (ModuleProgress::maxLevel))
                                    .replace ("{{k}}", juce::String (totals.atTop))
                                    .replace ("{{n}}", juce::String (totals.skills));

        const auto n = session.numModules();
        ensureTiles (n);
        const auto currentIdx = session.moduleIndex();

        for (int i = 0; i < n; ++i)
        {
            const auto st = progress.get (EarProgress::keyAt (session, i));
            TileData d;
            d.title = skillTitleAt (i);
            d.badgeText = juce::String (st.level) + "/" + juce::String (ModuleProgress::maxLevel);
            d.level = st.level;
            d.isCurrent = (i == currentIdx);
            d.isRecommended = (i == startTargetIndex);
            d.leftMeta = st.attempts > 0
                             ? strings.correctShort.replace ("{{p}}", juce::String (st.passes))
                                                   .replace ("{{a}}", juce::String (st.attempts))
                             : strings.notTried;

            if (st.level >= ModuleProgress::maxLevel)
                d.rightMeta = strings.topShort;
            else if (st.attempts > 0)
                d.rightMeta = strings.streakShort.replace ("{{s}}", juce::String (st.stepRun))
                                                  .replace ("{{n}}", juce::String (ModuleProgress::stepUpAfter));

            tiles[(size_t) i]->setData (d);
        }

        resized();
        repaint();
    }

    int currentRecommendationIndex() const noexcept { return startTargetIndex; }

    void paint (juce::Graphics& g) override
    {
        const auto& theme = AbcTrainTheme::current();
        const auto compact = compactLayout;

        g.setColour (earmapui::mixOn (theme.panelBackground, accent, 0.07f));
        g.fillRoundedRectangle (heroRect.toFloat(), 12.0f);
        g.setColour (accent.withAlpha (0.85f));
        g.drawRoundedRectangle (heroRect.toFloat().reduced (0.7f), 12.0f, 1.4f);

        g.setColour (accent);
        g.fillRoundedRectangle (juce::Rectangle<float> (heroRect.getX() + 1.0f, heroRect.getY() + 16.0f,
                                                        4.0f, juce::jmax (0.0f, heroRect.getHeight() - 32.0f)), 2.0f);

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (12.5f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, strings.focusLabel, focusRect.toFloat(), juce::Justification::centredLeft, false);

        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (compact ? 17.0f : 20.0f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, recTitleText, heroTitleRect.toFloat(), juce::Justification::centredLeft, false);

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (compact ? 12.5f : 13.5f, "Regular"));
        AbcTrainLookAndFeel::fitText (g, recReasonText, heroReasonRect.toFloat(), juce::Justification::centredLeft, false);

        g.setColour (theme.textBright);
        g.setFont (AbcTrainFonts::body (compact ? 19.0f : 22.0f, "Medium"));
        AbcTrainLookAndFeel::fitText (g, strings.title, titleRect.toFloat(), juce::Justification::centredLeft, false);

        g.setColour (theme.text);
        g.setFont (AbcTrainFonts::body (12.5f, "Regular"));
        AbcTrainLookAndFeel::fitText (g, subtitleText, subRect.toFloat(), juce::Justification::centredLeft, false);

        if (hasSummarySlot && ! summaryCardRect.isEmpty())
        {
            const auto sr = summaryCardRect.toFloat();
            g.setColour (theme.panelBackground);
            g.fillRoundedRectangle (sr, 10.0f);
            g.setColour (theme.outline);
            g.drawRoundedRectangle (sr.reduced (0.5f), 10.0f, 1.0f);

            g.setColour (accent);
            g.fillRoundedRectangle (juce::Rectangle<float> (sr.getX() + 1.0f, sr.getY() + 10.0f, 3.0f,
                                                            juce::jmax (0.0f, sr.getHeight() - 20.0f)), 1.5f);

            g.setColour (theme.textBright);
            g.setFont (AbcTrainFonts::body (12.5f, "Medium"));
            AbcTrainLookAndFeel::fitText (g, sumLine1, sumLine1Rect.toFloat(), juce::Justification::centredLeft, false);

            g.setColour (theme.text);
            g.setFont (AbcTrainFonts::body (12.0f, "Regular"));
            AbcTrainLookAndFeel::fitText (g, sumLine2, sumLine2Rect.toFloat(), juce::Justification::centredLeft, false);
        }
    }

    void resized() override
    {
        const int w = juce::jmax (0, getWidth());
        const int h = juce::jmax (0, getHeight());
        compactLayout = h < 520;
        const bool compact = compactLayout;
        const int n = session.numModules();
        ensureTiles (n);

        const int headerH = compact ? 46 : 56;
        const int gap = compact ? 8 : 12;
        const int backBtnH = compact ? 36 : 38;

        const auto backFont = AbcTrainFonts::body (14.0f, "Medium");
        const auto backTextW = AbcTrainLookAndFeel::trackedTextWidth (strings.back, backFont, 0.0f);
        const int backW = juce::jlimit (92, 210, (int) std::ceil (backTextW) + 36);
        const int actualBackW = juce::jmin (backW, w);
        backButton.setBounds (w - actualBackW, (headerH - backBtnH) / 2, actualBackW, backBtnH);

        const int headTextW = juce::jmax (0, w - actualBackW - 16);
        titleRect = juce::Rectangle<int> (0, 0, headTextW, compact ? 24 : 28);
        subRect = juce::Rectangle<int> (0, compact ? 25 : 29, headTextW, compact ? 19 : 22);

        const int heroY = headerH + gap;
        const int heroH = compact ? 92 : 116;
        heroRect = juce::Rectangle<int> (0, heroY, w, heroH);

        const int heroMarginX = compact ? 16 : 22;
        const auto startFont = AbcTrainFonts::body (14.5f, "Medium");
        const auto startTextW = AbcTrainLookAndFeel::trackedTextWidth (strings.start, startFont, 0.0f);
        const int startW = juce::jmin (juce::jmax (0, w - 2 * heroMarginX - 80),
                                       juce::jlimit (124, 200, (int) std::ceil (startTextW) + 40));
        const int startH = compact ? 40 : 46;
        startButton.setBounds (w - heroMarginX - startW, heroY + (heroH - startH) / 2, juce::jmax (0, startW), startH);

        const int heroTextX = heroMarginX;
        const int heroTextRight = startButton.getX() - (compact ? 12 : 18);
        const int heroTextW = juce::jmax (0, heroTextRight - heroTextX);
        focusRect = juce::Rectangle<int> (heroTextX, heroY + (compact ? 9 : 13), heroTextW, 18);
        heroTitleRect = juce::Rectangle<int> (heroTextX, focusRect.getBottom() + 2, heroTextW, compact ? 25 : 30);
        heroReasonRect = juce::Rectangle<int> (heroTextX, heroTitleRect.getBottom() + 2, heroTextW, compact ? 21 : 25);

        const int gridY = heroRect.getBottom() + gap;
        const int gridH = juce::jmax (0, h - gridY);
        const int rows = (n + 1) / 2;

        if (rows <= 0 || gridH <= 0)
        {
            for (auto& t : tiles) t->setVisible (false);
            summaryCardRect = {};
            hasSummarySlot = false;
            return;
        }

        const int colGap = compact ? 10 : 14;
        const int rowGap = compact ? 8 : 12;
        const int maxTileH = rows <= 2 ? 150 : (rows == 3 ? 130 : 104);
        const int rawTileH = (gridH - (rows - 1) * rowGap) / rows;
        const int tileH = juce::jmax (1, juce::jmin (rawTileH, maxTileH));
        const int blockH = rows * tileH + (rows - 1) * rowGap;
        const int gridTop = gridY + juce::jmax (0, (gridH - blockH) / 2);
        const int tileW = (w - colGap) / 2;

        for (int i = 0; i < n; ++i)
        {
            const int r = i / 2;
            const int c = i % 2;
            const int x = c * (tileW + colGap);
            const int bw = (c == 1) ? (w - x) : tileW;
            auto* t = tiles[(size_t) i].get();
            t->setVisible (true);
            t->setBounds (x, gridTop + r * (tileH + rowGap), juce::jmax (0, bw), tileH);
        }

        for (int i = n; i < (int) tiles.size(); ++i)
            tiles[(size_t) i]->setVisible (false);

        const int slotCount = rows * 2;
        hasSummarySlot = n < slotCount;
        summaryCardRect = {};

        if (hasSummarySlot)
        {
            const int i = n;
            const int r = i / 2;
            const int x = (tileW + colGap);
            summaryCardRect = juce::Rectangle<int> (x, gridTop + r * (tileH + rowGap), juce::jmax (0, w - x), tileH);
            auto in = summaryCardRect.reduced (14, 0);
            const int l1h = 20, l2h = 18;
            const int blockTextH = l1h + 3 + l2h;
            const int ty = summaryCardRect.getY() + juce::jmax (3, (tileH - blockTextH) / 2);
            sumLine1Rect = juce::Rectangle<int> (in.getX(), ty, in.getWidth(), l1h);
            sumLine2Rect = juce::Rectangle<int> (in.getX(), sumLine1Rect.getBottom() + 3, in.getWidth(), l2h);
        }
    }

private:
    struct TileButton : public juce::TextButton
    {
        TileData data;
        juce::Colour accent { juce::Colours::steelblue };
        bool smallTile = false;

        juce::Rectangle<int> dotRect, titleTextRect, badgeRect, barRect, leftMetaRect, rightMetaRect;
        float measuredRightW = 0.0f, measuredBadgeW = 0.0f;

        void setData (const TileData& d)
        {
            data = d;
            setButtonText (d.title);
            resized();
            repaint();
        }

        void setAccent (juce::Colour c)
        {
            accent = c;
            repaint();
        }

        void resized() override
        {
            const auto w = getWidth();
            const auto h = getHeight();
            smallTile = h < 78;
            const int px = smallTile ? 12 : 16;
            const int py = smallTile ? 6 : 10;

            auto inner = juce::Rectangle<int> (px, py, juce::jmax (0, w - 2 * px), juce::jmax (0, h - 2 * py));
            measure();

            const int titleH = smallTile ? 18 : 22;
            auto titleRow = inner.removeFromTop (titleH);
            badgeRect = titleRow.removeFromRight ((int) measuredBadgeW);
            titleRow.removeFromRight (6);
            auto dotCell = titleRow.removeFromLeft (18);
            dotRect = dotCell.withSizeKeepingCentre (8, 8);
            titleTextRect = titleRow;

            const int metaH = smallTile ? 16 : 20;
            auto metaRow = inner.removeFromBottom (metaH);
            const int maxRightW = juce::jmax (0, inner.getWidth() * 45 / 100);
            const int rightW = juce::jlimit (0, juce::jmin (maxRightW, juce::jmax (0, inner.getWidth() - 88)),
                                             (int) measuredRightW + 14);
            rightMetaRect = metaRow.removeFromRight (rightW);
            metaRow.removeFromRight (rightW > 0 ? 8 : 0);
            leftMetaRect = metaRow;

            const int titleBottom = titleH + py;
            const int metaTop = metaRow.getY();
            const int midSpace = juce::jmax (0, metaTop - titleBottom);
            const int barH = juce::jmin (smallTile ? 4 : 6, juce::jmax (2, midSpace / 3));
            const int barY = titleBottom + juce::jmax (1, (midSpace - barH) / 2);
            barRect = juce::Rectangle<int> (inner.getX(), barY, inner.getWidth(), barH);
        }

        void paintButton (juce::Graphics& g, bool highlighted, bool down) override
        {
            const auto& theme = AbcTrainTheme::current();
            const auto area = getLocalBounds().toFloat().reduced (1.0f);
            const auto radius = 10.0f;

            auto fill = data.isCurrent ? earmapui::mixOn (theme.widgetBackground, accent, 0.12f)
                                       : (data.isRecommended ? earmapui::mixOn (theme.panelBackground, accent, 0.07f)
                                                             : theme.panelBackground);
            if (down) fill = fill.darker (0.04f);
            auto border = (data.isCurrent || highlighted) ? accent : (data.isRecommended ? accent.withAlpha (0.75f) : theme.outline);
            const float borderW = data.isCurrent ? 2.0f : (data.isRecommended ? 1.4f : 1.0f);

            g.setColour (fill);
            g.fillRoundedRectangle (area, radius);
            g.setColour (border);
            g.drawRoundedRectangle (area.reduced (0.5f), radius, borderW);

            g.setColour ((data.isCurrent || data.isRecommended) ? accent : theme.outline);
            g.fillEllipse (dotRect.toFloat());

            g.setColour (theme.textBright);
            g.setFont (AbcTrainFonts::body (smallTile ? 13.5f : 14.5f, "Medium"));
            AbcTrainLookAndFeel::fitText (g, data.title, titleTextRect.toFloat(), juce::Justification::centredLeft, false);

            g.setColour (theme.text);
            g.setFont (AbcTrainFonts::body (12.0f, "Medium"));
            AbcTrainLookAndFeel::fitText (g, data.badgeText, badgeRect.toFloat(), juce::Justification::centredRight, false);

            if (barRect.getWidth() > 10 && barRect.getHeight() > 0)
            {
                const auto br = barRect.toFloat();
                const float gapB = 3.0f;
                const float segW = juce::jmax (1.0f, (br.getWidth() - 9.0f * gapB) / 10.0f);
                for (int i = 0; i < 10; ++i)
                {
                    const auto box = juce::Rectangle<float> (br.getX() + (float) i * (segW + gapB), br.getY(), segW, br.getHeight());
                    g.setColour (i < data.level ? accent : theme.displayBackground);
                    g.fillRoundedRectangle (box, juce::jmin (2.0f, segW * 0.4f));
                }
            }

            g.setColour (theme.text);
            g.setFont (AbcTrainFonts::body (smallTile ? 12.0f : 12.5f, "Regular"));
            if (data.leftMeta.isNotEmpty())
                AbcTrainLookAndFeel::fitText (g, data.leftMeta, leftMetaRect.toFloat(), juce::Justification::centredLeft, false);
            if (data.rightMeta.isNotEmpty())
                AbcTrainLookAndFeel::fitText (g, data.rightMeta, rightMetaRect.toFloat(), juce::Justification::centredRight, false);
        }

    private:
        void measure()
        {
            const auto metaFont = AbcTrainFonts::body (smallTile ? 12.0f : 12.5f, "Regular");
            measuredRightW = data.rightMeta.isNotEmpty()
                                 ? (float) std::ceil (juce::GlyphArrangement::getStringWidth (metaFont, data.rightMeta))
                                 : 0.0f;
            const auto badgeFont = AbcTrainFonts::body (12.0f, "Medium");
            const auto bw = juce::GlyphArrangement::getStringWidth (badgeFont, data.badgeText);
            measuredBadgeW = juce::jmax (48.0f, (float) std::ceil (bw) + 14.0f);
        }
    };

    void ensureTiles (int count)
    {
        while ((int) tiles.size() < count)
        {
            const int index = (int) tiles.size();
            auto t = std::make_unique<TileButton>();
            t->setComponentID ("ear-map-tile-" + juce::String (index));
            t->setAccent (accent);
            t->onClick = [this, index] { if (onChooseModule != nullptr) onChooseModule (index); };
            addAndMakeVisible (*t);
            tiles.push_back (std::move (t));
        }
    }

    juce::String skillTitleAt (int index) const
    {
        const auto* def = session.moduleAt (index);
        if (def == nullptr)
            return {};

        return translateText != nullptr ? translateText ("mod." + def->id + ".name", def->name) : def->name;
    }

    ModuleProgress& progress;
    const EarSession& session;
    Strings strings;
    juce::Colour accent { juce::Colours::steelblue };

    earmapui::RoundedButton backButton, startButton;
    std::vector<std::unique_ptr<TileButton>> tiles;

    int startTargetIndex = 0;
    bool compactLayout = true;
    bool hasSummarySlot = false;

    juce::String subtitleText, recTitleText, recReasonText, sumLine1, sumLine2;
    juce::Rectangle<int> heroRect, focusRect, heroTitleRect, heroReasonRect, titleRect, subRect;
    juce::Rectangle<int> summaryCardRect, sumLine1Rect, sumLine2Rect;
};
