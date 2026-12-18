#include "PluginEditor.h"
#include "BinaryData.h"
#include <algorithm>
#include <cmath>

namespace
{
// CMPLXTY Monochrome Obsidian/Silver House Palette (matches RIGGED/HEFT/SMOTHER 1.1.0)
inline juce::Colour kBg()        { return juce::Colour (0xff0b0b0c); }
inline juce::Colour kSurface()   { return juce::Colour (0xff141416); }
inline juce::Colour kSurfaceHi() { return juce::Colour (0xff1c1c20); }
inline juce::Colour kWell()      { return juce::Colour (0xff0e0e10); }
inline juce::Colour kBorder()    { return juce::Colour (0xff2c2c30); }
inline juce::Colour kBorderHi()  { return juce::Colour (0xff5a5a62); }
inline juce::Colour kInk()       { return juce::Colour (0xffefeff2); }
inline juce::Colour kMuted()     { return juce::Colour (0xff8e8e96); }
inline juce::Colour kDim()       { return juce::Colour (0xff4c4c52); }

constexpr int kHeaderH = 46;
constexpr int kTelemH  = 114;
constexpr int kFooterH = 24;

using gcui::uiFont;

float linToMeterNorm (float lin)
{
    const float db = 20.0f * std::log10 (std::max (lin, 1.0e-5f));
    return juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 66.0f); // -60 .. +6 dBFS
}

float textWidth (const juce::Font& f, const juce::String& s)
{
    juce::GlyphArrangement ga; ga.addLineOfText (f, s, 0.0f, 0.0f);
    return ga.getBoundingBox (0, -1, true).getWidth();
}

juce::juce_wchar drawMenuText (juce::Graphics& g, juce::Rectangle<int> r, const juce::String& text, const juce::Font& font)
{
    const int amp = text.indexOfChar ('&');
    g.setFont (font);
    if (amp < 0 || amp >= text.length() - 1) { g.drawText (text, r, juce::Justification::centredLeft, false); return 0; }
    const auto pre = text.substring (0, amp), key = text.substring (amp + 1, amp + 2), post = text.substring (amp + 2);
    const float wPre = textWidth (font, pre), wKey = textWidth (font, key);
    const float x = (float) r.getX(), cy = (float) r.getCentreY();
    g.drawText (pre, juce::Rectangle<float> (x, (float) r.getY(), wPre + 2, (float) r.getHeight()), juce::Justification::centredLeft, false);
    g.drawText (key, juce::Rectangle<float> (x + wPre, (float) r.getY(), wKey + 2, (float) r.getHeight()), juce::Justification::centredLeft, false);
    const float uy = cy + font.getHeight() * 0.5f - 1.0f;
    g.fillRect (x + wPre, uy, wKey, 1.0f);
    g.drawText (post, juce::Rectangle<float> (x + wPre + wKey, (float) r.getY(), (float) r.getWidth() - wPre - wKey, (float) r.getHeight()), juce::Justification::centredLeft, false);
    return juce::CharacterFunctions::toLowerCase (key[0]);
}
juce::juce_wchar shortcutOf (const juce::String& text)
{
    const int amp = text.indexOfChar ('&');
    return (amp >= 0 && amp < text.length() - 1) ? juce::CharacterFunctions::toLowerCase (text[amp + 1]) : 0;
}
juce::String stripAmp (const juce::String& t) { return t.replace ("&", ""); }
} // namespace

