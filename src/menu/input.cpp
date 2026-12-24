#include "core/keys.h"
#include "menu/input.h"

#include "core/core.h"
#include "features/features.h"


#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>

namespace input {
namespace {

struct Pending {
    int toggle = 0, up = 0, down = 0, left = 0, right = 0, select = 0, back = 0, bind = 0, tabL = 0, tabR = 0;
    uint8_t held = 0;  // directions held at the last poll
    bool pad = false;  // the pad was used last
    std::string text;  // typed digits while a number is entered
    uint32_t bound = 0;            // a captured hotkey (or cancel / clear) while binding
    std::vector<uint32_t> fired;   // hotkeys pressed
};
std::mutex g_inputMutex;
Pending g_pending;
std::atomic<bool> g_menuOpen{false};  // mirrored from the render thread
std::atomic<double> g_dpadAt{0}, g_dpadHeldAt{0};
Source g_source;
std::atomic<bool> g_inputStop{false};
std::thread g_inputThread;

// While the menu is open the game gets only what walks and drives: W A S D, Shift (sprint / aircraft pitch), in a
// vehicle also Space (handbrake) and Ctrl, on a pad the sticks and, in a vehicle, the triggers (stock bindings of
// the game). Function keys stay (the host's own).
bool MenuBlocksKey(int vk, bool driving) {
    switch (vk) {
    case 'W': case 'A': case 'S': case 'D':
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
        return false;
    case VK_SPACE: case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
        return !driving;
    }
    return vk < VK_F1 || vk > VK_F24 || vk == menu::OpenKey() || vk == menu::kBindKey;
}

// Fires on press, then after a delay repeatedly while held.
struct Repeat {
    bool was = false;
    double next = 0;
    bool Fire(bool down, double now) {
        bool fire = false;
        if (down && !was) {
            fire = true;
            next = now + 0.38;
        } else if (down && now >= next) {
            fire = true;
            next = now + 0.065;
        }
        was = down;
        return fire;
    }
};

void InputThread() {
    Repeat rUp, rDown, rLeft, rRight;
    bool wasSelect = false, wasBack = false, wasToggle = false, wasBind = false;
    bool wasTabL = true, wasTabR = true, padLast = false;
    uint16_t shoulder = 0;  // LB or RB held alone so far: switches the tab when let go (RB + a d-pad button opens and closes it)
    // hotkey capture: wait until everything is let go, then the first key, or the pad buttons held together
    int capPhase = 0;
    uint16_t capChord = 0;
    std::vector<std::pair<uint32_t, bool>> hkWas;  // fired hotkeys: held last poll
    uint8_t sticky[256] = {};
    bool digitWas[10] = {}, bsWas = false;
    uint16_t stickyPad = 0;
    bool stickyTrig = false;
    while (!g_inputStop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
        double now = core::Now();
        g_source.poll(now);
        menu::ScanMods();
        bool focus = g_source.focused();
        auto key = [&](int vk) { return focus && g_source.key(vk); };
        uint16_t pad = 0;
        bool trig = false;
        g_source.pads(now, pad, trig);
        bool open = g_menuOpen.load();
        {  // the d-pad alone: chords (the menu's RB + d-pad, hotkeys) are not the game's wheels
            constexpr uint16_t kPad4 = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT;
            static double chordAt = 0;
            if (pad & ~kPad4)
                chordAt = now;
            if (!open && (pad & kPad4))
                g_dpadHeldAt.store(now);
            if (!open && (pad & kPad4) && !(pad & ~kPad4) && now - chordAt > 0.3)
                g_dpadAt.store(now);
        }

        // Typing a number: the number row and numpad are digits, Backspace deletes (the menu cancels on an
        // empty field), only the arrows / pad navigate.
        bool editing = open && menu::Editing();
        auto nav = [&](int vk) { return !editing && key(vk); };
        std::string typed;
        if (editing) {
            for (int d = 0; d < 10; d++) {
                bool down = key('0' + d) || key(VK_NUMPAD0 + d);
                if (down && !digitWas[d])
                    typed += char('0' + d);
                digitWas[d] = down;
            }
            bool bs = key(VK_BACK);
            if (bs && !bsWas)
                typed += '\b';
            bsWas = bs;
        } else {
            std::fill(std::begin(digitWas), std::end(digitWas), true);  // a held key is not typed on entry
            bsWas = true;
        }
        const int openKey = menu::OpenKey();
        const uint16_t openPad = menu::OpenPad();
        bool toggle = key(openKey) || (pad & openPad) == openPad;
        // With the rest of the opening chord held, its buttons don't also move in the menu.
        constexpr uint16_t kDpad = XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT;
        const uint16_t chordRest = openPad & ~kDpad, padNav = chordRest && (pad & chordRest) == chordRest ? uint16_t(pad & ~openPad) : pad;
        bool up = key(VK_UP) || nav(VK_NUMPAD8) || (padNav & XINPUT_GAMEPAD_DPAD_UP);
        bool down = key(VK_DOWN) || nav(VK_NUMPAD2) || (padNav & XINPUT_GAMEPAD_DPAD_DOWN);
        bool left = key(VK_LEFT) || nav(VK_NUMPAD4) || (padNav & XINPUT_GAMEPAD_DPAD_LEFT);
        bool right = key(VK_RIGHT) || nav(VK_NUMPAD6) || (padNav & XINPUT_GAMEPAD_DPAD_RIGHT);
        bool select = key(VK_RETURN) || nav(VK_NUMPAD5) || (padNav & XINPUT_GAMEPAD_A);
        bool back = nav(VK_BACK) || nav(VK_NUMPAD0) || (padNav & XINPUT_GAMEPAD_B);
        bool bind = nav(menu::kBindKey) || (padNav & XINPUT_GAMEPAD_Y);

        bool tabL = nav('Q'), tabR = nav('E'), shoulderL = false, shoulderR = false;
        if (pad == XINPUT_GAMEPAD_LEFT_SHOULDER || pad == XINPUT_GAMEPAD_RIGHT_SHOULDER) {
            if (!shoulder)
                shoulder = pad;
        } else if (pad) {
            shoulder = 0xFFFF;  // with another button: a chord
        } else {
            shoulderL = shoulder == XINPUT_GAMEPAD_LEFT_SHOULDER, shoulderR = shoulder == XINPUT_GAMEPAD_RIGHT_SHOULDER;
            shoulder = 0;
        }
        if (pad)
            padLast = true;
        else if (toggle || up || down || left || right || select || back || tabL || tabR)
            padLast = false;

        // Binding a hotkey: the menu waits; nothing else is read.
        uint32_t bound = 0;
        if (menu::Binding()) {
            auto anyKey = [&]() -> int {
                for (int vk = 0x08; vk <= 0xFE; vk++) {
                    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || (vk == openKey && !menu::BindingOpen()) || vk == menu::kBindKey)
                        continue;
                    if (key(vk))
                        return vk;
                }
                return 0;
            };
            int k = anyKey();
            if (capPhase == 0) {
                if (!k && !pad && !key(menu::kBindKey))
                    capPhase = 1, capChord = 0;
            } else if (k) {
                bound = k == VK_ESCAPE ? menu::kBindCancel : k == VK_DELETE ? menu::kBindClear : menu::kHotkeyKey | k;
            } else if (pad) {
                capChord |= pad;
            } else if (capChord) {
                bound = capChord == XINPUT_GAMEPAD_B   ? menu::kBindCancel
                        : capChord == XINPUT_GAMEPAD_Y ? menu::kBindClear
                                                       : menu::kHotkeyPad | capChord;
            }
            if (bound)
                capPhase = 0;
        } else {
            capPhase = 0;
        }

        // Hotkeys (not while binding): a key's press, or the moment a pad chord is complete.
        std::vector<uint32_t> fired;
        {
            std::vector<uint32_t> codes = menu::HotkeyCodes();
            std::erase_if(hkWas, [&](auto& kv) { return std::find(codes.begin(), codes.end(), kv.first) == codes.end(); });
            for (uint32_t c : codes) {
                bool down = (c & menu::kHotkeyPad) ? (pad & (c & 0xFFFF)) == (c & 0xFFFF) : key(int(c & 0xFF));
                auto it = std::find_if(hkWas.begin(), hkWas.end(), [&](auto& kv) { return kv.first == c; });
                if (it == hkWas.end()) {
                    hkWas.push_back({c, true});  // held when first seen: not a press
                    continue;
                }
                if (down && !it->second && !menu::Binding() && !editing)
                    fired.push_back(c);
                it->second = down;
            }
        }
        {
            std::lock_guard<std::mutex> lock(g_inputMutex);
            if (toggle && !wasToggle && !menu::Binding())
                g_pending.toggle++;
            g_pending.text += typed;
            if (bound)
                g_pending.bound = bound;
            for (uint32_t c : fired)
                g_pending.fired.push_back(c);
            if (open && bind && !wasBind && !menu::Binding())
                g_pending.bind++;
            g_pending.pad = padLast;
            if (open && !menu::Binding()) {
                g_pending.tabL += (tabL && !wasTabL) || shoulderL;
                g_pending.tabR += (tabR && !wasTabR) || shoulderR;
            }
            g_pending.held = open ? uint8_t((up ? 1 : 0) | (down ? 2 : 0) | (left ? 4 : 0) | (right ? 8 : 0)) : 0;
            if (open) {
                g_pending.up += rUp.Fire(up, now);
                g_pending.down += rDown.Fire(down, now);
                g_pending.left += rLeft.Fire(left, now);
                g_pending.right += rRight.Fire(right, now);
                if (select && !wasSelect)
                    g_pending.select++;
                if (back && !wasBack)
                    g_pending.back++;
            } else {
                rUp.Fire(false, now), rDown.Fire(false, now), rLeft.Fire(false, now), rRight.Fire(false, now);
            }
        }
        // What was just picked to open the menu is still held: not a press.
        wasToggle = toggle || bound || menu::Binding(), wasSelect = select, wasBack = back, wasBind = bind, wasTabL = tabL, wasTabR = tabR;

        // Only moving reaches the game while the menu is open (or a hotkey is being set). What is still held when it
        // closes stays hidden until let go, so closing with Backspace or B is not a fresh press. The open key is always ours.
        const bool hold = open || menu::Binding();
        {
            const bool driving = features::InVehicle();
            uint8_t keys[256] = {};
            for (int vk = 1; vk < 255; vk++) {
                const bool mine = hold && MenuBlocksKey(vk, driving);
                if (mine)
                    sticky[vk] = 1;
                else if (sticky[vk])  // asked only once the menu is closed, until each key is up
                    sticky[vk] = g_source.key(vk);
                keys[vk] = mine || sticky[vk];
            }
            keys[menu::OpenKey()] = 1;
            stickyPad = hold ? pad : uint16_t(stickyPad & pad);
            const bool holdTrig = hold && !driving;
            stickyTrig = trig && (holdTrig || (stickyTrig && !driving));
            const uint16_t mask = hold ? 0xFFFF : stickyPad;
            g_source.block(keys, mask, holdTrig || stickyTrig, hold, focus);
        }
    }
    const uint8_t none[256] = {};
    g_source.block(none, 0, false, false, false);
}

std::deque<std::string> g_injected;  // MCP menu_input, one per frame (under g_inputMutex)

}  // namespace

