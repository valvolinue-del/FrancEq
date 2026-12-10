// Generic window-size test for the shared FrancWindowSize.h, run against the plugin's real processor + editor.
// Built by each plugin's CMake with:  FWS_PROCESSOR=<processor class>  (header "PluginProcessor.h").
#include "PluginProcessor.h"

#include <iostream>

#ifndef FWS_PROCESSOR
 #error "define FWS_PROCESSOR"
#endif

using namespace franc::window;

static int failures = 0, checks = 0;

static void expect (bool ok, const juce::String& what)
{
    ++checks;
    if (! ok) ++failures;
    std::cout << (ok ? "  ok:   " : "  FAIL: ") << what << "\n";
}

static void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
static juce::String str (Size s) { return juce::String (s.w) + "x" + juce::String (s.h); }
static Size sizeOf (juce::Component& c) { return { c.getWidth(), c.getHeight() }; }

struct Instance
{
    std::unique_ptr<juce::AudioProcessor> proc { createPluginFilter() };
    std::unique_ptr<juce::AudioProcessorEditor> editor;
    FWS_PROCESSOR& p() { return *dynamic_cast<FWS_PROCESSOR*> (proc.get()); }
    WindowSizeModel& model() { return p().windowSize; }
    juce::AudioProcessorEditor& open() { editor.reset (proc->createEditorIfNeeded()); return *editor; }
    void close() { if (editor != nullptr) proc->editorBeingDeleted (editor.get()); editor = nullptr; }
    ~Instance() { close(); }
    WindowSizeController* controller()
    {
        for (auto* c : editor->getChildren())
            if (auto* b = dynamic_cast<SizeButton*> (c)) return &b->controller;
        return nullptr;
    }
    ResizeGrip* grip()
    {
        for (auto* c : editor->getChildren())
            if (auto* g = dynamic_cast<ResizeGrip*> (c)) return g;
        return nullptr;
    }
    juce::MemoryBlock save() { juce::MemoryBlock mb; proc->getStateInformation (mb); return mb; }
    void load (const juce::MemoryBlock& mb) { proc->setStateInformation (mb.getData(), (int) mb.getSize()); }
};

// the plugin's own saved state with the size properties replaced (or removed when s is invalid)
static juce::MemoryBlock stateWithSize (Instance& i, Size s)
{
    auto mb = i.save();
    auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
    if (xml == nullptr) return {};
    const auto& spec = i.model().getSpec();
    xml->setAttribute (spec.widthKey, s.w);
    xml->setAttribute (spec.heightKey, s.h);
    juce::MemoryBlock out;
    juce::AudioProcessor::copyXmlToBinary (*xml, out);
    return out;
}

