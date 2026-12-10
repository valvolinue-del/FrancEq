#pragma once

// FrancWindowSize.h - shared, header-only window-size handling for the Franc plugin suite.
//
//  * A sensible default ("100%") size that is clamped to the display the editor opens on.
//  * The last size is remembered per project (plugin state) AND globally (a small
//    PropertiesFile) as the default for new instances.
//    Restore order: project state -> global -> default, always clamped to the display.
//  * A larger, clearly visible resize grip (the built-in 18 px JUCE corner is replaced).
//  * A SIZE button with 75 / 100 / 125 % presets.
//  * Fixed aspect ratio with sensible min / max limits.
//  * Only GENUINE user resizes are remembered (project + global): a resize is persisted only when the
//    startup grace period is over AND a mouse button is (or just was) down, or the SIZE menu was used.
//    Programmatic / startup / host-driven / display-clamp resizes are never saved, so they can never
//    turn into a "remembered" size for every later instance.
//
// Integration (see FrancSpace):
//   processor:  franc::window::WindowSizeModel windowSize { "FrancSpace", spec };
//               getStateInformation:  windowSize.writeTo (state);
//               setStateInformation: windowSize.readFrom (state);
//   editor:     franc::window::WindowSizeController windowSize { *this, processor.windowSize };
//               constructor:  windowSize.attach();   (replaces setResizable/setResizeLimits/setSize)
//               optional:     windowSize.sizeButtonBounds = [] (juce::Rectangle<int> b) { ... };

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_data_structures/juce_data_structures.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <optional>
#include <vector>

namespace franc::window
{
struct Size
{
    int w = 0;
    int h = 0;
    bool valid() const noexcept { return w > 0 && h > 0; }
    bool operator== (const Size& o) const noexcept { return w == o.w && h == o.h; }
    bool operator!= (const Size& o) const noexcept { return ! (*this == o); }
};

struct Spec
{
    int baseW = 960, baseH = 608;   // the "100%" size in logical pixels
    int minW = 640, minH = 405;
    int maxW = 1800, maxH = 1120;
    bool keepAspect = true;         // aspect ratio = baseW / baseH
    float restoreScreenFraction = 0.85f; // restored/default size never exceeds this part of the usable display
    float presetScreenFraction = 0.95f;  // 75/100/125 % presets are offered while they fit in this part of the display
    float limitScreenFraction = 1.0f;    // the user can never drag the window larger than this part of the display
    int startupGraceMs = 1500;           // resizes this soon after the editor was created / shown are never remembered
    std::vector<Size> legacyDefaults;    // stored sizes equal to one of these are treated as "never resized"
    juce::String widthKey = "uiWidth";   // property names in the plugin state (kept from each plugin's
    juce::String heightKey = "uiHeight"; // older versions, so old and new builds read each other's projects)

    double aspect() const noexcept { return (double) baseW / (double) baseH; }
};

namespace detail
{
    // Test hook: pretend the usable display area is this rectangle.
    inline std::optional<juce::Rectangle<int>>& areaOverride()
    {
        static std::optional<juce::Rectangle<int>> value;
        return value;
    }

    // Test hooks for the "genuine user resize" check (unset = real behaviour).
    inline std::optional<bool>& mouseDownOverride()
    {
        static std::optional<bool> value;
        return value;
    }
    inline std::optional<int>& graceMsOverride()
    {
        static std::optional<int> value;
        return value;
    }

    // Test hook: use this file instead of the real per-user settings file.
    inline juce::File& globalFileOverride()
    {
        static juce::File value;
        return value;
    }

    // JUCE 8.0.15 renamed Display::userArea to userBounds; support both (FrancBeat builds with 8.0.4).
    template <typename D>
    auto userAreaOf (const D& d, int) -> decltype (d.userBounds, juce::Rectangle<int>()) { return d.userBounds.toNearestInt(); }
    template <typename D>
    juce::Rectangle<int> userAreaOf (const D& d, long) { return d.userArea; }

