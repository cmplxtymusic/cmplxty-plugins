#include "PluginEditor.h"
#include <BinaryData.h>
#include <algorithm>
#include <cmath>

namespace
{
// CMPLXTY Monochrome House Palette (obsidian / silver, zero colour)
inline juce::Colour kBg() { return juce::Colour(0xff0b0b0c); }
inline juce::Colour kSurface() { return juce::Colour(0xff141416); }
inline juce::Colour kSurfaceHi() { return juce::Colour(0xff1c1c20); }
inline juce::Colour kWell() { return juce::Colour(0xff0e0e10); }
inline juce::Colour kBorder() { return juce::Colour(0xff2c2c30); }
inline juce::Colour kBorderHi() { return juce::Colour(0xff5a5a62); }
inline juce::Colour kInk() { return juce::Colour(0xffefeff2); }
inline juce::Colour kMuted() { return juce::Colour(0xff8e8e96); }
inline juce::Colour kDim() { return juce::Colour(0xff4c4c52); }
const juce::Colour bg = kBg(), panel = kSurface(), line = kBorder(), dim = kMuted(),
    accent = kInk(), playCol = juce::Colour(0xffc8c8cc);

float linToMeterNorm(float lin)
{
    const float db = 20.f * std::log10(std::max(lin, 1.0e-5f));
    return juce::jlimit(0.f, 1.f, (db + 60.f) / 66.f); // -60 dB .. +6 dB
}
const juce::Colour sleeveFill[8] = { juce::Colour(0xaa1a1a1a), juce::Colour(0xaa2a2a2a), juce::Colour(0xaa333333),
                                     juce::Colour(0xaa3d3d3d), juce::Colour(0xaa2e2e2e), juce::Colour(0xaa262626),
                                     juce::Colour(0xaa303030), juce::Colour(0xaa383838) };
juce::Font fontOf(juce::Typeface::Ptr t, float s)
{
    return juce::Font(juce::FontOptions(t).withHeight(s));
}
void styleKnob(juce::Slider &s, juce::Label &l, const juce::String &name, juce::Slider::SliderStyle st)
{
    s.setSliderStyle(st);
    s.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 52, 12);
    s.setRotaryParameters(juce::MathConstants<float>::pi * 1.2f, juce::MathConstants<float>::pi * 2.8f, true);
    l.setText(name, juce::dontSendNotification);
    l.setJustificationType(juce::Justification::centred);
    l.setInterceptsMouseClicks(false, false);
}
} // namespace