namespace gcui
{
juce::Typeface::Ptr uiTypeface (bool bold)
{
    static const juce::Typeface::Ptr regular = juce::Typeface::createSystemTypefaceFor (BinaryData::BarlowRegular_ttf, (size_t) BinaryData::BarlowRegular_ttfSize);
    static const juce::Typeface::Ptr semi    = juce::Typeface::createSystemTypefaceFor (BinaryData::BarlowSemiBold_ttf, (size_t) BinaryData::BarlowSemiBold_ttfSize);
    return bold ? semi : regular;
}

PopupOverlay::PopupOverlay() { setWantsKeyboardFocus (false); setMouseClickGrabsKeyboardFocus (false); setVisible (false); setInterceptsMouseClicks (true, true); }

void PopupOverlay::show (juce::Point<int> where, std::vector<Item> newItems)
{
    items = std::move (newItems);
    const auto f = uiFont (12.5f);
    float w = 160.0f;
    for (auto& it : items) w = juce::jmax (w, textWidth (f, stripAmp (it.text.upToFirstOccurrenceOf ("\t", false, false))) + textWidth (uiFont (10.5f), it.text.fromFirstOccurrenceOf ("\t", false, false)) + 52.0f);
    const int h = (int) items.size() * 24 + 8 + (int) std::count_if (items.begin(), items.end(), [] (const Item& i) { return i.separatorAbove; }) * 6;
    panel = { where.x, where.y, (int) w, h };
    panel.setPosition (juce::jlimit (4, juce::jmax (4, getWidth() - panel.getWidth() - 4), panel.getX()),
                       juce::jlimit (4, juce::jmax (4, getHeight() - panel.getHeight() - 4), panel.getY()));
    hover = -1; open = true;
    setVisible (true); toFront (false);
    hostkeys::remember (*this);
    setWantsKeyboardFocus (true); grabKeyboardFocus();
    repaint();
}

void PopupOverlay::dismiss()
{
    const bool wasOpen = open;
    open = false; setWantsKeyboardFocus (false); giveAwayKeyboardFocus(); setVisible (false);
    if (wasOpen) hostkeys::release (*this);
}

juce::Rectangle<int> PopupOverlay::rowBounds (int i) const
{
    int y = panel.getY() + 4;
    for (int k = 0; k <= i; ++k)
    {
        if (items[(size_t) k].separatorAbove) y += 6;
        if (k == i) return { panel.getX() + 2, y, panel.getWidth() - 4, 24 };
        y += 24;
    }
    return {};
}

int PopupOverlay::itemAt (juce::Point<int> p) const
{
    for (size_t i = 0; i < items.size(); ++i)
        if (rowBounds ((int) i).contains (p)) return (int) i;
    return -1;
}

void PopupOverlay::trigger (int i)
{
    if (i < 0 || i >= (int) items.size() || ! items[(size_t) i].enabled) return;
    auto fn = items[(size_t) i].action;
    dismiss();
    if (fn) fn();
}

void PopupOverlay::paint (juce::Graphics& g)
{
    if (! open) return;
    g.setColour (juce::Colours::black.withAlpha (0.5f));
    g.fillRoundedRectangle (panel.translated (2, 3).toFloat(), 5.0f);
    g.setColour (kSurface());
    g.fillRoundedRectangle (panel.toFloat(), 5.0f);
    g.setColour (kBorderHi());
    g.drawRoundedRectangle (panel.toFloat().reduced (0.5f), 5.0f, 1.0f);
    for (size_t i = 0; i < items.size(); ++i)
    {
        const auto& it = items[i];
        const auto r = rowBounds ((int) i);
        if (it.separatorAbove) { g.setColour (kBorder()); g.fillRect (r.getX() + 6, r.getY() - 3, r.getWidth() - 12, 1); }
        if ((int) i == hover && it.enabled) { g.setColour (kSurfaceHi()); g.fillRoundedRectangle (r.toFloat(), 3.0f); }
        if (it.ticked)
        {
            juce::Path t; const float x0 = (float) r.getX() + 7, cy = (float) r.getCentreY();
            t.startNewSubPath (x0, cy); t.lineTo (x0 + 3.5f, cy + 4); t.lineTo (x0 + 10, cy - 4);
            g.setColour (kInk()); g.strokePath (t, juce::PathStrokeType (1.8f));
        }
        const auto main = it.text.upToFirstOccurrenceOf ("\t", false, false);
        const auto hint = it.text.fromFirstOccurrenceOf ("\t", false, false);
        g.setColour (it.enabled ? kInk() : kDim());
        drawMenuText (g, r.withTrimmedLeft (22).withTrimmedRight (8), main, uiFont (12.5f));
        if (hint.isNotEmpty())
        {
            g.setColour (kMuted()); g.setFont (uiFont (10.5f));
            g.drawText (hint, r.withTrimmedRight (8), juce::Justification::centredRight, false);
        }
    }
}

void PopupOverlay::mouseMove (const juce::MouseEvent& e)
{
    const int h = itemAt (e.getPosition());
    if (h != hover) { hover = h; repaint(); }
}

void PopupOverlay::mouseDown (const juce::MouseEvent& e)
{
    if (! panel.contains (e.getPosition())) { dismiss(); return; }
    trigger (itemAt (e.getPosition()));
}

bool PopupOverlay::keyPressed (const juce::KeyPress& k)
{
    if (! open) return false;
    if (k == juce::KeyPress::escapeKey) { dismiss(); return true; }
    if (k == juce::KeyPress::returnKey && hover >= 0) { trigger (hover); return true; }
    if (k == juce::KeyPress::downKey || k == juce::KeyPress::upKey)
    {
        const int dir = k == juce::KeyPress::downKey ? 1 : -1;
        for (size_t step = 0; step < items.size(); ++step)
        {
            hover = (hover + dir + (int) items.size()) % (int) items.size();
            if (items[(size_t) hover].enabled) break;
        }
        repaint(); return true;
    }
    const auto ch = juce::CharacterFunctions::toLowerCase (k.getTextCharacter());
    if (ch != 0)
        for (size_t i = 0; i < items.size(); ++i)
            if (items[i].enabled && shortcutOf (items[i].text) == ch) { trigger ((int) i); return true; }
    return false;
}

UpdateBanner::UpdateBanner()
{
    setWantsKeyboardFocus (false); setVisible (false);
    for (auto* b : { &update, &later, &skip }) { b->setWantsKeyboardFocus (false); b->setMouseClickGrabsKeyboardFocus (false); addAndMakeVisible (*b); }
    update.onClick = [this] { if (onUpdate) onUpdate(); };
    later.onClick  = [this] { if (onLater) onLater(); };
    skip.onClick   = [this] { if (onSkip) onSkip(); };
}
void UpdateBanner::show (const gc::upd::Info& i) { title = "UPDATE " + i.version + " AVAILABLE"; setVisible (true); toFront (false); resized(); repaint(); }
void UpdateBanner::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour (kSurfaceHi()); g.fillRoundedRectangle (r, 4.0f);
    g.setColour (kBorderHi());  g.drawRoundedRectangle (r.reduced (0.5f), 4.0f, 1.0f);
    g.setColour (kInk()); g.setFont (uiFont (11.0f, true));
    g.drawText (title, 10, 0, getWidth() - 220, getHeight(), juce::Justification::centredLeft);
}
void UpdateBanner::resized()
{
    auto r = getLocalBounds().reduced (4);
    skip.setBounds   (r.removeFromRight (100)); r.removeFromRight (4);
    later.setBounds  (r.removeFromRight (48));  r.removeFromRight (4);
    update.setBounds (r.removeFromRight (58));
}
} // namespace gcui

//==============================================================================
GlitchCrusherEditor::Look::Look()
{
    setDefaultSansSerifTypeface (gcui::uiTypeface (false));
    setColour (juce::ResizableWindow::backgroundColourId, kBg());
    setColour (juce::Slider::textBoxTextColourId, kInk());
    setColour (juce::Slider::textBoxBackgroundColourId, kWell());
    setColour (juce::Slider::textBoxOutlineColourId, kBorder());
    setColour (juce::ComboBox::backgroundColourId, kWell());
    setColour (juce::ComboBox::textColourId, kInk());
    setColour (juce::ComboBox::outlineColourId, kBorder());
    setColour (juce::ComboBox::arrowColourId, kMuted());
    setColour (juce::PopupMenu::backgroundColourId, kSurface());
    setColour (juce::PopupMenu::textColourId, kInk());
    setColour (juce::PopupMenu::highlightedBackgroundColourId, kSurfaceHi());
    setColour (juce::PopupMenu::highlightedTextColourId, juce::Colours::white);
    setColour (juce::TextButton::buttonColourId, kSurfaceHi());
    setColour (juce::TextButton::textColourOffId, kInk());
    setColour (juce::ToggleButton::textColourId, kInk());
    setColour (juce::Label::textColourId, kMuted());
}