    inline juce::Rectangle<int> usableAreaFor (const juce::Component* c)
    {
        if (auto& o = areaOverride(); o.has_value())
            return *o;

        const auto& displays = juce::Desktop::getInstance().getDisplays();
        if (c != nullptr && c->isShowing())
            if (auto* d = displays.getDisplayForRect (c->getScreenBounds()))
                return userAreaOf (*d, 0);
        if (auto* d = displays.getPrimaryDisplay())
            return userAreaOf (*d, 0);
        return { 0, 0, 1440, 875 }; // typical 15" MacBook "looks like" area
    }
} // namespace detail

// Pure function: the window size closest to `wanted` that honours the spec, the aspect ratio and the display.
inline Size fitSize (const Spec& spec, Size wanted, juce::Rectangle<int> area, float areaFraction)
{
    if (! wanted.valid())
        wanted = { spec.baseW, spec.baseH };

    const double capW = area.isEmpty() ? 1.0e9 : area.getWidth() * (double) areaFraction;
    const double capH = area.isEmpty() ? 1.0e9 : area.getHeight() * (double) areaFraction;

    if (spec.keepAspect)
    {
        double s = (double) wanted.w / (double) spec.baseW;
        double sMin = std::max ((double) spec.minW / spec.baseW, (double) spec.minH / spec.baseH);
        double sMax = std::min ({ (double) spec.maxW / spec.baseW, (double) spec.maxH / spec.baseH,
                                  capW / spec.baseW, capH / spec.baseH });
        sMin = std::min (sMin, sMax); // a tiny display wins over the minimum size
        s = std::clamp (s, sMin, sMax);
        return { (int) std::lround (spec.baseW * s), (int) std::lround (spec.baseH * s) };
    }

    const int maxW = (int) std::min<double> (spec.maxW, capW);
    const int maxH = (int) std::min<double> (spec.maxH, capH);
    return { std::clamp (wanted.w, std::min (spec.minW, maxW), maxW),
             std::clamp (wanted.h, std::min (spec.minH, maxH), maxH) };
}

// Small global store: one PropertiesFile shared by all Franc plugins ("<Plugin>.w" / "<Plugin>.h").
struct GlobalStore
{
    static juce::File file()
    {
        if (auto f = detail::globalFileOverride(); f != juce::File())
            return f;
#if JUCE_MAC
        auto root = juce::File ("~/Library/Application Support");
#else
        auto root = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
#endif
        return root.getChildFile ("Franc").getChildFile ("FrancWindowSize.settings");
    }

    static juce::PropertiesFile::Options options()
    {
        juce::PropertiesFile::Options o;
        o.applicationName = "FrancWindowSize";
        o.filenameSuffix = ".settings";
        o.storageFormat = juce::PropertiesFile::storeAsXML;
        return o;
    }

    static Size read (const juce::String& plugin)
    {
        const auto f = file();
        if (! f.existsAsFile())
            return {};
        juce::PropertiesFile props (f, options());
        return { props.getIntValue (plugin + ".w", 0), props.getIntValue (plugin + ".h", 0) };
    }

    static void write (const juce::String& plugin, Size s)
    {
        if (! s.valid())
            return;
        const auto f = file();
        f.getParentDirectory().createDirectory();
        juce::PropertiesFile props (f, options());
        if (props.getIntValue (plugin + ".w", 0) == s.w && props.getIntValue (plugin + ".h", 0) == s.h)
            return;
        props.setValue (plugin + ".w", s.w);
        props.setValue (plugin + ".h", s.h);
        props.saveIfNeeded();
    }
};

// Lives in the processor: the size that belongs to this project/instance.
class WindowSizeModel : public juce::ChangeBroadcaster
{
public:
    WindowSizeModel (juce::String pluginName, Spec s) : name (std::move (pluginName)), spec (std::move (s)) {}

    const Spec& getSpec() const noexcept { return spec; }
    const juce::String& getName() const noexcept { return name; }

    Size getProjectSize() const noexcept { return { projW.load(), projH.load() }; }
    bool hasProjectSize() const noexcept { return getProjectSize().valid(); }

    // Called by the editor after the user (or a preset) changed the size.
    void setProjectSize (Size s) noexcept { projW.store (s.w); projH.store (s.h); }

    void writeTo (juce::ValueTree& state) const
    {
        const auto s = getProjectSize();
        if (s.valid())
        {
            state.setProperty (juce::Identifier (spec.widthKey), s.w, nullptr);
            state.setProperty (juce::Identifier (spec.heightKey), s.h, nullptr);
        }
        else
        {
            state.removeProperty (juce::Identifier (spec.widthKey), nullptr);
            state.removeProperty (juce::Identifier (spec.heightKey), nullptr);
        }
    }