int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    const auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getChildFile ("franc_window_test_" + juce::String (juce::Time::currentTimeMillis()));
    tmp.createDirectory();
    const auto globalFile = tmp.getChildFile ("FrancWindowSize.settings");
    detail::globalFileOverride() = globalFile;

    // Sections [1]..[9] simulate a user who drags the window: mouse down, no startup grace.
    // Section [10] switches to the real behaviour to prove that startup / host / clamp resizes are never saved.
    detail::mouseDownOverride() = true;
    detail::graceMsOverride() = 0;

    const juce::Rectangle<int> macbook15 (0, 0, 1440, 875), small720 (0, 0, 1280, 695), big4k (0, 0, 3840, 2100);
    detail::areaOverride() = macbook15;

    Instance first;
    const Spec spec = first.model().getSpec();
    const juce::String name = first.model().getName();
    const Size base { spec.baseW, spec.baseH };
    const Size expectedDefault = fitSize (spec, base, macbook15, spec.restoreScreenFraction);
    std::cout << name << ": base " << str (base) << ", limits " << spec.minW << "x" << spec.minH << " .. "
              << spec.maxW << "x" << spec.maxH << ", keys " << spec.widthKey << "/" << spec.heightKey << "\n";

    std::cout << "[1] default size of a brand-new instance\n";
    {
        auto& e = first.open();
        expect (sizeOf (e) == expectedDefault, "opens at " + str (sizeOf (e)) + " (expected " + str (expectedDefault) + ")");
        expect (e.getHeight() <= 875 * 0.85 + 1 && e.getWidth() <= 1440 * 0.85 + 1, "fits in 85% of a 1440x875 display");
        expect (! first.model().hasProjectSize(), "opening does not pin a project size");
        expect (! globalFile.existsAsFile(), "opening does not write the global file");
        first.close();
    }

    auto scaled = [&spec] (double k) { return Size { (int) std::lround (spec.baseW * k), (int) std::lround (spec.baseH * k) }; };
    const Size s1 = fitSize (spec, scaled (0.85), macbook15, 0.85f);
    const Size s2 = fitSize (spec, scaled (1.1), macbook15, 0.85f);
    std::cout << "[2] user resize -> project + global (" << str (s1) << ")\n";
    juce::MemoryBlock stateA;
    {
        Instance a;
        auto& e = a.open();
        e.setSize (s1.w, s1.h);
        expect (a.model().getProjectSize() == s1, "project size recorded " + str (a.model().getProjectSize()));
        pump (700);
        expect (GlobalStore::read (name) == s1, "global file says " + str (GlobalStore::read (name)));
        a.close();
        stateA = a.save();
        auto xml = juce::AudioProcessor::getXmlFromBinary (stateA.getData(), (int) stateA.getSize());
        expect (xml != nullptr && xml->getIntAttribute (spec.widthKey) == s1.w, "saved state contains " + spec.widthKey + "=" + juce::String (s1.w));
    }

    std::cout << "[3] new instance after 'restart' reads the global file\n";
    {
        Instance b;
        auto& e = b.open();
        expect (sizeOf (e) == s1, "new instance opens at " + str (sizeOf (e)));
        e.setSize (s2.w, s2.h);
        pump (700);
        b.close();
    }
    expect (GlobalStore::read (name) == s2, "global is now " + str (GlobalStore::read (name)));

    std::cout << "[4] project state beats global\n";
    {
        Instance c;
        c.load (stateA);
        auto& e = c.open();
        expect (sizeOf (e) == s1, "project reopens at " + str (sizeOf (e)) + " although global is " + str (s2));
        expect (GlobalStore::read (name) == s2, "reopening a project does not overwrite the global");
    }

    std::cout << "[5] state loaded while the editor is open\n";
    {
        Instance f;
        auto& e = f.open();
        f.load (stateA);
        pump (200);
        expect (sizeOf (e) == s1, "open editor follows the loaded state -> " + str (sizeOf (e)));
    }

    std::cout << "[6] legacy untouched default in old projects\n";
    for (auto legacy : spec.legacyDefaults)
    {
        Instance g;
        auto mb = stateWithSize (g, legacy);
        expect (mb.getSize() > 0, "built an old-style state with " + str (legacy));
        g.load (mb);
        expect (! g.model().hasProjectSize(), "stored " + str (legacy) + " is ignored");
        auto& e = g.open();
        expect (sizeOf (e) == s2, "...so the editor uses the global size " + str (sizeOf (e)));
    }
    {
        Instance g;
        const Size chosen = fitSize (spec, scaled (0.9), macbook15, 0.85f);
        g.load (stateWithSize (g, chosen));
        expect (g.model().getProjectSize() == chosen, "a real user size " + str (chosen) + " is honoured");
    }

    std::cout << "[7] display clamp\n";
    {
        detail::areaOverride() = small720;
        Instance h;
        const Size huge { spec.maxW, spec.maxH };
        h.load (stateWithSize (h, huge));
        auto& e = h.open();
        expect (e.getHeight() <= (int) (695 * 0.85f) + 1, "max-size project opens at " + str (sizeOf (e)) + " on a 1280x720 laptop");
        expect (h.model().getProjectSize() == huge, "...but the stored project size stays " + str (h.model().getProjectSize()));
        detail::areaOverride() = macbook15;
    }

    std::cout << "[8] grip, SIZE button, limits, aspect\n";
    {
        Instance k;
        auto& e = k.open();
        auto* grip = k.grip();
        auto* ctl = k.controller();
        expect (grip != nullptr, "resize grip present");
        expect (ctl != nullptr, "SIZE button present");
        if (grip != nullptr)
        {
            expect (grip->getWidth() == 30 && grip->getHeight() == 30, "grip 30x30");
            expect (grip->isVisible() && grip->isAlwaysOnTop(), "grip visible, always on top");
            expect (grip->getRight() == e.getWidth() && grip->getBottom() == e.getHeight(), "grip in the bottom-right corner");
            expect (grip->hitTest (26, 26) && grip->hitTest (6, 27), "grip hit area covers the 30 px corner");
        }
        if (ctl != nullptr)
        {
            auto& b = ctl->getSizeButton();
            expect (b.isVisible() && e.getLocalBounds().contains (b.getBounds()), "SIZE button visible inside the editor at " + b.getBounds().toString());
        }
        auto* cons = e.getConstrainer();
        expect (cons != nullptr && std::abs (cons->getFixedAspectRatio() - spec.aspect()) < 1e-6, "fixed aspect ratio " + juce::String (spec.aspect(), 4));
        if (cons != nullptr)
        {
            juce::Rectangle<int> old (0, 0, expectedDefault.w, expectedDefault.h), b (0, 0, expectedDefault.w + 120, expectedDefault.h);
            cons->checkBounds (b, old, juce::Rectangle<int> (0, 0, 4000, 4000), false, false, false, true);
            expect (std::abs ((double) b.getWidth() / b.getHeight() - spec.aspect()) < 0.01, "a distorted drag is corrected to " + juce::String (b.getWidth()) + "x" + juce::String (b.getHeight()));
            expect (cons->getMaximumHeight() <= 875, "max height capped to the display: " + juce::String (cons->getMaximumWidth()) + "x" + juce::String (cons->getMaximumHeight()));
        }
    }

    std::cout << "[9] presets 75 / 100 / 125 % on 1440x875\n";
    {
        Instance q;
        auto& e = q.open();
        if (auto* ctl = q.controller())
        {
            for (double scale : { 1.25, 0.75, 1.0 }) // 100 % last: the editor already opens at 100 %
            {
                const Size want { (int) std::lround (spec.baseW * scale), (int) std::lround (spec.baseH * scale) };
                const bool can = ctl->canApplyScale (scale);
                if (can)
                {
                    const bool ok = ctl->applyScale (scale);
                    const auto got = sizeOf (e);
                    expect (ok && got == want, juce::String ((int) (scale * 100)) + "% -> " + str (got));
                    expect (q.model().getProjectSize() == want, "...remembered in the project");
                }
                else
                    std::cout << "  info: " << (int) (scale * 100) << "% (" << str (want) << ") is disabled here (outside the limits or the display)\n";
            }
            expect (ctl->canApplyScale (1.0), "100% is always offered on a 1440x875 display");
        }
        pump (700);
    }

    std::cout << "[10] startup / host / clamp resizes are never remembered (regression: FrancSpace 840x532)\n";
    {
        globalFile.deleteFile();
        detail::mouseDownOverride().reset();                        // real behaviour: no mouse button is down
        detail::graceMsOverride().reset();                          // real behaviour: default startup grace
        const Size odd = fitSize (spec, scaled (0.875), macbook15, 0.85f);

        std::cout << "  -- a) resizes right after opening (startup grace) while the mouse is down\n";
        {
            Instance a;
            auto& e = a.open();
            detail::mouseDownOverride() = true;
            e.setSize (odd.w, odd.h);
            detail::mouseDownOverride().reset();
            pump (700);
            expect (! a.model().hasProjectSize(), "no project size recorded during startup grace");
            expect (! globalFile.existsAsFile(), "global file not written during startup grace");
        }

        std::cout << "  -- b) window-system / host resizes with no mouse button, after the grace period\n";
        {
            detail::graceMsOverride() = 0;
            Instance b;
            auto& e = b.open();
            e.setSize (odd.w, odd.h);
            e.setSize (scaled (0.8).w, scaled (0.8).h);
            pump (700);
            expect (! b.model().hasProjectSize(), "no project size recorded without a mouse gesture");
            expect (! globalFile.existsAsFile(), "global file not written without a mouse gesture");
            auto saved = b.save();
            auto xml = juce::AudioProcessor::getXmlFromBinary (saved.getData(), (int) saved.getSize());
            expect (xml != nullptr && ! xml->hasAttribute (spec.widthKey), "saved state has no " + spec.widthKey);
        }

        std::cout << "  -- c) display clamp at startup (small usable area) is not remembered\n";
        {
            detail::graceMsOverride().reset();
            detail::areaOverride() = juce::Rectangle<int> (0, 25, 1440, 626);
            Instance c;
            auto& e = c.open();
            const auto got = sizeOf (e);
            std::cout << "  info: opened at " << str (got) << " on a 626 px high area\n";
            e.setSize (got.w, got.h);                               // a second clamp pass / host echo
            pump (700);
            expect (got.h <= 626 && got != base, "opened smaller than 100% because of the display");
            expect (! c.model().hasProjectSize(), "clamped size not recorded in the project");
            expect (! globalFile.existsAsFile(), "clamped size not written to the global file");
            detail::areaOverride() = macbook15;
        }

        std::cout << "  -- d) a genuine drag after the grace period IS remembered\n";
        {
            detail::graceMsOverride() = 0;
            Instance d;
            auto& e = d.open();
            detail::mouseDownOverride() = true;
            e.setSize (odd.w, odd.h);
            detail::mouseDownOverride() = false;
            const Size tail = fitSize (spec, scaled (0.9), macbook15, 0.85f);
            e.setSize (tail.w, tail.h);                             // last drag step right after the release
            pump (700);
            expect (d.model().getProjectSize() == tail, "drag recorded in the project: " + str (d.model().getProjectSize()));
            expect (GlobalStore::read (name) == tail, "drag written to the global file: " + str (GlobalStore::read (name)));
        }

        std::cout << "  -- e) the SIZE menu counts as a user action even without a mouse button\n";
        {
            globalFile.deleteFile();
            detail::mouseDownOverride() = false;
            detail::graceMsOverride().reset();
            Instance f;
            auto& e = f.open();
            if (auto* ctl = f.controller())
                if (ctl->canApplyScale (0.75))
                {
                    ctl->applyScale (0.75);
                    pump (700);
                    expect (f.model().getProjectSize() == sizeOf (e), "preset recorded in the project: " + str (f.model().getProjectSize()));
                    expect (GlobalStore::read (name) == sizeOf (e), "preset written to the global file");
                }
        }
        detail::mouseDownOverride().reset();
        detail::graceMsOverride().reset();
    }

    tmp.deleteRecursively();
    std::cout << "\n" << name << ": " << (checks - failures) << "/" << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
