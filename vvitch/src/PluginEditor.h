#pragma once
#include "PluginProcessor.h"
#include "UpdateCheck.h"
#include "HostKeys.h"

// 1.0.1: when 1, a 10 Hz check hands the native keyboard focus back to the host if the plug-in ever ends up holding it (e.g. after a combo box popup).
// The real fix is that nothing in the editor wants keyboard focus; set to 0 to test that on its own.
#ifndef VV_FOCUS_NET
 #define VV_FOCUS_NET 1
#endif

namespace vvui
{
// Bundled UI fonts (Barlow Regular / SemiBold, SIL OFL 1.1): no dependence on whatever fonts the host machine has.
juce::Typeface::Ptr uiTypeface (bool bold);
inline juce::Font uiFont (float h, bool bold = false) { return juce::Font (juce::FontOptions (uiTypeface (bold)).withHeight (h * 1.14f)); }
juce::Typeface::Ptr gothTypeface();   // UnifrakturMaguntia (OFL): title and section headers only
inline juce::Font gothFont (float h) { return juce::Font (juce::FontOptions (gothTypeface()).withHeight (h)); }
// Blackletter text with every V/v replaced by a drawn, sharp V (UnifrakturMaguntia's V reads as B).
// Use this instead of drawText for anything set in gothFont.
void drawGothText (juce::Graphics&, const juce::String&, juce::Rectangle<float> area, float height, juce::Justification);
float gothTextWidth (const juce::String&, float height);
// thin motifs: a latin cross (optionally inverted) and an outlined triangle (pointing down when `down`)
void drawCross (juce::Graphics&, juce::Point<float> centre, float size, float thickness, bool inverted = false);
void drawTriangle (juce::Graphics&, juce::Point<float> centre, float size, float thickness, bool down = false);

// Slider that asks its owner for a context menu on right-click (Reset / Type in value / Copy / Paste / Init) and resets on double-click.
struct Knob : juce::Slider, private juce::Label::Listener
{
    Knob() : juce::Slider (juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow) { setWantsKeyboardFocus (false); setMouseClickGrabsKeyboardFocus (false); setTextBoxIsEditable (false); noFocus(); }
    // Typing a value is only offered from the right-click menu: a plain click on the value text must never open an editor (it grabbed the focus).
    void typeValue() { setTextBoxIsEditable (true); noFocus(); showTextBox(); }
    std::function<void (Knob&, juce::Point<int> screenPos)> onContextMenu;
    std::function<bool (Knob&)> onClickIntercept;   // 1.2.0 macro "click a knob to assign" mode: true = the click was used, the knob does not move
    // 1.3.0: a press on the macro ring around the knob (or Alt + drag anywhere on it) changes a macro amount instead of the knob
    std::function<bool (Knob&, const juce::MouseEvent&)> onModDown;
    std::function<void (Knob&, const juce::MouseEvent&)> onModDrag, onModUp;
    void mouseDown (const juce::MouseEvent& e) override
    {
        intercepted = false; modDragging = false;
        if (e.mods.isPopupMenu() && onContextMenu) { onContextMenu (*this, e.getScreenPosition()); return; }
        if (onClickIntercept && onClickIntercept (*this)) { intercepted = true; return; }
        if (onModDown && onModDown (*this, e)) { intercepted = modDragging = true; return; }
        juce::Slider::mouseDown (e);
    }
    void mouseUp (const juce::MouseEvent& e) override
    {
        if (modDragging) { modDragging = false; if (onModUp) onModUp (*this, e); return; }
        if (! e.mods.isPopupMenu() && ! intercepted) juce::Slider::mouseUp (e);
    }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (modDragging) { if (onModDrag) onModDrag (*this, e); return; }
        if (! e.mods.isPopupMenu() && ! intercepted) juce::Slider::mouseDrag (e);
    }
    void mouseDoubleClick (const juce::MouseEvent& e) override { if (! intercepted) juce::Slider::mouseDoubleClick (e); }
    bool intercepted = false, modDragging = false;

