#include "PluginEditor.h"
#include "BinaryData.h"

namespace
{
const juce::Colour kBg (0xff0c0c0c), kPanel (0xff181818), kPri (0xffffffff), kSec (0xffb8b8b8), kDim (0xff9f9f9f), kTrack (0xff2d2d2d);

using vvui::uiFont;

float textWidth (const juce::Font& f, const juce::String& s)
{
    juce::GlyphArrangement ga; ga.addLineOfText (f, s, 0.0f, 0.0f);
    return ga.getBoundingBox (0, -1, true).getWidth();
}

// Draws "Re&set" as Re<u>s</u>et. Returns the shortcut letter (lower case) or 0.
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

namespace vvui
{
juce::Typeface::Ptr uiTypeface (bool bold)
{
    static const juce::Typeface::Ptr regular = juce::Typeface::createSystemTypefaceFor (BinaryData::BarlowRegular_ttf, (size_t) BinaryData::BarlowRegular_ttfSize);
    static const juce::Typeface::Ptr semi    = juce::Typeface::createSystemTypefaceFor (BinaryData::BarlowSemiBold_ttf, (size_t) BinaryData::BarlowSemiBold_ttfSize);
    return bold ? semi : regular;
}
juce::Typeface::Ptr gothTypeface()
{
    static const juce::Typeface::Ptr t = juce::Typeface::createSystemTypefaceFor (BinaryData::UnifrakturMaguntiaBook_ttf, (size_t) BinaryData::UnifrakturMaguntiaBook_ttfSize);
    return t;
}
namespace
{
    float gothRunWidth (const juce::String& run, const juce::Font& f) { return juce::GlyphArrangement::getStringWidth (f, run); }
    float vWidth (float h, bool upper) { return h * (upper ? 0.56f : 0.40f); }
    // broad-nib V: heavy left stroke, hairline right stroke, sharp point on the baseline, angled flags at the top
    void drawV (juce::Graphics& g, float x, float baseline, float capH, float w)
    {
        const float top = baseline - capH, th = w * 0.36f, hair = juce::jmax (1.2f, w * 0.12f), mid = x + w * 0.52f;
        juce::Path p;
        p.startNewSubPath (x + w * 0.02f, top + capH * 0.10f);       // left flag
        p.lineTo (x + w * 0.02f + th, top);
        p.lineTo (mid + th * 0.15f, baseline - capH * 0.18f);
        p.lineTo (x + w - hair, top + capH * 0.06f);                   // right hairline
        p.lineTo (x + w, top + capH * 0.06f + hair);
        p.lineTo (mid, baseline);                                      // sharp point
        p.closeSubPath();
        g.fillPath (p);
    }
}
float gothTextWidth (const juce::String& text, float h)
{
    const auto f = gothFont (h); float w = 0.0f; juce::String run;
    for (auto c : text)
    {
        if (c == 'V' || c == 'v') { w += gothRunWidth (run, f) + vWidth (h, c == 'V') + h * 0.04f; run.clear(); }
        else run << juce::String::charToString (c);
    }
    return w + gothRunWidth (run, f);
}
void drawGothText (juce::Graphics& g, const juce::String& text, juce::Rectangle<float> area, float h, juce::Justification j)
{
    const auto f = gothFont (h); g.setFont (f);
    const float total = gothTextWidth (text, h);
    float x = area.getX();
    if (j.testFlags (juce::Justification::horizontallyCentred)) x = area.getCentreX() - total * 0.5f;
    else if (j.testFlags (juce::Justification::right)) x = area.getRight() - total;
    const float capH = h * 0.74f, xH = h * 0.42f;   // measured off the rendered UnifrakturMaguntia caps / x-height
    const float baseline = std::round (area.getCentreY() + capH * 0.5f);
    juce::String run;
    auto flush = [&] { if (run.isEmpty()) return; g.drawSingleLineText (run, (int) std::round (x), (int) std::round (baseline)); x += gothRunWidth (run, f); run.clear(); };
    for (auto c : text)
    {
        if (c == 'V' || c == 'v')
        {
            flush(); const bool up = c == 'V'; const float w = vWidth (h, up);
            drawV (g, x + h * 0.02f, baseline, up ? capH : xH, w); x += w + h * 0.04f;
        }
        else run << juce::String::charToString (c);
    }
    flush();
}
void drawCross (juce::Graphics& g, juce::Point<float> c, float s, float th, bool inverted)
{
    const float arm = inverted ? 0.28f : -0.28f;   // the cross bar sits a little above the centre (below when inverted)
    g.fillRect (juce::Rectangle<float> (th, s).withCentre (c));
    g.fillRect (juce::Rectangle<float> (s * 0.62f, th).withCentre ({ c.x, c.y + arm * s * 0.5f * 1.4f }));
}
void drawTriangle (juce::Graphics& g, juce::Point<float> c, float s, float th, bool down)
{
    const float h = s * 0.866f, d = down ? -1.0f : 1.0f;
    juce::Path p; p.addTriangle (c.x, c.y - d * h * 0.5f, c.x - s * 0.5f, c.y + d * h * 0.5f, c.x + s * 0.5f, c.y + d * h * 0.5f);
    g.strokePath (p, juce::PathStrokeType (th));
}
} // namespace vvui

//==============================================================================
namespace vvui
{
PopupOverlay::PopupOverlay() { setWantsKeyboardFocus (false); setMouseClickGrabsKeyboardFocus (false); setVisible (false); setInterceptsMouseClicks (true, true); }

void PopupOverlay::show (juce::Point<int> where, std::vector<Item> newItems)
{
    items = std::move (newItems);
    const auto f = uiFont (13.0f);
    float w = 150.0f;
    for (auto& it : items) w = juce::jmax (w, textWidth (f, stripAmp (it.text.upToFirstOccurrenceOf ("\t", false, false))) + textWidth (uiFont (11.0f), it.text.fromFirstOccurrenceOf ("\t", false, false)) + 52.0f);
    const int colW = juce::jmin ((int) w, juce::jmax (150, getWidth() - 8));
    // lay the rows out top to bottom; a menu taller than the window continues in the next column
    const int maxH = juce::jmax (60, getHeight() - 16);
    rects.clear();
    int col = 0, y = 4, tallest = 0;
    for (auto& it : items)
    {
        const int need = (it.separatorAbove && y > 4 ? 6 : 0) + 24;
        if (y + need + 4 > maxH && y > 4) { ++col; y = 4; }
        if (it.separatorAbove && y > 4) y += 6;
        rects.push_back ({ col * colW + 2, y, colW - 4, 24 });
        y += 24; tallest = juce::jmax (tallest, y + 4);
    }
    const int cols = col + 1;
    panel = { where.x, where.y, juce::jmin (cols * colW, juce::jmax (150, getWidth() - 8)), tallest };
    panel.setPosition (juce::jlimit (4, juce::jmax (4, getWidth() - panel.getWidth() - 4), panel.getX()),
                       juce::jlimit (4, juce::jmax (4, getHeight() - panel.getHeight() - 4), panel.getY()));
    for (auto& r : rects) r.translate (panel.getX(), panel.getY());
    hover = -1; open = true;
    setVisible (true); toFront (false);
    hostkeys::remember (*this);                          // which host window has the keyboard right now
    setWantsKeyboardFocus (true); grabKeyboardFocus();   // only while the menu is open, so its shortcut letters work
    repaint();
}

void PopupOverlay::dismiss()
{
    const bool wasOpen = open;
    open = false; setWantsKeyboardFocus (false); giveAwayKeyboardFocus(); setVisible (false);
    if (wasOpen) hostkeys::release (*this);   // native focus back to the host window (Space = play / pause keeps working)
}

juce::Rectangle<int> PopupOverlay::rowBounds (int i) const { return i >= 0 && i < (int) rects.size() ? rects[(size_t) i] : juce::Rectangle<int>(); }
int PopupOverlay::itemAt (juce::Point<int> p) const
{
    for (int i = 0; i < (int) items.size(); ++i) if (rowBounds (i).contains (p)) return i;
    return -1;
}

void PopupOverlay::paint (juce::Graphics& g)
{
    if (! open) return;
    g.setColour (juce::Colours::black.withAlpha (0.35f)); g.fillRoundedRectangle (panel.translated (2, 3).toFloat(), 6.0f);
    g.setColour (juce::Colour (0xff202020)); g.fillRoundedRectangle (panel.toFloat(), 6.0f);
    g.setColour (kPri.withAlpha (0.7f)); g.drawRoundedRectangle (panel.toFloat().reduced (0.5f), 6.0f, 1.0f);
    const auto f = uiFont (13.0f);
    for (int i = 0; i < (int) items.size(); ++i)
    {
        auto& it = items[(size_t) i]; auto r = rowBounds (i);
        if (it.separatorAbove && r.getY() > panel.getY() + 8) { g.setColour (kDim.withAlpha (0.35f)); g.fillRect (r.getX() + 6, r.getY() - 4, r.getWidth() - 12, 1); }
        if (i == hover && it.enabled) { g.setColour (kSec.darker (0.5f)); g.fillRoundedRectangle (r.toFloat(), 3.0f); }
        g.setColour ((it.enabled ? juce::Colours::white : kDim.withAlpha (0.6f)));
        if (it.ticked)
        {
            juce::Path tick; auto t = juce::Rectangle<float> ((float) r.getX() + 6, (float) r.getCentreY() - 5, 10, 10);
            tick.startNewSubPath (t.getX(), t.getCentreY()); tick.lineTo (t.getX() + 3.5f, t.getBottom() - 1); tick.lineTo (t.getRight(), t.getY() + 1);
            g.setColour (kPri); g.strokePath (tick, juce::PathStrokeType (2.0f)); g.setColour (juce::Colours::white);
        }
        const auto label = it.text.upToFirstOccurrenceOf ("\t", false, false), hint = it.text.fromFirstOccurrenceOf ("\t", false, false);
        drawMenuText (g, r.withTrimmedLeft (24), label, f);
        if (hint.isNotEmpty()) { g.setColour (kDim); g.setFont (uiFont (11.0f)); g.drawText (hint, r.withTrimmedRight (8), juce::Justification::centredRight, false); }
    }
}

void PopupOverlay::mouseMove (const juce::MouseEvent& e) { const int h = itemAt (e.getPosition()); if (h != hover) { hover = h; repaint(); } }
void PopupOverlay::mouseDown (const juce::MouseEvent& e)
{
    const int i = itemAt (e.getPosition());
    if (i >= 0 && items[(size_t) i].enabled) trigger (i); else dismiss();
}
void PopupOverlay::trigger (int i)
{
    auto fn = items[(size_t) i].action;
    dismiss();
    if (fn) fn();
}
bool PopupOverlay::keyPressed (const juce::KeyPress& k)
{
    if (! open) return false;
    if (k.isKeyCode (juce::KeyPress::escapeKey)) { dismiss(); return true; }
    if (k.getModifiers().isCommandDown() || k.getModifiers().isAltDown()) return false;
    const int n = (int) items.size();
    if (k.isKeyCode (juce::KeyPress::downKey) || k.isKeyCode (juce::KeyPress::upKey))
    {
        const int d = k.isKeyCode (juce::KeyPress::downKey) ? 1 : -1;
        int i = hover;
        for (int tries = 0; tries < n; ++tries) { i = (i + d + n) % n; if (items[(size_t) i].enabled) break; }
        hover = i; repaint(); return true;
    }
    if (k.isKeyCode (juce::KeyPress::returnKey) && hover >= 0 && items[(size_t) hover].enabled) { trigger (hover); return true; }
    const auto c = juce::CharacterFunctions::toLowerCase (k.getTextCharacter());
    if (c != 0)
        for (int i = 0; i < n; ++i)
            if (items[(size_t) i].enabled && shortcutOf (items[(size_t) i].text) == c) { trigger (i); return true; }
    return false; // not ours (Space, transport keys, ...): let it travel on to the host
}

//------------------------------------------------------------------------------
UpdateBanner::UpdateBanner()
{
    for (auto* b : { &update, &later, &skip }) addAndMakeVisible (b);
    update.onClick = [this] { if (onUpdate) onUpdate(); };
    later.onClick = [this] { if (onLater) onLater(); };
    skip.onClick = [this] { if (onSkip) onSkip(); };
    setVisible (false);
}
void UpdateBanner::show (const vv::upd::Info& i)
{
    title = "v" + i.version + " AVAILABLE";
    setVisible (true); toFront (false); repaint();
}
void UpdateBanner::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour (juce::Colour (0xff202020)); g.fillRoundedRectangle (r, 6.0f);
    g.setColour (kSec.withAlpha (0.85f)); g.drawRoundedRectangle (r.reduced (0.5f), 6.0f, 1.0f);
    g.setColour (kSec); g.fillEllipse (10.0f, r.getCentreY() - 3.0f, 6.0f, 6.0f);
    g.setColour (juce::Colours::white); g.setFont (uiFont (12.0f, true));
    g.drawText (title, 22, 0, 110, getHeight(), juce::Justification::centredLeft, false);
}
void UpdateBanner::resized()
{
    int x = getWidth() - 6; const int y = 4, h = getHeight() - 8;
    skip.setBounds (x - 118, y, 118, h); x -= 118 + 4;
    later.setBounds (x - 52, y, 52, h); x -= 52 + 4;
    update.setBounds (x - 60, y, 60, h);
}
} // namespace vvui

