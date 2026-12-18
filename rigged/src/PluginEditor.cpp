#include "PluginEditor.h"
#include "BinaryData.h"
#include "Presets.h"
#include <algorithm>
#include <cmath>

namespace
{
// CMPLXTY Monochrome House Palette (zero color / neon)
inline juce::Colour kBg() { return juce::Colour(0xff0b0b0c); }
inline juce::Colour kSurface() { return juce::Colour(0xff141416); }
inline juce::Colour kSurfaceHi() { return juce::Colour(0xff1c1c20); }
inline juce::Colour kWell() { return juce::Colour(0xff0e0e10); }
inline juce::Colour kBorder() { return juce::Colour(0xff2c2c30); }
inline juce::Colour kBorderHi() { return juce::Colour(0xff5a5a62); }
inline juce::Colour kInk() { return juce::Colour(0xffefeff2); }
inline juce::Colour kMuted() { return juce::Colour(0xff8e8e96); }
inline juce::Colour kDim() { return juce::Colour(0xff4c4c52); }

float linToMeterNorm(float lin)
{
    const float db = 20.f * std::log10(std::max(lin, 1.0e-5f));
    return rigged::clampf((db + 60.f) / 66.f, 0.f, 1.f); // -60 dB .. +6 dB
}
} // namespace

// ----- LookAndFeel -----------------------------------------------------------

RiggedLook::RiggedLook()
{
    face = juce::Typeface::createSystemTypefaceFor(BinaryData::BarlowRegular_ttf,
                                                   BinaryData::BarlowRegular_ttfSize);
    faceB = juce::Typeface::createSystemTypefaceFor(BinaryData::BarlowSemiBold_ttf,
                                                    BinaryData::BarlowSemiBold_ttfSize);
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
    setColour(juce::TextButton::textColourOffId, kInk());
    setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xff34343a));
    setColour(juce::PopupMenu::backgroundColourId, kSurface());
    setColour(juce::PopupMenu::textColourId, kInk());
    setColour(juce::PopupMenu::highlightedBackgroundColourId, juce::Colour(0xff2c2c32));
    setColour(juce::PopupMenu::highlightedTextColourId, juce::Colours::white);
    setColour(juce::ToggleButton::textColourId, kInk());
    setColour(juce::Label::textColourId, kMuted());
    setColour(juce::CaretComponent::caretColourId, kInk());
    setColour(juce::TextEditor::backgroundColourId, kWell());
    setColour(juce::TextEditor::textColourId, kInk());
    setColour(juce::TextEditor::outlineColourId, kBorderHi());
    setColour(juce::FileChooserDialogBox::titleTextColourId, kInk());
}

juce::Font RiggedLook::getLabelFont(juce::Label &)
{
    return juce::Font(juce::FontOptions(faceB).withHeight(10.5f));
}
juce::Font RiggedLook::getComboBoxFont(juce::ComboBox &)
{
    return juce::Font(juce::FontOptions(face).withHeight(12.f));
}
juce::Font RiggedLook::getTextButtonFont(juce::TextButton &, int)
{
    return juce::Font(juce::FontOptions(faceB).withHeight(11.5f));
}