    // The value text box is a juce::Label. Slider switches "wants keyboard focus" back ON for it (it is click-to-type) every time the look-and-feel
    // or the enabled state changes, and a click anywhere near it then moved the native keyboard focus into the plug-in window (Space stopped
    // reaching the DAW). So after each of those changes: no focus for it, and watch it so the focus goes back to the host when typing ends.
    void lookAndFeelChanged() override { juce::Slider::lookAndFeelChanged(); noFocus(); }
    void enablementChanged() override  { juce::Slider::enablementChanged(); noFocus(); }

private:
    void noFocus()
    {
        for (auto* c : getChildren())
        {
            c->setWantsKeyboardFocus (false);
            c->setMouseClickGrabsKeyboardFocus (false);
            if (auto* l = dynamic_cast<juce::Label*> (c)) { l->removeListener (this); l->addListener (this); }
        }
    }
    void labelTextChanged (juce::Label*) override {}
    void editorHidden (juce::Label*, juce::TextEditor&) override { setTextBoxIsEditable (false); noFocus(); hostkeys::releaseLater (*this); }   // typed value done: Space goes to the host again
};

// Toggle button for the plug-in UI: never takes keyboard focus (so Space and the other transport keys always reach the host),
// and a right-click only opens the parameter menu - it must not flip the switch.
struct Btn : juce::ToggleButton
{
    Btn() { setWantsKeyboardFocus (false); setMouseClickGrabsKeyboardFocus (false); }
    void mouseDown (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu()) juce::ToggleButton::mouseDown (e); }
    void mouseUp (const juce::MouseEvent& e) override   { if (! e.mods.isPopupMenu()) juce::ToggleButton::mouseUp (e); }
};

// 1.3.0 Serum-style macro drag handle (a small grip next to each macro's name; the name itself drags too): drag it onto any knob
// to make that knob one of the macro's targets. The panel does the work; this only paints the grip and forwards the mouse.
struct MacroHandle : juce::Component, juce::SettableTooltipClient
{
    int macro = 0; bool hot = false;
    std::function<void (int, const juce::MouseEvent&)> onDown, onDrag, onUp, onHover;
    MacroHandle() { setWantsKeyboardFocus (false); setMouseClickGrabsKeyboardFocus (false); setMouseCursor (juce::MouseCursor::DraggingHandCursor); }
    void paint (juce::Graphics&) override;
    void mouseEnter (const juce::MouseEvent& e) override { hot = true; repaint(); if (onHover) onHover (macro, e); }
    void mouseExit (const juce::MouseEvent&) override  { hot = false; repaint(); }
    void mouseDown (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu() && onDown) onDown (macro, e); }
    void mouseDrag (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu() && onDrag) onDrag (macro, e); }
    void mouseUp (const juce::MouseEvent& e) override   { if (! e.mods.isPopupMenu() && onUp) onUp (macro, e); }
};

struct NoFocusCombo : juce::ComboBox
{
    NoFocusCombo() { setWantsKeyboardFocus (false); setMouseClickGrabsKeyboardFocus (false); }
};

// Small in-editor popup menu with underlined shortcut letters ("&Reset" -> R is underlined and pressing R runs it).
class PopupOverlay : public juce::Component
{
public:
    struct Item { juce::String text; std::function<void()> action; bool enabled = true, ticked = false, separatorAbove = false; };
    PopupOverlay();
    void show (juce::Point<int> where, std::vector<Item> newItems);
    void dismiss();
    bool isOpen() const { return open; }
    juce::StringArray itemTexts() const { juce::StringArray s; for (auto& i : items) s.add (i.text); return s; }   // test hook
    bool activate (const juce::String& textPart) { for (size_t i = 0; i < items.size(); ++i) if (items[i].enabled && items[i].text.contains (textPart)) { trigger ((int) i); return true; } return false; }
    void paint (juce::Graphics&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;   // handles only its own shortcut letters / arrows / Enter / Esc; everything else (Space ...) returns false -> host
    void focusLost (FocusChangeType) override {}
    bool hitTest (int, int) override { return open; }

private:
    int itemAt (juce::Point<int>) const;
    juce::Rectangle<int> rowBounds (int i) const;
    void trigger (int i);
    std::vector<Item> items;
    juce::Rectangle<int> panel;
    std::vector<juce::Rectangle<int>> rects;   // row of every item (long menus flow into several columns)
    int hover = -1;
    bool open = false;
};

class UpdateBanner : public juce::Component
{
public:
    std::function<void()> onUpdate, onLater, onSkip;
    UpdateBanner();
    void show (const vv::upd::Info&);
    void paint (juce::Graphics&) override;
    void resized() override;
    juce::String title;
    juce::TextButton update { "UPDATE" }, later { "LATER" }, skip { "SKIP THIS VERSION" };
};

// ---- layout description: every plug-in fills this in (Layout.h) and the generic panel builds the controls from it
struct CtlSpec { char kind; const char* id; const char* label; };   // kind: 'k' knob, 'c' combo, 't' toggle
struct SecSpec { const char* title; const char* powerId; juce::Rectangle<int> area; std::vector<CtlSpec> ctls; int columnW = 132; };
struct PanelSpec
{
    const char* title; const char* subtitle;
    juce::Rectangle<int> display;                 // area handed to the plug-in's own display component (empty = none)
    std::vector<SecSpec> secs;
    const char* demoKnob;                         // knob used by the screenshot "menu" mode and the audits
};
const PanelSpec& panelSpec();
class Panel;
std::unique_ptr<juce::Component> makeDisplay (VvitchProcessor&, Panel&);
void demoDisplay (juce::Component*);   // screenshot helper: fill the display with demo data

// The whole interface, laid out at a fixed base size and scaled by the editor (so the window can be resized freely).
class Panel final : public juce::Component, private juce::Timer
{
public:
    Panel (VvitchProcessor&, juce::AudioProcessorEditor& owner);
    ~Panel() override;
    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;