menu::Input Take() {
    std::lock_guard<std::mutex> lock(g_inputMutex);
    if (!g_injected.empty()) {
        std::string k = g_injected.front();
        g_injected.pop_front();
        menu::Input in{k == "toggle", k == "up", k == "down", k == "left", k == "right", k == "select", k == "back", {}};
        if (k.rfind("type:", 0) == 0)  // MCP: "type:1234"
            in.text = k.substr(5);
        in.tabLeft = k == "tab_left", in.tabRight = k == "tab_right";
        return in;
    }
    menu::Input in{g_pending.toggle > 0, g_pending.up > 0,     g_pending.down > 0, g_pending.left > 0,
                   g_pending.right > 0,  g_pending.select > 0, g_pending.back > 0, std::move(g_pending.text)};
    g_pending.text.clear();
    in.bind = g_pending.bind > 0;
    in.bound = g_pending.bound;
    g_pending.bound = 0;
    in.fired = std::move(g_pending.fired);
    g_pending.fired.clear();
    in.tabLeft = g_pending.tabL > 0, in.tabRight = g_pending.tabR > 0, in.pad = g_pending.pad;
    in.held = g_pending.held;
    // one step per frame; extra repeats carry over
    auto dec = [](int& v) { v = v > 0 ? v - 1 : 0; };
    dec(g_pending.toggle), dec(g_pending.up), dec(g_pending.down), dec(g_pending.left), dec(g_pending.right);
    dec(g_pending.select), dec(g_pending.back), dec(g_pending.bind), dec(g_pending.tabL), dec(g_pending.tabR);
    return in;
}

void Start(const Source& s) {
    g_source = s;
    g_inputStop = false;
    g_inputThread = std::thread([] {
        while (!g_inputStop.load())
            core::Guard("menu input", InputThread);
    });
}

void Stop() {
    g_inputStop = true;
    if (g_inputThread.joinable())
        g_inputThread.join();
}

void SetOpen(bool open) { g_menuOpen.store(open); }
bool IsOpen() { return g_menuOpen.load(); }

void Inject(const std::vector<std::string>& keys) {
    std::lock_guard<std::mutex> lock(g_inputMutex);
    for (const auto& k : keys)
        g_injected.push_back(k);
}

bool Injected() {
    std::lock_guard<std::mutex> lock(g_inputMutex);
    return !g_injected.empty();
}

double DpadAt() { return g_dpadAt.load(); }
double DpadHeldAt() { return g_dpadHeldAt.load(); }

}  // namespace input