void GlitchCrusherEditor::Look::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h,
                                                  float pos, float start, float end, juce::Slider& s)
{
    auto b = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h).reduced (4.0f);
    const float radius = std::max (10.0f, std::min (b.getWidth(), b.getHeight()) * 0.5f);
    const auto c = b.getCentre();
    const bool en = s.isEnabled();

    // Obsidian knob well + hairline ring
    g.setColour (kWell());
    g.fillEllipse (c.x - radius + 2.5f, c.y - radius + 2.5f, 2.0f * (radius - 2.5f), 2.0f * (radius - 2.5f));
    g.setColour (kBorder());
    g.drawEllipse (c.x - radius + 2.5f, c.y - radius + 2.5f, 2.0f * (radius - 2.5f), 2.0f * (radius - 2.5f), 1.0f);

    // Track arc
    juce::Path track;
    track.addCentredArc (c.x, c.y, radius - 1.0f, radius - 1.0f, 0.0f, start, end, true);
    g.setColour (juce::Colour (0xff2e2e34));
    g.strokePath (track, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Active arc
    const float angle = start + pos * (end - start);
    juce::Path arc;
    arc.addCentredArc (c.x, c.y, radius - 1.0f, radius - 1.0f, 0.0f, start, angle, true);
    g.setColour (en ? kInk() : kDim());
    g.strokePath (arc, juce::PathStrokeType (2.3f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // Pointer line
    g.setColour (en ? juce::Colours::white : kDim());
    g.drawLine (c.x + std::sin (angle) * radius * 0.34f, c.y - std::cos (angle) * radius * 0.34f,
                c.x + std::sin (angle) * radius * 0.78f, c.y - std::cos (angle) * radius * 0.78f, 2.0f);
}

void GlitchCrusherEditor::Look::drawToggleButton (juce::Graphics& g, juce::ToggleButton& b, bool over, bool down)
{
    auto r = b.getLocalBounds().toFloat().reduced (0.5f);
    const bool on = b.getToggleState();
    if (on)
        g.setColour (down ? juce::Colour (0xffd0d0d6) : (over ? juce::Colours::white : kInk()));
    else
        g.setColour (down ? kSurfaceHi() : (over ? juce::Colour (0xff1e1e22) : kWell()));
    g.fillRoundedRectangle (r, 3.0f);
    g.setColour (on ? kInk() : (over ? kBorderHi() : kBorder()));
    g.drawRoundedRectangle (r, 3.0f, 1.0f);
    g.setColour (on ? kBg() : kMuted());
    g.setFont (uiFont (10.0f, true));
    g.drawText (b.getButtonText(), r.toNearestInt(), juce::Justification::centred, false);
}

void GlitchCrusherEditor::Look::drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down)
{
    auto r = b.getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (down ? kBorder() : (over ? kSurfaceHi() : kWell()));
    g.fillRoundedRectangle (r, 3.0f);
    g.setColour (over ? kBorderHi() : kBorder());
    g.drawRoundedRectangle (r, 3.0f, 1.0f);
}

void GlitchCrusherEditor::Look::drawComboBox (juce::Graphics& g, int w, int h, bool, int, int, int, int, juce::ComboBox& box)
{
    auto r = juce::Rectangle<float> (0.5f, 0.5f, (float) w - 1.0f, (float) h - 1.0f);
    g.setColour (box.isEnabled() ? kWell() : kSurface());
    g.fillRoundedRectangle (r, 3.0f);
    g.setColour (box.isEnabled() ? kBorder() : juce::Colour (0xff222226));
    g.drawRoundedRectangle (r, 3.0f, 1.0f);
    const float ax = (float) w - 14.0f, ay = (float) h * 0.5f;
    juce::Path p; p.addTriangle (ax, ay - 2.0f, ax + 6.0f, ay - 2.0f, ax + 3.0f, ay + 3.0f);
    g.setColour (box.isEnabled() ? kMuted() : kDim());
    g.fillPath (p);
}

//==============================================================================
GlitchCrusherEditor::GlitchCrusherEditor (GlitchCrusherProcessor& p)
    : AudioProcessorEditor (&p), proc (p)
{
    setLookAndFeel (&look);
    setWantsKeyboardFocus (false);
    setMouseClickGrabsKeyboardFocus (false);

    addKnob (bits,    "bits",       "BIT DEPTH");
    addKnob (down,    "downsample", "DOWNSAMPLE");
    addKnob (drive,   "drive",      "DRIVE");
    addKnob (prob,    "glitchProb", "PROBABILITY");
    addKnob (cutoff,  "cutoff",     "CUTOFF");
    addKnob (res,     "resonance",  "RESONANCE");
    addKnob (mix,     "mix",        "MIX");
    addKnob (outGain, "outGain",    "OUT GAIN");

    addCombo (rate,  "glitchRate", "SLICE RATE");
    addCombo (rev,   "reverse",    "DIRECTION");
    addCombo (ftype, "filterType", "TYPE");
    addCombo (os,    "oversample", "OVERSAMPLING");

    crushSec.members  = { &bits.slider, &bits.label, &down.slider, &down.label, &drive.slider, &drive.label };
    glitchSec.members = { &prob.slider, &prob.label, &rate.box, &rate.label, &rev.box, &rev.label };
    filterSec.members = { &ftype.box, &ftype.label, &cutoff.slider, &cutoff.label, &res.slider, &res.label };
    addSection (crushSec,  "crushOn",  "Crush section on / off");
    addSection (glitchSec, "glitchOn", "Glitch section on / off");
    addSection (filterSec, "filterOn", "Filter section on / off");

    // Top-bar monochrome pills: TP LIMIT -1 dBTP & BYPASS
    tpLimitBtn.setButtonText ("TP LIMIT -1 dBTP");
    tpLimitBtn.setTooltip ("8x lookahead true-peak ceiling (-1.0 dBTP)");
    addAndMakeVisible (tpLimitBtn);
    tpLimitAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, "tpLimit", tpLimitBtn);
    paramOf.push_back ({ &tpLimitBtn, "tpLimit" });
    tpLimitBtn.addMouseListener (this, true);

    bypassBtn.setButtonText ("BYPASS");
    bypassBtn.setTooltip ("Latency-matched smooth bypass");
    addAndMakeVisible (bypassBtn);
    bypassAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, "bypass", bypassBtn);
    paramOf.push_back ({ &bypassBtn, "bypass" });
    bypassBtn.addMouseListener (this, true);

    // Preset bar & menu
    addAndMakeVisible (presetBar);
    addChildComponent (presetMenu);
    presetBar.setLookAndFeel (&look);
    presetBar.font = presetMenu.font = [] (float h) { return uiFont (h); };
    presetBar.bg = kWell(); presetBar.line = kBorder(); presetBar.text = kInk(); presetBar.dim = kMuted();
    presetMenu.bg = kSurface(); presetMenu.line = kBorderHi(); presetMenu.text = kInk(); presetMenu.dim = kMuted(); presetMenu.hi = kSurfaceHi(); presetMenu.tick = kInk();
    presetBar.showMenu = [this] (std::vector<pk::MenuItem> items, juce::Rectangle<int> a) { popup.dismiss(); presetMenu.show (a + presetBar.getPosition(), std::move (items)); };
    presetBar.afterDialog = [this] { gcui::hostkeys::releaseLater (*this); };
    presetMenu.onDismiss = [this] { gcui::hostkeys::release (*this); };

    addChildComponent (banner);
    banner.onUpdate = [this] { if (bannerInfo.url.isNotEmpty()) juce::URL (bannerInfo.url).launchInDefaultBrowser(); banner.setVisible (false); };
    banner.onLater  = [this] { banner.setVisible (false); };
    banner.onSkip   = [this] { auto s = gc::upd::Settings::load(); s.skipVersion = bannerInfo.version; s.save(); banner.setVisible (false); };

    addChildComponent (popup);

    updatesOn = gc::upd::Settings::load().enabled;
    startUpdateCheck (false);

    const int initW = juce::jlimit (kBaseW * 2 / 3, kBaseW * 2, proc.uiWidth.load());
    setResizable (true, true);
    getConstrainer()->setFixedAspectRatio ((double) kBaseW / (double) kBaseH);
    setResizeLimits (kBaseW * 2 / 3, kBaseH * 2 / 3, kBaseW * 2, kBaseH * 2);
    setSize (initW, juce::roundToInt ((double) initW * kBaseH / kBaseW));
    gcui::hostkeys::noKeyboardFocus (*this, &popup);

    startTimerHz (30); // 30 Hz live scope + meters + focus safety net
}