    // hooks for the screenshot / test harness and for the plug-in's display
    void demoBanner (const vv::upd::Info& i) { showBanner (i); }
    void demoKnobMenu();
    void refreshRackLabels();
    juce::String auditKeyboard();
    juce::String auditMenus();   // right-click path with a fake host context menu / without one
    juce::String auditPresets(); // preset bar: prev / next / menu, every factory preset, user save + load round trip
    void demoPresetMenu() { showPresetMenu(); }
    vvui::PopupOverlay& popupOverlay() { return popup; }
    void setNote (const juce::String& s) { footerNote = s; repaint (footerArea); }
    juce::Component* display() { return disp.get(); }
    void showParamMenu (const juce::String& paramId, vvui::Knob* knob, juce::Point<int> pos);   // right-click menu for a knob / combo / switch
    // 1.2.0 macro assignment UI (right-click a macro: assign / targets / clear; right-click any knob: Assign to macro)
    void showAssignMenu (const juce::String& paramId, juce::Point<int> pos);
    void showAmountMenu (int macro, const juce::String& paramId, juce::Point<int> pos);
    void startAssign (int macro);
    void endAssign();
    int assigningMacro() const { return learnMacro; }
    bool learnClick (const juce::String& paramId);   // a knob clicked while assigning (also the test hook)
    juce::String macroLabel (int m) const;            // "M1 BRIGHT"
    // 1.3.0 drag and drop (macro grip -> knob) and the amount rings; the hooks below drive the real mouse handlers (tests / screenshots)
    juce::String auditDragDrop();
    void demoDrag (int macro, const juce::String& paramId);   // screenshot: freeze a drag over a knob
    void paintOverChildren (juce::Graphics&) override;
    juce::String targetName (const juce::String& paramId) const;

    struct Look : juce::LookAndFeel_V4
    {
        Look();
        void drawToggleButton (juce::Graphics&, juce::ToggleButton&, bool highlighted, bool down) override;
        void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour&, bool highlighted, bool down) override;
        void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos, float startAngle, float endAngle, juce::Slider&) override;
        void drawCornerResizer (juce::Graphics&, int w, int h, bool mouseOver, bool mouseDown) override;
        juce::Font getLabelFont (juce::Label& l) override { return vvui::uiFont (dynamic_cast<juce::Slider*> (l.getParentComponent()) != nullptr ? 12.5f : 10.5f); }
        juce::Font getComboBoxFont (juce::ComboBox&) override { return vvui::uiFont (12.0f); }
        juce::Font getPopupMenuFont() override { return vvui::uiFont (11.5f); }
        juce::Font getTextButtonFont (juce::TextButton&, int) override { return vvui::uiFont (11.0f, true); }
    } look;