SmotherLook::SmotherLook()
{
    face = juce::Typeface::createSystemTypefaceFor(BinaryData::BarlowRegular_ttf, BinaryData::BarlowRegular_ttfSize);
    bold = juce::Typeface::createSystemTypefaceFor(BinaryData::BarlowSemiBold_ttf, BinaryData::BarlowSemiBold_ttfSize);
    setDefaultSansSerifTypeface(face);
    setColour(juce::ResizableWindow::backgroundColourId, kBg());
    setColour(juce::Slider::textBoxTextColourId, kInk());
    setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour(juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    setColour(juce::Slider::trackColourId, kMuted());
    setColour(juce::Slider::thumbColourId, kInk());
    setColour(juce::ComboBox::backgroundColourId, kSurfaceHi());
    setColour(juce::ComboBox::outlineColourId, kBorder());
    setColour(juce::ComboBox::textColourId, kInk());
    setColour(juce::ComboBox::arrowColourId, kMuted());
    setColour(juce::TextButton::buttonColourId, kSurfaceHi());
    setColour(juce::TextButton::buttonOnColourId, kInk());
    setColour(juce::TextButton::textColourOffId, kInk());
    setColour(juce::TextButton::textColourOnId, kBg());
    setColour(juce::PopupMenu::backgroundColourId, kSurface());
    setColour(juce::PopupMenu::textColourId, kInk());
    setColour(juce::PopupMenu::highlightedBackgroundColourId, juce::Colour(0xff2c2c32));
    setColour(juce::PopupMenu::highlightedTextColourId, juce::Colours::white);
    setColour(juce::Label::textColourId, kMuted());
    setColour(juce::ToggleButton::textColourId, kInk());
    setColour(juce::ToggleButton::tickColourId, kInk());
    setColour(juce::ToggleButton::tickDisabledColourId, kDim());
    setColour(juce::ScrollBar::thumbColourId, kBorderHi());
    setColour(juce::ScrollBar::trackColourId, kWell());
    setColour(juce::ScrollBar::backgroundColourId, kWell());
}
juce::Font SmotherLook::getLabelFont(juce::Label &) { return fontOf(bold, 10.5f); }
juce::Font SmotherLook::getComboBoxFont(juce::ComboBox &) { return fontOf(face, 12); }
juce::Font SmotherLook::getTextButtonFont(juce::TextButton &, int) { return fontOf(bold, 11); }
juce::Font SmotherLook::getPopupMenuFont() { return fontOf(face, 13); }

void SmotherLook::drawRotarySlider(juce::Graphics &g, int x, int y, int w, int h, float pos, float a0, float a1,
                                   juce::Slider &s)
{
    auto bb = juce::Rectangle<float>((float)x, (float)y, (float)w, (float)h).reduced(4.f);
    const float radius = std::max(6.f, std::min(bb.getWidth(), bb.getHeight()) * 0.5f);
    const auto c = bb.getCentre();
    const bool enabled = s.isEnabled();
    g.setColour(kWell());
    g.fillEllipse(c.x - radius + 2.f, c.y - radius + 2.f, 2.f * (radius - 2.f), 2.f * (radius - 2.f));
    g.setColour(kBorder());
    g.drawEllipse(c.x - radius + 2.f, c.y - radius + 2.f, 2.f * (radius - 2.f), 2.f * (radius - 2.f), 1.f);
    juce::Path track;
    track.addCentredArc(c.x, c.y, radius - 0.5f, radius - 0.5f, 0.f, a0, a1, true);
    g.setColour(juce::Colour(0xff2e2e34));
    g.strokePath(track, juce::PathStrokeType(2.f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    const float ang = a0 + (a1 - a0) * pos;
    juce::Path arc;
    if (s.getMinimum() < 0.0 && s.getMaximum() > 0.0)
    {
        const float mid = a0 + (a1 - a0) * (float)s.valueToProportionOfLength(0.0);
        arc.addCentredArc(c.x, c.y, radius - 0.5f, radius - 0.5f, 0.f, std::min(mid, ang), std::max(mid, ang), true);
    }
    else
        arc.addCentredArc(c.x, c.y, radius - 0.5f, radius - 0.5f, 0.f, a0, ang, true);
    g.setColour(enabled ? kInk() : kDim());
    g.strokePath(arc, juce::PathStrokeType(2.3f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour(enabled ? juce::Colours::white : kDim());
    g.drawLine(c.x + std::sin(ang) * radius * 0.34f, c.y - std::cos(ang) * radius * 0.34f,
               c.x + std::sin(ang) * radius * 0.78f, c.y - std::cos(ang) * radius * 0.78f, 2.f);
}

void SmotherLook::drawLinearSlider(juce::Graphics &g, int x, int y, int w, int h, float sliderPos, float, float,
                                   juce::Slider::SliderStyle, juce::Slider &)
{
    const float cy = (float)y + (float)h * 0.5f;
    g.setColour(kBorder());
    g.fillRoundedRectangle((float)x, cy - 2.f, (float)w, 4.f, 2.f);
    g.setColour(kInk());
    g.fillRoundedRectangle((float)x, cy - 2.f, std::max(0.f, sliderPos - (float)x), 4.f, 2.f);
    g.setColour(juce::Colours::white);
    g.fillEllipse(sliderPos - 4.5f, cy - 4.5f, 9.f, 9.f);
}

void SmotherLook::drawToggleButton(juce::Graphics &g, juce::ToggleButton &b, bool over, bool down)
{
    auto r = b.getLocalBounds().toFloat().reduced(0.5f);
    const bool on = b.getToggleState();
    if (on)
        g.setColour(down ? juce::Colour(0xffd0d0d6) : (over ? juce::Colours::white : kInk()));
    else
        g.setColour(down ? kSurfaceHi() : (over ? juce::Colour(0xff1e1e22) : kWell()));
    g.fillRoundedRectangle(r, 3.f);
    g.setColour(on ? kInk() : (over ? kBorderHi() : kBorder()));
    g.drawRoundedRectangle(r, 3.f, 1.f);
    // small square indicator
    const float sq = 8.f;
    auto box = juce::Rectangle<float>(r.getX() + 7.f, r.getCentreY() - sq * 0.5f, sq, sq);
    g.setColour(on ? kBg() : kMuted());
    if (on)
        g.fillRect(box);
    else
        g.drawRect(box, 1.f);
    g.setColour(on ? kBg() : kMuted());
    g.setFont(fontOf(bold, 11.f));
    g.drawText(b.getButtonText(), b.getLocalBounds().withTrimmedLeft(14), juce::Justification::centred, false);
}

void SmotherLook::drawButtonBackground(juce::Graphics &g, juce::Button &b, const juce::Colour &, bool over, bool down)
{
    auto r = b.getLocalBounds().toFloat().reduced(0.5f);
    const bool on = b.getToggleState();
    if (on)
        g.setColour(down ? juce::Colour(0xffd0d0d6) : kInk());
    else
        g.setColour(down ? juce::Colour(0xff2c2c32) : (over ? juce::Colour(0xff24242a) : kSurfaceHi()));
    g.fillRoundedRectangle(r, 3.f);
    g.setColour(on ? kInk() : (over ? kBorderHi() : kBorder()));
    g.drawRoundedRectangle(r, 3.f, 1.f);
}

void SmotherLook::drawComboBox(juce::Graphics &g, int w, int h, bool, int, int, int, int, juce::ComboBox &)
{
    auto r = juce::Rectangle<float>(0.5f, 0.5f, (float)w - 1.f, (float)h - 1.f);
    g.setColour(kSurfaceHi());
    g.fillRoundedRectangle(r, 3.f);
    g.setColour(kBorder());
    g.drawRoundedRectangle(r, 3.f, 1.f);
    juce::Path pth;
    const float cx = (float)w - 13.f, cy = (float)h * 0.5f;
    pth.addTriangle(cx - 4.f, cy - 2.f, cx + 4.f, cy - 2.f, cx, cy + 3.f);
    g.setColour(kMuted());
    g.fillPath(pth);
}

PlayButton::PlayButton() : juce::Button("PLAY")
{
    setClickingTogglesState(true);
    setWantsKeyboardFocus(false);
    setTooltip("Play / Stop pattern audition inside SMOTHER");
}

void PlayButton::paintButton(juce::Graphics &g, bool over, bool down)
{
    auto r = getLocalBounds().toFloat().reduced(0.5f);
    const bool on = getToggleState();
    if (on)
        g.setColour(down ? juce::Colour(0xffd0d0d6) : (over ? juce::Colours::white : kInk()));
    else
        g.setColour(down ? juce::Colour(0xff2c2c32) : (over ? juce::Colour(0xff24242a) : kSurfaceHi()));
    g.fillRoundedRectangle(r, 3.f);
    g.setColour(on ? kInk() : (over ? kBorderHi() : kBorder()));
    g.drawRoundedRectangle(r, 3.f, 1.f);

    auto *look = dynamic_cast<SmotherLook *>(&getLookAndFeel());
    const juce::Colour fg = on ? kBg() : kInk();
    g.setColour(fg);
    const float cy = r.getCentreY();
    const float ix = r.getX() + 14.f;
    if (on)
    {
        g.fillRect(ix - 4.f, cy - 4.f, 8.f, 8.f);
    }
    else
    {
        juce::Path tri;
        tri.addTriangle(ix - 3.5f, cy - 4.5f, ix - 3.5f, cy + 4.5f, ix + 5.f, cy);
        g.fillPath(tri);
    }
    g.setFont(look ? fontOf(look->bold, 11.5f) : juce::Font(juce::FontOptions(11.5f)));
    g.drawText(on ? "STOP" : "PLAY", getLocalBounds().withTrimmedLeft(18), juce::Justification::centred, false);
}

GridView::GridView(SmotherProcessor &p) : proc(p) { setOpaque(false); }

int GridView::desiredHeight(int viewportHeight) const
{
    const int rows = proc.pattern().numLanes + 1; // + ALL
    const int baseRowH = std::max(kMinRowH, viewportHeight / 9);
    if (rows <= 9)
        return std::max(viewportHeight, rows * kMinRowH);
    return rows * baseRowH;
}

juce::Rectangle<int> GridView::rowBounds(int visualRow) const
{
    const int n = proc.pattern().numLanes + 1; // + ALL
    const int h = getHeight();
    const int rowH = std::max(24, h / std::max(1, n));
    return { 0, visualRow * rowH, getWidth(), rowH };
}

juce::Rectangle<int> GridView::laneWavChipBounds(int visualRow) const
{
    if (visualRow < 1)
        return {};
    auto rb = rowBounds(visualRow);
    const int ch = std::min(19, std::max(14, rb.getHeight() - 8));
    const int cy = rb.getCentreY() - ch / 2;
    return { headerW - 48, cy, 21, ch };
}

juce::Rectangle<int> GridView::laneMidiChipBounds(int visualRow) const
{
    if (visualRow < 1)
        return {};
    auto rb = rowBounds(visualRow);
    const int ch = std::min(19, std::max(14, rb.getHeight() - 8));
    const int cy = rb.getCentreY() - ch / 2;
    return { headerW - 24, cy, 21, ch };
}

juce::Rectangle<int> GridView::stepCell(int visualRow, int step, int length) const
{
    auto r = rowBounds(visualRow).withTrimmedLeft(headerW).reduced(1, 3);
    const int n = std::max(1, length);
    const int w = r.getWidth() / n;
    return { r.getX() + step * w, r.getY(), std::max(2, w - 1), r.getHeight() };
}

void GridView::paint(juce::Graphics &g)
{
    auto p = proc.pattern();
    const int nL = p.numLanes;
    auto look = dynamic_cast<SmotherLook *>(&getLookAndFeel());
    auto f = look ? fontOf(look->face, 10.5f) : juce::Font(juce::FontOptions(10.5f));
    auto fb = look ? fontOf(look->bold, 10.f) : juce::Font(juce::FontOptions(10.f));
    auto fChip = look ? fontOf(look->bold, 9.5f) : juce::Font(juce::FontOptions(9.5f));

    auto paintRow = [&](int visual, const juce::String &name, int length, int play, bool isAll,
                        const smother::Lane *ln) {
        auto rb = rowBounds(visual);
        const bool selectedLaneRow = !isAll && (proc.selectedLane == visual - 1);
        g.setColour(selectedLaneRow ? juce::Colour(0xff17171b)
                                    : (visual % 2 ? juce::Colour(0xff121214) : juce::Colour(0xff0f0f11)));
        g.fillRect(rb);
        if (selectedLaneRow)
        {
            g.setColour(kInk());
            g.fillRect(rb.getX(), rb.getY() + 2, 2, rb.getHeight() - 4);
        }
        g.setColour(line);
        g.drawHorizontalLine(rb.getBottom() - 1, (float)rb.getX(), (float)rb.getRight());
        auto head = rb.withWidth(headerW).reduced(4, 2);
        g.setColour(isAll ? accent : (selectedLaneRow ? juce::Colours::white : kInk()));
        g.setFont(fb);
        if (ln == nullptr)
        {
            g.drawText(name, head.withTrimmedLeft(4), juce::Justification::centredLeft);
        }
        else
        {
            auto nameBox = juce::Rectangle<int>(rb.getX() + 7, rb.getY(), 46, rb.getHeight());
            g.drawText(name, nameBox, juce::Justification::centredLeft, false);
            g.setFont(f);
            g.setColour(dim);
            juce::String meta = juce::String(ln->length) + " " +
                                smother::rateNames[smother::clampi((int)ln->rate, 0, 5)];
            if (ln->doubleLen)
                meta += " x2";
            auto metaBox = juce::Rectangle<int>(rb.getX() + 52, rb.getY(), headerW - 104, rb.getHeight());
            g.drawText(meta, metaBox, juce::Justification::centredRight, false);

            // Per-lane W (WAV) and M (MIDI) drag-out chips
            auto drawMiniChip = [&](juce::Rectangle<int> box, const char *lbl, bool isHover) {
                g.setColour(isHover ? juce::Colour(0xff2c2c34) : juce::Colour(0xff1a1a1f));
                g.fillRoundedRectangle(box.toFloat(), 2.5f);
                g.setColour(isHover ? kInk() : juce::Colour(0xff46464f));
                g.drawRoundedRectangle(box.toFloat().reduced(0.5f), 2.5f, 1.f);
                g.setFont(fChip);
                g.setColour(isHover ? juce::Colours::white : juce::Colour(0xffd4d4dc));
                g.drawText(lbl, box, juce::Justification::centred, false);
            };
            drawMiniChip(laneWavChipBounds(visual), "W", hoverChipRow == visual && hoverChipKind == 1);
            drawMiniChip(laneMidiChipBounds(visual), "M", hoverChipRow == visual && hoverChipKind == 2);
        }
        const int cols = std::max(1, length);
        for (int s = 0; s < cols; ++s)
        {
            auto c = stepCell(visual, s, cols);
            const bool beat = (s % 4) == 0;
            g.setColour(beat ? juce::Colour(0xff1e1e22) : juce::Colour(0xff18181b));
            g.fillRect(c);
            if (!isAll && ln != nullptr)
            {
                const float v = (s < smother::maxSteps) ? ln->vel[(size_t)s] : 0;
                if (v > 0)
                {
                    auto fill = c.reduced(1).withHeight(std::max(3, int(c.getHeight() * v)));
                    fill = fill.withY(c.getBottom() - fill.getHeight() - 1);
                    g.setColour(accent.withAlpha(0.55f + 0.4f * v));
                    g.fillRect(fill);
                }
            }
            if (play == s)
            {
                g.setColour(playCol.withAlpha(0.28f));
                g.fillRect(c);
            }
            g.setColour(juce::Colour(0xff2c2c30));
            g.drawRect(c, 1);
        }
    };

    paintRow(0, "ALL", 16, proc.allPlayStep(), true, nullptr);
    for (int i = 0; i < nL; ++i)
    {
        const auto &ln = p.lanes[(size_t)i];
        paintRow(i + 1, smother::drumLabel(ln.drum), ln.length, proc.playStep(i), false, &ln);
    }

    auto paintSleeves = [&](int visual, const smother::Sleeve *list, int n, int length, bool all, int sel) {
        for (int i = 0; i < n; ++i)
        {
            const auto &sv = list[i];
            const int a = smother::clampi(sv.start, 0, length - 1);
            const int b = smother::clampi(sv.start + sv.length, a + 1, length);
            auto left = stepCell(visual, a, length);
            auto right = stepCell(visual, b - 1, length);
            auto box = left.getUnion(right).reduced(1, 1);
            const int ti = smother::clampi((int)sv.type, 0, 7);
            const bool selected = (sel == i);
            g.setColour(sleeveFill[ti].withAlpha(selected ? 0.85f : 0.62f));
            g.fillRoundedRectangle(box.toFloat(), 3.f);
            // Type texture (monochrome patterns so types stay distinct).
            g.saveState();
            g.reduceClipRegion(box);
            g.setColour(juce::Colours::white.withAlpha(0.12f));
            if (ti == 0)
            { // MUTE — dense verticals
                for (int x = box.getX(); x < box.getRight(); x += 3)
                    g.drawVerticalLine(x, (float)box.getY(), (float)box.getBottom());
            }
            else if (ti == 1)
            { // LP — fade from left
                juce::ColourGradient gr(juce::Colours::white.withAlpha(0.18f), (float)box.getX(), 0,
                                        juce::Colours::transparentWhite, (float)box.getRight(), 0, false);
                g.setGradientFill(gr);
                g.fillRect(box);
            }
            else if (ti == 2)
            { // HP — fade from right
                juce::ColourGradient gr(juce::Colours::transparentWhite, (float)box.getX(), 0,
                                        juce::Colours::white.withAlpha(0.18f), (float)box.getRight(), 0, false);
                g.setGradientFill(gr);
                g.fillRect(box);
            }
            else if (ti == 3)
            { // CRUSH — checker
                for (int y = box.getY(); y < box.getBottom(); y += 4)
                    for (int x = box.getX() + ((y / 4) & 1) * 4; x < box.getRight(); x += 8)
                        g.fillRect(x, y, 4, 4);
            }
            else if (ti == 4)
            { // DISTORT — thick border only, handled below
            }
            else if (ti == 5)
            { // FLANGE — diagonals
                for (int x = box.getX() - box.getHeight(); x < box.getRight(); x += 6)
                    g.drawLine((float)x, (float)box.getY(), (float)(x + box.getHeight()), (float)box.getBottom(),
                               1.f);
            }
            else if (ti == 6)
            { // DELAY — dots
                for (int y = box.getY() + 3; y < box.getBottom(); y += 6)
                    for (int x = box.getX() + 3; x < box.getRight(); x += 6)
                        g.fillEllipse((float)x, (float)y, 2.f, 2.f);
            }
            else
            { // REVERB — soft inner glow
                g.setColour(juce::Colours::white.withAlpha(0.08f));
                g.fillRoundedRectangle(box.reduced(3).toFloat(), 4.f);
            }
            g.restoreState();
            g.setColour(selected ? juce::Colours::white : juce::Colour(0xffaaaaaa));
            g.drawRoundedRectangle(box.toFloat(), 3.f, selected || ti == 4 ? 1.8f : 1.1f);
            g.setFont(fb);
            g.setColour(juce::Colours::white.withAlpha(0.95f));
            g.drawText(smother::sleeveNames[ti], box.reduced(3, 0), juce::Justification::centred);
            // Resize handles
            g.setColour(juce::Colours::white.withAlpha(0.45f));
            g.fillRect(box.getX(), box.getY(), 3, box.getHeight());
            g.fillRect(box.getRight() - 3, box.getY(), 3, box.getHeight());
            juce::ignoreUnused(all);
        }
    };

    paintSleeves(0, p.allSleeves.data(), p.allCount, 16, true, proc.selectedAll);
    for (int i = 0; i < nL; ++i)
    {
        const auto &ln = p.lanes[(size_t)i];
        const int sel = (proc.selectedLane == i) ? proc.selectedSleeve : -1;
        paintSleeves(i + 1, ln.sleeves.data(), ln.sleeveCount, ln.length, false, sel);
    }
}

static int hitStep(GridView &g, int visual, int length, juce::Point<int> pt)
{
    for (int s = 0; s < length; ++s)
        if (g.stepCell(visual, s, length).contains(pt))
            return s;
    return -1;
}

static int hitSleeve(const smother::Sleeve *list, int n, int length, int visual, GridView &g,
                     juce::Point<int> pt, int &edge)
{
    edge = 0;
    for (int i = n - 1; i >= 0; --i)
    {
        const auto &sv = list[i];
        const int a = smother::clampi(sv.start, 0, length - 1);
        const int b = smother::clampi(sv.start + sv.length, a + 1, length);
        auto box = g.stepCell(visual, a, length).getUnion(g.stepCell(visual, b - 1, length)).reduced(1, 1);
        if (!box.contains(pt))
            continue;
        if (pt.x <= box.getX() + 6)
            edge = -1;
        else if (pt.x >= box.getRight() - 6)
            edge = 1;
        return i;
    }
    return -1;
}

void GridView::mouseMove(const juce::MouseEvent &e)
{
    const auto pt = e.getPosition();
    const int nL = proc.pattern().numLanes;
    int newRow = -1, newKind = 0;
    for (int v = 1; v <= nL; ++v)
    {
        if (laneWavChipBounds(v).contains(pt))
        {
            newRow = v;
            newKind = 1;
            break;
        }
        if (laneMidiChipBounds(v).contains(pt))
        {
            newRow = v;
            newKind = 2;
            break;
        }
    }
    if (newRow != hoverChipRow || newKind != hoverChipKind)
    {
        hoverChipRow = newRow;
        hoverChipKind = newKind;
        setMouseCursor(newKind != 0 ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
        setTooltip(newKind == 1 ? "Drag lane WAV" : (newKind == 2 ? "Drag lane MIDI" : ""));
        repaint();
    }
}

void GridView::mouseExit(const juce::MouseEvent &)
{
    if (hoverChipRow != -1 || hoverChipKind != 0)
    {
        hoverChipRow = -1;
        hoverChipKind = 0;
        setMouseCursor(juce::MouseCursor::NormalCursor);
        setTooltip("");
        repaint();
    }
}

void GridView::mouseDown(const juce::MouseEvent &e)
{
    auto p = proc.pattern();
    const int nL = p.numLanes;
    downRow = -1;
    drag = None;
    dragLaneIdx = -1;
    laneDragStarted = false;
    for (int v = 0; v <= nL; ++v)
        if (rowBounds(v).contains(e.getPosition()))
            downRow = v;
    if (downRow < 0)
        return;
    const bool all = downRow == 0;
    const int lane = downRow - 1;

    // Check per-lane WAV / MIDI drag-out chips first
    if (!all)
    {
        if (laneWavChipBounds(downRow).contains(e.getPosition()))
        {
            proc.selectedLane = lane;
            proc.selectedSleeve = -1;
            proc.selectedAll = -1;
            drag = DragLaneWav;
            dragLaneIdx = lane;
            repaint();
            return;
        }
        if (laneMidiChipBounds(downRow).contains(e.getPosition()))
        {
            proc.selectedLane = lane;
            proc.selectedSleeve = -1;
            proc.selectedAll = -1;
            drag = DragLaneMidi;
            dragLaneIdx = lane;
            repaint();
            return;
        }
        if (e.getPosition().x < headerW)
        {
            proc.selectedLane = lane;
            proc.selectedSleeve = -1;
            proc.selectedAll = -1;
            repaint();
            return;
        }
    }

    const int length = all ? 16 : p.lanes[(size_t)lane].length;
    int edge = 0;
    const int si =
        all ? hitSleeve(p.allSleeves.data(), p.allCount, length, 0, *this, e.getPosition(), edge)
            : hitSleeve(p.lanes[(size_t)lane].sleeves.data(), p.lanes[(size_t)lane].sleeveCount, length,
                        downRow, *this, e.getPosition(), edge);
    downStep = hitStep(*this, downRow, length, e.getPosition());
    if (si >= 0)
    {
        dragSleeve = si;
        dragAll = all ? 1 : 0;
        if (all)
        {
            proc.selectedAll = si;
            proc.selectedSleeve = -1;
            proc.selectedLane = 0;
        }
        else
        {
            proc.selectedLane = lane;
            proc.selectedSleeve = si;
            proc.selectedAll = -1;
        }
        auto sv = all ? p.allSleeves[(size_t)si] : p.lanes[(size_t)lane].sleeves[(size_t)si];
        startStart = sv.start;
        startLen = sv.length;
        drag = edge < 0 ? ResizeL : (edge > 0 ? ResizeR : MoveSleeve);
        return;
    }
    if (sleeveMode || e.mods.isShiftDown() || all)
    {
        if (downStep < 0)
            return;
        drag = NewSleeve;
        dragAll = all ? 1 : 0;
        lastToggle = downStep;
        return;
    }
    if (!all && downStep >= 0)
    {
        proc.selectedLane = lane;
        proc.selectedSleeve = -1;
        proc.selectedAll = -1;
        auto pat = p;
        auto &v = pat.lanes[(size_t)lane].vel[(size_t)downStep];
        v = v > 0 ? 0.f : (e.mods.isCommandDown() ? 0.6f : 1.f);
        proc.setPattern(pat);
        drag = Step;
        lastToggle = downStep;
    }
}

void GridView::mouseDrag(const juce::MouseEvent &e)
{
    if (drag == None || downRow < 0)
        return;
    if (drag == DragLaneWav || drag == DragLaneMidi)
    {
        if (laneDragStarted || e.getDistanceFromDragStart() < 4 || dragLaneIdx < 0)
            return;
        laneDragStarted = true;
        juce::String err;
        auto f = (drag == DragLaneWav)
                     ? proc.exportWav(err, SmotherProcessor::WavExportKind::SingleLane, dragLaneIdx)
                     : proc.exportMidi(err, dragLaneIdx);
        lastError = err;
        if (f.existsAsFile())
        {
            juce::DragAndDropContainer::performExternalDragDropOfFiles(
                { f.getFullPathName() }, false, this,
                [this]() {
                    laneDragStarted = false;
                    drag = None;
                });
        }
        else
        {
            laneDragStarted = false;
            drag = None;
        }
        return;
    }
    auto p = proc.pattern();
    const bool all = dragAll != 0;
    const int lane = downRow - 1;
    const int length = all ? 16 : (lane >= 0 ? p.lanes[(size_t)lane].length : 16);
    const int step = hitStep(*this, downRow, length, e.getPosition());
    if (step < 0)
        return;
    if (drag == Step && !all && step != lastToggle)
    {
        auto &v = p.lanes[(size_t)lane].vel[(size_t)step];
        v = v > 0 ? 0.f : 1.f;
        lastToggle = step;
        proc.setPattern(p);
        return;
    }
    if (drag == NewSleeve)
    {
        const int a = std::min(downStep, step), b = std::max(downStep, step);
        startStart = a;
        startLen = b - a + 1;
        return;
    }
    if ((drag == MoveSleeve || drag == ResizeL || drag == ResizeR) && dragSleeve >= 0)
    {
        const int delta = step - downStep;
        smother::Sleeve *sv = nullptr;
        if (all && dragSleeve < p.allCount)
            sv = &p.allSleeves[(size_t)dragSleeve];
        else if (!all && lane >= 0 && dragSleeve < p.lanes[(size_t)lane].sleeveCount)
            sv = &p.lanes[(size_t)lane].sleeves[(size_t)dragSleeve];
        if (sv == nullptr)
            return;
        if (drag == MoveSleeve)
        {
            sv->start = smother::clampi(startStart + delta, 0, length - 1);
            sv->length = smother::clampi(startLen, 1, length - sv->start);
        }
        else if (drag == ResizeL)
        {
            const int end = startStart + startLen;
            sv->start = smother::clampi(startStart + delta, 0, end - 1);
            sv->length = smother::clampi(end - sv->start, 1, length - sv->start);
        }
        else
        {
            sv->start = startStart;
            sv->length = smother::clampi(startLen + delta, 1, length - sv->start);
        }
        proc.setPattern(p);
    }
}

void GridView::mouseUp(const juce::MouseEvent &)
{
    if (drag == NewSleeve && startLen >= 1)
    {
        auto p = proc.pattern();
        smother::Sleeve s;
        s.start = startStart;
        s.length = startLen;
        s.type = smother::SleeveType::Mute;
        s.attackMs = 20;
        s.releaseMs = 40;
        s.depth = 1;
        s.curve = 0.3f;
        if (dragAll)
        {
            if (p.allCount < smother::maxSleeves)
            {
                p.allSleeves[(size_t)p.allCount] = s;
                proc.selectedAll = p.allCount;
                proc.selectedSleeve = -1;
                ++p.allCount;
            }
        }
        else if (downRow > 0)
        {
            auto &ln = p.lanes[(size_t)(downRow - 1)];
            if (ln.sleeveCount < smother::maxSleeves)
            {
                ln.sleeves[(size_t)ln.sleeveCount] = s;
                proc.selectedLane = downRow - 1;
                proc.selectedSleeve = ln.sleeveCount;
                proc.selectedAll = -1;
                ++ln.sleeveCount;
            }
        }
        proc.setPattern(p);
    }
    drag = None;
    startLen = 0;
    laneDragStarted = false;
}

void GridView::mouseDoubleClick(const juce::MouseEvent &e)
{
    auto p = proc.pattern();
    int edge = 0;
    int vrow = -1;
    for (int v = 0; v <= p.numLanes; ++v)
        if (rowBounds(v).contains(e.getPosition()))
            vrow = v;
    if (vrow < 0)
        return;
    const bool isAll = vrow == 0;
    const int ln = vrow - 1;
    const int len = isAll ? 16 : p.lanes[(size_t)ln].length;
    const int si =
        isAll ? hitSleeve(p.allSleeves.data(), p.allCount, len, 0, *this, e.getPosition(), edge)
              : hitSleeve(p.lanes[(size_t)ln].sleeves.data(), p.lanes[(size_t)ln].sleeveCount, len, vrow,
                          *this, e.getPosition(), edge);
    juce::ignoreUnused(edge);
    if (si < 0)
        return;
    auto &sv = isAll ? p.allSleeves[(size_t)si] : p.lanes[(size_t)ln].sleeves[(size_t)si];
    sv.type = (smother::SleeveType)(((int)sv.type + 1) % smother::sleeveTypeCount);
    proc.setPattern(p);
}

DragChip::DragChip(SmotherProcessor &p, Kind k) : proc(p), kind(k)
{
    setMouseCursor(juce::MouseCursor::DraggingHandCursor);
    switch (kind)
    {
    case Kind::FullWav:
        setTooltip("Drag full mix WAV loop");
        break;
    case Kind::KscWav:
        setTooltip("Drag Kicks, Snares & Claps WAV loop");
        break;
    case Kind::TopsWav:
        setTooltip("Drag Tops (hats, toms, perc & cymbals) WAV loop");
        break;
    case Kind::Midi:
        setTooltip("Drag full pattern MIDI");
        break;
    }
}

void DragChip::mouseEnter(const juce::MouseEvent &)
{
    hover = true;
    repaint();
}

void DragChip::mouseExit(const juce::MouseEvent &)
{
    hover = false;
    repaint();
}

void DragChip::paint(juce::Graphics &g)
{
    auto *look = dynamic_cast<SmotherLook *>(&getLookAndFeel());
    g.setColour(hover ? juce::Colour(0xff282830) : juce::Colour(0xff1c1c20));
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 3.f);
    g.setColour(hover ? kInk() : (kind == Kind::Midi ? juce::Colour(0xff9a9aa2) : juce::Colour(0xffc6c6ce)));
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 3.f, 1.f);
    g.setColour(juce::Colours::white);
    g.setFont(look ? fontOf(look->bold, 10.5f) : juce::Font(juce::FontOptions(10.5f)));
    const char *label = "FULL WAV";
    if (kind == Kind::KscWav)
        label = "K/S/C WAV";
    else if (kind == Kind::TopsWav)
        label = "TOPS WAV";
    else if (kind == Kind::Midi)
        label = "MIDI";
    g.drawText(label, getLocalBounds(), juce::Justification::centred, false);
}

void DragChip::mouseDrag(const juce::MouseEvent &e)
{
    if (dragging || e.getDistanceFromDragStart() < 4)
        return;
    dragging = true;
    juce::String err;
    juce::File f;
    if (kind == Kind::Midi)
        f = proc.exportMidi(err);
    else if (kind == Kind::KscWav)
        f = proc.exportWav(err, SmotherProcessor::WavExportKind::KicksSnaresClaps);
    else if (kind == Kind::TopsWav)
        f = proc.exportWav(err, SmotherProcessor::WavExportKind::Tops);
    else
        f = proc.exportWav(err, SmotherProcessor::WavExportKind::Full);
    lastError = err;
    if (f.existsAsFile())
        juce::DragAndDropContainer::performExternalDragDropOfFiles({ f.getFullPathName() }, false, this,
                                                                   [this]() { dragging = false; });
    else
        dragging = false;
}

SampleDrop::SampleDrop(SmotherProcessor &p) : proc(p) {}
void SampleDrop::paint(juce::Graphics &g)
{
    g.setColour(hover ? juce::Colour(0xff24242a) : juce::Colour(0xff0e0e10));
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 3.f);
    g.setColour(line);
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 3.f, 1.f);
    auto pat = proc.pattern();
    const int ln = juce::jlimit(0, pat.numLanes - 1, proc.selectedLane);
    const auto &lane = pat.lanes[(size_t)ln];
    g.setColour(juce::Colours::white);
    g.setFont(11.f);
    const juce::String t = lane.hasUser ? juce::String(lane.userName) : "DROP SAMPLE (WAV)";
    g.drawText(t, getLocalBounds().reduced(6, 0), juce::Justification::centredLeft);
}
void SampleDrop::mouseDown(const juce::MouseEvent &)
{
    auto chooser = std::make_shared<juce::FileChooser>("Load a sample", juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.ogg");
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                         [this, chooser](const juce::FileChooser &c) {
                             auto f = c.getResult();
                             if (f.existsAsFile())
                                 proc.loadSample(proc.selectedLane, f);
                         });
}
bool SampleDrop::isInterestedInFileDrag(const juce::StringArray &files)
{
    for (auto &s : files)
        if (s.endsWithIgnoreCase(".wav") || s.endsWithIgnoreCase(".aif") || s.endsWithIgnoreCase(".aiff") ||
            s.endsWithIgnoreCase(".flac") || s.endsWithIgnoreCase(".ogg"))
            return true;
    return false;
}
void SampleDrop::filesDropped(const juce::StringArray &files, int, int)
{
    hover = false;
    for (auto &s : files)
    {
        juce::File f(s);
        if (isInterestedInFileDrag({ s }) && proc.loadSample(proc.selectedLane, f))
            break;
    }
    repaint();
}

SmotherEditor::SmotherEditor(SmotherProcessor &p)
    : AudioProcessorEditor(&p), proc(p), grid(p), fullWavChip(p, DragChip::Kind::FullWav),
      kscWavChip(p, DragChip::Kind::KscWav), topsWavChip(p, DragChip::Kind::TopsWav),
      midiChip(p, DragChip::Kind::Midi), drop(p)
{
    setLookAndFeel(&look);
    setSize(1280, 820);
    setResizable(true, true);
    setResizeLimits(1120, 760, 1900, 1300);
    for (int i = 0; i < smother::Count; ++i)
    {
        const auto &d = smother::definitions[i];
        labels[(size_t)i].setText(d.name, juce::dontSendNotification);
        labels[(size_t)i].setJustificationType(juce::Justification::centred);
        labels[(size_t)i].setInterceptsMouseClicks(false, false);
        addAndMakeVisible(labels[(size_t)i]);
        if (d.choice)
        {
            if (juce::String(d.id) == "kit")
                for (auto *nm : smother::kitNames)
                    boxes[(size_t)i].addItem(nm, boxes[(size_t)i].getNumItems() + 1);
            else
                boxes[(size_t)i].addItemList({ "Off", "On" }, 1);
            addAndMakeVisible(boxes[(size_t)i]);
            choices.push_back(std::make_unique<CA>(proc.state, d.id, boxes[(size_t)i]));
        }
        else
        {
            knobs[(size_t)i].setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
            knobs[(size_t)i].setTextBoxStyle(juce::Slider::TextBoxBelow, false, 52, 12);
            knobs[(size_t)i].setRotaryParameters(juce::MathConstants<float>::pi * 1.2f,
                                                 juce::MathConstants<float>::pi * 2.8f, true);
            addAndMakeVisible(knobs[(size_t)i]);
            attachments.push_back(std::make_unique<SA>(proc.state, d.id, knobs[(size_t)i]));
        }
    }
    presets.addItemList(SmotherProcessor::presetNames(), 1);
    presets.setSelectedItemIndex(proc.lastPreset, juce::dontSendNotification);
    presets.onChange = [this] {
        const int i = presets.getSelectedItemIndex();
        if (i >= 0)
        {
            proc.factory(i);
            updateGridSize();
            grid.repaint();
        }
    };
    addAndMakeVisible(presets);
    playBtn.setToggleState(proc.isInternalPlaying(), juce::dontSendNotification);
    playBtn.onClick = [this] { proc.setInternalPlay(playBtn.getToggleState()); };
    addAndMakeVisible(playBtn);
    auto arm = [this](juce::Button &b) { addAndMakeVisible(b); };
    arm(save);
    arm(load);
    arm(addLane);
    arm(remLane);
    arm(stepMode);
    arm(sleeveMode);
    arm(delSleeve);
    arm(clearSample);
    save.onClick = [this] { file(true); };
    load.onClick = [this] { file(false); };
    addLane.onClick = [this] {
        proc.addLane();
        updateGridSize();
        grid.repaint();
    };
    remLane.onClick = [this] {
        proc.removeLane();
        updateGridSize();
        grid.repaint();
    };
    stepMode.setClickingTogglesState(true);
    sleeveMode.setClickingTogglesState(true);
    stepMode.setRadioGroupId(77);
    sleeveMode.setRadioGroupId(77);
    stepMode.setToggleState(true, juce::dontSendNotification);
    stepMode.onClick = [this] { grid.sleeveMode = false; };
    sleeveMode.onClick = [this] { grid.sleeveMode = true; };
    delSleeve.onClick = [this] {
        auto p = proc.pattern();
        if (proc.selectedAll >= 0 && proc.selectedAll < p.allCount)
        {
            for (int i = proc.selectedAll; i < p.allCount - 1; ++i)
                p.allSleeves[(size_t)i] = p.allSleeves[(size_t)i + 1];
            --p.allCount;
            proc.selectedAll = -1;
        }
        else if (proc.selectedSleeve >= 0 && proc.selectedLane >= 0 && proc.selectedLane < p.numLanes)
        {
            auto &ln = p.lanes[(size_t)proc.selectedLane];
            if (proc.selectedSleeve < ln.sleeveCount)
            {
                for (int i = proc.selectedSleeve; i < ln.sleeveCount - 1; ++i)
                    ln.sleeves[(size_t)i] = ln.sleeves[(size_t)i + 1];
                --ln.sleeveCount;
                proc.selectedSleeve = -1;
            }
        }
        proc.setPattern(p);
        grid.repaint();
    };
    clearSample.onClick = [this] {
        proc.clearSample(proc.selectedLane);
        drop.repaint();
    };
    gridViewport.setViewedComponent(&grid, false);
    gridViewport.setScrollBarsShown(true, false);
    gridViewport.setScrollBarThickness(8);
    addAndMakeVisible(gridViewport);
    addAndMakeVisible(fullWavChip);
    addAndMakeVisible(kscWavChip);
    addAndMakeVisible(topsWavChip);
    addAndMakeVisible(midiChip);
    addAndMakeVisible(drop);
    addAndMakeVisible(status);
    addAndMakeVisible(inspTitle);
    addAndMakeVisible(laneTitle);
    status.setJustificationType(juce::Justification::centredLeft);
    inspTitle.setJustificationType(juce::Justification::centredLeft);
    laneTitle.setJustificationType(juce::Justification::centredLeft);

    auto prep = [this](juce::Slider &s, juce::Label &l, const juce::String &n, double lo, double hi, double mid) {
        styleKnob(s, l, n, juce::Slider::RotaryHorizontalVerticalDrag);
        s.setRange(lo, hi, (hi - lo) > 100 ? 1 : ((hi - lo) > 20 ? 0.1 : 0.01));
        if (hi / std::max(lo, 1.0) > 20 && lo > 0)
            s.setSkewFactorFromMidPoint(mid);
        s.onValueChange = [this] { writeInspector(); };
        addAndMakeVisible(s);
        addAndMakeVisible(l);
    };
    prep(tune, tuneL, "TUNE", -12, 12, 0);
    prep(decay, decayL, "DECAY", 0, 1, 0.5);
    prep(tone, toneL, "TONE", 0, 1, 0.5);
    prep(pan, panL, "PAN", -1, 1, 0);
    prep(level, levelL, "LEVEL", 0, 1, 0.7);
    prep(eqLo, eqLoL, "EQ LO", -12, 12, 0);
    prep(eqMid, eqMidL, "EQ MID", -12, 12, 0);
    prep(eqHi, eqHiL, "EQ HI", -12, 12, 0);
    prep(hp, hpL, "HP", 20, 2000, 200);
    prep(lp, lpL, "LP", 200, 20000, 4000);
    prep(drive, driveL, "DRIVE", 0, 1, 0.4);
    prep(crush, crushL, "CRUSH", 0, 1, 0.4);
    prep(trans, transL, "TRANS", 0, 1, 0.4);
    prep(ott, ottL, "OTT", 0, 1, 0.4);
    prep(chop0, chop0L, "START", 0, 1, 0.5);
    prep(chop1, chop1L, "END", 0, 1, 0.5);
    prep(att, attL, "ATTACK", 1, 500, 40);
    prep(rel, relL, "RELEASE", 1, 500, 60);
    prep(depth, depthL, "DEPTH", 0, 1, 0.5);
    prep(curve, curveL, "CURVE", 0, 1, 0.5);
    length.setRange(1, 32, 1);
    length.onValueChange = [this] { writeInspector(); };
    lengthL.setText("LENGTH", juce::dontSendNotification);
    lengthL.setJustificationType(juce::Justification::centred);
    midiNote.setRange(0, 127, 1);
    midiNote.onValueChange = [this] { writeInspector(); };
    midiL.setText("MIDI", juce::dontSendNotification);
    midiL.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(length);
    addAndMakeVisible(lengthL);
    addAndMakeVisible(midiNote);
    addAndMakeVisible(midiL);
    length.setSliderStyle(juce::Slider::LinearHorizontal);
    length.setTextBoxStyle(juce::Slider::TextBoxRight, false, 36, 14);
    midiNote.setSliderStyle(juce::Slider::LinearHorizontal);
    midiNote.setTextBoxStyle(juce::Slider::TextBoxRight, false, 36, 14);

    for (auto *nm : smother::rateNames)
        rateBox.addItem(nm, rateBox.getNumItems() + 1);
    for (auto *nm : smother::envNames)
        envBox.addItem(nm, envBox.getNumItems() + 1);
    for (auto *nm : smother::drumNames)
        drumBox.addItem(nm, drumBox.getNumItems() + 1);
    for (auto *nm : smother::sleeveNames)
        typeBox.addItem(nm, typeBox.getNumItems() + 1);
    for (auto *nm : smother::kitNames)
        kitLane.addItem(nm, kitLane.getNumItems() + 1);
    auto combo = [this](juce::ComboBox &c) {
        c.onChange = [this] { writeInspector(); };
        addAndMakeVisible(c);
    };
    combo(rateBox);
    combo(envBox);
    combo(drumBox);
    combo(typeBox);
    combo(kitLane);
    addAndMakeVisible(dbl);
    addAndMakeVisible(mute);
    addAndMakeVisible(solo);
    dbl.onClick = [this] { writeInspector(); };
    mute.onClick = [this] { writeInspector(); };
    solo.onClick = [this] { writeInspector(); };

    auto setupToggle = [this](juce::ToggleButton &b, const char *id, std::unique_ptr<BA> &att) {
        b.setWantsKeyboardFocus(false);
        addAndMakeVisible(b);
        att = std::make_unique<BA>(proc.state, id, b);
    };
    setupToggle(autoGainBtn, "autogain", autoGainAtt);
    setupToggle(tpLimitBtn, "tp_limit", tpLimitAtt);
    setupToggle(bypassBtn, "bypass", bypassAtt);
    // The new 1.1.0 choice params are driven by the toggle pills, not combo boxes.
    for (int id : { (int)smother::AutoGain, (int)smother::TpLimit, (int)smother::Bypass })
    {
        boxes[(size_t)id].setVisible(false);
        labels[(size_t)id].setVisible(false);
    }
    status.setColour(juce::Label::textColourId, juce::Colour(0xff8e8e96));

    syncInspector();
    startTimerHz(30);
}

SmotherEditor::~SmotherEditor()
{
    stopTimer();
    setLookAndFeel(nullptr);
}

void SmotherEditor::layoutKnob(juce::Slider &s, juce::Label &l, juce::Rectangle<int> r)
{
    l.setBounds(r.removeFromTop(12));
    s.setBounds(r);
}

void SmotherEditor::resized()
{
    const int W = getWidth(), H = getHeight();
    headerRect = { 0, 0, W, 50 };

    // Header: brand (left 170) ... PLAY ... preset / save / load ... toggles (right)
    playBtn.setBounds(174, 12, 84, 26);
    presets.setBounds(268, 12, 204, 26);
    save.setBounds(480, 12, 56, 26);
    load.setBounds(542, 12, 56, 26);

    int rx = W - 14;
    bypassBtn.setBounds(rx - 84, 12, 84, 26);
    rx -= 92;
    tpLimitBtn.setBounds(rx - 140, 12, 140, 26);
    rx -= 148;
    autoGainBtn.setBounds(rx - 104, 12, 104, 26);

    // Bottom status strip
    statusRect = { 10, H - 38, W - 20, 28 };
    auto bot = statusRect;
    midiChip.setBounds(bot.removeFromRight(62).reduced(2, 3));
    topsWavChip.setBounds(bot.removeFromRight(84).reduced(2, 3));
    kscWavChip.setBounds(bot.removeFromRight(88).reduced(2, 3));
    fullWavChip.setBounds(bot.removeFromRight(84).reduced(2, 3));
    stepMode.setBounds(bot.removeFromLeft(74).reduced(2, 3));
    sleeveMode.setBounds(bot.removeFromLeft(84).reduced(2, 3));
    status.setBounds(bot.reduced(8, 2));

    // Telemetry strip: scope + output meters
    const int telTop = statusRect.getY() - 8 - 118;
    meterCard = { W - 10 - 250, telTop, 250, 118 };
    scopeCard = { 10, telTop, meterCard.getX() - 8 - 10, 118 };

    // Master card
    masterCard = { 10, 58, W - 20, 104 };

    // Middle: grid + inspector
    const int midTop = masterCard.getBottom() + 8;
    const int midBot = telTop - 8;
    const int inspW = 306;
    laneCard = { W - 10 - inspW, midTop, inspW, 0 };
    gridCard = { 10, midTop, laneCard.getX() - 8 - 10, midBot - midTop };

    // ---- Master card controls
    {
        auto inner = masterCard.reduced(12, 0).withTrimmedTop(32).withTrimmedBottom(5);
        auto *kitBox = &boxes[smother::Kit];
        auto *seqBox = &boxes[smother::Seq];
        auto kitCell = inner.removeFromLeft(110);
        labels[smother::Kit].setBounds(kitCell.removeFromTop(14));
        kitBox->setBounds(kitCell.withSizeKeepingCentre(kitCell.getWidth() - 6, 26));
        auto seqCell = inner.removeFromLeft(80);
        labels[smother::Seq].setBounds(seqCell.removeFromTop(14));
        seqBox->setBounds(seqCell.withSizeKeepingCentre(seqCell.getWidth() - 6, 26));
        inner.removeFromLeft(8);

        const int ids[] = { smother::Swing, smother::Human, smother::SleeveHuman, smother::MasterHP,
                            smother::MasterLP, smother::MasterOTT, smother::Output };
        const int cw = inner.getWidth() / 7;
        for (int id : ids)
        {
            auto cell = inner.removeFromLeft(cw);
            labels[(size_t)id].setBounds(cell.removeFromTop(13));
            auto kb = cell;
            knobs[(size_t)id].setTextBoxStyle(juce::Slider::TextBoxBelow, false, 52, 13);
            const int ks = std::min(kb.getHeight(), 58);
            knobs[(size_t)id].setBounds(kb.withSizeKeepingCentre(std::min(kb.getWidth() - 2, 76), ks));
        }
    }

    // ---- Inspector (right column), split into LANE card + SLEEVE card
    const int laneH = (midBot - midTop) - 8 - 150;
    laneCard = laneCard.withHeight(std::max(300, laneH));
    sleeveCard = { laneCard.getX(), laneCard.getBottom() + 8, inspW, midBot - laneCard.getBottom() - 8 };

    auto right = laneCard.reduced(10, 0).withTrimmedTop(34);
    laneTitle.setBounds(laneCard.getX() + 120, laneCard.getY() + 8, laneCard.getWidth() - 132, 18);
    laneTitle.setJustificationType(juce::Justification::centredRight);
    auto row1 = right.removeFromTop(26);
    const int rw = row1.getWidth() / 3;
    drumBox.setBounds(row1.removeFromLeft(rw).reduced(2, 2));
    kitLane.setBounds(row1.removeFromLeft(rw).reduced(2, 2));
    envBox.setBounds(row1.reduced(2, 2));
    auto row2 = right.removeFromTop(26);
    rateBox.setBounds(row2.removeFromLeft(72).reduced(2, 2));
    dbl.setBounds(row2.removeFromLeft(84).reduced(2, 2));
    mute.setBounds(row2.removeFromLeft(64).reduced(2, 2));
    solo.setBounds(row2.reduced(2, 2));
    auto row3 = right.removeFromTop(22);
    lengthL.setBounds(row3.removeFromLeft(56));
    length.setBounds(row3);
    auto row4 = right.removeFromTop(22);
    midiL.setBounds(row4.removeFromLeft(56));
    midiNote.setBounds(row4);

    right.removeFromBottom(4);
    auto sampleRow = right.removeFromBottom(30);
    auto knobsArea = right;
    const int kw = knobsArea.getWidth() / 5;
    const int kh = knobsArea.getHeight() / 3;
    juce::Slider *ks[] = { &tune, &decay, &tone, &pan, &level, &eqLo, &eqMid, &eqHi, &hp,
                           &lp,   &drive, &crush, &trans, &ott, &chop0 };
    juce::Label *ls[] = { &tuneL, &decayL, &toneL, &panL, &levelL, &eqLoL, &eqMidL, &eqHiL, &hpL,
                          &lpL,   &driveL, &crushL, &transL, &ottL, &chop0L };
    for (int i = 0; i < 15; ++i)
    {
        const int c = i % 5, rw2 = i / 5;
        layoutKnob(*ks[i], *ls[i], { knobsArea.getX() + c * kw, knobsArea.getY() + rw2 * kh, kw, kh });
    }
    layoutKnob(chop1, chop1L, sampleRow.removeFromLeft(kw));
    drop.setBounds(sampleRow.removeFromLeft(sampleRow.getWidth() - 92).reduced(3, 3));
    clearSample.setBounds(sampleRow.reduced(3, 3));

    auto sl = sleeveCard.reduced(10, 0).withTrimmedTop(32).withTrimmedBottom(6);
    inspTitle.setBounds(sleeveCard.getX() + 120, sleeveCard.getY() + 8, sleeveCard.getWidth() - 132, 18);
    inspTitle.setJustificationType(juce::Justification::centredRight);
    auto typeRow = sl.removeFromTop(26);
    typeBox.setBounds(typeRow.removeFromLeft(typeRow.getWidth() - 130).reduced(2, 2));
    delSleeve.setBounds(typeRow.reduced(2, 2));
    auto slvK = sl;
    const int sw = slvK.getWidth() / 4;
    layoutKnob(att, attL, slvK.removeFromLeft(sw));
    layoutKnob(rel, relL, slvK.removeFromLeft(sw));
    layoutKnob(depth, depthL, slvK.removeFromLeft(sw));
    layoutKnob(curve, curveL, slvK);

    // + LANE / - LANE in SEQUENCER card header
    remLane.setBounds(gridCard.getRight() - 10 - 64, gridCard.getY() + 6, 64, 22);
    addLane.setBounds(remLane.getX() - 6 - 64, gridCard.getY() + 6, 64, 22);

    gridViewport.setBounds(gridCard.reduced(6, 0).withTrimmedTop(34).withTrimmedBottom(6));
    updateGridSize();
}

void SmotherEditor::updateGridSize()
{
    auto vb = gridViewport.getLocalBounds();
    if (vb.getWidth() <= 0 || vb.getHeight() <= 0)
        return;
    const int desiredH = grid.desiredHeight(vb.getHeight());
    const bool needsScroll = desiredH > vb.getHeight();
    const int contentW = std::max(1, vb.getWidth() - (needsScroll ? gridViewport.getScrollBarThickness() : 0));
    grid.setSize(contentW, desiredH);
    lastLaneCount = proc.pattern().numLanes;
}

void SmotherEditor::drawCard(juce::Graphics &g, juce::Rectangle<int> area, const juce::String &title,
                             const juce::String &subtitle, int subtitleRightTrim) const
{
    auto r = area.toFloat().reduced(0.5f);
    g.setColour(juce::Colour(0xff141416));
    g.fillRoundedRectangle(r, 6.f);
    g.setColour(juce::Colour(0xff2c2c30));
    g.drawRoundedRectangle(r, 6.f, 1.f);
    g.setColour(juce::Colour(0xffefeff2));
    g.setFont(fontOf(look.bold, 12.f));
    g.drawText(title, area.getX() + 14, area.getY() + 9, 200, 16, juce::Justification::centredLeft, false);
    if (subtitle.isNotEmpty())
    {
        g.setColour(juce::Colour(0xff4c4c52));
        g.setFont(fontOf(look.face, 10.5f));
        g.drawText(subtitle, area.getX() + 14, area.getY() + 9, std::max(0, area.getWidth() - 28 - subtitleRightTrim), 16,
                   juce::Justification::centredRight, false);
    }
    g.setColour(juce::Colour(0xff202024));
    g.drawHorizontalLine(area.getY() + 29, (float)area.getX() + 12.f, (float)area.getRight() - 12.f);
}

void SmotherEditor::drawMeterColumn(juce::Graphics &g, juce::Rectangle<int> area, float peak, float rms,
                                    const juce::String &label) const
{
    auto labelArea = area.removeFromBottom(13);
    auto bar = area.reduced(3, 2);
    g.setColour(juce::Colour(0xff0e0e10));
    g.fillRoundedRectangle(bar.toFloat(), 2.f);
    g.setColour(juce::Colour(0xff2c2c30));
    g.drawRoundedRectangle(bar.toFloat(), 2.f, 0.8f);
    const float rmsN = linToMeterNorm(rms), pkN = linToMeterNorm(peak);
    const int rmsH = (int)std::round(rmsN * (float)bar.getHeight());
    const int pkY = bar.getBottom() - (int)std::round(pkN * (float)bar.getHeight());
    if (rmsH > 0)
    {
        g.setColour(juce::Colour(0xff6a6a72));
        g.fillRect(bar.getX() + 1, bar.getBottom() - rmsH, bar.getWidth() - 2, rmsH);
    }
    if (pkN > 0.005f)
        {
            g.setColour(juce::Colour(0xffefeff2));
            g.fillRect(bar.getX() + 1, std::clamp(pkY, bar.getY(), bar.getBottom() - 2), bar.getWidth() - 2, 2);
        }
    const float tickN = (-1.f + 60.f) / 66.f;
    const int ty = bar.getBottom() - (int)std::round(tickN * (float)bar.getHeight());
    g.setColour(juce::Colour(0xff8e8e96));
    g.drawHorizontalLine(ty, (float)bar.getX() - 2.f, (float)bar.getRight() + 2.f);
    g.setFont(fontOf(look.bold, 9.5f));
    g.drawText(label, labelArea, juce::Justification::centred, false);
}

void SmotherEditor::drawGrColumn(juce::Graphics &g, juce::Rectangle<int> area, float grDb) const
{
    auto labelArea = area.removeFromBottom(13);
    auto bar = area.reduced(3, 2);
    g.setColour(juce::Colour(0xff0e0e10));
    g.fillRoundedRectangle(bar.toFloat(), 2.f);
    g.setColour(juce::Colour(0xff2c2c30));
    g.drawRoundedRectangle(bar.toFloat(), 2.f, 0.8f);
    const float grN = juce::jlimit(0.f, 1.f, grDb / 18.f);
    const int grH = (int)std::round(grN * (float)bar.getHeight());
    if (grH > 0)
    {
        g.setColour(juce::Colour(0xffefeff2));
        g.fillRect(bar.getX() + 1, bar.getY() + 1, bar.getWidth() - 2, grH);
    }
    g.setColour(juce::Colour(0xff8e8e96));
    g.setFont(fontOf(look.bold, 9.5f));
    g.drawText("GR", labelArea, juce::Justification::centred, false);
}

void SmotherEditor::drawScope(juce::Graphics &g, juce::Rectangle<int> area) const
{
    auto plot = area.reduced(10, 0).withTrimmedTop(34).withTrimmedBottom(8);
    g.setColour(juce::Colour(0xff0e0e10));
    g.fillRoundedRectangle(plot.toFloat(), 4.f);
    g.setColour(juce::Colour(0xff202024));
    const float midY = (float)plot.getCentreY();
    g.drawHorizontalLine((int)midY, (float)plot.getX() + 2.f, (float)plot.getRight() - 2.f);
    for (int k = 1; k < 8; ++k)
    {
        const float x = (float)plot.getX() + (float)plot.getWidth() * (float)k / 8.f;
        g.drawVerticalLine((int)x, (float)plot.getY() + 2.f, (float)plot.getBottom() - 2.f);
    }
    constexpr int N = smother::Engine::kScopeSize;
    juce::Path path;
    const float halfH = (float)plot.getHeight() * 0.44f;
    for (int i = 0; i < N; ++i)
    {
        const float x = (float)plot.getX() + (float)i / (float)(N - 1) * (float)plot.getWidth();
        const float y = midY - juce::jlimit(-1.f, 1.f, scope[(size_t)i]) * halfH;
        if (i == 0)
            path.startNewSubPath(x, y);
        else
            path.lineTo(x, y);
    }
    g.setColour(juce::Colour(0xffefeff2));
    g.strokePath(path, juce::PathStrokeType(1.5f));
}

void SmotherEditor::paint(juce::Graphics &g)
{
    g.fillAll(juce::Colour(0xff0b0b0c));

    // Header bar
    g.setColour(juce::Colour(0xff141416));
    g.fillRect(headerRect);
    g.setColour(juce::Colour(0xff2c2c30));
    g.drawHorizontalLine(headerRect.getBottom() - 1, 0.f, (float)getWidth());
    g.setFont(fontOf(look.bold, 22.f));
    g.setColour(juce::Colour(0xffefeff2));
    g.drawText("CMPLXTY", 16, 6, 120, 24, juce::Justification::centredLeft, false);
    g.setFont(fontOf(look.face, 13.f));
    g.setColour(juce::Colour(0xff8e8e96));
    g.drawText("SMOTHER", 16, 28, 120, 16, juce::Justification::centredLeft, false);
    g.setColour(juce::Colour(0xff4c4c52));
    g.setFont(fontOf(look.bold, 10.5f));
    g.drawText("v1.2.0", 108, 12, 60, 14, juce::Justification::centredLeft, false);

    drawCard(g, masterCard, "MASTER", "GROOVE  |  M.HP / M.LP  |  M.OTT  |  OUTPUT");
    drawCard(g, gridCard, "SEQUENCER", "STEPS  |  SLEEVES  |  DRAG W/M PER LANE", 148);
    drawCard(g, laneCard, "LANE", "");
    drawCard(g, sleeveCard, "SLEEVE", "ATTACK  |  RELEASE  |  DEPTH  |  CURVE");

    // Scope card
    {
        auto r = scopeCard.toFloat().reduced(0.5f);
        g.setColour(juce::Colour(0xff141416));
        g.fillRoundedRectangle(r, 6.f);
        g.setColour(juce::Colour(0xff2c2c30));
        g.drawRoundedRectangle(r, 6.f, 1.f);
        g.setColour(juce::Colour(0xff8e8e96));
        g.setFont(fontOf(look.bold, 10.5f));
        g.drawText("OUTPUT SCOPE", scopeCard.getX() + 12, scopeCard.getY() + 8, 150, 16,
                   juce::Justification::centredLeft, false);
        const juce::String telem = "8x ELLIPTIC OS  |  PDC " + juce::String(proc.getLatencySamples()) +
                                   " smp  |  DIST MATCH " + juce::String(dispAgDb > 0.05f ? "+" : "") +
                                   juce::String(dispAgDb, 1) + " dB  |  TP GR " + juce::String(dispGrDb, 1) + " dB";
        g.setColour(juce::Colour(0xff4c4c52));
        g.setFont(fontOf(look.face, 10.5f));
        g.drawText(telem, scopeCard.getX() + 160, scopeCard.getY() + 8, scopeCard.getWidth() - 172, 16,
                   juce::Justification::centredRight, false);
        drawScope(g, scopeCard);
    }

    // Output meter card
    {
        auto r = meterCard.toFloat().reduced(0.5f);
        g.setColour(juce::Colour(0xff141416));
        g.fillRoundedRectangle(r, 6.f);
        g.setColour(juce::Colour(0xff2c2c30));
        g.drawRoundedRectangle(r, 6.f, 1.f);
        g.setColour(juce::Colour(0xff8e8e96));
        g.setFont(fontOf(look.bold, 10.5f));
        g.drawText("OUT  PEAK / RMS", meterCard.getX() + 12, meterCard.getY() + 6, 130, 14,
                   juce::Justification::centredLeft, false);
        const float pk = std::max(dispPeakL, dispPeakR);
        const float pkDb = 20.f * std::log10(std::max(pk, 1.0e-5f));
        g.setColour(juce::Colour(0xffefeff2));
        g.drawText(pkDb <= -59.f ? "-inf" : juce::String(pkDb, 1) + " dB", meterCard.getX() + 120,
                   meterCard.getY() + 6, meterCard.getWidth() - 132, 14, juce::Justification::centredRight, false);
        auto mArea = meterCard.reduced(14, 8).withTrimmedTop(18);
        const int cw = mArea.getWidth() / 3;
        drawMeterColumn(g, mArea.removeFromLeft(cw), dispPeakL, dispRmsL, "L");
        drawMeterColumn(g, mArea.removeFromLeft(cw), dispPeakR, dispRmsR, "R");
        drawGrColumn(g, mArea, dispGrDb);
    }

    // ASCII status strip background
    g.setColour(juce::Colour(0xff0e0e10));
    g.fillRoundedRectangle(statusRect.toFloat(), 4.f);
    g.setColour(juce::Colour(0xff2c2c30));
    g.drawRoundedRectangle(statusRect.toFloat().reduced(0.5f), 4.f, 1.f);
}

void SmotherEditor::timerCallback()
{
    if (proc.pattern().numLanes != lastLaneCount)
        updateGridSize();
    const bool playingNow = proc.isInternalPlaying();
    if (playBtn.getToggleState() != playingNow)
        playBtn.setToggleState(playingNow, juce::dontSendNotification);

    grid.repaint();
    drop.repaint();
    juce::String errMsg;
    for (auto *chip : { &fullWavChip, &kscWavChip, &topsWavChip, &midiChip })
    {
        if (!chip->lastError.isEmpty())
        {
            errMsg = chip->lastError;
            chip->lastError.clear();
        }
    }
    if (!grid.lastError.isEmpty())
    {
        errMsg = grid.lastError;
        grid.lastError.clear();
    }
    dispPeakL = proc.outPeakL.load();
    dispPeakR = proc.outPeakR.load();
    dispRmsL = proc.outRmsL.load();
    dispRmsR = proc.outRmsR.load();
    dispGrDb = std::max(0.f, -proc.reduction.load());
    dispAgDb = proc.distAutoGainDb.load();
    proc.copyScope(scope);

    const int ps = proc.playStep(0);
    const auto bpm = proc.tempo();
    auto onOff = [](bool on) { return on ? "ON" : "OFF"; };
    auto val = [this](int id) { return proc.state.getRawParameterValue(smother::definitions[id].id)->load(); };
    const float pk = std::max(dispPeakL, dispPeakR);
    const float pkDb = 20.f * std::log10(std::max(pk, 1.0e-5f));
    juce::String txt;
    txt << "[ SMOTHER 1.2.0 ] | " << juce::String(bpm, 1) << " BPM | STEP "
        << (ps < 0 ? juce::String("--") : juce::String(ps + 1)) << " | " << proc.pattern().numLanes << "/"
        << smother::maxLanes << " LANES | PDC " << proc.getLatencySamples() << " smp"
        << " | AG " << onOff(val(smother::AutoGain) >= 0.5f)
        << " | TP " << onOff(val(smother::TpLimit) >= 0.5f)
        << " | OUT " << (pkDb <= -59.f ? juce::String("-inf") : juce::String(pkDb, 1)) << " dB"
        << " | GR " << juce::String(dispGrDb, 1) << " dB";
    status.setText(errMsg.isNotEmpty() ? errMsg : txt, juce::dontSendNotification);
    repaint(scopeCard.getUnion(meterCard).getUnion(statusRect));
    syncInspector();
}

void SmotherEditor::syncInspector()
{
    if (syncing)
        return;
    syncing = true;
    auto p = proc.pattern();
    const int ln = juce::jlimit(0, std::max(0, p.numLanes - 1), proc.selectedLane);
    const auto &lane = p.lanes[(size_t)ln];
    laneTitle.setText("LANE  " + juce::String(smother::drumLabel(lane.drum)) +
                          (lane.hasUser ? "  ·  sample" : ""),
                      juce::dontSendNotification);
    drumBox.setSelectedItemIndex((int)lane.drum, juce::dontSendNotification);
    kitLane.setSelectedItemIndex(smother::clampi(lane.kit, 0, 11), juce::dontSendNotification);
    envBox.setSelectedItemIndex((int)lane.env, juce::dontSendNotification);
    rateBox.setSelectedItemIndex((int)lane.rate, juce::dontSendNotification);
    dbl.setToggleState(lane.doubleLen, juce::dontSendNotification);
    mute.setToggleState(lane.mute, juce::dontSendNotification);
    solo.setToggleState(lane.solo, juce::dontSendNotification);
    length.setValue(lane.length, juce::dontSendNotification);
    midiNote.setValue(lane.midiNote, juce::dontSendNotification);
    tune.setValue(lane.tune, juce::dontSendNotification);
    decay.setValue(lane.decay, juce::dontSendNotification);
    tone.setValue(lane.tone, juce::dontSendNotification);
    pan.setValue(lane.pan, juce::dontSendNotification);
    level.setValue(lane.level, juce::dontSendNotification);
    eqLo.setValue(lane.eqLow, juce::dontSendNotification);
    eqMid.setValue(lane.eqMid, juce::dontSendNotification);
    eqHi.setValue(lane.eqHigh, juce::dontSendNotification);
    hp.setValue(lane.hp, juce::dontSendNotification);
    lp.setValue(lane.lp, juce::dontSendNotification);
    drive.setValue(lane.drive, juce::dontSendNotification);
    crush.setValue(lane.crush, juce::dontSendNotification);
    trans.setValue(lane.transient, juce::dontSendNotification);
    ott.setValue(lane.ott, juce::dontSendNotification);
    chop0.setValue(lane.chopStart, juce::dontSendNotification);
    chop1.setValue(lane.chopEnd, juce::dontSendNotification);

    const smother::Sleeve *sv = nullptr;
    if (proc.selectedAll >= 0 && proc.selectedAll < p.allCount)
        sv = &p.allSleeves[(size_t)proc.selectedAll];
    else if (proc.selectedSleeve >= 0 && proc.selectedSleeve < lane.sleeveCount)
        sv = &lane.sleeves[(size_t)proc.selectedSleeve];
    if (sv)
    {
        inspTitle.setText("SLEEVE  " + juce::String(smother::sleeveNames[(int)sv->type]),
                          juce::dontSendNotification);
        typeBox.setSelectedItemIndex((int)sv->type, juce::dontSendNotification);
        att.setValue(sv->attackMs, juce::dontSendNotification);
        rel.setValue(sv->releaseMs, juce::dontSendNotification);
        depth.setValue(sv->depth, juce::dontSendNotification);
        curve.setValue(sv->curve, juce::dontSendNotification);
    }
    else
        inspTitle.setText("SLEEVE  (draw in SLEEVES mode, or Shift-drag)", juce::dontSendNotification);
    syncing = false;
}

void SmotherEditor::writeInspector()
{
    if (syncing)
        return;
    auto p = proc.pattern();
    const int ln = juce::jlimit(0, std::max(0, p.numLanes - 1), proc.selectedLane);
    auto &lane = p.lanes[(size_t)ln];
    if (drumBox.getSelectedItemIndex() >= 0)
        lane.drum = (smother::DrumType)drumBox.getSelectedItemIndex();
    if (kitLane.getSelectedItemIndex() >= 0)
        lane.kit = kitLane.getSelectedItemIndex();
    if (envBox.getSelectedItemIndex() >= 0)
        lane.env = (smother::EnvShape)envBox.getSelectedItemIndex();
    if (rateBox.getSelectedItemIndex() >= 0)
        lane.rate = (smother::Rate)rateBox.getSelectedItemIndex();
    lane.doubleLen = dbl.getToggleState();
    lane.mute = mute.getToggleState();
    lane.solo = solo.getToggleState();
    lane.length = (int)length.getValue();
    lane.midiNote = (int)midiNote.getValue();
    lane.tune = (float)tune.getValue();
    lane.decay = (float)decay.getValue();
    lane.tone = (float)tone.getValue();
    lane.pan = (float)pan.getValue();
    lane.level = (float)level.getValue();
    lane.eqLow = (float)eqLo.getValue();
    lane.eqMid = (float)eqMid.getValue();
    lane.eqHigh = (float)eqHi.getValue();
    lane.hp = (float)hp.getValue();
    lane.lp = (float)lp.getValue();
    lane.drive = (float)drive.getValue();
    lane.crush = (float)crush.getValue();
    lane.transient = (float)trans.getValue();
    lane.ott = (float)ott.getValue();
    lane.chopStart = (float)chop0.getValue();
    lane.chopEnd = (float)chop1.getValue();

    smother::Sleeve *sv = nullptr;
    if (proc.selectedAll >= 0 && proc.selectedAll < p.allCount)
        sv = &p.allSleeves[(size_t)proc.selectedAll];
    else if (proc.selectedSleeve >= 0 && proc.selectedSleeve < lane.sleeveCount)
        sv = &lane.sleeves[(size_t)proc.selectedSleeve];
    if (sv)
    {
        if (typeBox.getSelectedItemIndex() >= 0)
            sv->type = (smother::SleeveType)typeBox.getSelectedItemIndex();
        sv->attackMs = (float)att.getValue();
        sv->releaseMs = (float)rel.getValue();
        sv->depth = (float)depth.getValue();
        sv->curve = (float)curve.getValue();
    }
    proc.setPattern(p);
    grid.repaint();
}

void SmotherEditor::file(bool saveFile)
{
    const auto dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                         .getChildFile("CMPLXTY SMOTHER");
    dir.createDirectory();
    chooser = std::make_unique<juce::FileChooser>(saveFile ? "Save preset" : "Load preset", dir, "*.smother");
    const auto flags = saveFile ? (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                                   juce::FileBrowserComponent::warnAboutOverwriting)
                                : (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles);
    chooser->launchAsync(flags, [this, saveFile](const juce::FileChooser &c) {
        auto f = c.getResult();
        if (f == juce::File())
            return;
        if (saveFile)
        {
            if (f.getFileExtension().isEmpty())
                f = f.withFileExtension(".smother");
            juce::MemoryBlock mb;
            proc.getStateInformation(mb);
            f.replaceWithData(mb.getData(), mb.getSize());
        }
        else
        {
            juce::MemoryBlock mb;
            if (f.loadFileAsData(mb))
                proc.setStateInformation(mb.getData(), (int)mb.getSize());
            grid.repaint();
        }
    });
}