GlitchCrusherEditor::~GlitchCrusherEditor()
{
    stopTimer();
    checker.cancelAndWait();
    presetBar.setLookAndFeel (nullptr);
    setLookAndFeel (nullptr);
}

void GlitchCrusherEditor::addKnob (KnobBox& k, const char* id, const char* name)
{
    k.slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 78, 17);
    k.slider.setDoubleClickReturnValue (true, proc.apvts.getParameter (id)->convertFrom0to1 (proc.apvts.getParameter (id)->getDefaultValue()));
    k.slider.onContextMenu = [this] (gcui::Knob& s, juce::Point<int> p) { showParamMenu (s, toBase (getLocalPoint (nullptr, p))); };
    addAndMakeVisible (k.slider);
    k.label.setText (name, juce::dontSendNotification);
    k.label.setJustificationType (juce::Justification::centred);
    k.label.setColour (juce::Label::textColourId, kMuted());
    k.label.setWantsKeyboardFocus (false);
    addAndMakeVisible (k.label);
    k.att = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, id, k.slider);
    paramOf.push_back ({ &k.slider, id });
}

void GlitchCrusherEditor::addCombo (Combo& c, const char* id, const char* name)
{
    auto* choice = dynamic_cast<juce::AudioParameterChoice*> (proc.apvts.getParameter (id));
    if (choice) c.box.addItemList (choice->choices, 1);
    c.box.setJustificationType (juce::Justification::centredLeft);
    c.box.addMouseListener (this, true);
    addAndMakeVisible (c.box);
    c.label.setText (name, juce::dontSendNotification);
    c.label.setJustificationType (juce::Justification::centredLeft);
    c.label.setColour (juce::Label::textColourId, kMuted());
    c.label.setWantsKeyboardFocus (false);
    addAndMakeVisible (c.label);
    c.att = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment> (proc.apvts, id, c.box);
    paramOf.push_back ({ &c.box, id });
}

void GlitchCrusherEditor::addSection (Section& s, const char* paramId, const char* tip)
{
    s.power.setTooltip (tip);
    s.power.addMouseListener (this, true);
    addAndMakeVisible (s.power);
    auto* prm = proc.apvts.getParameter (paramId);
    s.att = std::make_unique<juce::ParameterAttachment> (*prm, [this, &s] (float v) { applySectionState (s, v > 0.5f); }, nullptr);
    s.power.onClick = [&s] { s.att->setValueAsCompleteGesture (s.power.getToggleState() ? 1.0f : 0.0f); };
    s.att->sendInitialUpdate();
    paramOf.push_back ({ &s.power, paramId });
}

void GlitchCrusherEditor::applySectionState (Section& s, bool on)
{
    s.on = on;
    s.power.setToggleState (on, juce::dontSendNotification);
    s.power.setButtonText (on ? "ON" : "OFF");
    for (auto* c : s.members) { c->setEnabled (on); c->setAlpha (on ? 1.0f : 0.36f); }
    repaint();
}

juce::String GlitchCrusherEditor::paramIdOf (juce::Component* c) const
{
    for (auto* p = c; p != nullptr && p != this; p = p->getParentComponent())
        for (auto& kv : paramOf)
            if (kv.first == p) return kv.second;
    return {};
}

void GlitchCrusherEditor::mouseDown (const juce::MouseEvent& e)
{
    const auto basePos = toBase (e.getEventRelativeTo (this).getPosition());
    if (e.mods.isPopupMenu())
    {
        auto id = paramIdOf (e.originalComponent);
        if (id.isNotEmpty()) { showParamMenu (*e.originalComponent, basePos); return; }
    }
    if (updateLinkBounds().contains (basePos)) showUpdateMenu();
}

void GlitchCrusherEditor::showParamMenu (juce::Component& source, juce::Point<int> pos)
{
    const auto id = paramIdOf (&source);
    auto* prm = dynamic_cast<juce::RangedAudioParameter*> (proc.apvts.getParameter (id));
    if (! prm) return;
    const bool isKnob = dynamic_cast<gcui::Knob*> (&source) != nullptr || dynamic_cast<gcui::Knob*> (source.getParentComponent()) != nullptr;
    std::vector<gcui::PopupOverlay::Item> items;

    items.push_back ({ "&Reset to default\tdouble-click", [prm] { prm->beginChangeGesture(); prm->setValueNotifyingHost (prm->getDefaultValue()); prm->endChangeGesture(); } });
    if (isKnob)
    {
        auto* kn = dynamic_cast<gcui::Knob*> (&source);
        if (! kn) kn = dynamic_cast<gcui::Knob*> (source.getParentComponent());
        items.push_back ({ "&Type in value...", [kn] { if (kn) for (auto* c : kn->getChildren()) if (auto* l = dynamic_cast<juce::Label*> (c)) l->showEditor(); } });
    }
    items.push_back ({ "&Copy value", [prm] { juce::SystemClipboard::copyTextToClipboard (prm->getCurrentValueAsText()); }, true, false, true });
    const auto clip = juce::SystemClipboard::getTextFromClipboard().trim();
    items.push_back ({ "&Paste value", [prm, clip] { prm->beginChangeGesture(); prm->setValueNotifyingHost (prm->getValueForText (clip)); prm->endChangeGesture(); }, clip.isNotEmpty() });
    items.push_back ({ "&Init all parameters", [this] { resetAll(); }, true, false, true });

    // Host-provided context menu if available; otherwise fallback Automate gesture
    bool addedHost = false;
    if (auto* hc = getHostContext())
        if (auto hm = hc->getContextMenuForParameter (prm))
        {
            auto pm = hm->getEquivalentPopupMenu();
            std::function<void (const juce::PopupMenu&, const juce::String&, bool)> flatten = [&] (const juce::PopupMenu& m, const juce::String& prefix, bool sepFirst)
            {
                juce::PopupMenu::MenuItemIterator it (m);
                bool first = true;
                while (it.next())
                {
                    const auto& mi = it.getItem();
                    if (mi.isSeparator) { first = true; continue; }
                    if (mi.subMenu) { flatten (*mi.subMenu, prefix + mi.text + " > ", first && sepFirst); first = false; continue; }
                    auto act = mi.action;
                    items.push_back ({ prefix + mi.text, act, mi.isEnabled, mi.isTicked, first && sepFirst });
                    first = false; sepFirst = false; addedHost = true;
                }
            };
            flatten (pm, {}, true);
        }
    if (! addedHost)
        items.push_back ({ "&Automate (touch parameter)", [prm] { prm->beginChangeGesture(); prm->setValueNotifyingHost (prm->getValue()); prm->endChangeGesture(); }, true, false, true });

    popup.show (pos, std::move (items));
}

