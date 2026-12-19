#pragma once
#include "PluginProcessor.h"
#include <juce_audio_utils/juce_audio_utils.h>
#include "UpdateCheck.h"
#include "HostKeys.h"
#include "PresetKit.h"

// 1.0.1: when 1, a 10 Hz check hands the native keyboard focus back to the host if the plug-in ever ends up holding it (e.g. after a combo box popup).
// The real fix is that nothing in the editor wants keyboard focus; set to 0 to test that on its own.
#ifndef SLT_FOCUS_NET
 #define SLT_FOCUS_NET 1
#endif

namespace sltui
{
// Bundled UI fonts (Barlow Regular / SemiBold, SIL OFL 1.1): no dependence on whatever fonts the host machine has.
juce::Typeface::Ptr uiTypeface (bool bold);
inline juce::Font uiFont (float h, bool bold = false) { return juce::Font (juce::FontOptions (uiTypeface (bold)).withHeight (h * 1.14f)); }

// Slider that asks its owner for a context menu on right-click (Reset / Type in value / Copy / Paste / Init) and resets on double-click.
struct Knob : juce::Slider, private juce::Label::Listener
{
    Knob() : juce::Slider (juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow) { setWantsKeyboardFocus (false); setMouseClickGrabsKeyboardFocus (false); setTextBoxIsEditable (false); noFocus(); }
    // Typing a value is only offered from the right-click menu: a plain click on the value text must never open an editor (it grabbed the focus).
    void typeValue() { setTextBoxIsEditable (true); noFocus(); showTextBox(); }
    std::function<void (Knob&, juce::Point<int> screenPos)> onContextMenu;
    void mouseDown (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu() && onContextMenu) { onContextMenu (*this, e.getScreenPosition()); return; }
        juce::Slider::mouseDown (e);
    }
    void mouseUp (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu()) juce::Slider::mouseUp (e); }
    void mouseDrag (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu()) juce::Slider::mouseDrag (e); }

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
    int hover = -1;
    bool open = false;
};

class UpdateBanner : public juce::Component
{
public:
    std::function<void()> onUpdate, onLater, onSkip;
    UpdateBanner();
    void show (const slt::upd::Info&);
    void paint (juce::Graphics&) override;
    void resized() override;
    juce::String title;
    juce::TextButton update { "UPDATE" }, later { "LATER" }, skip { "SKIP THIS VERSION" };
};

// ---- layout description: every plug-in fills this in (Layout.h) and the generic panel builds the controls from it
struct CtlSpec { char kind; const char* id; const char* label; };   // kind: 'k' knob, 'c' combo, 't' toggle
struct SecSpec { const char* title; const char* powerId; juce::Rectangle<int> area; std::vector<CtlSpec> ctls; int columnW = 132; int page = -1; };   // page -1: every page
struct ExtraSpec { int kind; int page; juce::Rectangle<int> area; };   // a custom component from makeExtra(), shown on one page
struct PanelSpec
{
    const char* title; const char* subtitle;
    juce::Rectangle<int> display;                 // area handed to the plug-in's own display component (empty = none)
    std::vector<SecSpec> secs;
    const char* demoKnob;                         // knob used by the screenshot "menu" mode and the audits
    std::vector<const char*> pages;               // tab names (empty = one page)
    juce::Rectangle<int> tabs;                    // where the tab strip goes
    std::vector<ExtraSpec> extras;
};
const PanelSpec& panelSpec();
class Panel;
std::unique_ptr<juce::Component> makeDisplay (SiltProcessor&, Panel&);
std::unique_ptr<juce::Component> makeExtra (int kind, SiltProcessor&, Panel&);
void displayDrop (juce::Component* display, int target, const juce::StringArray& files);   // target: 0 layer A, 1 layer B, 20 anywhere else (A, then B)
void displayHover (juce::Component* display, int target);
juce::String modSourceName (int src);

// The whole interface, laid out at a fixed base size and scaled by the editor (so the window can be resized freely).
class Panel final : public juce::Component, private juce::Timer
{
public:
    Panel (SiltProcessor&, juce::AudioProcessorEditor& owner);
    ~Panel() override;
    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;

    // hooks for the screenshot / test harness and for the plug-in's display
    void demoBanner (const slt::upd::Info& i) { showBanner (i); }
    void demoKnobMenu();
    juce::String auditKeyboard();
    juce::String auditMenus();   // right-click path with a fake host context menu / without one
    sltui::PopupOverlay& popupOverlay() { return popup; }
    void setNote (const juce::String& s) { footerNote = s; repaint (footerArea); }
    juce::Component* display() { return disp.get(); }
    juce::Component* extra (int kind) { for (auto& e : extras) if (e.first == kind) return e.second.get(); return nullptr; }