//==============================================================================
using Panel = vvui::Panel;

Panel::Look::Look()
{
    setDefaultSansSerifTypeface (vvui::uiTypeface (false));
    setColour (juce::Slider::rotarySliderFillColourId, kPri);
    setColour (juce::Slider::rotarySliderOutlineColourId, kTrack);
    setColour (juce::Slider::thumbColourId, kSec);
    setColour (juce::Slider::textBoxTextColourId, juce::Colours::white);
    setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::textBoxHighlightColourId, kSec.darker (0.3f));
    setColour (juce::Label::textColourId, kDim);
    setColour (juce::ComboBox::backgroundColourId, kPanel);
    setColour (juce::ComboBox::textColourId, juce::Colours::white);
    setColour (juce::ComboBox::outlineColourId, kPri.withAlpha (0.55f));
    setColour (juce::ComboBox::arrowColourId, kPri);
    setColour (juce::PopupMenu::backgroundColourId, kPanel);
    setColour (juce::PopupMenu::textColourId, juce::Colours::white);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, kSec.darker (0.5f));
    setColour (juce::TextButton::buttonColourId, kTrack);
    setColour (juce::TextButton::textColourOffId, juce::Colours::white);
}

void Panel::Look::drawCornerResizer (juce::Graphics& g, int w, int h, bool over, bool down)
{
    g.setColour (kPri.withAlpha (down ? 1.0f : over ? 0.9f : 0.5f));
    for (int i = 1; i <= 3; ++i)
    {
        const float o = (float) i * 4.0f;
        g.drawLine ((float) w - o, (float) h - 1.0f, (float) w - 1.0f, (float) h - o, 1.4f);
    }
}