void GlitchCrusherEditor::resetAll()
{
    for (auto* prm : proc.getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (prm))
            if (r->paramID != "bypass") { r->beginChangeGesture(); r->setValueNotifyingHost (r->getDefaultValue()); r->endChangeGesture(); }
    proc.presets.setCurrent ("Init", false);
}

void GlitchCrusherEditor::demoKnobMenu() { showParamMenu (cutoff.slider, cutoff.slider.getBounds().getCentre()); }

void GlitchCrusherEditor::showBanner (const gc::upd::Info& i) { bannerInfo = i; banner.show (i); }

void GlitchCrusherEditor::startUpdateCheck (bool force)
{
    if (! force && ! gc::upd::Settings::load().enabled) return;
    checker.start ([safe = juce::Component::SafePointer<GlitchCrusherEditor> (this), force] (const gc::upd::Result& r)
    {
        if (! safe) return;
        if (r.ok && gc::upd::shouldNotify (r, gc::upd::Settings::load(), force)) safe->showBanner (r.info);
        else if (force) { safe->footerNote = r.ok ? "Up to date" : "Check failed"; safe->repaint(); }
    });
}

void GlitchCrusherEditor::showUpdateMenu()
{
    auto ul = updateLinkBounds();
    std::vector<gcui::PopupOverlay::Item> items;
    items.push_back ({ "&Check for updates now", [this] { footerNote = "Checking..."; repaint(); startUpdateCheck (true); } });
    items.push_back ({ "&Automatic update check", [this] { updatesOn = ! updatesOn; auto s = gc::upd::Settings::load(); s.enabled = updatesOn; s.save(); repaint(); }, true, updatesOn, true });
    popup.show ({ ul.getX() - 40, ul.getY() - 56 }, std::move (items));
}

juce::Rectangle<int> GlitchCrusherEditor::updateLinkBounds() const
{
    return { footerArea.getRight() - 182, footerArea.getY(), 158, footerArea.getHeight() };
}

void GlitchCrusherEditor::timerCallback()
{
    ++uiTick;
    presetBar.setVisible (! banner.isVisible());
    gcui::hostkeys::remember (*this);
   #if GC_FOCUS_NET
    if ((uiTick % 3) == 0 && ! popup.isOpen() && ! presetMenu.isOpen())
        gcui::hostkeys::release (*this);
   #endif
    // Repaint live scope & meter cards at 30 Hz
    const float sc = uiScale();
    auto toWin = [sc] (juce::Rectangle<int> r) { return r.toFloat().transformedBy (juce::AffineTransform::scale (sc)).getSmallestIntegerContainer().expanded (2); };
    repaint (toWin (scopeArea));
    repaint (toWin (meterArea));
}