    void readFrom (const juce::ValueTree& state)
    {
        Size s { (int) state.getProperty (juce::Identifier (spec.widthKey), 0),
                 (int) state.getProperty (juce::Identifier (spec.heightKey), 0) };
        if (std::find (spec.legacyDefaults.begin(), spec.legacyDefaults.end(), s) != spec.legacyDefaults.end())
            s = {}; // an old plugin version stored its untouched default: do not let it pin the window size
        const auto before = getProjectSize();
        setProjectSize (s.valid() ? s : Size {});
        if (before != getProjectSize())
        {
            // an open editor follows: right away on the message thread, otherwise asynchronously
            auto* mm = juce::MessageManager::getInstanceWithoutCreating();
            if (mm != nullptr && mm->isThisTheMessageThread())
                sendSynchronousChangeMessage();
            else
                sendChangeMessage();
        }
    }

    // project -> global -> default, clamped to the display.
    Size initialSize (juce::Rectangle<int> area) const
    {
        Size wanted = getProjectSize();
        if (! wanted.valid())
            wanted = GlobalStore::read (name);
        if (! wanted.valid())
            wanted = { spec.baseW, spec.baseH };
        return fitSize (spec, wanted, area, spec.restoreScreenFraction);
    }

private:
    juce::String name;
    Spec spec;
    std::atomic<int> projW { 0 }, projH { 0 };
};

// The visible, bigger resize grip (30 px instead of JUCE's 18 px, bright gold, hover highlight).
class ResizeGrip : public juce::ResizableCornerComponent,
                   public juce::SettableTooltipClient
{
public:
    static constexpr int gripSize = 30;

    ResizeGrip (juce::Component* toResize, juce::ComponentBoundsConstrainer* c)
        : juce::ResizableCornerComponent (toResize, c)
    {
        setAlwaysOnTop (true);
        setTooltip ("Drag to resize the window");
    }

    void paint (juce::Graphics& g) override
    {
        const auto w = (float) getWidth(), h = (float) getHeight();
        juce::Path tri;
        tri.addTriangle (w, 0.0f, w, h, 0.0f, h);
        const auto gold = juce::Colour::fromRGB (0xe4, 0xc5, 0x6b);
        g.setColour (gold.withAlpha (over ? 0.55f : 0.32f));
        g.fillPath (tri);
        g.setColour (juce::Colour::fromRGB (0x0a, 0x0a, 0x0f).withAlpha (0.85f));
        for (int i = 0; i < 3; ++i)
        {
            const float o = 7.0f + (float) i * 6.0f;
            g.drawLine (w - 3.0f, h - o - 3.0f, w - o - 3.0f, h - 3.0f, 1.6f);
        }
        g.setColour (gold.withAlpha (over ? 1.0f : 0.9f));
        for (int i = 0; i < 3; ++i)
        {
            const float o = 7.0f + (float) i * 6.0f;
            g.drawLine (w - 3.0f, h - o - 4.5f, w - o - 4.5f, h - 3.0f, 1.6f);
        }
    }

    bool hitTest (int x, int y) override { return juce::ResizableCornerComponent::hitTest (x, y); }

    void mouseEnter (const juce::MouseEvent& e) override { over = true; repaint(); juce::ResizableCornerComponent::mouseEnter (e); }
    void mouseExit (const juce::MouseEvent& e) override { over = false; repaint(); juce::ResizableCornerComponent::mouseExit (e); }

private:
    bool over = false;
};

class WindowSizeController;

// The SIZE button (75 / 100 / 125 %). Knows its controller, so tests and editors can reach it.
class SizeButton : public juce::TextButton
{
public:
    explicit SizeButton (WindowSizeController& c) : juce::TextButton ("SIZE"), controller (c)
    {
        setName ("FrancSizeButton");
        setTooltip ("Window size: 75 / 100 / 125 %");
    }
    WindowSizeController& controller;
};

// One per editor: sets up resizing, restores the size, persists it, hosts the grip and the SIZE button.
class WindowSizeController : private juce::ComponentListener,
                             private juce::ChangeListener,
                             private juce::Timer
{
public:
    WindowSizeController (juce::AudioProcessorEditor& e, WindowSizeModel& m) : editor (e), model (m), sizeButton (*this) {}

    ~WindowSizeController() override
    {
        stopTimer();
        flushGlobal();
        model.removeChangeListener (this);
        editor.removeComponentListener (this);
    }

    SizeButton& getSizeButton() noexcept { return sizeButton; }
    const WindowSizeModel& getModel() const noexcept { return model; }
    ResizeGrip* getGrip() noexcept { return grip.get(); }

    // Where the SIZE button sits (default: top-left). Editors with a busy title bar can override it.
    std::function<juce::Rectangle<int> (juce::Rectangle<int> editorBounds)> sizeButtonBounds
        = [] (juce::Rectangle<int> b) { return juce::Rectangle<int> (b.getX() + 12, b.getY() + 8, 64, 22); };

    void attach()
    {
        startMs = juce::Time::getMillisecondCounter();
        editor.setResizable (true, false); // host may resize; the built-in 18 px corner is replaced by ResizeGrip
        applyLimits (detail::usableAreaFor (nullptr));

        const auto initial = model.initialSize (detail::usableAreaFor (nullptr));
        programmatic = true;
        editor.setSize (initial.w, initial.h);
        programmatic = false;

        grip = std::make_unique<ResizeGrip> (&editor, editor.getConstrainer());
        editor.addAndMakeVisible (*grip);

        sizeButton.onClick = [this] { showMenu(); };
        editor.addAndMakeVisible (sizeButton);

        editor.addComponentListener (this);
        model.addChangeListener (this);
        layoutChildren();
        ready = true;
    }

    // 0.75 / 1.0 / 1.25 relative to the spec's base size.
    bool canApplyScale (double scale) const
    {
        const auto& spec = model.getSpec();
        const auto area = detail::usableAreaFor (&editor);
        const Size want { (int) std::lround (spec.baseW * scale), (int) std::lround (spec.baseH * scale) };
        const auto fitted = fitSize (spec, want, area, spec.presetScreenFraction);
        return std::abs (fitted.w - want.w) <= 1 && std::abs (fitted.h - want.h) <= 1;
    }

    bool applyScale (double scale)
    {
        const auto& spec = model.getSpec();
        const auto area = detail::usableAreaFor (&editor);
        const Size want { (int) std::lround (spec.baseW * scale), (int) std::lround (spec.baseH * scale) };
        const auto fitted = fitSize (spec, want, area, spec.presetScreenFraction);
        ++userActions;
        editor.setSize (fitted.w, fitted.h); // a user action (SIZE menu): remembered like a manual resize
        --userActions;
        return std::abs (fitted.w - want.w) <= 1 && std::abs (fitted.h - want.h) <= 1;
    }

    double currentScale() const
    {
        return (double) editor.getWidth() / (double) model.getSpec().baseW;
    }

    void showMenu()
    {
        juce::PopupMenu menu;
        const double current = currentScale();
        int id = 1;
        for (double scale : { 0.75, 1.0, 1.25 })
        {
            menu.addItem (id++, juce::String ((int) std::lround (scale * 100)) + " %  ("
                                    + juce::String ((int) std::lround (model.getSpec().baseW * scale)) + " x "
                                    + juce::String ((int) std::lround (model.getSpec().baseH * scale)) + ")",
                          canApplyScale (scale), std::abs (current - scale) < 0.02);
        }
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&sizeButton),
                            [safe = juce::Component::SafePointer<juce::Component> (&editor), this] (int result)
                            {
                                if (safe == nullptr || result <= 0)
                                    return;
                                static constexpr double scales[] = { 0.75, 1.0, 1.25 };
                                applyScale (scales[result - 1]);
                            });
    }

    // After attaching to the desktop the real display is known: shrink if it does not fit there.
    void clampToCurrentDisplay()
    {
        const auto& spec = model.getSpec();
        const auto area = detail::usableAreaFor (&editor);
        applyLimits (area);
        const auto fitted = fitSize (spec, { editor.getWidth(), editor.getHeight() }, area, spec.restoreScreenFraction);
        if (fitted.w < editor.getWidth() || fitted.h < editor.getHeight())
        {
            programmatic = true; // not a user choice: keep the stored size
            editor.setSize (fitted.w, fitted.h);
            programmatic = false;
        }
    }

    // Editors whose SIZE button position depends on their own layout call this at the end of resized().
    void layoutChildren()
    {
        if (grip != nullptr)
            grip->setBounds (editor.getWidth() - ResizeGrip::gripSize, editor.getHeight() - ResizeGrip::gripSize,
                             ResizeGrip::gripSize, ResizeGrip::gripSize);
        sizeButton.setBounds (sizeButtonBounds (editor.getLocalBounds()));
        sizeButton.toFront (false);
        if (grip != nullptr)
            grip->toFront (false);
    }