    // pages (tabs)
    int currentPage() const noexcept { return page; }
    void setPage (int p);
    // controls owned by the plug-in's own components get the same right-click parameter menu
    void registerParam (juce::Component& c, const juce::String& paramId) { paramOf.push_back ({ &c, paramId }); c.addMouseListener (this, false); }
    // drag-to-knob modulation: a source chip is dragged onto a knob (screen coordinates); returns the knob's parameter id when it was assigned
    void modDragMove (int src, juce::Point<int> screenPos);
    juce::String modDragEnd (int src, juce::Point<int> screenPos);
    juce::String assignModTo (int src, const juce::String& paramId);   // test hook: same as dropping chip 'src' on that knob
    juce::Rectangle<int> knobBoundsFor (const juce::String& id) { if (auto* k = knobFor (id)) return k->slider.getBounds(); return {}; }
    void paintOverChildren (juce::Graphics&) override;
    void showParamMenu (const juce::String& paramId, sltui::Knob* knob, juce::Point<int> pos);   // right-click menu for a knob / combo / switch

    struct Look : juce::LookAndFeel_V4
    {
        Look();
        void drawToggleButton (juce::Graphics&, juce::ToggleButton&, bool highlighted, bool down) override;
        void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour&, bool highlighted, bool down) override;
        void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos, float startAngle, float endAngle, juce::Slider&) override;
        void drawCornerResizer (juce::Graphics&, int w, int h, bool mouseOver, bool mouseDown) override;
        juce::Font getLabelFont (juce::Label& l) override { return sltui::uiFont (dynamic_cast<juce::Slider*> (l.getParentComponent()) != nullptr ? 12.5f : 10.5f); }
        juce::Font getComboBoxFont (juce::ComboBox&) override { return sltui::uiFont (12.0f); }
        juce::Font getPopupMenuFont() override { return sltui::uiFont (11.5f); }
        juce::Font getTextButtonFont (juce::TextButton&, int) override { return sltui::uiFont (11.0f, true); }
    } look;

private:
    void timerCallback() override;
    struct KnobBox { sltui::Knob slider; juce::Label label; std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> att; };
    struct Combo   { sltui::NoFocusCombo box; juce::Label label; std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> att; };
    struct Tog     { sltui::Btn button; juce::Label label; std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> att; };
    struct Section
    {
        const SecSpec* spec = nullptr;
        sltui::Btn power; juce::Label label;
        std::unique_ptr<juce::ParameterAttachment> att;
        std::vector<juce::Component*> members;
        bool on = true;
    };

    KnobBox& addKnob (const char* id, const char* name);
    Combo& addCombo (const char* id, const char* name);
    Tog& addTog (const char* id, const char* name);
    void addSection (Section&, const char* paramId);
    void applyPage();
    void refreshModRings();
    juce::Rectangle<int> tabBounds (int i) const;
    int page = 0;
    int dragSrc = 0; juce::Point<int> dragPos; juce::String dragTarget;
    std::vector<std::pair<int, std::unique_ptr<juce::Component>>> extras;
    std::vector<std::pair<juce::Component*, int>> extraPage;
    void applySectionState (Section&, bool on);
    KnobBox* knobFor (const juce::String& id);

    void resetAll();
    void showBanner (const slt::upd::Info&);
    void startUpdateCheck (bool force = false);
    void showUpdateMenu();
    juce::Rectangle<int> updateLinkBounds() const;
    juce::String paramIdOf (juce::Component*) const;

    SiltProcessor& proc;
    juce::AudioProcessorEditor& owner;
    std::unique_ptr<juce::Component> disp;
    std::vector<std::unique_ptr<KnobBox>> knobBoxes;
    std::vector<std::unique_ptr<Combo>> combos;
    std::vector<std::unique_ptr<Tog>> togs;
    std::vector<std::unique_ptr<Section>> sections;
    juce::TextButton undoBtn { "UNDO" }, redoBtn { "REDO" };
    juce::TextButton tpLimitBtn { "TP LIMIT -1 dBTP" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> tpLimitAtt;
    juce::Rectangle<int> footerArea;
    sltui::PopupOverlay popup;
    sltui::UpdateBanner banner;
    pk::PresetBar presetBar { proc.presets };
    pk::PresetMenu presetMenu;
public:
    pk::PresetBar& getPresetBar() { return presetBar; }
    pk::PresetMenu& getPresetMenu() { return presetMenu; }
private:
    slt::upd::Checker checker;
    slt::upd::Info bannerInfo;
    juce::String footerNote;
    bool updatesOn = true;
    std::vector<std::pair<juce::Component*, juce::String>> paramOf;   // right-click target -> parameter id

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Panel)
};
} // namespace sltui

class SiltEditor final : public juce::AudioProcessorEditor
{
public:
    explicit SiltEditor (SiltProcessor&);
    ~SiltEditor() override;
    void paint (juce::Graphics&) override {}
    void resized() override;
    void applySavedSize();
    sltui::Panel& getPanel() { return panel; }
    // Sees every click in the editor (listener on all children): if the click left the native keyboard focus in the plug-in window, it goes straight
    // back to the host before the button-up is finished, so Space never lands in the plug-in.
    void mouseDown (const juce::MouseEvent&) override { handBack(); }
    void mouseUp (const juce::MouseEvent&) override   { handBack(); }

private:
    void handBack() { if (! panel.popupOverlay().isOpen()) sltui::hostkeys::release (*this); }
    SiltProcessor& proc;
    sltui::Panel panel;
    juce::ComponentBoundsConstrainer constrainer;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SiltEditor)
};