//==============================================================================
void GlitchCrusherEditor::paintScope (juce::Graphics& g, juce::Rectangle<int> r) const
{
    g.setColour (kSurface());
    g.fillRoundedRectangle (r.toFloat(), 6.0f);
    g.setColour (kBorder());
    g.drawRoundedRectangle (r.toFloat().reduced (0.5f), 6.0f, 1.0f);

    // Header row inside scope card
    auto hdr = r.reduced (10, 5).removeFromTop (16);
    g.setFont (uiFont (10.5f, true));
    g.setColour (kMuted());
    g.drawText ("WAVEFORM / CRUSH SCOPE", hdr.removeFromLeft (180), juce::Justification::centredLeft);

    const auto m = proc.getMeters();
    // Stutter activity pill
    auto stPill = hdr.removeFromRight (72);
    g.setColour (m.glitchActive ? kInk() : kWell());
    g.fillRoundedRectangle (stPill.toFloat(), 3.0f);
    g.setColour (m.glitchActive ? kInk() : kBorder());
    g.drawRoundedRectangle (stPill.toFloat().reduced (0.5f), 3.0f, 1.0f);
    g.setColour (m.glitchActive ? kBg() : kDim());
    g.setFont (uiFont (9.5f, true));
    g.drawText ("STUTTER", stPill, juce::Justification::centred);

    // Legend
    hdr.removeFromRight (10);
    g.setFont (uiFont (9.5f, true));
    g.setColour (kInk());   g.drawText ("OUT", hdr.removeFromRight (32), juce::Justification::centredRight);
    g.setColour (kDim());   g.drawText ("DRY", hdr.removeFromRight (36), juce::Justification::centredRight);

    // Scope well
    auto well = r.reduced (10, 6).withTrimmedTop (18);
    g.setColour (kWell());
    g.fillRoundedRectangle (well.toFloat(), 4.0f);
    g.setColour (juce::Colour (0xff202024));
    g.drawRoundedRectangle (well.toFloat().reduced (0.5f), 4.0f, 1.0f);

    // Subtle grid + zero line
    const float cy = well.toFloat().getCentreY();
    const float halfH = well.getHeight() * 0.44f;
    g.setColour (juce::Colour (0xff1a1a1f));
    for (int i = 1; i < 8; ++i)
    {
        const float gx = well.getX() + (float) well.getWidth() * (float) i / 8.0f;
        g.drawVerticalLine ((int) gx, (float) well.getY() + 2.0f, (float) well.getBottom() - 2.0f);
    }
    g.setColour (juce::Colour (0xff26262c));
    g.drawHorizontalLine ((int) cy, (float) well.getX() + 2.0f, (float) well.getRight() - 2.0f);

    // Dual-trace waveforms
    const auto& sDry = proc.getScopeDry();
    const auto& sOut = proc.getScopeOut();
    const int head = proc.getScopePos();
    const int N = gc::kScopeSize;
    juce::Path pDry, pOut;
    for (int i = 0; i < N; ++i)
    {
        const int idx = (head + i) % N;
        const float x = (float) well.getX() + 3.0f + (float) (well.getWidth() - 6) * (float) i / (float) (N - 1);
        const float yd = cy - juce::jlimit (-1.0f, 1.0f, sDry[(size_t) idx]) * halfH;
        const float yo = cy - juce::jlimit (-1.0f, 1.0f, sOut[(size_t) idx]) * halfH;
        if (i == 0) { pDry.startNewSubPath (x, yd); pOut.startNewSubPath (x, yo); }
        else        { pDry.lineTo (x, yd);          pOut.lineTo (x, yo); }
    }
    g.setColour (kDim().withAlpha (0.85f));
    g.strokePath (pDry, juce::PathStrokeType (1.25f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour (kInk());
    g.strokePath (pOut, juce::PathStrokeType (1.75f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

void GlitchCrusherEditor::paintMeters (juce::Graphics& g, juce::Rectangle<int> r) const
{
    g.setColour (kSurface());
    g.fillRoundedRectangle (r.toFloat(), 6.0f);
    g.setColour (kBorder());
    g.drawRoundedRectangle (r.toFloat().reduced (0.5f), 6.0f, 1.0f);

    const auto m = proc.getMeters();
    auto inner = r.reduced (10, 6);
    auto hdr = inner.removeFromTop (15);
    g.setFont (uiFont (10.0f, true));
    g.setColour (kMuted());
    g.drawText ("METERS (IN / OUT / TP GR)", hdr, juce::Justification::centredLeft);

    inner.removeFromTop (4);
    auto labels = inner.removeFromBottom (14);

    auto drawBar = [&] (juce::Rectangle<int> bar, float peak, float rms, bool invertedGr)
    {
        g.setColour (kWell());
        g.fillRoundedRectangle (bar.toFloat(), 2.0f);
        g.setColour (juce::Colour (0xff242428));
        g.drawRoundedRectangle (bar.toFloat().reduced (0.5f), 2.0f, 1.0f);
        if (invertedGr)
        {
            const float norm = juce::jlimit (0.0f, 1.0f, peak / 18.0f); // 0..18 dB GR
            const int h = juce::roundToInt (norm * (float) (bar.getHeight() - 2));
            if (h > 0)
            {
                g.setColour (kInk());
                g.fillRoundedRectangle ((float) bar.getX() + 1.0f, (float) bar.getY() + 1.0f, (float) bar.getWidth() - 2.0f, (float) h, 1.5f);
            }
            return;
        }
        const float pNorm = linToMeterNorm (peak);
        const float rNorm = linToMeterNorm (rms);
        const int ph = juce::roundToInt (pNorm * (float) (bar.getHeight() - 2));
        const int rh = juce::roundToInt (rNorm * (float) (bar.getHeight() - 2));
        if (ph > 0)
        {
            g.setColour (kDim());
            g.fillRoundedRectangle ((float) bar.getX() + 1.0f, (float) (bar.getBottom() - 1 - ph), (float) bar.getWidth() - 2.0f, (float) ph, 1.5f);
        }
        if (rh > 0)
        {
            g.setColour (kInk());
            g.fillRoundedRectangle ((float) bar.getX() + 1.0f, (float) (bar.getBottom() - 1 - rh), (float) bar.getWidth() - 2.0f, (float) rh, 1.5f);
        }
    };

    const int barW = 12, gap = 3, grpGap = 12;
    int x = inner.getX() + 4;
    const int by = inner.getY(), bh = inner.getHeight();

    // IN L/R
    drawBar ({ x, by, barW, bh }, m.inPeakL, m.inRmsL, false); x += barW + gap;
    drawBar ({ x, by, barW, bh }, m.inPeakR, m.inRmsR, false);
    g.setFont (uiFont (9.5f, true)); g.setColour (kMuted());
    g.drawText ("IN", x - barW - gap, labels.getY(), barW * 2 + gap, labels.getHeight(), juce::Justification::centred);
    x += barW + grpGap;

    // OUT L/R
    drawBar ({ x, by, barW, bh }, m.outPeakL, m.outRmsL, false); x += barW + gap;
    drawBar ({ x, by, barW, bh }, m.outPeakR, m.outRmsR, false);
    g.drawText ("OUT", x - barW - gap, labels.getY(), barW * 2 + gap, labels.getHeight(), juce::Justification::centred);
    x += barW + grpGap;

    // GR bar
    drawBar ({ x, by, barW, bh }, m.tpGrDb, 0.0f, true);
    g.drawText ("GR", x - 2, labels.getY(), barW + 4, labels.getHeight(), juce::Justification::centred);
    x += barW + 10;

    // Numeric readouts on the right
    auto numArea = juce::Rectangle<int> (x, by, inner.getRight() - x, bh);
    auto fmtDb = [] (float lin) -> juce::String
    {
        if (lin < 1.0e-5f) return "-inf";
        return juce::String (20.0f * std::log10 (lin), 1) + " dB";
    };
    g.setFont (uiFont (10.0f));
    g.setColour (kMuted()); g.drawText ("IN",  numArea.removeFromTop (14), juce::Justification::centredLeft);
    g.setColour (kInk());   g.drawText (fmtDb (std::max (m.inPeakL, m.inPeakR)), numArea.removeFromTop (14), juce::Justification::centredLeft);
    g.setColour (kMuted()); g.drawText ("OUT", numArea.removeFromTop (14), juce::Justification::centredLeft);
    g.setColour (kInk());   g.drawText (fmtDb (std::max (m.outPeakL, m.outPeakR)), numArea.removeFromTop (14), juce::Justification::centredLeft);
    g.setColour (kMuted()); g.drawText ("GR " + juce::String (-m.tpGrDb, 1) + " dB", numArea.removeFromTop (14), juce::Justification::centredLeft);
}

void GlitchCrusherEditor::paint (juce::Graphics& g)
{
    g.addTransform (juce::AffineTransform::scale (uiScale()));
    g.fillAll (kBg());

    // Top bar background + bottom hairline
    g.setColour (kSurface());
    g.fillRect (headerArea);
    g.setColour (kBorder());
    g.fillRect (0, headerArea.getBottom() - 1, kBaseW, 1);

    // Brand + Title + Version pill
    g.setColour (kInk());
    g.setFont (uiFont (17.5f, true));
    g.drawText ("GLITCH CRUSHER", 16, 10, 170, 24, juce::Justification::centredLeft);

    auto verPill = juce::Rectangle<float> (184.0f, 14.0f, 44.0f, 18.0f);
    g.setColour (kWell());   g.fillRoundedRectangle (verPill, 3.0f);
    g.setColour (kBorder()); g.drawRoundedRectangle (verPill, 3.0f, 1.0f);
    g.setColour (kMuted());  g.setFont (uiFont (10.0f, true));
    g.drawText (GC_VERSION_STRING, verPill.toNearestInt(), juce::Justification::centred);

    g.setColour (kDim());
    g.setFont (uiFont (10.0f, true));
    g.drawText ("CMPLXTY", 238, 14, 70, 18, juce::Justification::centredLeft);

    // Live scope & meters
    paintScope (g, scopeArea);
    paintMeters (g, meterArea);

    // Modular control cards
    auto drawCard = [&] (juce::Rectangle<int> r, const char* title, const char* sub, bool on)
    {
        g.setColour (kSurface());
        g.fillRoundedRectangle (r.toFloat(), 6.0f);
        g.setColour (on ? kBorder() : juce::Colour (0xff202024));
        g.drawRoundedRectangle (r.toFloat().reduced (0.5f), 6.0f, 1.0f);
        g.setColour (on ? kInk() : kDim());
        g.setFont (uiFont (11.5f, true));
        g.drawText (title, r.getX() + 12, r.getY() + 8, 90, 16, juce::Justification::centredLeft);
        g.setColour (kMuted().withAlpha (0.72f));
        g.setFont (uiFont (9.5f));
        g.drawText (sub, r.getX() + 78, r.getY() + 9, 210, 14, juce::Justification::centredLeft);
        g.setColour (juce::Colour (0xff222226));
        g.fillRect (r.getX() + 10, r.getY() + 28, r.getWidth() - 20, 1);
    };
    drawCard (crushArea,  "CRUSH",  "8x OS QUANTISER & DRIVE", crushSec.on);
    drawCard (glitchArea, "GLITCH", "TEMPO-SYNCED STUTTER",    glitchSec.on);
    drawCard (filterArea, "FILTER", "TPT STATE-VARIABLE",      filterSec.on);
    drawCard (outArea,    "OUTPUT", "MIX / GAIN / OS",         true);

    // Footer ASCII status strip
    g.setColour (kSurface());
    g.fillRect (footerArea);
    g.setColour (kBorder());
    g.fillRect (0, footerArea.getY(), kBaseW, 1);

    const int osIdx = (int) std::lround (proc.apvts.getRawParameterValue ("oversample")->load());
    const char* osStr = osIdx == 0 ? "1x" : osIdx == 1 ? "2x" : osIdx == 2 ? "4x" : "8x";
    const auto status = juce::String ("CMPLXTY / GLITCH CRUSHER ") + GC_VERSION_STRING
                        + "  |  " + osStr + " OS  |  " + juce::String (proc.getEngineLatency()) + " smp PDC  |  15 Hz DC  |  120 Hz MONO";
    g.setFont (uiFont (10.0f));
    g.setColour (kMuted());
    g.drawText (status, footerArea.getX() + 14, footerArea.getY(), 520, footerArea.getHeight(), juce::Justification::centredLeft);

    if (footerNote.isNotEmpty())
    {
        g.setColour (kInk());
        g.drawFittedText (footerNote, footerArea.getX() + 540, footerArea.getY(), 240, footerArea.getHeight(), juce::Justification::centredLeft, 1);
    }

    auto ul = updateLinkBounds();
    g.setColour (updatesOn ? kMuted() : kDim());
    g.drawText (updatesOn ? "UPDATE CHECK: ON" : "UPDATE CHECK: OFF", ul, juce::Justification::centredRight);
}

void GlitchCrusherEditor::resized()
{
    auto full = baseBounds();
    headerArea = full.removeFromTop (kHeaderH);
    footerArea = full.removeFromBottom (kFooterH);

    auto body = full.reduced (12, 10);
    auto telemRow = body.removeFromTop (kTelemH);
    scopeArea = telemRow.removeFromLeft (body.getWidth() * 70 / 100).withTrimmedRight (8);
    meterArea = telemRow;

    body.removeFromTop (10);
    auto topRow = body.removeFromTop ((body.getHeight() - 10) / 2);
    body.removeFromTop (10);
    auto botRow = body;

    crushArea  = topRow.removeFromLeft (topRow.getWidth() * 58 / 100).withTrimmedRight (8);
    glitchArea = topRow;
    filterArea = botRow.removeFromLeft (botRow.getWidth() * 58 / 100).withTrimmedRight (8);
    outArea    = botRow;

    // Header right-aligned controls: [PresetBar] [TP LIMIT -1 dBTP] [BYPASS]
    auto hdrRight = headerArea.reduced (12, 10);
    bypassBtn.setBounds  (hdrRight.removeFromRight (72));  hdrRight.removeFromRight (8);
    tpLimitBtn.setBounds (hdrRight.removeFromRight (126)); hdrRight.removeFromRight (10);
    presetBar.setBounds  (hdrRight.removeFromRight (310));

    auto layoutKnob = [] (KnobBox& k, juce::Rectangle<int> cell)
    {
        k.label.setBounds  (cell.removeFromTop (16));
        k.slider.setBounds (cell.reduced (4, 2));
    };

    // CRUSH card: 3 equal rotary knobs
    {
        auto r = crushArea.reduced (12, 8).withTrimmedTop (26);
        const int w = r.getWidth() / 3;
        layoutKnob (bits,  r.removeFromLeft (w));
        layoutKnob (down,  r.removeFromLeft (w));
        layoutKnob (drive, r);
    }

    // GLITCH card: 1 rotary knob + 2 stacked combos
    {
        auto r = glitchArea.reduced (12, 8).withTrimmedTop (26);
        auto left = r.removeFromLeft (r.getWidth() * 46 / 100);
        layoutKnob (prob, left);
        r.removeFromLeft (10);
        auto c1 = r.removeFromTop (r.getHeight() / 2).reduced (0, 6);
        rate.label.setBounds (c1.removeFromTop (15));
        rate.box.setBounds   (c1.removeFromTop (28));
        auto c2 = r.reduced (0, 6);
        rev.label.setBounds  (c2.removeFromTop (15));
        rev.box.setBounds    (c2.removeFromTop (28));
    }

    // FILTER card: 1 combo + 2 rotary knobs
    {
        auto r = filterArea.reduced (12, 8).withTrimmedTop (26);
        auto cb = r.removeFromLeft (r.getWidth() * 28 / 100).reduced (0, 20);
        ftype.label.setBounds (cb.removeFromTop (15));
        ftype.box.setBounds   (cb.removeFromTop (28));
        r.removeFromLeft (8);
        const int w = r.getWidth() / 2;
        layoutKnob (cutoff, r.removeFromLeft (w));
        layoutKnob (res,    r);
    }

    // OUTPUT card: 2 rotary knobs + 1 combo
    {
        auto r = outArea.reduced (12, 8).withTrimmedTop (26);
        auto cb = r.removeFromRight (r.getWidth() * 34 / 100).reduced (0, 20);
        os.label.setBounds (cb.removeFromTop (15));
        os.box.setBounds   (cb.removeFromTop (28));
        r.removeFromRight (6);
        const int w = r.getWidth() / 2;
        layoutKnob (mix,     r.removeFromLeft (w));
        layoutKnob (outGain, r);
    }

    // Section ON/OFF pills in card headers
    for (auto [sec, area] : { std::pair<Section*, juce::Rectangle<int>> { &crushSec, crushArea },
                              { &glitchSec, glitchArea },
                              { &filterSec, filterArea } })
        sec->power.setBounds (area.getRight() - 52, area.getY() + 6, 42, 18);

    banner.setBounds     (kBaseW - 12 - 420, 9, 420, 28);
    presetMenu.setBounds (baseBounds());
    popup.setBounds      (baseBounds());

    const auto sc = juce::AffineTransform::scale (uiScale());
    for (auto* ch : getChildren())
        if (ch != resizableCorner.get())
            ch->setTransform (sc);
    proc.uiWidth.store (getWidth()); proc.uiHeight.store (getHeight());
}

//==============================================================================
// Test hooks (preserved from v1.1.0 for CI & screenshot harness)
juce::String GlitchCrusherEditor::auditKeyboard()
{
    juce::String out; int bad = 0;
    auto walk = [&] (juce::Component* c, auto& self) -> void
    {
        if (c != &popup && (c->getWantsKeyboardFocus() || c->getMouseClickGrabsKeyboardFocus()))
        {
            out << "  FAIL focusable: " << typeid (*c).name() << "\n"; ++bad;
        }
        for (auto* ch : c->getChildren()) self (ch, self);
    };
    walk (this, walk);
    out << (bad == 0 ? "AUDIT OK\n" : "AUDIT FAILED\n");
    return out;
}

namespace
{
struct FakeHostMenu final : juce::HostProvidedContextMenu
{
    std::shared_ptr<int> hits;
    explicit FakeHostMenu (std::shared_ptr<int> h) : hits (std::move (h)) {}
    juce::PopupMenu getEquivalentPopupMenu() const override
    {
        juce::PopupMenu m, sub; auto h = hits;
        m.addItem (juce::PopupMenu::Item ("Show automation lane for parameter").setAction ([h] { ++*h; }));
        sub.addItem (juce::PopupMenu::Item ("Create automation clip").setAction ([h] { *h += 10; }));
        m.addSeparator(); m.addSubMenu ("Host", sub);
        return m;
    }
    void showNativeMenu (juce::Point<int>) const override {}
};
struct FakeHost final : juce::AudioProcessorEditorHostContext
{
    std::shared_ptr<int> hits = std::make_shared<int> (0);
    int asked = 0;
    std::unique_ptr<juce::HostProvidedContextMenu> getContextMenuForParameter (const juce::AudioProcessorParameter*) const override
    { const_cast<FakeHost*> (this)->asked++; return std::make_unique<FakeHostMenu> (hits); }
};
struct GestureCounter final : juce::AudioProcessorParameter::Listener
{
    int begins = 0, ends = 0;
    void parameterValueChanged (int, float) override {}
    void parameterGestureChanged (int, bool starting) override { (starting ? begins : ends)++; }
};
}

juce::String GlitchCrusherEditor::auditMenus()
{
    juce::String out; bool ok = true;
    auto check = [&] (bool cond, const juce::String& what) { out << (cond ? "  ok   " : "  FAIL ") << what << "\n"; ok = ok && cond; };
    auto rightClick = [this] (juce::Component& c)
    {
        auto src = juce::Desktop::getInstance().getMainMouseSource();
        const auto now = juce::Time::getCurrentTime();
        juce::MouseEvent e (src, juce::Point<float> (4.0f, 4.0f), juce::ModifierKeys (juce::ModifierKeys::rightButtonModifier), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                            &c, &c, now, juce::Point<float> (4.0f, 4.0f), now, 1, false);
        c.mouseDown (e);
        mouseDown (e);
        c.mouseUp (e);
    };
    auto* pw = proc.apvts.getParameter ("filterOn");
    GestureCounter gc;

    popup.dismiss();
    rightClick (cutoff.slider);
    auto t = popup.itemTexts();
    check (popup.isOpen() && t.size() >= 5, "right-click on a knob opens the menu");
    check (t.contains ("&Reset to default\tdouble-click") && t.joinIntoString ("|").contains ("&Automate"), "menu has Reset and Automate");
    auto* cutP = proc.apvts.getParameter ("cutoff"); cutP->addListener (&gc);
    check (popup.keyPressed (juce::KeyPress ('a', juce::ModifierKeys(), 'a')) && ! popup.isOpen() && gc.begins == 1 && gc.ends == 1, "pressing A runs Automate");
    cutP->removeListener (&gc);

    const float before = pw->getValue();
    rightClick (filterSec.power);
    check (popup.isOpen() && pw->getValue() == before, "right-click on switch opens menu without toggling");
    popup.dismiss();
    rightClick (rev.box);
    check (popup.isOpen() && ! popup.itemTexts().contains ("&Type in value..."), "right-click on combo opens menu");
    popup.dismiss();

    FakeHost host; setHostContext (&host);
    rightClick (cutoff.slider);
    t = popup.itemTexts();
    check (host.asked >= 1, "asked host context for parameter menu");
    check (t.joinIntoString ("|").contains ("Show automation lane") && t.joinIntoString ("|").contains ("Host > Create automation clip"), "host items flattened");
    check (popup.activate ("Show automation lane") && *host.hits == 1, "host item action runs");
    rightClick (cutoff.slider); popup.activate ("Create automation clip");
    check (*host.hits == 11, "submenu host item runs");
    popup.dismiss();
    setHostContext (nullptr);
    out << (ok ? "MENU AUDIT OK\n" : "MENU AUDIT FAILED\n");
    return out;
}

juce::String GlitchCrusherEditor::auditPresets()
{
    juce::String r; int bad = 0;
    auto chk = [&] (bool c, const juce::String& w) { r << (c ? "  ok   " : "  FAIL ") << w << "\n"; bad += c ? 0 : 1; };
    bool anyFocus = presetBar.getWantsKeyboardFocus() || presetMenu.getWantsKeyboardFocus();
    for (auto* c : presetBar.getChildren()) anyFocus = anyFocus || c->getWantsKeyboardFocus() || c->getMouseClickGrabsKeyboardFocus();
    chk (! anyFocus, "preset bar/menu never want keyboard focus");
    proc.presets.loadFactory (0);
    chk (proc.presets.currentName() == pk::factoryPresets()[0].name, "factory preset 0 loads");
    proc.presets.step (1);
    chk (proc.presets.currentName() == pk::factoryPresets()[1].name, "next steps to preset 2");
    proc.presets.step (-1); proc.presets.step (-1);
    chk (proc.presets.indexOfCurrent (proc.presets.userFiles()) == proc.presets.numFactory() + proc.presets.userFiles().size() - 1, "prev wraps around");
    presetBar.openMenu();
    chk (presetMenu.isOpen() && presetMenu.numItems() >= proc.presets.numFactory() + 4 && baseBounds().contains (presetMenu.panelBounds()), "menu opens inside window");
    chk (! presetMenu.getWantsKeyboardFocus() && ! presetMenu.keyPressed (juce::KeyPress (juce::KeyPress::spaceKey)), "open menu does not take focus or eat Space");
    presetMenu.triggerForTest (3);
    chk (! presetMenu.isOpen() && proc.presets.currentName() == pk::factoryPresets()[3].name, "clicking menu item loads preset");
    r << (bad == 0 ? "PRESET AUDIT OK\n" : "PRESET AUDIT FAILED\n");
    return r;
}