private:
    void applyLimits (juce::Rectangle<int> area)
    {
        const auto& spec = model.getSpec();
        const auto lim = fitSize (spec, { spec.maxW, spec.maxH }, area, spec.limitScreenFraction);
        const auto lo = fitSize (spec, { spec.minW, spec.minH }, area, spec.limitScreenFraction);
        editor.setResizeLimits (lo.w, lo.h, lim.w, lim.h);
        if (spec.keepAspect)
            if (auto* c = editor.getConstrainer())
                c->setFixedAspectRatio (spec.aspect());
    }

    void componentMovedOrResized (juce::Component&, bool wasMoved, bool wasResized) override
    {
        juce::ignoreUnused (wasMoved);
        if (! wasResized || ! ready)
            return;
        layoutChildren();
        if (programmatic || applyingFromModel)
            return;
        if (! isGenuineUserResize())
            return; // startup / host / window-system resize: follow it, but never remember it
        const Size now { editor.getWidth(), editor.getHeight() };
        if (now == lastRecorded)
            return;
        lastRecorded = now;
        model.setProjectSize (now);   // per project: written by getStateInformation
        pending = now;                // global default for new instances: written after the drag settled
        startTimer (400);
    }

    void componentParentHierarchyChanged (juce::Component&) override
    {
        if (editor.getPeer() != nullptr && ! displayChecked)
        {
            displayChecked = true;
            startMs = juce::Time::getMillisecondCounter(); // the grace period starts when the window really appears
            clampToCurrentDisplay();
        }
    }

    // A host (or preset/undo) loaded new project state while the editor is open.
    void changeListenerCallback (juce::ChangeBroadcaster*) override
    {
        const auto want = model.initialSize (detail::usableAreaFor (&editor));
        if (want.w != editor.getWidth() || want.h != editor.getHeight())
        {
            applyingFromModel = true;
            editor.setSize (want.w, want.h);
            applyingFromModel = false;
        }
        lastRecorded = { editor.getWidth(), editor.getHeight() };
    }

    // True only for a resize the user really made: the SIZE menu, or a drag (mouse button down, or released a
    // moment ago) after the startup grace period. Everything else is a startup / host / display-clamp resize.
    bool isGenuineUserResize()
    {
        if (userActions > 0)
            return true;
        const auto now = juce::Time::getMillisecondCounter();
        const int grace = detail::graceMsOverride().value_or (model.getSpec().startupGraceMs);
        if ((int) (now - startMs) < grace)
            return false;
        const bool down = detail::mouseDownOverride().has_value()
                              ? *detail::mouseDownOverride()
                              : juce::ModifierKeys::getCurrentModifiersRealtime().isAnyMouseButtonDown();
        if (down)
        {
            lastGestureMs = now;
            gestureSeen = true;
            return true;
        }
        return gestureSeen && (int) (now - lastGestureMs) < 400; // the last step of a drag can arrive just after the release
    }

    void timerCallback() override
    {
        stopTimer();
        flushGlobal();
    }

    void flushGlobal()
    {
        if (pending.valid())
        {
            GlobalStore::write (model.getName(), pending);
            pending = {};
        }
    }

    juce::AudioProcessorEditor& editor;
    WindowSizeModel& model;
    std::unique_ptr<ResizeGrip> grip;
    SizeButton sizeButton;
    bool ready = false, programmatic = false, applyingFromModel = false, displayChecked = false, gestureSeen = false;
    int userActions = 0;
    juce::uint32 startMs = 0, lastGestureMs = 0;
    Size lastRecorded, pending;
};
} // namespace franc::window