void RiggedLook::drawRotarySlider(juce::Graphics &g, int x, int y, int w, int h, float pos, float start,
                                  float end, juce::Slider &s)
{
    auto b = juce::Rectangle<float>((float)x, (float)y, (float)w, (float)h).reduced(4.f);
    const float radius = std::max(6.f, std::min(b.getWidth(), b.getHeight()) * 0.5f);
    const auto c = b.getCentre();
    const bool enabled = s.isEnabled();

    // Subtle dark knob cap
    g.setColour(kWell());
    g.fillEllipse(c.x - radius + 2.f, c.y - radius + 2.f, 2.f * (radius - 2.f), 2.f * (radius - 2.f));
    g.setColour(kBorder());
    g.drawEllipse(c.x - radius + 2.f, c.y - radius + 2.f, 2.f * (radius - 2.f), 2.f * (radius - 2.f), 1.f);

    // Track arc
    juce::Path track;
    track.addCentredArc(c.x, c.y, radius - 1.f, radius - 1.f, 0.f, start, end, true);
    g.setColour(juce::Colour(0xff2e2e34));
    g.strokePath(track, juce::PathStrokeType(2.f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Active value arc
    const float angle = start + pos * (end - start);
    juce::Path arc;
    arc.addCentredArc(c.x, c.y, radius - 1.f, radius - 1.f, 0.f, start, angle, true);
    g.setColour(enabled ? kInk() : kDim());
    g.strokePath(arc, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Pointer line
    g.setColour(enabled ? juce::Colours::white : kDim());
    g.drawLine(c.x + std::sin(angle) * radius * 0.36f, c.y - std::cos(angle) * radius * 0.36f,
               c.x + std::sin(angle) * radius * 0.78f, c.y - std::cos(angle) * radius * 0.78f, 2.f);
}

void RiggedLook::drawLinearSlider(juce::Graphics &g, int x, int y, int w, int h, float sliderPos, float, float,
                                  juce::Slider::SliderStyle, juce::Slider &)
{
    const float cy = (float)y + (float)h * 0.5f;
    g.setColour(kBorder());
    g.fillRoundedRectangle((float)x, cy - 2.f, (float)w, 4.f, 2.f);
    g.setColour(kInk());
    g.fillRoundedRectangle((float)x, cy - 2.f, std::max(0.f, sliderPos - (float)x), 4.f, 2.f);
    g.setColour(juce::Colours::white);
    g.fillEllipse(sliderPos - 5.f, cy - 5.f, 10.f, 10.f);
}

void RiggedLook::drawToggleButton(juce::Graphics &g, juce::ToggleButton &b, bool over, bool down)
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

    g.setColour(on ? kBg() : kMuted());
    g.setFont(juce::Font(juce::FontOptions(faceB).withHeight(10.5f)));
    g.drawText(b.getButtonText(), r, juce::Justification::centred);
}

void RiggedLook::drawButtonBackground(juce::Graphics &g, juce::Button &b, const juce::Colour &, bool over,
                                      bool down)
{
    auto r = b.getLocalBounds().toFloat().reduced(0.5f);
    g.setColour(down ? juce::Colour(0xff303036) : (over ? juce::Colour(0xff24242a) : kSurfaceHi()));
    g.fillRoundedRectangle(r, 3.f);
    g.setColour(over ? kBorderHi() : kBorder());
    g.drawRoundedRectangle(r, 3.f, 1.f);
}

void RiggedLook::drawComboBox(juce::Graphics &g, int w, int h, bool, int, int, int, int, juce::ComboBox &)
{
    auto r = juce::Rectangle<float>(0.5f, 0.5f, (float)w - 1.f, (float)h - 1.f);
    g.setColour(kWell());
    g.fillRoundedRectangle(r, 3.f);
    g.setColour(kBorder());
    g.drawRoundedRectangle(r, 3.f, 1.f);

    // Minimal monochrome chevron
    const float cx = (float)w - 11.f, cy = (float)h * 0.5f;
    juce::Path arrow;
    arrow.startNewSubPath(cx - 3.5f, cy - 1.5f);
    arrow.lineTo(cx, cy + 2.f);
    arrow.lineTo(cx + 3.5f, cy - 1.5f);
    g.setColour(kMuted());
    g.strokePath(arrow, juce::PathStrokeType(1.3f));
}

// ----- DiceView (monochrome wireframe cube) ----------------------------------

DiceView::DiceView() { startTimerHz(30); }

void DiceView::kick()
{
    spin = 0.55f;
    pip = 1 + (pip * 7 + 3) % 6;
}

void DiceView::setReduce(bool r)
{
    reduce = r;
    if (reduce)
        speed = 0.f;
}

void DiceView::timerCallback()
{
    if (reduce)
        return;
    speed = 0.015f + spin;
    spin *= 0.93f;
    if (spin < 0.002f)
        spin = 0.f;
    angle += speed;
    if (angle > juce::MathConstants<float>::twoPi)
        angle -= juce::MathConstants<float>::twoPi;
    if (spin > 0.05f && (((int)(angle * 8) & 3) == 0))
        pip = 1 + (int)(std::fmod(angle * 13.7f, 6.f));
    repaint();
}

void DiceView::paint(juce::Graphics &g)
{
    auto b = getLocalBounds().toFloat().reduced(3.f);
    const auto c = b.getCentre();
    const float s = std::min(b.getWidth(), b.getHeight()) * 0.38f;
    const float ca = std::cos(angle), sa = std::sin(angle);
    auto rot = [&](float x, float y, float z) {
        const float x1 = x * ca - z * sa;
        const float z1 = x * sa + z * ca;
        const float y1 = y * 0.92f - z1 * 0.22f;
        return juce::Point<float>(c.x + x1 * s, c.y + y1 * s);
    };
    const juce::Point<float> v[8] = {
        rot(-1, -1, -1), rot(1, -1, -1), rot(1, 1, -1), rot(-1, 1, -1),
        rot(-1, -1, 1),  rot(1, -1, 1),  rot(1, 1, 1),  rot(-1, 1, 1)
    };
    const int e[12][2] = { { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 4, 5 }, { 5, 6 },
                           { 6, 7 }, { 7, 4 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
    g.setColour(kBorderHi());
    for (int i = 0; i < 4; ++i)
        g.drawLine(v[e[i][0]].x, v[e[i][0]].y, v[e[i][1]].x, v[e[i][1]].y, 1.f);
    g.setColour(kInk());
    for (int i = 4; i < 12; ++i)
        g.drawLine(v[e[i][0]].x, v[e[i][0]].y, v[e[i][1]].x, v[e[i][1]].y, 1.3f);
}

// ----- StereoMeterView -------------------------------------------------------

StereoMeterView::StereoMeterView(juce::String t, bool showGrBar, RiggedLook &l)
    : title(std::move(t)), showGr(showGrBar), look(l)
{
}

void StereoMeterView::setLevels(float pkL, float pkR, float rL, float rR, float grDb, bool ceilingOn)
{
    peakL = pkL;
    peakR = pkR;
    rmsL = rL;
    rmsR = rR;
    gr = grDb;
    ceiling = ceilingOn;
    repaint();
}

void StereoMeterView::paint(juce::Graphics &g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour(kSurface());
    g.fillRoundedRectangle(r, 4.f);
    g.setColour(kBorder());
    g.drawRoundedRectangle(r.reduced(0.5f), 4.f, 1.f);

    auto inner = r.reduced(6.f, 5.f);
    auto top = inner.removeFromTop(14.f);
    g.setColour(kMuted());
    g.setFont(juce::Font(juce::FontOptions(look.bold()).withHeight(10.f)));
    g.drawText(title, top, juce::Justification::centred);

    inner.removeFromTop(3.f);
    auto bottom = inner.removeFromBottom(12.f);

    const int cols = showGr ? 3 : 2;
    const float gap = 4.f;
    const float barW = (inner.getWidth() - gap * float(cols - 1)) / float(cols);

    auto drawLevelBar = [&](float x, float pk, float rm, const char *lbl) {
        juce::Rectangle<float> bar(x, inner.getY(), barW, inner.getHeight());
        g.setColour(kWell());
        g.fillRoundedRectangle(bar, 2.f);

        const float pkN = linToMeterNorm(pk);
        const float rmN = linToMeterNorm(rm);
        const float pkH = bar.getHeight() * pkN;
        const float rmH = bar.getHeight() * rmN;

        // RMS body (silver)
        g.setColour(juce::Colour(0xff6a6a72));
        g.fillRoundedRectangle(bar.getX(), bar.getBottom() - rmH, barW, rmH, 1.5f);

        // Peak cap (crisp white)
        if (pkH > 1.f)
        {
            g.setColour(kInk());
            g.fillRect(bar.getX(), bar.getBottom() - pkH, barW, std::max(2.f, pkH - rmH));
        }

        // -1 dBTP ceiling tick mark
        if (ceiling)
        {
            const float ceilNorm = (-1.f + 60.f) / 66.f;
            const float cy = bar.getBottom() - bar.getHeight() * ceilNorm;
            g.setColour(juce::Colours::white);
            g.fillRect(bar.getX() - 1.f, cy, barW + 2.f, 1.5f);
        }

        g.setColour(kDim());
        g.setFont(juce::Font(juce::FontOptions(look.regular()).withHeight(9.5f)));
        g.drawText(lbl, juce::Rectangle<float>(x, bottom.getY(), barW, bottom.getHeight()),
                   juce::Justification::centred);
    };

    drawLevelBar(inner.getX(), peakL, rmsL, "L");
    drawLevelBar(inner.getX() + barW + gap, peakR, rmsR, "R");

    if (showGr)
    {
        const float x = inner.getX() + 2.f * (barW + gap);
        juce::Rectangle<float> bar(x, inner.getY(), barW, inner.getHeight());
        g.setColour(kWell());
        g.fillRoundedRectangle(bar, 2.f);
        const float grN = rigged::clampf(gr / 18.f, 0.f, 1.f);
        if (grN > 0.005f)
        {
            g.setColour(kInk());
            g.fillRoundedRectangle(bar.getX(), bar.getY(), barW, bar.getHeight() * grN, 1.5f);
        }
        g.setColour(kDim());
        g.setFont(juce::Font(juce::FontOptions(look.regular()).withHeight(9.5f)));
        g.drawText("GR", juce::Rectangle<float>(x, bottom.getY(), barW, bottom.getHeight()),
                   juce::Justification::centred);
    }
}

// ----- ScopeView -------------------------------------------------------------

ScopeView::ScopeView(RiggedLook &l) : look(l) {}

void ScopeView::update(const std::array<float, rigged::Engine::kScopeSize> &dry,
                       const std::array<float, rigged::Engine::kScopeSize> &wet,
                       const juce::String &chainText, const juce::String &statsText)
{
    dryBuf = dry;
    wetBuf = wet;
    chain = chainText;
    stats = statsText;
    repaint();
}

void ScopeView::paint(juce::Graphics &g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour(kSurface());
    g.fillRoundedRectangle(r, 4.f);
    g.setColour(kBorder());
    g.drawRoundedRectangle(r.reduced(0.5f), 4.f, 1.f);

    auto inner = r.reduced(10.f, 6.f);
    auto topBar = inner.removeFromTop(16.f);

    g.setColour(kMuted());
    g.setFont(juce::Font(juce::FontOptions(look.bold()).withHeight(10.5f)));
    g.drawText(chain, topBar.removeFromLeft(topBar.getWidth() * 0.56f), juce::Justification::centredLeft, true);

    g.setColour(kInk());
    g.setFont(juce::Font(juce::FontOptions(look.regular()).withHeight(10.5f)));
    g.drawText(stats, topBar, juce::Justification::centredRight, true);

    inner.removeFromTop(3.f);
    g.setColour(kWell());
    g.fillRoundedRectangle(inner, 3.f);

    // Subtle hairline grid (-6 dB, 0, +6 dB)
    const float midY = inner.getCentreY();
    const float ampH = inner.getHeight() * 0.44f;
    g.setColour(juce::Colour(0xff1e1e22));
    g.drawHorizontalLine((int)std::round(midY), inner.getX() + 4.f, inner.getRight() - 4.f);
    g.drawHorizontalLine((int)std::round(midY - ampH * 0.5f), inner.getX() + 4.f, inner.getRight() - 4.f);
    g.drawHorizontalLine((int)std::round(midY + ampH * 0.5f), inner.getX() + 4.f, inner.getRight() - 4.f);

    // Dual-trace waveform (dry muted, wet crisp white)
    constexpr int N = rigged::Engine::kScopeSize;
    const float x0 = inner.getX() + 4.f;
    const float w = inner.getWidth() - 8.f;
    juce::Path dryPath, wetPath;
    for (int i = 0; i < N; ++i)
    {
        const float px = x0 + (float(i) / float(N - 1)) * w;
        const float yd = midY - rigged::clampf(dryBuf[(size_t)i], -1.f, 1.f) * ampH;
        const float yw = midY - rigged::clampf(wetBuf[(size_t)i], -1.f, 1.f) * ampH;
        if (i == 0)
        {
            dryPath.startNewSubPath(px, yd);
            wetPath.startNewSubPath(px, yw);
        }
        else
        {
            dryPath.lineTo(px, yd);
            wetPath.lineTo(px, yw);
        }
    }
    g.setColour(juce::Colour(0xff42424a));
    g.strokePath(dryPath, juce::PathStrokeType(1.1f));
    g.setColour(kInk());
    g.strokePath(wetPath, juce::PathStrokeType(1.5f));
}

// ----- ModulePanel -----------------------------------------------------------

ModulePanel::ModulePanel(int fx, RiggedProcessor &p, RiggedLook &l) : fxIndex(fx), proc(p), look(l)
{
    setLookAndFeel(&look);
    addAndMakeVisible(on);
    addAndMakeVisible(lock);
    on.setButtonText("ON");
    lock.setButtonText("LOCK");
    bAtt.push_back(std::make_unique<BA>(proc.state, rigged::definitions[(size_t)rigged::enableOf(fx)].id, on));
    bAtt.push_back(std::make_unique<BA>(proc.state, rigged::definitions[(size_t)rigged::lockOf(fx)].id, lock));
    on.onClick = [this] { updateDim(); repaint(); };

    const int first = rigged::fxFirst[fx];
    const int count = rigged::fxCountParams[fx];
    for (int k = 2; k < count; ++k)
    {
        const int idx = first + k;
        const auto &d = rigged::definitions[(size_t)idx];
        if (d.kind == rigged::Kind::Choice)
        {
            auto cb = std::make_unique<juce::ComboBox>();
            for (int c = 0; c < d.choices; ++c)
                cb->addItem(d.labels[c], c + 1);
            addAndMakeVisible(*cb);
            cAtt.push_back(std::make_unique<CA>(proc.state, d.id, *cb));
            boxes.push_back(std::move(cb));
        }
        else
        {
            auto sl = std::make_unique<juce::Slider>(juce::Slider::RotaryHorizontalVerticalDrag,
                                                     juce::Slider::TextBoxBelow);
            sl->setTextBoxStyle(juce::Slider::TextBoxBelow, false, 58, 15);
            addAndMakeVisible(*sl);
            sAtt.push_back(std::make_unique<SA>(proc.state, d.id, *sl));
            knobs.push_back(std::move(sl));

            auto lb = std::make_unique<juce::Label>("", d.name);
            lb->setJustificationType(juce::Justification::centred);
            // Compact label text (strip module prefix if redundant)
            juce::String shortName(d.name);
            juce::String prefix = juce::String(rigged::fxNames[fx]) + " ";
            if (shortName.startsWithIgnoreCase(prefix))
                shortName = shortName.substring(prefix.length());
            lb->setText(shortName, juce::dontSendNotification);
            addAndMakeVisible(*lb);
            labels.push_back(std::move(lb));
        }
    }
    updateDim();
}

void ModulePanel::updateDim()
{
    const bool active = on.getToggleState();
    const float a = active ? 1.f : 0.42f;
    for (auto &k : knobs)
        k->setAlpha(a);
    for (auto &lb : labels)
        lb->setAlpha(a);
    for (auto &cb : boxes)
        cb->setAlpha(a);
}

void ModulePanel::paint(juce::Graphics &g)
{
    auto r = getLocalBounds().toFloat();
    const bool active = on.getToggleState();
    g.setColour(active ? kSurface() : juce::Colour(0xff101012));
    g.fillRoundedRectangle(r, 4.f);

    g.setColour(highlight ? juce::Colours::white : (active ? kBorderHi() : kBorder()));
    g.drawRoundedRectangle(r.reduced(0.5f), 4.f, highlight ? 1.6f : 1.f);

    // Top active hairline indicator
    if (active)
    {
        g.setColour(kInk());
        g.fillRect(r.getX() + 4.f, r.getY() + 0.5f, r.getWidth() - 8.f, 1.5f);
    }

    // Header separator
    g.setColour(kBorder());
    g.drawHorizontalLine(30, 8.f, r.getWidth() - 8.f);

    // Slot index + Module Title
    auto hdr = getLocalBounds().removeFromTop(30).reduced(10, 0);
    g.setColour(kDim());
    g.setFont(juce::Font(juce::FontOptions(look.regular()).withHeight(10.5f)));
    const juce::String idxStr = juce::String(slotIndex + 1).paddedLeft('0', 2);
    g.drawText(idxStr, hdr.removeFromLeft(20), juce::Justification::centredLeft);

    g.setColour(active ? kInk() : kMuted());
    g.setFont(juce::Font(juce::FontOptions(look.bold()).withHeight(12.f)));
    juce::String title(rigged::fxNames[fxIndex]);
    if (fxIndex == (int)rigged::Fx::Drive)
        title += " / 8X";
    else if (fxIndex == (int)rigged::Fx::Reverb)
        title += " / FDN";
    else if (fxIndex == (int)rigged::Fx::Width)
        title += " / LR4";
    g.drawText(title, hdr.removeFromLeft(110), juce::Justification::centredLeft);
}

void ModulePanel::resized()
{
    auto r = getLocalBounds();
    auto hdr = r.removeFromTop(30).reduced(8, 5);
    lock.setBounds(hdr.removeFromRight(42));
    hdr.removeFromRight(4);
    on.setBounds(hdr.removeFromRight(34));

    auto body = r.reduced(8, 6);
    if (!boxes.empty())
    {
        auto topRow = body.removeFromTop(24);
        const int bw = topRow.getWidth() / (int)boxes.size();
        for (size_t i = 0; i < boxes.size(); ++i)
            boxes[i]->setBounds(topRow.removeFromLeft(bw).reduced(2, 0));
        body.removeFromTop(4);
    }

    const int nk = (int)knobs.size();
    if (nk > 0)
    {
        const int kw = body.getWidth() / nk;
        for (int i = 0; i < nk; ++i)
        {
            auto col = body.removeFromLeft(kw).reduced(2, 0);
            labels[(size_t)i]->setBounds(col.removeFromTop(14));
            knobs[(size_t)i]->setBounds(col);
        }
    }
}

// ----- RiggedEditor ----------------------------------------------------------

RiggedEditor::RiggedEditor(RiggedProcessor &p)
    : AudioProcessorEditor(&p), proc(p), inMeter("IN", false, look), outMeter("OUT", true, look), scope(look)
{
    setLookAndFeel(&look);

    addAndMakeVisible(dice);
    addAndMakeVisible(inMeter);
    addAndMakeVisible(outMeter);
    addAndMakeVisible(scope);

    // Presets
    presets.setTextWhenNothingSelected("INIT (NEUTRAL)");
    auto names = RiggedProcessor::presetNames();
    for (int i = 0; i < names.size(); ++i)
        presets.addItem(names[i], i + 1);
    presets.onChange = [this] {
        const int id = presets.getSelectedId();
        if (id > 0)
        {
            proc.factory(id - 1);
            layoutModules();
        }
    };
    addAndMakeVisible(presets);

    // Header buttons
    addAndMakeVisible(save);
    addAndMakeVisible(load);
    addAndMakeVisible(undo);
    addAndMakeVisible(redo);
    addAndMakeVisible(roll);
    addAndMakeVisible(bypass);

    save.onClick = [this] { file(true); };
    load.onClick = [this] { file(false); };
    undo.onClick = [this] { proc.undo(); layoutModules(); };
    redo.onClick = [this] { proc.redo(); layoutModules(); };
    roll.onClick = [this] {
        proc.randomize();
        dice.kick();
        layoutModules();
    };

    // Roll Amount slider in header
    amount.setSliderStyle(juce::Slider::LinearHorizontal);
    amount.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    addAndMakeVisible(amount);
    amountL.setText("AMT", juce::dontSendNotification);
    amountL.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(amountL);

    // Master card controls
    for (auto *sl : { &mix, &output })
    {
        sl->setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        sl->setTextBoxStyle(juce::Slider::TextBoxBelow, false, 62, 15);
        addAndMakeVisible(*sl);
    }
    mixL.setText("MIX", juce::dontSendNotification);
    mixL.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(mixL);
    outputL.setText("OUTPUT", juce::dontSendNotification);
    outputL.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(outputL);

    addAndMakeVisible(match);
    addAndMakeVisible(limit);
    addAndMakeVisible(reduce);

    sAtt.push_back(std::make_unique<SA>(proc.state, "amount", amount));
    sAtt.push_back(std::make_unique<SA>(proc.state, "mix", mix));
    sAtt.push_back(std::make_unique<SA>(proc.state, "output", output));
    bAtt.push_back(std::make_unique<BA>(proc.state, "gainmatch", match));
    bAtt.push_back(std::make_unique<BA>(proc.state, "limiter", limit));
    bAtt.push_back(std::make_unique<BA>(proc.state, "bypass", bypass));
    bAtt.push_back(std::make_unique<BA>(proc.state, "reducemotion", reduce));

    for (int i = 0; i < rigged::kFxCount; ++i)
    {
        modules[(size_t)i] = std::make_unique<ModulePanel>(i, proc, look);
        addAndMakeVisible(*modules[(size_t)i]);
    }

    setSize(1060, 700);
    layoutModules();
    startTimerHz(30);
}

RiggedEditor::~RiggedEditor()
{
    stopTimer();
    setLookAndFeel(nullptr);
}

juce::Rectangle<int> RiggedEditor::masterCardBounds() const
{
    const int pad = 14;
    const int gap = 10;
    const int topY = 54 + 10 + 88 + 10; // header + telemetry
    const int gridH = getHeight() - topY - pad;
    const int cardW = (getWidth() - 2 * pad - 3 * gap) / 4;
    const int cardH = (gridH - 2 * gap) / 3;
    return juce::Rectangle<int>(pad + 3 * (cardW + gap), topY + 2 * (cardH + gap), cardW, cardH);
}

void RiggedEditor::paint(juce::Graphics &g)
{
    g.fillAll(kBg());

    // Header bar background
    auto hdr = getLocalBounds().removeFromTop(54);
    g.setColour(kSurface());
    g.fillRect(hdr);
    g.setColour(kBorder());
    g.drawHorizontalLine(54, 0.f, (float)getWidth());

    // Brand & Title
    g.setColour(kMuted());
    g.setFont(juce::Font(juce::FontOptions(look.bold()).withHeight(10.f)));
    g.drawText("CMPLXTY", 16, 8, 90, 12, juce::Justification::centredLeft);

    g.setColour(kInk());
    g.setFont(juce::Font(juce::FontOptions(look.bold()).withHeight(22.f)));
    g.drawText("RIGGED", 16, 20, 110, 26, juce::Justification::centredLeft);

    g.setColour(kBorder());
    g.drawRoundedRectangle(104.f, 26.f, 38.f, 16.f, 3.f, 1.f);
    g.setColour(kMuted());
    g.setFont(juce::Font(juce::FontOptions(look.regular()).withHeight(10.f)));
    g.drawText("1.1.0", 104, 26, 38, 16, juce::Justification::centred);

    // Master Output & Safety card (slot 12)
    auto mc = masterCardBounds().toFloat();
    g.setColour(kSurfaceHi());
    g.fillRoundedRectangle(mc, 4.f);
    g.setColour(kBorderHi());
    g.drawRoundedRectangle(mc.reduced(0.5f), 4.f, 1.f);
    g.setColour(kInk());
    g.fillRect(mc.getX() + 4.f, mc.getY() + 0.5f, mc.getWidth() - 8.f, 1.5f);
    g.setColour(kBorder());
    g.drawHorizontalLine((int)mc.getY() + 30, mc.getX() + 8.f, mc.getRight() - 8.f);

    g.setColour(kInk());
    g.setFont(juce::Font(juce::FontOptions(look.bold()).withHeight(12.f)));
    g.drawText("MASTER / OUTPUT", (int)mc.getX() + 10, (int)mc.getY(), 150, 30, juce::Justification::centredLeft);

    g.setColour(kMuted());
    g.setFont(juce::Font(juce::FontOptions(look.regular()).withHeight(10.f)));
    g.drawText("-1.0 dBTP", (int)mc.getRight() - 70, (int)mc.getY(), 60, 30, juce::Justification::centredRight);
}

void RiggedEditor::resized()
{
    // Header controls (height 54)
    presets.setBounds(156, 13, 196, 28);
    save.setBounds(360, 13, 48, 28);
    load.setBounds(412, 13, 48, 28);
    undo.setBounds(470, 13, 50, 28);
    redo.setBounds(524, 13, 50, 28);

    dice.setBounds(650, 9, 36, 36);
    roll.setBounds(692, 13, 62, 28);
    amountL.setBounds(758, 13, 30, 28);
    amount.setBounds(792, 15, 110, 24);
    bypass.setBounds(getWidth() - 86, 13, 72, 28);

    // Telemetry & Visualizer strip (y = 64..152)
    const int pad = 14;
    const int stripY = 64;
    const int stripH = 88;
    inMeter.setBounds(pad, stripY, 68, stripH);
    outMeter.setBounds(getWidth() - pad - 92, stripY, 92, stripH);
    scope.setBounds(pad + 68 + 10, stripY, getWidth() - 2 * pad - 68 - 92 - 20, stripH);

    // Master card (slot 12)
    auto mc = masterCardBounds();
    auto mBody = mc.withTrimmedTop(30).reduced(10, 8);
    auto btnRow = mBody.removeFromBottom(24);
    const int bw = (btnRow.getWidth() - 8) / 3;
    match.setBounds(btnRow.removeFromLeft(bw));
    btnRow.removeFromLeft(4);
    limit.setBounds(btnRow.removeFromLeft(bw));
    btnRow.removeFromLeft(4);
    reduce.setBounds(btnRow);

    mBody.removeFromBottom(6);
    auto leftCol = mBody.removeFromLeft(mBody.getWidth() / 2).reduced(2, 0);
    auto rightCol = mBody.reduced(2, 0);
    mixL.setBounds(leftCol.removeFromTop(14));
    mix.setBounds(leftCol);
    outputL.setBounds(rightCol.removeFromTop(14));
    output.setBounds(rightCol);

    layoutModules();
}

void RiggedEditor::layoutModules()
{
    const auto s = proc.getSettings();
    const int pad = 14;
    const int gap = 10;
    const int topY = 54 + 10 + 88 + 10;
    const int gridH = getHeight() - topY - pad;
    const int cardW = (getWidth() - 2 * pad - 3 * gap) / 4;
    const int cardH = (gridH - 2 * gap) / 3;

    for (int slot = 0; slot < rigged::kFxCount; ++slot)
    {
        const int fx = s.order[(size_t)slot];
        if (fx < 0 || fx >= rigged::kFxCount)
            continue;
        const int row = slot / 4;
        const int col = slot % 4;
        auto &m = modules[(size_t)fx];
        if (!m) continue;
        m->setSlotIndex(slot);
        m->setBounds(pad + col * (cardW + gap), topY + row * (cardH + gap), cardW, cardH);
        m->updateDim();
    }
}

void RiggedEditor::applyOrder(const std::array<int, rigged::kFxCount> &o)
{
    proc.setOrder(o);
    layoutModules();
}

void RiggedEditor::mouseDown(const juce::MouseEvent &e)
{
    dragFx = -1;
    hoverSlot = -1;
    for (int i = 0; i < rigged::kFxCount; ++i)
    {
        auto *m = modules[(size_t)i].get();
        auto hdr = m->headerBounds().translated(m->getX(), m->getY());
        if (hdr.contains(e.getPosition()))
        {
            dragFx = i;
            break;
        }
    }
}

void RiggedEditor::mouseDrag(const juce::MouseEvent &e)
{
    if (dragFx < 0)
        return;
    const auto s = proc.getSettings();
    hoverSlot = -1;
    for (int slot = 0; slot < rigged::kFxCount; ++slot)
    {
        const int fx = s.order[(size_t)slot];
        auto *m = modules[(size_t)fx].get();
        const bool hit = m->getBounds().contains(e.getPosition());
        m->setDragHighlight(hit && fx != dragFx);
        if (hit)
            hoverSlot = slot;
    }
}

void RiggedEditor::mouseUp(const juce::MouseEvent &)
{
    for (auto &m : modules)
        m->setDragHighlight(false);
    if (dragFx >= 0 && hoverSlot >= 0)
    {
        auto s = proc.getSettings();
        int fromSlot = -1;
        for (int i = 0; i < rigged::kFxCount; ++i)
            if (s.order[(size_t)i] == dragFx)
                fromSlot = i;
        if (fromSlot >= 0 && fromSlot != hoverSlot)
        {
            auto o = s.order;
            const int moved = o[(size_t)fromSlot];
            if (fromSlot < hoverSlot)
            {
                for (int i = fromSlot; i < hoverSlot; ++i)
                    o[(size_t)i] = o[(size_t)i + 1];
            }
            else
            {
                for (int i = fromSlot; i > hoverSlot; --i)
                    o[(size_t)i] = o[(size_t)i - 1];
            }
            o[(size_t)hoverSlot] = moved;
            applyOrder(o);
        }
    }
    dragFx = -1;
    hoverSlot = -1;
}

void RiggedEditor::timerCallback()
{
    const int k = proc.diceKick.load();
    if (k != lastKick)
    {
        lastKick = k;
        dice.kick();
    }
    dice.setReduce(reduce.getToggleState());
    undo.setEnabled(proc.canUndo() > 0);
    redo.setEnabled(proc.canRedo() > 0);

    inMeter.setLevels(proc.inPeakL.load(), proc.inPeakR.load(), proc.inRmsL.load(), proc.inRmsR.load());
    outMeter.setLevels(proc.outPeakL.load(), proc.outPeakR.load(), proc.outRmsL.load(), proc.outRmsR.load(),
                       proc.reduction.load(), limit.getToggleState());

    // Build active signal chain readout
    const auto s = proc.getSettings();
    juce::StringArray activeNames;
    for (int slot = 0; slot < rigged::kFxCount; ++slot)
    {
        const int fx = s.order[(size_t)slot];
        if (fx >= 0 && fx < rigged::kFxCount && s.on(fx))
            activeNames.add(rigged::fxNames[fx]);
    }
    juce::String chain = activeNames.isEmpty() ? "CHAIN: NEUTRAL PASS-THROUGH"
                                               : ("CHAIN: " + activeNames.joinIntoString(" > "));
    if (limit.getToggleState())
        chain += " > TP LIMIT";

    const float mk = proc.makeup.load();
    const float gr = proc.reduction.load();
    const int pdc = proc.getLatencySamples();
    juce::String stats = "MATCH " + juce::String(mk >= 0 ? "+" : "") + juce::String(mk, 1) + " dB   |   TP GR -" +
                         juce::String(gr, 1) + " dB   |   PDC " + juce::String(pdc) + " smp";

    std::array<float, rigged::Engine::kScopeSize> dBuf{}, wBuf{};
    proc.copyScope(dBuf, wBuf);
    scope.update(dBuf, wBuf, chain, stats);

    for (auto &m : modules)
        m->updateDim();
}

void RiggedEditor::file(bool saveMode)
{
    chooser = std::make_unique<juce::FileChooser>(
        saveMode ? "Save RIGGED Preset" : "Load RIGGED Preset",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.rigged");
    const int flags = saveMode ? (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles)
                               : (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles);
    chooser->launchAsync(flags, [this, saveMode](const juce::FileChooser &fc) {
        auto f = fc.getResult();
        if (f == juce::File{})
            return;
        if (saveMode)
        {
            juce::MemoryBlock mb;
            proc.getStateInformation(mb);
            f.replaceWithData(mb.getData(), mb.getSize());
        }
        else
        {
            juce::MemoryBlock mb;
            if (f.loadFileAsData(mb))
            {
                proc.setStateInformation(mb.getData(), (int)mb.getSize());
                layoutModules();
            }
        }
    });
}