void Panel::Look::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, juce::Slider& s)
{
    const auto b = juce::Rectangle<int> (x, y, w, h).toFloat().reduced (6.0f);
    const float d = juce::jmin (b.getWidth(), b.getHeight()), r = d * 0.5f;
    const auto c = b.getCentre();
    const float ring = juce::jmax (3.0f, d * 0.075f), rr = r - ring * 0.5f;
    const float ang = a0 + pos * (a1 - a0);
    // knob body
    g.setGradientFill (juce::ColourGradient (juce::Colour (0xff272727), c.x, c.y - r, juce::Colour (0xff111111), c.x, c.y + r, false));
    g.fillEllipse (c.x - rr + ring, c.y - rr + ring, (rr - ring) * 2.0f, (rr - ring) * 2.0f);
    // track
    juce::Path track; track.addCentredArc (c.x, c.y, rr, rr, 0.0f, a0, a1, true);
    g.setColour (kTrack); g.strokePath (track, juce::PathStrokeType (ring, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    // value arc (bipolar controls grow from the middle)
    const bool bipolar = s.getMinimum() < 0.0 && s.getMaximum() > 0.0;
    const float zero = bipolar ? (float) s.valueToProportionOfLength (0.0) : 0.0f;
    const float from = a0 + zero * (a1 - a0);
    if (std::fabs (ang - from) > 0.01f)
    {
        juce::Path val; val.addCentredArc (c.x, c.y, rr, rr, 0.0f, juce::jmin (from, ang), juce::jmax (from, ang), true);
        g.setColour (kPri.withAlpha (0.25f)); g.strokePath (val, juce::PathStrokeType (ring + 4.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour (kPri); g.strokePath (val, juce::PathStrokeType (ring, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    // pointer
    const float pr1 = (rr - ring) * 0.35f, pr2 = (rr - ring) * 0.88f;
    juce::Path p; p.startNewSubPath (c.x + std::sin (ang) * pr1, c.y - std::cos (ang) * pr1); p.lineTo (c.x + std::sin (ang) * pr2, c.y - std::cos (ang) * pr2);
    g.setColour (kSec); g.strokePath (p, juce::PathStrokeType (2.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    // 1.3.0 macro rings (Serum style): an arc from the knob's value to where the macro takes it at full; the macro a ring drag / Alt-drag
    // adjusts is the bright outer one, other macros on this knob are thin inner hairlines
    auto& props = s.getProperties();
    if (auto* mods = props["vvMods"].getArray())
    {
        const int focus = (int) props["vvFocus"];
        for (int pass = 0; pass < 2; ++pass)
            for (auto& mv : *mods)
            {
                const int m = (int) mv[0]; const float amt = (float) (double) mv[1];
                const bool f = m == focus;
                if ((pass == 0) == f) continue;   // others first, the focused one on top
                const float to = juce::jlimit (0.0f, 1.0f, pos + amt), angTo = a0 + to * (a1 - a0);
                const float rad = f ? r + 3.0f : r + 0.6f;
                if (std::fabs (angTo - ang) > 0.005f)
                {
                    juce::Path arc; arc.addCentredArc (c.x, c.y, rad, rad, 0.0f, juce::jmin (ang, angTo), juce::jmax (ang, angTo), true);
                    g.setColour (f ? (amt < 0 ? kSec : kPri) : kDim.withAlpha (0.8f));
                    g.strokePath (arc, juce::PathStrokeType (f ? 2.2f : 1.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
                }
                if (f) { g.setColour (kPri); g.fillEllipse (c.x + std::sin (angTo) * rad - 2.2f, c.y - std::cos (angTo) * rad - 2.2f, 4.4f, 4.4f); }
            }
    }
    // drop target while a macro is dragged over this knob: 1 = will be added, 2 = already a target (no duplicate)
    if (const int drop = (int) props["vvDrop"]; drop > 0)
    {
        g.setColour (kPri.withAlpha (drop == 1 ? 0.16f : 0.07f)); g.fillEllipse (c.x - r - 4.0f, c.y - r - 4.0f, (r + 4.0f) * 2.0f, (r + 4.0f) * 2.0f);
        g.setColour (kPri.withAlpha (drop == 1 ? 1.0f : 0.5f)); g.drawEllipse (c.x - r - 4.0f, c.y - r - 4.0f, (r + 4.0f) * 2.0f, (r + 4.0f) * 2.0f, drop == 1 ? 2.0f : 1.0f);
    }
}

void vvui::MacroHandle::paint (juce::Graphics& g)
{
    // six-dot grip in a rounded box
    const auto b = getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (kPri.withAlpha (hot ? 0.22f : 0.08f)); g.fillRoundedRectangle (b, 3.0f);
    g.setColour (kPri.withAlpha (hot ? 0.9f : 0.45f)); g.drawRoundedRectangle (b, 3.0f, 1.0f);
    g.setColour (hot ? kPri : kSec);
    for (int i = 0; i < 2; ++i) for (int j = 0; j < 3; ++j)
        g.fillEllipse (b.getCentreX() - 3.0f + (float) i * 4.0f, b.getCentreY() - 5.0f + (float) j * 4.0f, 2.0f, 2.0f);
}

void Panel::Look::drawToggleButton (juce::Graphics& g, juce::ToggleButton& b, bool highlighted, bool)
{
    auto r = b.getLocalBounds().toFloat().reduced (1.0f);
    const bool on = b.getToggleState();
    g.setColour (on ? kPri.withAlpha (0.20f) : kTrack); g.fillRoundedRectangle (r, 3.0f);
    g.setColour (on ? kPri : kDim.withAlpha (highlighted ? 0.9f : 0.6f)); g.drawRoundedRectangle (r, 3.0f, 1.0f);
    const float d = r.getHeight() - 6.0f;
    const float cx = on ? r.getRight() - 3.0f - d : r.getX() + 3.0f;
    g.setColour (on ? kPri : kDim); g.fillRoundedRectangle (cx, r.getY() + 3.0f, d, d, 2.0f);
    g.setFont (uiFont (9.0f, true)); g.setColour (on ? kPri : kDim);
    g.drawText (on ? "ON" : "OFF", r.withTrimmedLeft (on ? 5.0f : d + 6.0f).withTrimmedRight (on ? d + 6.0f : 3.0f), juce::Justification::centred, false);
}

void Panel::Look::drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour& c, bool highlighted, bool down)
{
    auto r = b.getLocalBounds().toFloat().reduced (0.5f);
    if (b.getButtonText() == "TP LIMIT -1 dBTP")   // 1.4.0: lit when the true-peak limiter is on
    {
        const bool on = b.getToggleState();
        g.setColour (on ? kPri.withAlpha (highlighted ? 0.28f : 0.18f) : kTrack); g.fillRoundedRectangle (r, 3.0f);
        g.setColour (on ? kPri.withAlpha (0.9f) : kDim.withAlpha (highlighted ? 0.9f : 0.55f)); g.drawRoundedRectangle (r, 3.0f, 1.0f);
        return;
    }
    g.setColour (c.brighter (down ? 0.4f : highlighted ? 0.2f : 0.0f)); g.fillRoundedRectangle (r, 3.0f);
    g.setColour (kPri.withAlpha (0.55f)); g.drawRoundedRectangle (r, 3.0f, 1.0f);
}

//==============================================================================
namespace vvui
{
Panel::KnobBox& Panel::addKnob (const char* id, const char* name)
{
    auto& k = *knobBoxes.emplace_back (std::make_unique<KnobBox>());
    k.slider.setLookAndFeel (&look);
    k.slider.setTextBoxStyle (juce::Slider::TextBoxBelow, true, 86, 18);   // read-only: a click on the number must not open an editor (typing is in the right-click menu)
    addAndMakeVisible (k.slider);
    k.label.setText (name, juce::dontSendNotification);
    k.label.setJustificationType (juce::Justification::centred);
    k.label.setLookAndFeel (&look);
    addAndMakeVisible (k.label);
    k.att = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, id, k.slider);
    auto* prm = proc.apvts.getParameter (id);
    jassert (prm != nullptr);
    k.slider.setDoubleClickReturnValue (true, prm->convertFrom0to1 (prm->getDefaultValue()));   // double-click resets to the default
    k.slider.textFromValueFunction = [prm] (double v)
    {
        auto t = prm->getText (prm->convertTo0to1 ((float) v), 0);
        const auto u = prm->getLabel();
        return u.isEmpty() ? t : t + " " + u;
    };
    k.slider.valueFromTextFunction = [prm] (const juce::String& s) { return (double) prm->convertFrom0to1 (prm->getValueForText (s)); };
    k.slider.updateText();
    paramOf.push_back ({ &k.slider, id });
    k.slider.onContextMenu = [this, id = juce::String (id)] (vvui::Knob& kn, juce::Point<int> screenPos) { showParamMenu (id, &kn, getLocalPoint (nullptr, screenPos)); };
    k.slider.onClickIntercept = [this, id = juce::String (id)] (vvui::Knob&) { return learnMacro >= 0 && learnClick (id); };
    if (! juce::String (id).startsWith ("macro"))
    {
        k.slider.onModDown = [this, id = juce::String (id)] (vvui::Knob& kn, const juce::MouseEvent& e) { return modDown (id, kn, e); };
        k.slider.onModDrag = [this, id = juce::String (id)] (vvui::Knob&, const juce::MouseEvent& e) { modDrag (id, e); };
        k.slider.onModUp   = [this] (vvui::Knob&, const juce::MouseEvent&) { ringMacro = -1; ringId = {}; };
    }
    return k;
}

Panel::Combo& Panel::addCombo (const char* id, const char* name)
{
    auto& c = *combos.emplace_back (std::make_unique<Combo>());
    c.box.setLookAndFeel (&look);
    c.box.addItemList (proc.apvts.getParameter (id)->getAllValueStrings(), 1);
    addAndMakeVisible (c.box);
    c.label.setText (name, juce::dontSendNotification);
    c.label.setJustificationType (juce::Justification::centredLeft);
    c.label.setLookAndFeel (&look);
    addAndMakeVisible (c.label);
    c.att = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment> (proc.apvts, id, c.box);
    paramOf.push_back ({ &c.box, id }); c.box.addMouseListener (this, true);
    return c;
}

Panel::Tog& Panel::addTog (const char* id, const char* name)
{
    auto& t = *togs.emplace_back (std::make_unique<Tog>());
    t.button.setLookAndFeel (&look);
    addAndMakeVisible (t.button);
    t.label.setText (name, juce::dontSendNotification);
    t.label.setJustificationType (juce::Justification::centredLeft);
    t.label.setLookAndFeel (&look);
    addAndMakeVisible (t.label);
    t.att = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, id, t.button);
    paramOf.push_back ({ &t.button, id }); t.button.addMouseListener (this, false);
    return t;
}

void Panel::applySectionState (Section& s, bool on)
{
    s.on = on;
    s.power.setToggleState (on, juce::dontSendNotification);
    for (auto* c : s.members) c->setAlpha (on ? 1.0f : 0.4f);
    repaint();
}

void Panel::addSection (Section& s, const char* paramId)
{
    s.power.setLookAndFeel (&look);
    s.power.setClickingTogglesState (false);
    addAndMakeVisible (s.power);
    auto* prm = proc.apvts.getParameter (paramId);
    s.att = std::make_unique<juce::ParameterAttachment> (*prm, [this, &s] (float v) { applySectionState (s, v > 0.5f); }, &proc.undoManager);
    s.power.onClick = [&s] { s.att->setValueAsCompleteGesture (s.on ? 0.0f : 1.0f); };
    paramOf.push_back ({ &s.power, paramId }); s.power.addMouseListener (this, false);
    s.att->sendInitialUpdate();
}

Panel::KnobBox* Panel::knobFor (const juce::String& id)
{
    for (auto& pr : paramOf)
        if (pr.second == id)
            for (auto& k : knobBoxes) if (&k->slider == pr.first) return k.get();
    return nullptr;
}

Panel::Panel (VvitchProcessor& p, juce::AudioProcessorEditor& o) : proc (p), owner (o)
{
    const auto& sp = panelSpec();
    if (! sp.display.isEmpty()) { disp = makeDisplay (proc, *this); if (disp) addAndMakeVisible (*disp); }
    for (auto& ss : sp.secs)
    {
        auto& sec = *sections.emplace_back (std::make_unique<Section>());
        sec.spec = &ss;
        for (auto& c : ss.ctls)
        {
            if (c.kind == 'k')      { auto& k = addKnob (c.id, c.label);  sec.members.insert (sec.members.end(), { &k.slider, &k.label }); }
            else if (c.kind == 'c') { auto& k = addCombo (c.id, c.label); sec.members.insert (sec.members.end(), { &k.box, &k.label }); }
            else                    { auto& k = addTog (c.id, c.label);   sec.members.insert (sec.members.end(), { &k.button, &k.label }); }
        }
        if (ss.powerId != nullptr) addSection (sec, ss.powerId);
    }

    for (auto* b : { &undoBtn, &redoBtn })
    {
        b->setLookAndFeel (&look); addAndMakeVisible (*b);
        b->setWantsKeyboardFocus (false); b->setMouseClickGrabsKeyboardFocus (false);
    }
    {   // 1.4.0
        tpBtn.setLookAndFeel (&look); addAndMakeVisible (tpBtn);
        tpBtn.setWantsKeyboardFocus (false); tpBtn.setMouseClickGrabsKeyboardFocus (false);
        tpBtn.setClickingTogglesState (true);
        tpBtn.setTooltip ("True-peak output limiter: keeps the output at or under -1 dBTP");
        tpAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, "tplimit", tpBtn);
    }
    undoBtn.onClick = [this] { proc.undoManager.undo(); };
    redoBtn.onClick = [this] { proc.undoManager.redo(); };

    for (auto* b : { &presetPrev, &presetBtn, &presetNext })
    {
        b->setLookAndFeel (&look); addAndMakeVisible (*b);
        b->setWantsKeyboardFocus (false); b->setMouseClickGrabsKeyboardFocus (false);
    }
    presetPrev.setTooltip ("Previous preset"); presetNext.setTooltip ("Next preset"); presetBtn.setTooltip ("Presets: factory, user, save / load");
    presetPrev.onClick = [this] { proc.presets.step (-1); refreshPresetName(); };
    presetNext.onClick = [this] { proc.presets.step (+1); refreshPresetName(); };
    presetBtn.onClick  = [this] { showPresetMenu(); };
    refreshPresetName();

    addChildComponent (banner);
    banner.setLookAndFeel (&look);
    for (auto* b : { &banner.update, &banner.later, &banner.skip }) { b->setWantsKeyboardFocus (false); b->setMouseClickGrabsKeyboardFocus (false); }
    banner.onUpdate = [this]
    {
        const auto page = vv::upd::pageForUrl (bannerInfo.url);
        if (vv::upd::isTrustedUrl (page)) juce::URL (page).launchInDefaultBrowser();
        banner.setVisible (false); footerNote = {}; repaint();
    };
    banner.onLater = [this] { banner.setVisible (false); footerNote = {}; repaint(); };
    banner.onSkip = [this]
    {
        auto s = vv::upd::Settings::load(); s.skipVersion = bannerInfo.version; s.save();
        banner.setVisible (false); footerNote = {}; repaint();
    };
    for (int m = 0; m < VvitchProcessor::kMacros; ++m)   // 1.3.0 drag handles (the macro name drags too)
    {
        auto& h = handles[(size_t) m]; h = std::make_unique<vvui::MacroHandle>(); h->macro = m;
        h->setTooltip ("Drag onto any knob to make it a target of this macro");
        h->onDown  = [this] (int mi, const juce::MouseEvent& e) { macroDown (mi, e, e.eventComponent != handles[(size_t) mi].get()); };
        h->onDrag  = [this] (int mi, const juce::MouseEvent& e) { macroDrag (mi, e); };
        h->onUp    = [this] (int mi, const juce::MouseEvent& e) { macroUp (mi, e); };
        h->onHover = [this] (int mi, const juce::MouseEvent& e) { if (dragMacro < 0 && e.eventComponent == handles[(size_t) mi].get()) setNote ("Drag " + macroLabel (mi) + " onto any knob to assign it  -  then drag the ring (or Alt + drag the knob) for the amount"); };
        addAndMakeVisible (*h);
        if (auto* k = knobFor ("macro" + juce::String (m + 1))) k->label.addMouseListener (h.get(), false);
    }
    refreshModRings();
    addChildComponent (popup);

    updatesOn = vv::upd::Settings::load().enabled;
    setWantsKeyboardFocus (false);            // never hold keyboard focus: Space & co. must keep driving the host transport
    setMouseClickGrabsKeyboardFocus (false);
    hostkeys::noKeyboardFocus (*this, &popup);   // no child (incl. the sliders' value labels and the display's buttons) may keep keyboard focus
    popup.setWantsKeyboardFocus (false);
    startTimerHz (10);                        // remembers the host's focused window; safety net, see timerCallback
    setSize (VvitchProcessor::kBaseW, VvitchProcessor::kBaseH);
    // update check: after the editor is up, on a background thread, at most once per 24 h, silent on failure
    juce::MessageManager::callAsync ([sp2 = juce::Component::SafePointer<Panel> (this)] { if (sp2 != nullptr) sp2->startUpdateCheck(); });
}

Panel::~Panel()
{
    stopTimer();
    for (int m = 0; m < VvitchProcessor::kMacros; ++m) if (auto* k = knobFor ("macro" + juce::String (m + 1))) k->label.removeMouseListener (handles[(size_t) m].get());
    checker.cancelAndWait();
    disp.reset();
    for (auto& k : knobBoxes) { k->slider.setLookAndFeel (nullptr); k->label.setLookAndFeel (nullptr); }
    for (auto& c : combos) { c->box.setLookAndFeel (nullptr); c->label.setLookAndFeel (nullptr); }
    for (auto& t : togs) { t->button.setLookAndFeel (nullptr); t->label.setLookAndFeel (nullptr); }
    for (auto& s : sections) { s->power.setLookAndFeel (nullptr); s->label.setLookAndFeel (nullptr); }
    undoBtn.setLookAndFeel (nullptr); redoBtn.setLookAndFeel (nullptr);
    for (auto* b : { &presetPrev, &presetBtn, &presetNext }) b->setLookAndFeel (nullptr);
    banner.setLookAndFeel (nullptr);
}

// Only acts when the plug-in window really holds the native keyboard focus and nothing needs it (no popup, no value being typed, no combo menu):
// then the focus goes back to the host. Normally it never fires, because nothing in the editor asks for focus.
void Panel::timerCallback()
{
    hostkeys::remember (*this);
   #if VV_FOCUS_NET
    if (! popup.isOpen()) hostkeys::release (*this);
   #endif
    undoBtn.setAlpha (proc.undoManager.canUndo() ? 1.0f : 0.4f);
    redoBtn.setAlpha (proc.undoManager.canRedo() ? 1.0f : 0.4f);
    if (proc.presets.changeCount() != lastPresetChange || presetBtn.getButtonText() != proc.presets.currentName()) refreshPresetName();
    const bool showBar = ! banner.isVisible();
    for (auto* b : { &presetPrev, &presetBtn, &presetNext }) if (b->isVisible() != showBar) b->setVisible (showBar);
    refreshRackLabels();
    const auto map = proc.macroMapString();
    if (map != lastMap) { lastMap = map; refreshModRings(); repaint(); }
}

// FX slot knob labels follow the slot type; macro labels show the (user-editable) macro names.
void Panel::refreshRackLabels()
{
    for (int n = 1; n <= vv::fx::kSlots; ++n)
    {
        const int type = (int) proc.apvts.getRawParameterValue ("fx" + juce::String (n) + "Type")->load();
        if (auto* k = knobFor ("fx" + juce::String (n) + "A")) if (k->label.getText() != vv::fx::labelA (type)) k->label.setText (vv::fx::labelA (type), juce::dontSendNotification);
        if (auto* k = knobFor ("fx" + juce::String (n) + "B")) if (k->label.getText() != vv::fx::labelB (type)) k->label.setText (vv::fx::labelB (type), juce::dontSendNotification);
    }
    for (int m = 0; m < VvitchProcessor::kMacros; ++m)
        if (auto* k = knobFor ("macro" + juce::String (m + 1)))
        {
            if (! k->label.isBeingEdited() && k->label.getText() != proc.macroName (m)) k->label.setText (proc.macroName (m), juce::dontSendNotification);
            if (! k->label.isEditableOnDoubleClick())
            {
                k->label.setEditable (false, true, false);
                k->label.setTooltip ("Double-click to rename this macro");
                k->label.onTextChange = [this, m, k] { proc.setMacroName (m, k->label.getText()); k->label.setText (proc.macroName (m), juce::dontSendNotification); hostkeys::releaseLater (*this); };
            }
        }
}

void Panel::refreshPresetName()
{
    lastPresetChange = proc.presets.changeCount();
    presetBtn.setButtonText (proc.presets.currentName());
}

// Preset menu: save / load / folder, then every factory preset and every user preset (ticked = current). Long lists flow into columns.
void Panel::showPresetMenu()
{
    auto& pm = proc.presets;
    std::vector<vvui::PopupOverlay::Item> v;
    auto safe = juce::Component::SafePointer<Panel> (this);
    v.push_back ({ "&Save preset as...", [this, safe]
    {
        auto& pm2 = proc.presets;
        pm2.userDir().createDirectory();
        chooser = std::make_unique<juce::FileChooser> ("Save preset", pm2.userFileFor (pm2.currentName()), juce::String ("*") + vv::PresetManager::kExt, true);
        chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::warnAboutOverwriting,
                              [this, safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr) return;
            auto f = fc.getResult();
            if (f != juce::File())
            {
                f = f.withFileExtension (vv::PresetManager::kExt);
                setNote (proc.presets.saveFile (f, f.getFileNameWithoutExtension()) ? "Saved preset: " + f.getFileNameWithoutExtension() : juce::String ("Could not save the preset"));
                refreshPresetName();
            }
            hostkeys::releaseLater (*this);
        });
    } });
    v.push_back ({ "&Load preset file...", [this, safe]
    {
        chooser = std::make_unique<juce::FileChooser> ("Load preset", proc.presets.userDir(), juce::String ("*") + vv::PresetManager::kExt, true);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [this, safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr) return;
            const auto f = fc.getResult();
            if (f != juce::File()) { setNote (proc.presets.loadFile (f) ? "Loaded preset: " + proc.presets.currentName() : juce::String ("Not a preset for this plug-in")); refreshPresetName(); }
            hostkeys::releaseLater (*this);
        });
    } });
    v.push_back ({ "&Open user preset folder", [this]
    {
        auto d = proc.presets.userDir(); d.createDirectory();
        d.startAsProcess();
        hostkeys::releaseLater (*this);
    } });
    v.push_back ({ "&Previous preset\t<", [this] { proc.presets.step (-1); refreshPresetName(); } });
    v.push_back ({ "&Next preset\t>", [this] { proc.presets.step (+1); refreshPresetName(); } });
    const auto users = pm.userFiles();
    const int cur = pm.indexOfCurrent (users);
    for (int i = 0; i < pm.numFactory(); ++i)
    {
        const auto& fp = vv::factoryPresets()[(size_t) i];
        vvui::PopupOverlay::Item it { juce::String (fp.name) + "\t" + juce::String (fp.category).toUpperCase(), [this, i] { proc.presets.loadFactory (i); refreshPresetName(); } };
        it.ticked = i == cur; it.separatorAbove = i == 0 || juce::String (fp.category) != vv::factoryPresets()[(size_t) i - 1].category;
        v.push_back (std::move (it));
    }
    for (int i = 0; i < users.size(); ++i)
    {
        const auto f = users[i];
        vvui::PopupOverlay::Item it { f.getFileNameWithoutExtension() + "\tuser", [this, f] { proc.presets.loadFile (f); refreshPresetName(); } };
        it.ticked = pm.numFactory() + i == cur; it.separatorAbove = i == 0;
        v.push_back (std::move (it));
    }
    popup.show ({ presetBtn.getX(), presetBtn.getBottom() + 2 }, std::move (v));
}

// Test hook for the preset bar (runs headless): no focus anywhere, prev / next walk and wrap, the menu lists everything and loads,
// and a user preset saved to the user folder comes back exactly.
juce::String Panel::auditPresets()
{
    juce::String out; bool ok = true;
    auto check = [&] (bool cond, const juce::String& what) { out << (cond ? "  ok   " : "  FAIL ") << what << "\n"; ok = ok && cond; };
    auto& pm = proc.presets;
    for (auto* b : { &presetPrev, &presetBtn, &presetNext }) check (! b->getWantsKeyboardFocus() && ! b->getMouseClickGrabsKeyboardFocus(), "preset button '" + b->getButtonText() + "' never takes focus");
    check (pm.numFactory() >= 41, juce::String (pm.numFactory()) + " factory presets (need >= 40 + Init)");
    juce::StringArray names; for (auto& f : vv::factoryPresets()) names.addIfNotAlreadyThere (f.name);
    check (names.size() == pm.numFactory(), "factory preset names are unique");
    pm.loadFactory (0); refreshPresetName();
    presetNext.onClick();
    check (presetBtn.getButtonText() == vv::factoryPresets()[1].name, "NEXT loads preset 2: " + presetBtn.getButtonText());
    presetPrev.onClick();
    presetPrev.onClick();
    const auto users0 = pm.userFiles();
    const juce::String expectLast = users0.isEmpty() ? juce::String (vv::factoryPresets().back().name) : users0.getLast().getFileNameWithoutExtension();
    check (presetBtn.getButtonText() == expectLast, "PREV from the first preset wraps to the last: " + presetBtn.getButtonText());
    showPresetMenu();
    auto t = popup.itemTexts();
    check (popup.isOpen() && t.size() >= pm.numFactory() + 5, "preset menu lists actions + all factory presets (" + juce::String (t.size()) + " items)");
    check (t.contains ("&Save preset as...") && t.contains ("&Load preset file...") && t.contains ("&Open user preset folder"), "menu has Save / Load / Folder with shortcut letters");
    const bool spaceUsed = popup.keyPressed (juce::KeyPress (juce::KeyPress::spaceKey));
    check (! spaceUsed, "Space is not consumed by the open preset menu");
    const juce::String pick = vv::factoryPresets()[3].name;
    check (popup.activate (pick) && ! popup.isOpen() && pm.currentName() == pick, "picking '" + pick + "' in the menu loads it");
    // user preset round trip
    auto* k = proc.apvts.getParameter (panelSpec().demoKnob);
    k->setValueNotifyingHost (0.123f);
    const auto file = pm.userFileFor ("Audit Preset");
    check (pm.saveFile (file, "Audit Preset") && file.existsAsFile(), "save a user preset into " + file.getParentDirectory().getFullPathName());
    pm.loadFactory (0);
    check (std::abs (k->getValue() - 0.123f) > 0.01f, "factory Init resets the knob");
    const bool loaded = pm.loadFile (file);
    check (loaded && std::abs (k->getValue() - 0.123f) < 2e-3f && pm.currentName() == "Audit Preset",
           "load the user preset back (loaded=" + juce::String ((int) loaded) + " value=" + juce::String (k->getValue(), 5) + " name=" + pm.currentName() + ")");
    showPresetMenu(); t = popup.itemTexts(); popup.dismiss();
    check (t.joinIntoString ("|").contains ("Audit Preset\tuser"), "user preset appears in the menu");
    juce::File bogus = file.getSiblingFile ("bogus" + juce::String (vv::PresetManager::kExt));
    bogus.replaceWithText ("<CMPLXTY_PRESET plugin=\"SomethingElse\" name=\"x\"/>");
    check (! pm.loadFile (bogus) && pm.currentName() == "Audit Preset", "a preset of another plug-in is refused");
    bogus.replaceWithText ("garbage <<<");
    check (! pm.loadFile (bogus), "a garbage file is refused");
    bogus.deleteFile(); file.deleteFile();
    pm.loadFactory (0); refreshPresetName();
    out << (ok ? "PRESET AUDIT OK\n" : "PRESET AUDIT FAILED\n");
    return out;
}

//==============================================================================
void Panel::startUpdateCheck (bool force)
{
    if (! force && ! vv::upd::Settings::load().enabled) return;
    checker.start ([this, force] (const vv::upd::Result& r)
    {
        if (r.ok && vv::upd::shouldNotify (r, vv::upd::Settings::load(), force)) showBanner (r.info);
        else if (force) { footerNote = r.ok ? juce::String (VvitchProcessor::kShortName) + " " + VV_VERSION_STRING + " is up to date" : juce::String ("Could not reach the update server"); repaint(); }
    }, force);
}

void Panel::showBanner (const vv::upd::Info& i)
{
    bannerInfo = i;
    banner.show (i);
    footerNote = i.notes.isNotEmpty() ? "What's new: " + i.notes : juce::String();
    resized(); repaint();
}

juce::Rectangle<int> Panel::updateLinkBounds() const { return footerArea.withTrimmedLeft (footerArea.getWidth() - 190).withTrimmedRight (14).reduced (0, 2); }

void Panel::showUpdateMenu()
{
    const bool on = vv::upd::Settings::load().enabled;
    std::vector<vvui::PopupOverlay::Item> v;
    v.push_back ({ "Check for &updates automatically", [this, on]
                   { auto s = vv::upd::Settings::load(); s.enabled = ! on; s.save(); updatesOn = s.enabled;
                     footerNote = s.enabled ? "Update check on (once a day, nothing is sent about you)" : "Update check off: the plugin never contacts the network"; repaint(); }, true, on });
    v.push_back ({ "Check &now", [this] { footerNote = "Checking..."; repaint(); startUpdateCheck (true); }, true, false });
    auto b = updateLinkBounds();
    popup.show ({ b.getRight() - 230, b.getY() - 70 }, std::move (v));
}

void Panel::resetAll()
{
    for (auto* prm : proc.getParameters())
        if (auto* r = dynamic_cast<juce::RangedAudioParameter*> (prm))
        {
            r->beginChangeGesture(); r->setValueNotifyingHost (r->getDefaultValue()); r->endChangeGesture();
        }
}

juce::String Panel::paramIdOf (juce::Component* c) const
{
    for (; c != nullptr && c != this; c = c->getParentComponent())
        for (auto& pr : paramOf) if (pr.first == c) return pr.second;
    return {};
}

// Right-click menu: our own items (with underlined shortcut letters) plus the host's own parameter menu when the host
// offers one (VST3 IComponentHandler3 -> automation lane, MIDI learn, ...). Without a host menu there is an "Automate" item
// that touches the parameter so the host registers it as the last-touched / automatable one.
void Panel::showParamMenu (const juce::String& id, vvui::Knob* knobPtr, juce::Point<int> pos)
{
    if (learnMacro >= 0) { endAssign(); return; }   // a right-click ends "click a knob to assign"
    auto* prm = id.isNotEmpty() ? proc.apvts.getParameter (id) : nullptr;
    juce::Component::SafePointer<vvui::Knob> knob (knobPtr);
    std::vector<vvui::PopupOverlay::Item> v;
    if (prm != nullptr)
    {
        v.push_back ({ knob != nullptr ? "&Reset to default\tdouble-click" : "&Reset to default", [prm]
                       { prm->beginChangeGesture(); prm->setValueNotifyingHost (prm->getDefaultValue()); prm->endChangeGesture(); } });
        if (knob != nullptr)
        {
            v.push_back ({ "&Type in value...", [knob] { if (knob != nullptr) knob->typeValue(); } });
            v.push_back ({ "&Copy value", [knob] { if (knob != nullptr) juce::SystemClipboard::copyTextToClipboard (knob->getTextFromValue (knob->getValue())); }, true, false, true });
            const auto clip = juce::SystemClipboard::getTextFromClipboard().trim();
            const bool pasteOk = clip.isNotEmpty() && clip.length() < 24 && clip.containsAnyOf ("0123456789");
            v.push_back ({ "&Paste value", [knob, clip, prm] { if (knob != nullptr) { prm->beginChangeGesture(); knob->setValue (knob->getValueFromText (clip), juce::sendNotificationSync); prm->endChangeGesture(); } }, pasteOk });
            // 1.2.0 macro assignment
            const int mi = id.startsWith ("macro") ? id.getTrailingIntValue() - 1 : -1;
            if (mi >= 0 && mi < VvitchProcessor::kMacros)
            {
                const auto targets = proc.macroTargets (mi);
                v.push_back ({ "Assi&gn: click knobs...\tadd targets", [this, mi] { startAssign (mi); }, (int) targets.size() < VvitchProcessor::kMaxTargets, false, true });
                for (auto& t : targets)
                    v.push_back ({ "    " + targetName (t.id) + "\t" + (t.amount > 0 ? "+" : "") + juce::String (juce::roundToInt (t.amount * 100.0f)) + " %",
                                   [this, mi, tid = t.id, pos] { showAmountMenu (mi, tid, pos); } });
                v.push_back ({ "C&lear all targets", [this, mi] { proc.clearMacro (mi); footerNote = macroLabel (mi) + ": no targets"; repaint(); }, ! targets.empty() });
                v.push_back ({ proc.presetMacroSpec().isNotEmpty() ? "Restore &preset targets" : "Restore &stock targets",
                               [this, mi] { proc.restoreDefaultMacro (mi); footerNote = macroLabel (mi) + ": " + (proc.presetMacroSpec().isNotEmpty() ? "the preset's own targets" : "stock targets"); repaint(); }, ! proc.macroIsDefault (mi) });
            }
            else if (proc.isAssignable (id))
            {
                juce::StringArray on; for (int m = 0; m < VvitchProcessor::kMacros; ++m) if (proc.macroAmount (m, id) != 0.0f || [&] { for (auto& t : proc.macroTargets (m)) if (t.id == id) return true; return false; }()) on.add ("M" + juce::String (m + 1));
                v.push_back ({ "Assign to &macro...\t" + on.joinIntoString (" "), [this, id, pos] { showAssignMenu (id, pos); }, true, false, true });
            }
        }
        std::shared_ptr<juce::HostProvidedContextMenu> host;
        if (auto* hc = owner.getHostContext())
            if (auto m = hc->getContextMenuForParameter (prm)) host = std::move (m);
        if (host != nullptr)
        {
            // flatten the host's menu (submenus get a "Name > " prefix); each entry runs the host's own action
            bool first = true;
            std::function<void (const juce::PopupMenu&, const juce::String&)> add = [&] (const juce::PopupMenu& m, const juce::String& prefix)
            {
                juce::PopupMenu::MenuItemIterator it (m);
                while (it.next())
                {
                    auto& item = it.getItem();
                    if (item.isSeparator) { first = true; continue; }
                    if (item.subMenu != nullptr) { add (*item.subMenu, prefix + item.text.replace ("&", "") + " > "); continue; }
                    if (item.text.isEmpty() || v.size() > 14) continue;
                    auto act = item.action;
                    v.push_back ({ prefix + item.text.replace ("&", ""), [host, act] { if (act) act(); }, item.isEnabled && (bool) act, item.isTicked, first });
                    first = false;
                }
            };
            add (host->getEquivalentPopupMenu(), {});
        }
        else
        {
            v.push_back ({ "&Automate", [this, prm]
                           { prm->beginChangeGesture(); prm->setValueNotifyingHost (prm->getValue()); prm->endChangeGesture();
                             footerNote = "Selected for automation - now use your host's automation command for this parameter"; repaint(); }, true, false, true });
        }
    }
    v.push_back ({ "&Init all controls", [this] { resetAll(); }, true, false, true });
    popup.show (pos, std::move (v));
}

juce::String Panel::macroLabel (int m) const { return "M" + juce::String (m + 1) + " " + proc.macroName (m); }
juce::String Panel::targetName (const juce::String& id) const
{
    if (auto* p = proc.apvts.getParameter (id)) return p->getName (40);
    return id;
}

// right-click a knob > Assign to macro...: the eight macros (ticked = already drives this knob, with its amount)
void Panel::showAssignMenu (const juce::String& id, juce::Point<int> pos)
{
    std::vector<vvui::PopupOverlay::Item> v;
    v.push_back ({ targetName (id) + ": assign to", {}, false });
    for (int m = 0; m < VvitchProcessor::kMacros; ++m)
    {
        bool has = false; float amt = 0;
        for (auto& t : proc.macroTargets (m)) if (t.id == id) { has = true; amt = t.amount; }
        const bool full = ! has && (int) proc.macroTargets (m).size() >= VvitchProcessor::kMaxTargets;
        const juce::String hint = has ? (amt > 0 ? "+" : "") + juce::String (juce::roundToInt (amt * 100.0f)) + " %" : full ? juce::String ("full") : juce::String();
        v.push_back ({ "Macro &" + juce::String (m + 1) + "  " + proc.macroName (m) + "\t" + hint, [this, m, id, pos, has]
                       {
                           if (! has) { proc.assignMacro (m, id, 0.5f); footerNote = targetName (id) + " -> " + macroLabel (m) + " at +50 % (right-click to change the amount)"; repaint(); }
                           showAmountMenu (m, id, pos);
                       }, ! full, has, m == 0 });
    }
    popup.show (pos, std::move (v));
}

// amount for one target: -100 .. +100 % of the knob's travel at full macro, or remove it
void Panel::showAmountMenu (int m, const juce::String& id, juce::Point<int> pos)
{
    std::vector<vvui::PopupOverlay::Item> v;
    const float cur = proc.macroAmount (m, id);
    v.push_back ({ macroLabel (m) + " > " + targetName (id) + ": amount", {}, false });
    for (int a = 100; a >= -100; a -= 10)
    {
        if (a == 0) continue;
        v.push_back ({ (a > 0 ? "+" : "") + juce::String (a) + " %", [this, m, id, a]
                       { proc.assignMacro (m, id, (float) a / 100.0f); footerNote = targetName (id) + " -> " + macroLabel (m) + " at " + (a > 0 ? "+" : "") + juce::String (a) + " %"; repaint(); },
                       true, juce::roundToInt (cur * 100.0f) == a, a == -10 });
    }
    v.push_back ({ "&Remove from " + macroLabel (m), [this, m, id] { proc.removeMacroTarget (m, id); footerNote = targetName (id) + " removed from " + macroLabel (m); repaint(); }, true, false, true });
    popup.show (pos, std::move (v));
}

void Panel::startAssign (int m)
{
    learnMacro = m;
    footerNote = "Assigning " + macroLabel (m) + ": click knobs to add them (+50 %), click the macro or right-click to finish";
    repaint();
}
void Panel::endAssign()
{
    if (learnMacro >= 0) footerNote = macroLabel (learnMacro) + ": " + juce::String ((int) proc.macroTargets (learnMacro).size()) + " target(s)";
    learnMacro = -1; repaint();
}
bool Panel::learnClick (const juce::String& id)
{
    if (learnMacro < 0) return false;
    if (id.startsWith ("macro")) { endAssign(); return true; }
    if (! proc.isAssignable (id)) return true;
    bool has = false; for (auto& t : proc.macroTargets (learnMacro)) has |= t.id == id;
    if (has) footerNote = targetName (id) + " is already on " + macroLabel (learnMacro) + " (right-click the macro to change it)";
    else if (proc.assignMacro (learnMacro, id, 0.5f)) footerNote = targetName (id) + " -> " + macroLabel (learnMacro) + " at +50 %  -  keep clicking knobs, or click the macro / right-click to finish";
    else footerNote = macroLabel (learnMacro) + " is full (" + juce::String (VvitchProcessor::kMaxTargets) + " targets)";
    repaint();
    return true;
}

// the targets next to each macro knob, and a small "M1 M3" tag on every knob a macro drives
void Panel::paintMacroTargets (juce::Graphics& g)
{
    for (int m = 0; m < VvitchProcessor::kMacros; ++m)
    {
        const auto r = macroInfo[(size_t) m];
        if (r.isEmpty()) continue;
        const auto t = proc.macroTargets (m);
        if (learnMacro == m) { g.setColour (kPri.withAlpha (0.10f)); g.fillRoundedRectangle (r.expanded (2).toFloat(), 3.0f); }
        g.setFont (uiFont (9.0f));
        int y = r.getY();
        if (t.empty()) { g.setColour (kDim.withAlpha (0.6f)); g.drawText (learnMacro == m ? "click knobs" : "no targets", r.getX(), y, r.getWidth(), 12, juce::Justification::centredLeft); continue; }
        const int maxLines = juce::jmax (1, r.getHeight() / 12);
        for (int i = 0; i < (int) t.size(); ++i)
        {
            if (i == maxLines - 1 && (int) t.size() > maxLines) { g.setColour (kDim); g.drawText ("+" + juce::String ((int) t.size() - i) + " more", r.getX(), y, r.getWidth(), 12, juce::Justification::centredLeft); break; }
            const auto pct = (t[(size_t) i].amount > 0 ? "+" : "") + juce::String (juce::roundToInt (t[(size_t) i].amount * 100.0f));
            g.setColour (kSec.withAlpha (0.95f));
            g.drawFittedText (targetName (t[(size_t) i].id), r.getX(), y, r.getWidth() - 24, 12, juce::Justification::centredLeft, 1, 0.7f);
            g.setColour (t[(size_t) i].amount < 0 ? kDim : kPri);
            g.drawText (pct, r.getRight() - 24, y, 24, 12, juce::Justification::centredRight);
            y += 12;
        }
    }
    // tags on the target knobs
    g.setFont (uiFont (8.5f, true));
    for (auto& pr : paramOf)
    {
        const auto& id = pr.second;
        if (id.startsWith ("macro")) continue;
        juce::StringArray tags;
        for (int m = 0; m < VvitchProcessor::kMacros; ++m) for (auto& t : proc.macroTargets (m)) if (t.id == id) tags.add (juce::String (m + 1));
        if (tags.isEmpty()) continue;
        const auto b = pr.first->getBounds();
        const juce::String txt = "M" + tags.joinIntoString (",");
        const int w = juce::jmin (b.getWidth() / 2, 8 + 6 * txt.length());
        juce::Rectangle<int> tr (b.getRight() - w, b.getY(), w, 11);   // top-right corner of the knob cell, clear of the label row
        g.setColour (kPri.withAlpha (learnMacro >= 0 ? 0.35f : 0.18f)); g.fillRoundedRectangle (tr.toFloat(), 3.0f);
        g.setColour (kPri.withAlpha (0.9f)); g.drawText (txt, tr, juce::Justification::centred);
    }
}

// ---- 1.3.0 drag and drop: macro grip / name -> knob
juce::String Panel::knobIdAt (juce::Point<float> pt) const
{
    for (auto& pr : paramOf)
        if (auto* kn = dynamic_cast<vvui::Knob*> (pr.first))
            if (kn->isVisible() && kn->getParentComponent() == this && kn->getBounds().toFloat().contains (pt)) return pr.second;
    return {};
}
void Panel::setDropHover (const juce::String& id, int state)
{
    for (auto& kb : knobBoxes)
    {
        const bool me = id.isNotEmpty() && paramIdOf (&kb->slider) == id;
        const int want = me ? state : 0;
        if ((int) kb->slider.getProperties()["vvDrop"] != want) { kb->slider.getProperties().set ("vvDrop", want); kb->slider.repaint(); }
    }
}
void Panel::macroDown (int m, const juce::MouseEvent& e, bool fromLabel)
{
    if (learnMacro >= 0) endAssign();
    dragMacro = m; dragLive = false; dragFromLabel = fromLabel;
    dragFrom = dragPos = e.getEventRelativeTo (this).position; dropId = {};
}
void Panel::macroDrag (int m, const juce::MouseEvent& e)
{
    if (dragMacro != m) return;
    dragPos = e.getEventRelativeTo (this).position;
    if (! dragLive && dragPos.getDistanceFrom (dragFrom) < 5.0f) return;   // a click (or a double-click to rename) is not a drag
    dragLive = true;
    auto id = knobIdAt (dragPos);
    if (id.isNotEmpty() && ! proc.isAssignable (id)) id = {};
    dropId = id;
    const bool has = id.isNotEmpty() && [&] { for (auto& t : proc.macroTargets (m)) if (t.id == id) return true; return false; }();
    setDropHover (id, id.isEmpty() ? 0 : has ? 2 : 1);
    footerNote = id.isEmpty() ? "Drop " + macroLabel (m) + " on a knob to assign it"
               : has ? targetName (id) + " is already on " + macroLabel (m) + "  -  drag its ring to change the amount"
                     : "Release to assign " + targetName (id) + " to " + macroLabel (m) + " at +50 %";
    repaint();
}
void Panel::macroUp (int m, const juce::MouseEvent& e)
{
    if (dragMacro != m) return;
    if (dragLive) macroDrag (m, e);
    const auto id = dragLive ? dropId : juce::String();
    const bool live = dragLive;
    dragMacro = -1; dragLive = false; dropId = {}; setDropHover ({}, 0);
    if (! live)
    {
        if (! dragFromLabel) { focusMacro = m; refreshModRings(); footerNote = macroLabel (m) + ": rings show its amounts  -  drag the grip onto a knob to add one"; }
        repaint(); return;
    }
    focusMacro = m;
    if (id.isEmpty()) footerNote = {};
    else
    {
        bool has = false; for (auto& t : proc.macroTargets (m)) has |= t.id == id;
        if (has) footerNote = targetName (id) + " is already on " + macroLabel (m) + " (not added twice)  -  drag its ring to change the amount";
        else if (proc.assignMacro (m, id, 0.5f)) footerNote = targetName (id) + " -> " + macroLabel (m) + " at +50 %  -  drag the ring or Alt + drag the knob to change it";
        else footerNote = macroLabel (m) + " is full (" + juce::String (VvitchProcessor::kMaxTargets) + " targets)";
    }
    refreshModRings(); repaint();
}
int Panel::ringMacroFor (const juce::String& id) const
{
    int first = -1;
    for (int m = 0; m < VvitchProcessor::kMacros; ++m)
        for (auto& t : proc.macroTargets (m)) if (t.id == id) { if (m == focusMacro) return m; if (first < 0) first = m; }
    return first;
}
void Panel::refreshModRings()
{
    for (auto& kb : knobBoxes)
    {
        const auto id = paramIdOf (&kb->slider);
        if (id.isEmpty() || id.startsWith ("macro")) continue;
        juce::Array<juce::var> mods;
        for (int m = 0; m < VvitchProcessor::kMacros; ++m)
            for (auto& t : proc.macroTargets (m)) if (t.id == id) mods.add (juce::Array<juce::var> { m, (double) t.amount });
        auto& pr = kb->slider.getProperties();
        const juce::var nv = mods.isEmpty() ? juce::var() : juce::var (mods);
        const int focus = ringMacroFor (id);
        const auto key = juce::JSON::toString (nv, true) + "/" + juce::String (focus);
        if (pr["vvModsKey"].toString() != key) { pr.set ("vvMods", nv); pr.set ("vvFocus", focus); pr.set ("vvModsKey", key); kb->slider.repaint(); }
    }
}
bool Panel::modDown (const juce::String& id, vvui::Knob& kn, const juce::MouseEvent& e)
{
    const int m = ringMacroFor (id);
    if (m < 0) return false;
    bool onRing = e.mods.isAltDown();
    if (! onRing)
    {
        const auto lay = kn.getLookAndFeel().getSliderLayout (kn);
        const auto b = lay.sliderBounds.toFloat().reduced (6.0f);
        const float r = juce::jmin (b.getWidth(), b.getHeight()) * 0.5f, d = e.position.getDistanceFrom (b.getCentre());
        onRing = d >= r - 1.0f && d <= r + 7.0f;
    }
    if (! onRing) return false;
    ringMacro = m; ringId = id; ringStart = proc.macroAmount (m, id); ringY = e.position.y;
    footerNote = macroLabel (m) + " > " + targetName (id) + ": " + (ringStart > 0 ? "+" : "") + juce::String (juce::roundToInt (ringStart * 100.0f)) + " %  (drag up / down, Shift = fine)";
    repaint (footerArea);
    return true;
}
void Panel::modDrag (const juce::String& id, const juce::MouseEvent& e)
{
    if (ringMacro < 0 || id != ringId) return;
    const float sens = e.mods.isShiftDown() ? 600.0f : 150.0f;   // 150 px = 100 %
    float a = juce::jlimit (-1.0f, 1.0f, ringStart + (ringY - e.position.y) / sens);
    a = (float) juce::roundToInt (a * 100.0f) / 100.0f;
    if (std::fabs (a - proc.macroAmount (ringMacro, id)) > 1.0e-6f) { proc.assignMacro (ringMacro, id, a); refreshModRings(); repaint(); }
    footerNote = macroLabel (ringMacro) + " > " + targetName (id) + ": " + (a > 0 ? "+" : "") + juce::String (juce::roundToInt (a * 100.0f)) + " %";
    repaint (footerArea);
}
void Panel::paintOverChildren (juce::Graphics& g)
{
    if (dragMacro < 0 || ! dragLive) return;
    // a dotted line from the grip and a tag that follows the mouse
    g.setColour (kPri.withAlpha (0.35f));
    const float dash[] = { 3.0f, 3.0f };
    g.drawDashedLine ({ dragFrom, dragPos }, dash, 2, 1.0f);
    const auto txt = macroLabel (dragMacro);
    g.setFont (uiFont (11.0f, true));
    const float w = (float) juce::GlyphArrangement::getStringWidthInt (g.getCurrentFont(), txt) + 30.0f;
    const juce::Rectangle<float> tag (dragPos.x + 12.0f, dragPos.y - 26.0f, w, 20.0f);
    g.setColour (juce::Colour (0xee0a0a0a)); g.fillRoundedRectangle (tag, 4.0f);
    g.setColour (kPri.withAlpha (dropId.isNotEmpty() ? 1.0f : 0.6f)); g.drawRoundedRectangle (tag, 4.0f, 1.2f);
    for (int i = 0; i < 2; ++i) for (int j = 0; j < 3; ++j) g.fillEllipse (tag.getX() + 7.0f + (float) i * 4.0f, tag.getCentreY() - 5.0f + (float) j * 4.0f, 2.0f, 2.0f);
    g.drawText (txt, tag.withTrimmedLeft (20.0f).withTrimmedRight (6.0f), juce::Justification::centredLeft);
}
void Panel::demoDrag (int m, const juce::String& id)
{
    auto* h = handles[(size_t) m].get(); auto* k = knobFor (id);
    if (h == nullptr || k == nullptr) return;
    auto src = juce::Desktop::getInstance().getMainMouseSource(); const auto now = juce::Time::getCurrentTime();
    auto ev = [&] (juce::Point<float> panelPt)
    {
        const auto lp = h->getLocalPoint (this, panelPt);
        return juce::MouseEvent (src, lp, juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, h, h, now, h->getLocalBounds().getCentre().toFloat(), now, 1, false);
    };
    const auto start = h->getBounds().getCentre().toFloat(), target = k->slider.getBounds().getCentre().toFloat().translated (6.0f, 4.0f);
    h->mouseDown (ev (start));
    for (int i = 1; i <= 10; ++i) h->mouseDrag (ev (start + (target - start) * ((float) i / 10.0f)));
}

void Panel::demoKnobMenu()
{
    if (auto* k = knobFor (panelSpec().demoKnob)) showParamMenu (panelSpec().demoKnob, &k->slider, k->slider.getBounds().getCentre());
}

void Panel::mouseDown (const juce::MouseEvent& e)
{
    if (e.mods.isPopupMenu())
    {
        if (auto* c = e.eventComponent; c != nullptr && c != this)
            if (const auto id = paramIdOf (c); id.isNotEmpty())
            { showParamMenu (id, dynamic_cast<vvui::Knob*> (c), getLocalPoint (nullptr, e.getScreenPosition())); return; }
    }
    else if (updateLinkBounds().contains (e.getPosition())) showUpdateMenu();
}

// Walks every component: nothing except the open popup / a text editor may want keyboard focus; unhandled keys must not be consumed.
juce::String Panel::auditKeyboard()
{
    juce::String out; int n = 0, bad = 0;
    std::function<void (juce::Component&)> walk = [&] (juce::Component& c)
    {
        ++n;
        if (c.getWantsKeyboardFocus() && &c != &popup && dynamic_cast<juce::TextEditor*> (&c) == nullptr)
        { ++bad; out << "  wants focus: " << c.getName() << " (" << typeid (c).name() << ")\n"; }
        for (auto* ch : c.getChildren()) walk (*ch);
    };
    std::function<void (juce::Component&)> walkUp = [&] (juce::Component& c)
    {
        if (&c != this && c.getWantsKeyboardFocus()) { ++bad; out << "  editor-level component wants focus: " << typeid (c).name() << "\n"; }
        for (auto* ch : c.getChildren()) if (ch != this) walkUp (*ch);
    };
    // Slider turns focus back on for its value box on look-and-feel / enablement changes: provoke both and make sure the knobs fix it up again
    for (auto& ks : knobBoxes) { ks->slider.setEnabled (false); ks->slider.setEnabled (true); ks->slider.sendLookAndFeelChange(); }
    {
        juce::Slider stock (juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow);
        stock.setBounds (0, 0, 80, 80); int stockWants = 0;
        for (auto* c : stock.getChildren()) stockWants += c->getWantsKeyboardFocus() ? 1 : 0;
        out << "  negative control: stock slider's value box wants focus=" << stockWants << " (expected 1)\n";
        if (stockWants != 1) ++bad;
    }
    walk (*this);
    walkUp (owner);
    if (owner.getWantsKeyboardFocus()) { ++bad; out << "  editor wants focus\n"; }
    out << "  " << n << " components, " << bad << " ask for keyboard focus (expected 0)\n";
    const bool closedWants = popup.getWantsKeyboardFocus();
    out << "  popup closed: wantsFocus=" << (int) closedWants << " (expected 0)\n";
    demoKnobMenu();
    const bool openWants = popup.getWantsKeyboardFocus();
    const bool spaceUsed = popup.keyPressed (juce::KeyPress (juce::KeyPress::spaceKey));
    const bool zUsed     = popup.keyPressed (juce::KeyPress ('z', juce::ModifierKeys(), 'z'));
    const bool rUsed     = popup.isOpen() && popup.keyPressed (juce::KeyPress ('r', juce::ModifierKeys(), 'r'));    // R = Reset, closes the menu
    out << "  menu open: wantsFocus=" << (int) openWants << " (expected 1)  Space consumed=" << (int) spaceUsed << " (expected 0)  unknown letter consumed=" << (int) zUsed
        << " (expected 0)  'R' shortcut consumed+closed=" << (int) (rUsed && ! popup.isOpen()) << " (expected 1)\n";
    demoKnobMenu(); popup.dismiss();
    const bool afterSpace = popup.keyPressed (juce::KeyPress (juce::KeyPress::spaceKey));
    out << "  after dismiss: open=" << (int) popup.isOpen() << " wantsFocus=" << (int) popup.getWantsKeyboardFocus() << " Space consumed=" << (int) afterSpace
        << "  panel wantsFocus=" << (int) getWantsKeyboardFocus() << " panel keyPressed(Space)=" << (int) keyPressed (juce::KeyPress (juce::KeyPress::spaceKey)) << " (all expected 0)\n";
    const bool ok = bad == 0 && ! closedWants && openWants && ! spaceUsed && ! zUsed && rUsed && ! popup.getWantsKeyboardFocus() && ! afterSpace && ! getWantsKeyboardFocus();
    out << (ok ? "KEYBOARD AUDIT OK\n" : "KEYBOARD AUDIT FAILED\n");
    return out;
}

//==============================================================================
void Panel::paint (juce::Graphics& g)
{
    const auto& sp = panelSpec();
    g.fillAll (kBg);
    g.setColour (juce::Colours::white.withAlpha (0.015f));
    for (int y = 0; y < getHeight(); y += 4) g.fillRect (0, y, getWidth(), 1);
    // title: blackletter wordmark between thin crosses, a hairline with a downward triangle under it
    g.setColour (kDim); g.setFont (uiFont (10.5f, true));
    g.drawText ("CMPLXTY", 190, 10, 120, 12, juce::Justification::centredLeft);
    g.setColour (kPri); drawCross (g, { 24.0f, 26.0f }, 22.0f, 1.2f, true);
    drawGothText (g, sp.title, { 38.0f, 12.0f, 300.0f, 40.0f }, 38.0f, juce::Justification::centredLeft);
    g.setColour (kSec.withAlpha (0.6f)); g.fillRect (190.0f, 41.0f, 300.0f, 1.0f);
    drawTriangle (g, { 500.0f, 41.5f }, 7.0f, 1.0f, true);
    g.setColour (kDim); g.setFont (uiFont (10.5f, true));
    g.drawText (sp.subtitle, 190, 26, 330, 12, juce::Justification::centredLeft);

    for (auto& s : sections)
    {
        const auto r = s->spec->area; const bool on = s->on;
        g.setColour (kPanel);          g.fillRoundedRectangle (r.toFloat(), 6.0f);
        g.setColour (kPri.withAlpha (on ? 0.35f : 0.15f)); g.drawRoundedRectangle (r.toFloat(), 6.0f, 1.0f);
        g.setColour (kSec.withAlpha (on ? 0.85f : 0.35f)); drawCross (g, { r.getX() + 11.0f, r.getY() + 13.0f }, 11.0f, 1.0f);
        g.setColour (on ? kPri.withAlpha (0.92f) : kDim.withAlpha (0.5f)); drawGothText (g, s->spec->title, juce::Rectangle<int> (r.getX() + 20, r.getY() + 2, r.getWidth() - 80, 20).toFloat(), 17.0f, juce::Justification::centredLeft);
    }

    // emblem in the free corner: a thin downward triangle around a cross, flanked by hairlines and the motto
    {
        const juce::Rectangle<float> em (712.0f, 656.0f, 372.0f, 114.0f);
        g.setColour (kPri.withAlpha (0.12f)); g.drawRoundedRectangle (em, 6.0f, 1.0f);
        const juce::Point<float> c (em.getX() + 64.0f, em.getCentreY());
        g.setColour (kSec.withAlpha (0.8f)); drawTriangle (g, c.translated (0.0f, -6.0f), 74.0f, 1.0f, true);
        g.setColour (kPri); drawCross (g, c.translated (0.0f, -12.0f), 34.0f, 1.2f);
        g.setColour (kPri.withAlpha (0.9f)); drawGothText (g, "VVitch", { em.getX() + 124.0f, em.getY() + 22.0f, 240.0f, 34.0f }, 26.0f, juce::Justification::centredLeft);
        g.setColour (kSec.withAlpha (0.5f)); g.fillRect (em.getX() + 124.0f, em.getY() + 60.0f, 220.0f, 1.0f);
        g.setColour (kDim); g.setFont (uiFont (10.0f, true));
        g.drawText ("GLASS  /  HAUNT  /  DRAG", (int) em.getX() + 124, (int) em.getY() + 66, 240, 14, juce::Justification::centredLeft);
        g.drawText ("FREE  /  GPLv3  /  CMPLXTY.MUSIC", (int) em.getX() + 124, (int) em.getY() + 82, 240, 14, juce::Justification::centredLeft);
    }

    paintMacroTargets (g);

    // footer: version, notes, update switch
    g.setFont (uiFont (11.0f));
    g.setColour (kDim.withAlpha (0.8f));
    g.drawText (juce::String ("v") + VV_VERSION_STRING + "  -  free, GPLv3  -  cmplxty.music", footerArea.getX() + 16, footerArea.getY(), 230, footerArea.getHeight(), juce::Justification::centredLeft);
    g.setColour (footerNote.isNotEmpty() ? kSec.withAlpha (0.9f) : kDim);
    g.drawFittedText (footerNote, footerArea.getX() + 250, footerArea.getY(), footerArea.getWidth() - 250 - 210, footerArea.getHeight(), juce::Justification::centredLeft, 1);
    auto ul = updateLinkBounds();
    g.setColour (updatesOn ? kPri.withAlpha (0.85f) : kDim);
    g.drawText (updatesOn ? "UPDATE CHECK: ON" : "UPDATE CHECK: OFF", ul, juce::Justification::centredRight);
}

void Panel::resized()
{
    const int W = getWidth();
    const auto& sp = panelSpec();
    footerArea = { 0, getHeight() - 24, W, 24 };
    if (disp) disp->setBounds (sp.display);

    size_t ki = 0, ci = 0, ti = 0;
    for (auto& s : sections)
    {
        const auto& ss = *s->spec;
        auto body = ss.area.reduced (8, 0).withTrimmedTop (22).withTrimmedBottom (4);
        int nk = 0, nside = 0;
        for (auto& c : ss.ctls) (c.kind == 'k' ? nk : nside)++;
        juce::Rectangle<int> col;
        if (nside > 0) col = nk > 0 ? body.removeFromRight (ss.columnW) : body;
        // side column: combos and toggles stacked, vertically centred
        int need = 0; for (auto& c : ss.ctls) need += c.kind == 'c' ? 44 : c.kind == 't' ? 26 : 0;
        int y = col.getY() + juce::jmax (0, (col.getHeight() - need) / 2);
        const int kw = nk > 0 ? body.getWidth() / nk : 0;
        int kx = body.getX();
        for (auto& c : ss.ctls)
        {
            if (c.kind == 'k')
            {
                auto& k = *knobBoxes[ki++];
                juce::Rectangle<int> r (kx, body.getY(), kw, body.getHeight()); kx += kw;
                const int mi = juce::String (c.id).startsWith ("macro") ? juce::String (c.id).getTrailingIntValue() - 1 : -1;
                if (mi >= 0 && mi < VvitchProcessor::kMacros)
                {   // 1.2.0: knob on the left, its targets listed on the right
                    auto lab = r.removeFromTop (16);
                    auto kn = r.removeFromLeft (juce::jmin (64, r.getWidth() / 2));
                    k.label.setBounds (lab.withWidth (kn.getWidth() + 8).withX (kn.getX() - 4)); k.slider.setBounds (kn);
                    if (auto& h = handles[(size_t) mi]) h->setBounds (kn.getRight() + 6, lab.getY() + 1, 14, 14);
                    macroInfo[(size_t) mi] = r.withTrimmedLeft (4).withTrimmedRight (6).withTrimmedTop (2).withTrimmedBottom (4);
                }
                else { k.label.setBounds (r.removeFromTop (16)); k.slider.setBounds (r); }
            }
            else if (c.kind == 'c')
            {
                auto& k = *combos[ci++];
                k.label.setBounds (col.getX() + 2, y, col.getWidth() - 4, 15); k.box.setBounds (col.getX() + 2, y + 16, col.getWidth() - 4, 24); y += 44;
            }
            else
            {
                auto& k = *togs[ti++];
                k.label.setBounds (col.getX() + 2, y + 2, col.getWidth() - 50, 18); k.button.setBounds (col.getRight() - 44, y + 2, 42, 18); y += 26;
            }
        }
        if (ss.powerId != nullptr) s->power.setBounds (ss.area.getRight() - 50, ss.area.getY() + 4, 42, 16);
    }
    tpBtn.setBounds (W - 128 - 8 - 118, 12, 118, 24);   // 1.4.0: between the preset bar and UNDO
    undoBtn.setBounds (W - 128, 12, 56, 24); redoBtn.setBounds (W - 68, 12, 56, 24);
    const int px = W / 2 + 2;   // preset bar right of centre (452 at the 900 px base width)
    presetPrev.setBounds (px, 12, 26, 24); presetBtn.setBounds (px + 30, 12, 236, 24); presetNext.setBounds (px + 270, 12, 26, 24);
    banner.setBounds (W - 136 - 392, 9, 392, 28);
    popup.setBounds (getLocalBounds());
}

// Test hook: drives the right-click path end to end - with and without a host-provided parameter menu.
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

// 1.3.0: drag a macro grip onto knobs, the hover highlight, no duplicates, the ring / Alt-drag amount, right-click still there
juce::String Panel::auditDragDrop()
{
    juce::String out; bool ok = true;
    auto check = [&] (bool cond, const juce::String& what) { out << (cond ? "  ok   " : "  FAIL ") << what << "\n"; ok = ok && cond; };
    auto src = juce::Desktop::getInstance().getMainMouseSource();
    auto ev = [&] (juce::Component& c, juce::Point<float> localPt, juce::ModifierKeys mods)
    {
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent (src, localPt, mods, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &c, &c, now, localPt, now, 1, false);
    };
    const juce::ModifierKeys left (juce::ModifierKeys::leftButtonModifier), alt (juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
    auto* h = handles[0].get(); auto* tk = knobFor ("glide"); auto* mk = knobFor ("macro3");
    check (h != nullptr && tk != nullptr && mk != nullptr && h->isVisible() && ! h->getBounds().isEmpty(), "macro grips exist and are laid out");
    if (h == nullptr || tk == nullptr || mk == nullptr) return out + "DRAG AUDIT FAILED\n";
    proc.clearMacro (0);
    auto inH = [&] (juce::Component& over) { return h->getLocalPoint (&over, over.getLocalBounds().getCentre().toFloat()); };
    auto amountOf = [&] { return proc.macroAmount (0, "glide"); };
    auto count = [&] { return (int) proc.macroTargets (0).size(); };
    const float glideVal = (float) tk->slider.getValue();
    // 1) drag M1's grip over empty panel space, then over the Glide knob, release
    h->mouseDown (ev (*h, h->getLocalBounds().getCentre().toFloat(), left));
    h->mouseDrag (ev (*h, h->getLocalBounds().getCentre().toFloat() + juce::Point<float> (0.0f, -40.0f), left));
    check (dropId.isEmpty() && (int) tk->slider.getProperties()["vvDrop"] == 0, "dragging over empty space: no drop target");
    h->mouseDrag (ev (*h, inH (tk->slider), left));
    check (dropId == "glide" && (int) tk->slider.getProperties()["vvDrop"] == 1, "hovering the Glide knob highlights it as the drop target");
    h->mouseUp (ev (*h, inH (tk->slider), left));
    check (count() == 1 && std::fabs (amountOf() - 0.5f) < 1e-6f && (int) tk->slider.getProperties()["vvDrop"] == 0, "drop: Glide becomes an M1 target at +50 %, highlight cleared");
    check (std::fabs ((float) tk->slider.getValue() - glideVal) < 1e-6f, "the knob itself did not move");
    check (tk->slider.getProperties()["vvMods"].isArray() && (int) tk->slider.getProperties()["vvFocus"] == 0, "the knob shows M1's amount ring");
    // 2) drag again onto the same knob: highlighted as 'already assigned', no duplicate, amount unchanged
    proc.assignMacro (0, "glide", 0.3f);
    h->mouseDown (ev (*h, h->getLocalBounds().getCentre().toFloat(), left));
    h->mouseDrag (ev (*h, inH (tk->slider), left));
    check ((int) tk->slider.getProperties()["vvDrop"] == 2, "an already assigned knob shows the 'already on' highlight");
    h->mouseUp (ev (*h, inH (tk->slider), left));
    check (count() == 1 && std::fabs (amountOf() - 0.3f) < 1e-6f, "dropping on an assigned knob does not duplicate it or change its amount");
    // 3) a drop on another macro knob is ignored; a plain click on the name does not assign anything
    h->mouseDown (ev (*h, h->getLocalBounds().getCentre().toFloat(), left));
    h->mouseDrag (ev (*h, inH (mk->slider), left));
    check (dropId.isEmpty() && (int) mk->slider.getProperties()["vvDrop"] == 0, "a macro knob is not a drop target");
    h->mouseUp (ev (*h, inH (mk->slider), left));
    check (count() == 1, "dropping on a macro knob adds nothing");
    if (auto* lab = &knobFor ("macro1")->label)
    {
        const auto c = lab->getLocalBounds().getCentre().toFloat();
        h->mouseDown (ev (*lab, c, left)); h->mouseDrag (ev (*lab, c + juce::Point<float> (2.0f, 1.0f), left)); h->mouseUp (ev (*lab, c, left));
        check (count() == 1 && ! dragLive && dragMacro < 0, "a click on the macro name (under 5 px of movement) is not a drag");
        h->mouseDown (ev (*lab, c, left)); h->mouseDrag (ev (*lab, lab->getLocalPoint (&tk->slider, tk->slider.getLocalBounds().getCentre().toFloat()), left));
        check (dropId == "glide", "the macro name drags too");
        h->mouseUp (ev (*lab, lab->getLocalPoint (&tk->slider, tk->slider.getLocalBounds().getCentre().toFloat()), left));
    }
    // 4) Alt + drag on the knob: changes M1's amount, not the knob (150 px = 100 %)
    const auto kc = tk->slider.getLocalBounds().getCentre().toFloat();
    tk->slider.mouseDown (ev (tk->slider, kc, alt));
    tk->slider.mouseDrag (ev (tk->slider, kc + juce::Point<float> (0.0f, -60.0f), alt));
    tk->slider.mouseUp (ev (tk->slider, kc + juce::Point<float> (0.0f, -60.0f), alt));
    check (std::fabs (amountOf() - 0.7f) < 0.011f && std::fabs ((float) tk->slider.getValue() - glideVal) < 1e-6f, "Alt + drag up 60 px: amount +30 % -> +70 %, knob unchanged (" + juce::String (amountOf(), 2) + ")");
    // 5) a press on the ring itself (no modifier), drag down
    const auto lay = tk->slider.getLookAndFeel().getSliderLayout (tk->slider);
    const auto b = lay.sliderBounds.toFloat().reduced (6.0f);
    const float r = juce::jmin (b.getWidth(), b.getHeight()) * 0.5f;
    const auto ringPt = b.getCentre() + juce::Point<float> (0.0f, -(r + 3.0f));
    tk->slider.mouseDown (ev (tk->slider, ringPt, left));
    tk->slider.mouseDrag (ev (tk->slider, ringPt + juce::Point<float> (0.0f, 75.0f), left));
    tk->slider.mouseUp (ev (tk->slider, ringPt + juce::Point<float> (0.0f, 75.0f), left));
    check (std::fabs (amountOf() - 0.2f) < 0.011f && std::fabs ((float) tk->slider.getValue() - glideVal) < 1e-6f, "dragging the ring down 75 px: +70 % -> +20 %, knob unchanged (" + juce::String (amountOf(), 2) + ")");
    // 6) a normal press in the middle of the knob still turns the knob
    tk->slider.mouseDown (ev (tk->slider, kc, left));
    tk->slider.mouseDrag (ev (tk->slider, kc + juce::Point<float> (0.0f, -40.0f), left));
    tk->slider.mouseUp (ev (tk->slider, kc + juce::Point<float> (0.0f, -40.0f), left));
    check ((float) tk->slider.getValue() > glideVal && std::fabs (amountOf() - 0.2f) < 0.011f, "a plain drag in the middle still turns the knob, the amount stays");
    tk->slider.setValue (glideVal, juce::sendNotificationSync);
    // 7) a knob with no macro: Alt + drag is a normal knob drag
    if (auto* other = knobFor ("dlyTime"))
    {
        bool none = true; for (int m = 0; m < VvitchProcessor::kMacros; ++m) none &= proc.macroAmount (m, "dlyTime") == 0.0f && [&] { for (auto& t : proc.macroTargets (m)) if (t.id == "dlyTime") return false; return true; }();
        if (none) { other->slider.mouseDown (ev (other->slider, other->slider.getLocalBounds().getCentre().toFloat(), alt)); check (! other->slider.modDragging, "a knob without macros ignores the ring / Alt gesture"); other->slider.mouseUp (ev (other->slider, other->slider.getLocalBounds().getCentre().toFloat(), alt)); }
    }
    // 8) a full macro refuses a 9th drop
    const char* fill[] = { "cutoff", "reso", "drive", "noise", "vox", "width", "detune" };
    for (auto* id : fill) proc.assignMacro (0, id, 0.1f);
    if (auto* k9 = knobFor ("pwm"))
    {
        h->mouseDown (ev (*h, h->getLocalBounds().getCentre().toFloat(), left)); h->mouseDrag (ev (*h, inH (k9->slider), left)); h->mouseUp (ev (*h, inH (k9->slider), left));
        check (count() == VvitchProcessor::kMaxTargets && proc.macroAmount (0, "pwm") == 0.0f && footerNote.contains ("full"), "a full macro (8 targets) refuses another drop");
    }
    // 9) right-click assign is still there
    {
        popup.dismiss();
        auto e = ev (tk->slider, kc, juce::ModifierKeys (juce::ModifierKeys::rightButtonModifier));
        tk->slider.mouseDown (e); tk->slider.mouseUp (e);
        check (popup.isOpen() && popup.itemTexts().joinIntoString ("|").contains ("Assign to &macro"), "right-click on a knob still offers Assign to macro");
        popup.dismiss();
    }
    proc.restoreDefaultMacro (0); refreshModRings();
    check (proc.macroIsDefault (0), "restore brings back the preset's own M1");
    out << (ok ? "DRAG AUDIT OK\n" : "DRAG AUDIT FAILED\n");
    return out;
}

juce::String Panel::auditMenus()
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
    const juce::String demoId = panelSpec().demoKnob;
    auto* demo = knobFor (demoId);
    check (demo != nullptr, "demo knob exists");
    if (demo == nullptr) return out + "MENU AUDIT FAILED\n";
    GestureCounter gc;

    // 1) no host menu: custom menu, with an Automate item
    popup.dismiss();
    rightClick (demo->slider);
    auto t = popup.itemTexts();
    out << "  knob menu (no host): " << t.joinIntoString (" | ") << "\n";
    check (popup.isOpen() && t.size() >= 5, "right-click on a knob opens the menu");
    check (t.contains ("&Reset to default\tdouble-click") && t.joinIntoString ("|").contains ("&Automate") && t.contains ("&Type in value..."), "menu has Reset, Type in value and Automate with shortcut letters");
    auto* dp = proc.apvts.getParameter (demoId); dp->addListener (&gc);
    check (popup.keyPressed (juce::KeyPress ('a', juce::ModifierKeys(), 'a')) && ! popup.isOpen() && gc.begins == 1 && gc.ends == 1, "pressing A runs Automate: touches the parameter (begin/end gesture), closes menu");
    dp->removeListener (&gc);

    // 2) switches and combos: menu opens, state unchanged
    for (auto& s : sections)
        if (s->spec->powerId != nullptr)
        {
            auto* pw = proc.apvts.getParameter (s->spec->powerId); const float before = pw->getValue();
            rightClick (s->power);
            check (popup.isOpen() && pw->getValue() == before, juce::String ("right-click on section switch '") + s->spec->powerId + "' opens the menu and does NOT toggle it");
            popup.dismiss();
        }
    for (auto& c : combos)
    {
        rightClick (c->box);
        check (popup.isOpen() && ! popup.itemTexts().contains ("&Type in value..."), "right-click on combo '" + c->label.getText() + "' opens the (no 'type in') menu");
        popup.dismiss();
    }
    for (auto& tg : togs)
    {
        const auto id = paramIdOf (&tg->button); auto* prm = proc.apvts.getParameter (id); const float before = prm->getValue();
        rightClick (tg->button);
        check (popup.isOpen() && prm->getValue() == before, "right-click on toggle '" + id + "' opens the menu without flipping it");
        popup.dismiss();
    }

    // 3) with a host-provided menu
    FakeHost host; owner.setHostContext (&host);
    rightClick (demo->slider);
    t = popup.itemTexts(); out << "  knob menu (host): " << t.joinIntoString (" | ") << "\n";
    check (host.asked >= 1, "asked host context for the parameter menu");
    check (t.joinIntoString ("|").contains ("Show automation lane") && t.joinIntoString ("|").contains ("Host > Create automation clip") && ! t.joinIntoString ("|").contains ("&Automate"),
           "host items shown (submenu flattened), custom Automate replaced");
    check (popup.activate ("Show automation lane") && *host.hits == 1, "clicking a host item runs the host's own action");
    rightClick (demo->slider); popup.activate ("Create automation clip");
    check (*host.hits == 11, "submenu host item runs too");
    popup.dismiss();
    owner.setHostContext (nullptr);

    // 4) every knob: typed text goes through the parameter's own parser (round trip of a non-default value) and double-click resets
    for (auto& k : knobBoxes)
    {
        const auto id = paramIdOf (&k->slider); auto* prm = proc.apvts.getParameter (id);
        const double target = k->slider.getMinimum() + 0.7 * (k->slider.getMaximum() - k->slider.getMinimum());
        const auto txt = k->slider.getTextFromValue (target);
        k->slider.setValue (k->slider.getValueFromText (txt), juce::sendNotificationSync);
        const double got = k->slider.getValue();
        const bool rt = k->slider.getTextFromValue (got) == txt;
        check (rt, "typing \"" + txt + "\" into '" + id + "' gives " + k->slider.getTextFromValue (got));
        prm->setValueNotifyingHost (prm->getDefaultValue());
    }
    out << (ok ? "MENU AUDIT OK\n" : "MENU AUDIT FAILED\n");
    return out;
}
} // namespace vvui

//==============================================================================
VvitchEditor::VvitchEditor (VvitchProcessor& p) : AudioProcessorEditor (&p), proc (p), panel (p, *this)
{
    setLookAndFeel (&panel.look);
    addAndMakeVisible (panel);
    constrainer.setFixedAspectRatio ((double) VvitchProcessor::kBaseW / (double) VvitchProcessor::kBaseH);
    constrainer.setMinimumSize (VvitchProcessor::kBaseW * 6 / 10, VvitchProcessor::kBaseH * 6 / 10);
    constrainer.setMaximumSize (VvitchProcessor::kBaseW * 24 / 10, VvitchProcessor::kBaseH * 24 / 10);
    setConstrainer (&constrainer);
    setResizable (true, true);                 // free resizing (host window frame or the corner handle), fixed aspect ratio
    setWantsKeyboardFocus (false);
    setMouseClickGrabsKeyboardFocus (false);
    vvui::hostkeys::noKeyboardFocus (*this, &panel.popupOverlay());   // includes the resize corner
    addMouseListener (this, true);
    const int w = p.uiWidth.load(), h = p.uiHeight.load();
    if (w >= VvitchProcessor::kBaseW * 6 / 10 && h >= VvitchProcessor::kBaseH * 6 / 10) setSize (w, h); else setSize (VvitchProcessor::kBaseW, VvitchProcessor::kBaseH);
}

VvitchEditor::~VvitchEditor() { removeMouseListener (this); setLookAndFeel (nullptr); }

void VvitchEditor::applySavedSize()
{
    const int w = proc.uiWidth.load(), h = proc.uiHeight.load();
    if (w >= VvitchProcessor::kBaseW * 6 / 10 && h >= VvitchProcessor::kBaseH * 6 / 10 && (w != getWidth() || h != getHeight())) setSize (w, h);
}

void VvitchEditor::resized()
{
    panel.setTransform (juce::AffineTransform::scale ((float) getWidth() / (float) VvitchProcessor::kBaseW, (float) getHeight() / (float) VvitchProcessor::kBaseH));
    panel.setBounds (0, 0, VvitchProcessor::kBaseW, VvitchProcessor::kBaseH);
    proc.uiWidth.store (getWidth()); proc.uiHeight.store (getHeight());
}
