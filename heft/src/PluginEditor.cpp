#include "PluginEditor.h"
#include "BinaryData.h"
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
    return heft::clampf((db + 60.f) / 66.f, 0.f, 1.f); // -60 dB .. +6 dB
}
} // namespace

HeftLook::HeftLook()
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
}

juce::Font HeftLook::getLabelFont(juce::Label &)
{
    return juce::Font(juce::FontOptions(faceB).withHeight(10.5f));
}
juce::Font HeftLook::getComboBoxFont(juce::ComboBox &)
{
    return juce::Font(juce::FontOptions(face).withHeight(12.f));
}
juce::Font HeftLook::getTextButtonFont(juce::TextButton &, int)
{
    return juce::Font(juce::FontOptions(faceB).withHeight(11.f));
}

void HeftLook::drawRotarySlider(juce::Graphics &g, int x, int y, int w, int h, float pos, float start,
                                float end, juce::Slider &s)
{
    auto b = juce::Rectangle<float>((float)x, (float)y, (float)w, (float)h).reduced(5.f);
    const float radius = std::max(8.f, std::min(b.getWidth(), b.getHeight()) * 0.5f);
    const auto c = b.getCentre();
    const bool enabled = s.isEnabled();

    // Obsidian knob well + hairline ring
    g.setColour(kWell());
    g.fillEllipse(c.x - radius + 2.f, c.y - radius + 2.f, 2.f * (radius - 2.f), 2.f * (radius - 2.f));
    g.setColour(kBorder());
    g.drawEllipse(c.x - radius + 2.f, c.y - radius + 2.f, 2.f * (radius - 2.f), 2.f * (radius - 2.f), 1.f);

    // Track arc
    juce::Path track;
    track.addCentredArc(c.x, c.y, radius - 1.f, radius - 1.f, 0.f, start, end, true);
    g.setColour(juce::Colour(0xff2e2e34));
    g.strokePath(track, juce::PathStrokeType(2.f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Active arc
    const float angle = start + pos * (end - start);
    juce::Path arc;
    arc.addCentredArc(c.x, c.y, radius - 1.f, radius - 1.f, 0.f, start, angle, true);
    g.setColour(enabled ? kInk() : kDim());
    g.strokePath(arc, juce::PathStrokeType(2.3f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Crisp pointer line
    g.setColour(enabled ? juce::Colours::white : kDim());
    g.drawLine(c.x + std::sin(angle) * radius * 0.34f, c.y - std::cos(angle) * radius * 0.34f,
               c.x + std::sin(angle) * radius * 0.78f, c.y - std::cos(angle) * radius * 0.78f, 2.f);
}

void HeftLook::drawLinearSlider(juce::Graphics &g, int x, int y, int w, int h, float sliderPos, float, float,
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

void HeftLook::drawToggleButton(juce::Graphics &g, juce::ToggleButton &b, bool over, bool down)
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
    g.setFont(juce::Font(juce::FontOptions(faceB).withHeight(11.f)));
    g.drawText(b.getButtonText(), b.getLocalBounds(), juce::Justification::centred, false);
}

void HeftLook::drawButtonBackground(juce::Graphics &g, juce::Button &b, const juce::Colour &, bool over, bool down)
{
    auto r = b.getLocalBounds().toFloat().reduced(0.5f);
    g.setColour(down ? juce::Colour(0xff2c2c32) : (over ? juce::Colour(0xff24242a) : kSurfaceHi()));
    g.fillRoundedRectangle(r, 3.f);
    g.setColour(over ? kBorderHi() : kBorder());
    g.drawRoundedRectangle(r, 3.f, 1.f);
}

void HeftLook::drawComboBox(juce::Graphics &g, int w, int h, bool, int, int, int, int, juce::ComboBox &)
{
    auto r = juce::Rectangle<float>(0.5f, 0.5f, (float)w - 1.f, (float)h - 1.f);
    g.setColour(kSurfaceHi());
    g.fillRoundedRectangle(r, 3.f);
    g.setColour(kBorder());
    g.drawRoundedRectangle(r, 3.f, 1.f);
    juce::Path p;
    const float cx = (float)w - 13.f, cy = (float)h * 0.5f;
    p.addTriangle(cx - 4.f, cy - 2.f, cx + 4.f, cy - 2.f, cx, cy + 3.f);
    g.setColour(kMuted());
    g.fillPath(p);
}

// ----- HeftEditor ------------------------------------------------------------

HeftEditor::HeftEditor(HeftProcessor &p) : AudioProcessorEditor(&p), proc(p)
{
    setLookAndFeel(&look);
    setWantsKeyboardFocus(false);

    for (int i = 0; i < 19; ++i)
    {
        auto &k = knobs[i];
        k.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        k.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 80, 18);
        k.setWantsKeyboardFocus(false);
        k.setMouseClickGrabsKeyboardFocus(false);
        const auto &d = heft::definitions[i];
        k.setDoubleClickReturnValue(true, d.initial);
        k.setNumDecimalPlacesToDisplay(d.high <= 1.f ? 2 : (d.high > 100.f ? 0 : 1));
        if (std::strlen(d.unit) > 0)
            k.setTextValueSuffix(juce::String(" ") + d.unit);
        addAndMakeVisible(k);

        labels[i].setText(d.name, juce::dontSendNotification);
        labels[i].setJustificationType(juce::Justification::centred);
        labels[i].setColour(juce::Label::textColourId, kMuted());
        addAndMakeVisible(labels[i]);

        attachments.push_back(std::make_unique<SA>(proc.state, d.id, k));
    }

    auto setupToggle = [&](juce::ToggleButton &b, const char *id, std::unique_ptr<BA> &att) {
        b.setWantsKeyboardFocus(false);
        addAndMakeVisible(b);
        att = std::make_unique<BA>(proc.state, id, b);
    };
    setupToggle(autoGainBtn, "autogain", autoGainAtt);
    setupToggle(limiterBtn, "limiter", limiterAtt);
    setupToggle(bypassBtn, "bypass", bypassAtt);

    const juce::StringArray srcNames{"Off", "Envelope", "LFO", "Noise", "Sidechain"};
    const juce::StringArray dstNames{"Slam", "Fuzz", "Wide", "Disperser", "Freq shift", "Transient", "Tight"};
    for (int i = 0; i < 4; ++i)
    {
        juce::String id = "mod" + juce::String(i);
        sources[i].addItemList(srcNames, 1);
        destinations[i].addItemList(dstNames, 1);
        depths[i].setSliderStyle(juce::Slider::LinearHorizontal);
        depths[i].setTextBoxStyle(juce::Slider::TextBoxRight, false, 48, 20);
        depths[i].setDoubleClickReturnValue(true, 0.0);
        addChildComponent(sources[i]);
        addChildComponent(destinations[i]);
        addChildComponent(depths[i]);
        choices.push_back(std::make_unique<CA>(proc.state, id + "src", sources[i]));
        choices.push_back(std::make_unique<CA>(proc.state, id + "dst", destinations[i]));
        attachments.push_back(std::make_unique<SA>(proc.state, id + "amt", depths[i]));
    }

    presets.addItemList(HeftProcessor::presetNames(), 1);
    presets.setTextWhenNothingSelected("Presets");
    presets.onChange = [this] {
        if (presets.getSelectedId() > 0)
            proc.factory(presets.getSelectedId() - 1);
    };
    addAndMakeVisible(presets);

    diceButton.onClick = [this] { proc.dice(); };
    save.onClick = [this] { file(true); };
    load.onClick = [this] { file(false); };
    cover.onClick = [this] { showAdvanced(!advanced); };
    for (auto *b : {&diceButton, &save, &load, &cover})
    {
        b->setWantsKeyboardFocus(false);
        addAndMakeVisible(*b);
    }

    showAdvanced(false);
    startTimerHz(30);
}

HeftEditor::~HeftEditor()
{
    stopTimer();
    setLookAndFeel(nullptr);
}

void HeftEditor::showAdvanced(bool on)
{
    advanced = on;
    cover.setButtonText(on ? "MOD -" : "MOD +");
    for (int i = heft::Rate; i <= heft::Motion; ++i)
    {
        knobs[i].setVisible(on);
        labels[i].setVisible(on);
    }
    for (int i = 0; i < 4; ++i)
    {
        sources[i].setVisible(on);
        destinations[i].setVisible(on);
        depths[i].setVisible(on);
    }
    setSize(1000, on ? 768 : 620);
    resized();
    repaint();
}

void HeftEditor::file(bool saving)
{
    chooser = std::make_unique<juce::FileChooser>(saving ? "Save HEFT preset" : "Load HEFT preset",
                                                  juce::File(), "*.heft");
    chooser->launchAsync(
        saving ? (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles)
               : (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles),
        [this, saving](const juce::FileChooser &c) {
            auto f = c.getResult();
            if (f == juce::File())
                return;
            if (saving)
            {
                juce::MemoryBlock data;
                proc.getStateInformation(data);
                f.replaceWithData(data.getData(), data.getSize());
            }
            else
            {
                juce::MemoryBlock data;
                if (f.loadFileAsData(data))
                    proc.setStateInformation(data.getData(), int(data.getSize()));
            }
        });
}

void HeftEditor::resized()
{
    // Header bar (y = 0..52)
    int rx = getWidth() - 16;
    bypassBtn.setBounds(rx - 74, 13, 74, 26);
    rx -= 82;
    cover.setBounds(rx - 66, 13, 66, 26);
    rx -= 74;
    load.setBounds(rx - 54, 13, 54, 26);
    rx -= 60;
    save.setBounds(rx - 54, 13, 54, 26);
    rx -= 60;
    diceButton.setBounds(rx - 54, 13, 54, 26);
    rx -= 62;
    presets.setBounds(rx - 196, 13, 196, 26);

    // Telemetry strip (y = 62..172)
    inMeterRect = {16, 62, 136, 110};
    scopeRect = {162, 62, 642, 110};
    outMeterRect = {814, 62, 170, 110};

    // Main 4 cards (2x2 grid)
    cardSlam = {16, 184, 540, 204};
    cardPunch = {568, 184, 416, 204};
    cardSpace = {16, 400, 540, 204};
    cardMaster = {568, 400, 416, 204};

    auto placeRow = [&](juce::Rectangle<int> card, std::initializer_list<int> ids) {
        auto inner = card.reduced(12, 10);
        inner.removeFromTop(30); // header inside card
        const int n = (int)ids.size();
        const int cellW = inner.getWidth() / std::max(n, 1);
        int x = inner.getX();
        for (int id : ids)
        {
            juce::Rectangle<int> cell(x, inner.getY(), cellW, inner.getHeight());
            labels[id].setBounds(cell.removeFromTop(18));
            const int knobSize = std::min(cell.getWidth() - 6, 108);
            auto kb = cell.withSizeKeepingCentre(knobSize, std::min(cell.getHeight(), 108));
            knobs[id].setBounds(kb);
            x += cellW;
        }
    };

    placeRow(cardSlam, {heft::Slam, heft::Drive, heft::Threshold, heft::Ratio, heft::Attack, heft::Release});
    placeRow(cardPunch, {heft::Transient, heft::Tight, heft::Fuzz, heft::Tone});
    placeRow(cardSpace, {heft::Wide, heft::Smear, heft::Focus, heft::Shift});

    // Card 4: Master & Ceiling (Mix, Output + Auto-Gain & TP Limit toggles)
    {
        auto inner = cardMaster.reduced(14, 10);
        inner.removeFromTop(30);
        auto leftHalf = inner.removeFromLeft(208);
        const int cw = leftHalf.getWidth() / 2;
        for (int idx = 0; idx < 2; ++idx)
        {
            const int id = idx == 0 ? heft::Mix : heft::Output;
            auto cell = leftHalf.removeFromLeft(cw);
            labels[id].setBounds(cell.removeFromTop(18));
            knobs[id].setBounds(cell.withSizeKeepingCentre(96, 108));
        }
        inner.removeFromLeft(12);
        auto btnArea = inner.reduced(4, 14);
        autoGainBtn.setBounds(btnArea.removeFromTop(34));
        btnArea.removeFromTop(12);
        limiterBtn.setBounds(btnArea.removeFromTop(34));
    }

    // Optional Modulation Drawer (y = 616..752)
    cardMod = {16, 616, 968, 136};
    if (advanced)
    {
        auto inner = cardMod.reduced(14, 8);
        inner.removeFromTop(24);
        auto leftKnobs = inner.removeFromLeft(276);
        const int cw = leftKnobs.getWidth() / 3;
        for (int id : {heft::Rate, heft::EnvTime, heft::Motion})
        {
            auto cell = leftKnobs.removeFromLeft(cw);
            labels[id].setBounds(cell.removeFromTop(16));
            knobs[id].setBounds(cell.withSizeKeepingCentre(78, 76));
        }
        inner.removeFromLeft(16);
        const int colW = inner.getWidth() / 2;
        for (int i = 0; i < 4; ++i)
        {
            const int col = i / 2;
            const int row = i % 2;
            const int rx0 = inner.getX() + col * colW + (col == 1 ? 10 : 0);
            const int ry0 = inner.getY() + 10 + row * 40;
            const int w = colW - 10;
            sources[i].setBounds(rx0, ry0, 96, 26);
            destinations[i].setBounds(rx0 + 102, ry0, 96, 26);
            depths[i].setBounds(rx0 + 204, ry0, w - 204, 26);
        }
    }
}

void HeftEditor::drawCard(juce::Graphics &g, juce::Rectangle<int> area, const juce::String &title,
                          const juce::String &subtitle) const
{
    auto r = area.toFloat().reduced(0.5f);
    g.setColour(kSurface());
    g.fillRoundedRectangle(r, 6.f);
    g.setColour(kBorder());
    g.drawRoundedRectangle(r, 6.f, 1.f);

    g.setColour(kInk());
    g.setFont(juce::Font(juce::FontOptions(look.faceB).withHeight(12.f)));
    g.drawText(title, area.getX() + 14, area.getY() + 10, 220, 16, juce::Justification::left, false);

    if (subtitle.isNotEmpty())
    {
        g.setColour(kDim());
        g.setFont(juce::Font(juce::FontOptions(look.face).withHeight(10.5f)));
        g.drawText(subtitle, area.getX() + 14, area.getY() + 10, area.getWidth() - 28, 16,
                   juce::Justification::right, false);
    }

    g.setColour(juce::Colour(0xff202024));
    g.drawHorizontalLine(area.getY() + 32, (float)area.getX() + 12.f, (float)area.getRight() - 12.f);
}

void HeftEditor::drawMeterColumn(juce::Graphics &g, juce::Rectangle<int> area, float peak, float rms,
                                 const juce::String &label, bool showCeilingTick) const
{
    auto labelArea = area.removeFromBottom(14);
    auto bar = area.reduced(3, 2);

    g.setColour(kWell());
    g.fillRoundedRectangle(bar.toFloat(), 2.f);
    g.setColour(kBorder());
    g.drawRoundedRectangle(bar.toFloat(), 2.f, 0.8f);

    const float rmsN = linToMeterNorm(rms);
    const float pkN = linToMeterNorm(peak);
    const int rmsH = (int)std::round(rmsN * (float)bar.getHeight());
    const int pkY = bar.getBottom() - (int)std::round(pkN * (float)bar.getHeight());

    if (rmsH > 0)
    {
        g.setColour(juce::Colour(0xff6a6a72));
        g.fillRect(bar.getX() + 1, bar.getBottom() - rmsH, bar.getWidth() - 2, rmsH);
    }
    if (pkN > 0.005f)
    {
        g.setColour(kInk());
        g.fillRect(bar.getX() + 1, std::clamp(pkY, bar.getY(), bar.getBottom() - 2), bar.getWidth() - 2, 2);
    }
    if (showCeilingTick)
    {
        // -1.0 dBTP tick mark
        const float tickN = (-1.f + 60.f) / 66.f;
        const int ty = bar.getBottom() - (int)std::round(tickN * (float)bar.getHeight());
        g.setColour(kMuted());
        g.drawHorizontalLine(ty, (float)bar.getX() - 2.f, (float)bar.getRight() + 2.f);
    }

    g.setColour(kMuted());
    g.setFont(juce::Font(juce::FontOptions(look.faceB).withHeight(9.5f)));
    g.drawText(label, labelArea, juce::Justification::centred, false);
}

void HeftEditor::drawGrColumn(juce::Graphics &g, juce::Rectangle<int> area, float grDb) const
{
    auto labelArea = area.removeFromBottom(14);
    auto bar = area.reduced(3, 2);

    g.setColour(kWell());
    g.fillRoundedRectangle(bar.toFloat(), 2.f);
    g.setColour(kBorder());
    g.drawRoundedRectangle(bar.toFloat(), 2.f, 0.8f);

    const float grN = heft::clampf(grDb / 18.f, 0.f, 1.f);
    const int grH = (int)std::round(grN * (float)bar.getHeight());
    if (grH > 0)
    {
        g.setColour(kInk());
        g.fillRect(bar.getX() + 1, bar.getY() + 1, bar.getWidth() - 2, grH);
    }

    g.setColour(kMuted());
    g.setFont(juce::Font(juce::FontOptions(look.faceB).withHeight(9.5f)));
    g.drawText("GR", labelArea, juce::Justification::centred, false);
}

void HeftEditor::drawScope(juce::Graphics &g, juce::Rectangle<int> area) const
{
    auto r = area.toFloat().reduced(0.5f);
    g.setColour(kSurface());
    g.fillRoundedRectangle(r, 6.f);
    g.setColour(kBorder());
    g.drawRoundedRectangle(r, 6.f, 1.f);

    auto plot = area.reduced(10, 22).withTrimmedTop(4);
    g.setColour(kWell());
    g.fillRoundedRectangle(plot.toFloat(), 4.f);
    g.setColour(juce::Colour(0xff202024));
    const float midY = plot.getCentreY();
    g.drawHorizontalLine((int)midY, (float)plot.getX() + 2.f, (float)plot.getRight() - 2.f);

    // Header inside scope
    g.setColour(kMuted());
    g.setFont(juce::Font(juce::FontOptions(look.faceB).withHeight(10.5f)));
    g.drawText("DUAL-TRACE SCOPE", area.getX() + 12, area.getY() + 6, 150, 14, juce::Justification::left, false);

    const juce::String telem =
        "8x OS  |  PDC " + juce::String(proc.getLatencySamples()) + " smp  |  MATCH " +
        juce::String(dispMakeupDb >= 0.f ? "+" : "") + juce::String(dispMakeupDb, 1) +
        " dB  |  GR " + juce::String(dispGrDb, 1) + " dB";
    g.setColour(kDim());
    g.setFont(juce::Font(juce::FontOptions(look.face).withHeight(10.5f)));
    g.drawText(telem, area.getX() + 170, area.getY() + 6, area.getWidth() - 182, 14,
               juce::Justification::right, false);

    // Dry & Wet traces
    constexpr int N = heft::Engine::kScopeSize;
    juce::Path dryPath, wetPath;
    const float halfH = (float)plot.getHeight() * 0.44f;
    for (int i = 0; i < N; ++i)
    {
        const float x = (float)plot.getX() + (float)i / (float)(N - 1) * (float)plot.getWidth();
        const float yDry = midY - heft::clampf(scopeDry[(size_t)i], -1.f, 1.f) * halfH;
        const float yWet = midY - heft::clampf(scopeOut[(size_t)i], -1.f, 1.f) * halfH;
        if (i == 0)
        {
            dryPath.startNewSubPath(x, yDry);
            wetPath.startNewSubPath(x, yWet);
        }
        else
        {
            dryPath.lineTo(x, yDry);
            wetPath.lineTo(x, yWet);
        }
    }
    g.setColour(kDim());
    g.strokePath(dryPath, juce::PathStrokeType(1.f));
    g.setColour(kInk());
    g.strokePath(wetPath, juce::PathStrokeType(1.6f));
}

void HeftEditor::paint(juce::Graphics &g)
{
    g.fillAll(kBg());

    // Header bar
    g.setColour(kSurface());
    g.fillRect(0, 0, getWidth(), 52);
    g.setColour(kBorder());
    g.drawHorizontalLine(52, 0.f, (float)getWidth());

    g.setColour(kMuted());
    g.setFont(juce::Font(juce::FontOptions(look.faceB).withHeight(10.5f)));
    g.drawText("CMPLXTY", 18, 9, 80, 12, juce::Justification::left, false);

    g.setColour(kInk());
    g.setFont(juce::Font(juce::FontOptions(look.faceB).withHeight(21.f)));
    g.drawText("HEFT", 18, 21, 90, 24, juce::Justification::left, false);

    // Version pill badge
    juce::Rectangle<float> badge(92.f, 23.f, 44.f, 18.f);
    g.setColour(kSurfaceHi());
    g.fillRoundedRectangle(badge, 3.f);
    g.setColour(kBorder());
    g.drawRoundedRectangle(badge, 3.f, 1.f);
    g.setColour(kMuted());
    g.setFont(juce::Font(juce::FontOptions(look.faceB).withHeight(10.f)));
    g.drawText("1.1.0", badge.toNearestInt(), juce::Justification::centred, false);

    // IN meter card
    {
        auto r = inMeterRect.toFloat().reduced(0.5f);
        g.setColour(kSurface());
        g.fillRoundedRectangle(r, 6.f);
        g.setColour(kBorder());
        g.drawRoundedRectangle(r, 6.f, 1.f);
        g.setColour(kMuted());
        g.setFont(juce::Font(juce::FontOptions(look.faceB).withHeight(10.5f)));
        g.drawText("IN", inMeterRect.getX() + 10, inMeterRect.getY() + 6, 40, 14, juce::Justification::left, false);
        const float inDb = heft::gainToDb(std::max(dispInPeakL, dispInPeakR));
        g.setColour(kDim());
        g.setFont(juce::Font(juce::FontOptions(look.face).withHeight(10.f)));
        g.drawText(inDb <= -59.f ? "-inf" : juce::String(inDb, 1) + " dB",
                   inMeterRect.getX() + 40, inMeterRect.getY() + 6, inMeterRect.getWidth() - 50, 14,
                   juce::Justification::right, false);

        auto mArea = inMeterRect.reduced(16, 22).withTrimmedTop(2);
        const int cw = mArea.getWidth() / 2;
        drawMeterColumn(g, mArea.removeFromLeft(cw), dispInPeakL, dispInRmsL, "L", true);
        drawMeterColumn(g, mArea, dispInPeakR, dispInRmsR, "R", true);
    }

    // Scope card
    drawScope(g, scopeRect);

    // OUT + GR meter card
    {
        auto r = outMeterRect.toFloat().reduced(0.5f);
        g.setColour(kSurface());
        g.fillRoundedRectangle(r, 6.f);
        g.setColour(kBorder());
        g.drawRoundedRectangle(r, 6.f, 1.f);
        g.setColour(kMuted());
        g.setFont(juce::Font(juce::FontOptions(look.faceB).withHeight(10.5f)));
        g.drawText("OUT", outMeterRect.getX() + 10, outMeterRect.getY() + 6, 40, 14, juce::Justification::left, false);
        const float outDb = heft::gainToDb(std::max(dispOutPeakL, dispOutPeakR));
        g.setColour(kDim());
        g.setFont(juce::Font(juce::FontOptions(look.face).withHeight(10.f)));
        g.drawText(outDb <= -59.f ? "-inf" : juce::String(outDb, 1) + " dB",
                   outMeterRect.getX() + 48, outMeterRect.getY() + 6, outMeterRect.getWidth() - 58, 14,
                   juce::Justification::right, false);

        auto mArea = outMeterRect.reduced(14, 22).withTrimmedTop(2);
        const int cw = mArea.getWidth() / 3;
        drawMeterColumn(g, mArea.removeFromLeft(cw), dispOutPeakL, dispOutRmsL, "L", true);
        drawMeterColumn(g, mArea.removeFromLeft(cw), dispOutPeakR, dispOutRmsR, "R", true);
        drawGrColumn(g, mArea, dispGrDb);
    }

    // 4 main control cards
    drawCard(g, cardSlam, "WEIGHT & SLAM", "8x MIN-PHASE OS  |  BUS COMP");
    drawCard(g, cardPunch, "PUNCH & GRIT", "TRANSIENT  |  TAIL GATE  |  FUZZ");
    drawCard(g, cardSpace, "SPACE & PHASE", "LR4 150 Hz BASS-MONO  |  HILBERT");
    drawCard(g, cardMaster, "MASTER & CEILING", "WET-ONLY OUT  |  8x TP LIMIT");

    // Subtle signal chain footer inside Master card
    g.setColour(kDim());
    g.setFont(juce::Font(juce::FontOptions(look.face).withHeight(10.f)));
    g.drawText("SLAM 8x  ->  HILBERT  ->  LR4 WIDE  ->  TP",
               cardMaster.getX() + 216, cardMaster.getBottom() - 28, 188, 16,
               juce::Justification::centred, false);

    if (advanced)
        drawCard(g, cardMod, "MODULATION MATRIX", "ENVELOPE  |  LFO  |  NOISE  |  SIDECHAIN");
}

void HeftEditor::timerCallback()
{
    dispInPeakL = proc.inPeakL.load();
    dispInPeakR = proc.inPeakR.load();
    dispInRmsL = proc.inRmsL.load();
    dispInRmsR = proc.inRmsR.load();
    dispOutPeakL = proc.outPeakL.load();
    dispOutPeakR = proc.outPeakR.load();
    dispOutRmsL = proc.outRmsL.load();
    dispOutRmsR = proc.outRmsR.load();
    dispGrDb = proc.reduction.load();
    dispMakeupDb = proc.makeup.load();
    proc.copyScope(scopeDry, scopeOut);
    repaint(inMeterRect.getUnion(scopeRect).getUnion(outMeterRect));
}