private:
    void timerCallback() override;
    struct KnobBox { vvui::Knob slider; juce::Label label; std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> att; };
    struct Combo   { vvui::NoFocusCombo box; juce::Label label; std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> att; };
    struct Tog     { vvui::Btn button; juce::Label label; std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> att; };
    struct Section
    {
        const SecSpec* spec = nullptr;
        vvui::Btn power; juce::Label label;
        std::unique_ptr<juce::ParameterAttachment> att;
        std::vector<juce::Component*> members;
        bool on = true;
    };

    KnobBox& addKnob (const char* id, const char* name);
    Combo& addCombo (const char* id, const char* name);
    Tog& addTog (const char* id, const char* name);
    void addSection (Section&, const char* paramId);
    void applySectionState (Section&, bool on);
    KnobBox* knobFor (const juce::String& id);

    void resetAll();
    void showBanner (const vv::upd::Info&);
    void startUpdateCheck (bool force = false);
    void showUpdateMenu();
    void showPresetMenu();
    void refreshPresetName();
    juce::Rectangle<int> updateLinkBounds() const;
    juce::String paramIdOf (juce::Component*) const;

    VvitchProcessor& proc;
    juce::AudioProcessorEditor& owner;
    std::unique_ptr<juce::Component> disp;
    std::vector<std::unique_ptr<KnobBox>> knobBoxes;
    std::vector<std::unique_ptr<Combo>> combos;
    std::vector<std::unique_ptr<Tog>> togs;
    std::vector<std::unique_ptr<Section>> sections;
    juce::TextButton undoBtn { "UNDO" }, redoBtn { "REDO" };
    juce::TextButton tpBtn { "TP LIMIT -1 dBTP" };   // 1.4.0 header toggle, wired to tplimit (on by default)
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> tpAtt;
    juce::TextButton presetPrev { "<" }, presetNext { ">" }, presetBtn { "Init" };   // preset browser
    std::unique_ptr<juce::FileChooser> chooser;
    int lastPresetChange = -1;
    juce::Rectangle<int> footerArea;
    vvui::PopupOverlay popup;
    vvui::UpdateBanner banner;
    vv::upd::Checker checker;
    vv::upd::Info bannerInfo;
    juce::String footerNote;
    bool updatesOn = true;
    std::vector<std::pair<juce::Component*, juce::String>> paramOf;   // right-click target -> parameter id
    int learnMacro = -1;                                               // macro being assigned by clicking knobs (-1 = off)
    std::array<juce::Rectangle<int>, VvitchProcessor::kMacros> macroInfo;   // target list next to each macro knob
    juce::String lastMap;
    void paintMacroTargets (juce::Graphics&);
    // 1.3.0 drag and drop + rings
    std::array<std::unique_ptr<vvui::MacroHandle>, VvitchProcessor::kMacros> handles;
    int dragMacro = -1, focusMacro = 0, ringMacro = -1; bool dragLive = false, dragFromLabel = false;
    juce::Point<float> dragFrom, dragPos; juce::String dropId, ringId; float ringStart = 0.0f, ringY = 0.0f;
    void macroDown (int m, const juce::MouseEvent&, bool fromLabel);
    void macroDrag (int m, const juce::MouseEvent&);
    void macroUp (int m, const juce::MouseEvent&);
    juce::String knobIdAt (juce::Point<float> panelPos) const;
    void setDropHover (const juce::String& id, int state);
    void refreshModRings();
    int ringMacroFor (const juce::String& id) const;   // the macro whose ring a press on this knob adjusts (-1 = none)
    bool modDown (const juce::String& id, vvui::Knob&, const juce::MouseEvent&);
    void modDrag (const juce::String& id, const juce::MouseEvent&);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Panel)
};
} // namespace vvui

class VvitchEditor final : public juce::AudioProcessorEditor
{
public:
    explicit VvitchEditor (VvitchProcessor&);
    ~VvitchEditor() override;
    void paint (juce::Graphics&) override {}
    void resized() override;
    void applySavedSize();
    vvui::Panel& getPanel() { return panel; }
    // Sees every click in the editor (listener on all children): if the click left the native keyboard focus in the plug-in window, it goes straight
    // back to the host before the button-up is finished, so Space never lands in the plug-in.
    void mouseDown (const juce::MouseEvent&) override { handBack(); }
    void mouseUp (const juce::MouseEvent&) override   { handBack(); }

private:
    void handBack() { if (! panel.popupOverlay().isOpen()) vvui::hostkeys::release (*this); }
    VvitchProcessor& proc;
    vvui::Panel panel;
    juce::ComponentBoundsConstrainer constrainer;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VvitchEditor)
};
