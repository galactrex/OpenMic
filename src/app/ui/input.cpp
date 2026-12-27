#include "app/ui/input.h"

#include <windows.h>

#include <algorithm>
#include <cmath>

namespace om::ui {

namespace {

bool inside(const Rect& r, float x, float y) { return x >= r.x && x < r.right() && y >= r.y && y < r.bottom(); }

// Steps a drag of `travel` DIPs has made: whole steps only, so a value moves only once the
// pointer has gone a full step (a hair short of it still counts, for float travel).
int wholeSteps(float travel) { return int(std::trunc(travel / Input::kStageDragDip + std::copysign(1e-3f, travel))); }

bool focusable(Target t) {
    switch (t) {
    case Target::Mic:
    case Target::Voice:
    case Target::Auto:
    case Target::AbA:
    case Target::AbB:
    case Target::Power:
    case Target::Band:
    case Target::Stage: return true;
    default: return false;  // nothing, the print, and the menu's rows (the menu keeps its own lit row)
    }
}

}  // namespace

HitMap buildHitMap(Gfx& gfx, const Layout& l, const TopBarState& top, const VoiceMenuState& menu,
                   const dsp::ChainParams& p, double fs) {
    HitMap m;
    const TopBarGeometry tg = topBarGeometry(gfx, l, top);
    m.mic = tg.mic;
    m.voice = tg.voice;
    m.autoPill = tg.autoPill;
    m.abA = tg.abA;
    m.abB = tg.abB;
    m.power = tg.power;
    if (menu.open) {
        const VoiceMenuGeometry mg = voiceMenuGeometry(gfx, l, tg, menu);
        m.menuOpen = true;
        m.menuPanel = mg.panel;
        m.menuItems = mg.items;
        m.menuSave = mg.save;
    }
    m.print = l.print;
    const PrintMap pm = PrintMap::of(l.print);
    for (int b = 0; b < 8; ++b) {
        m.handleOn[b] = p.bands[b].type != dsp::BandType::Off;
        if (!m.handleOn[b] || pm.width <= 0.f || pm.height <= 0.f) continue;
        const HandlePoint h = handlePoint(pm, p, b, fs);
        m.handles[b] = {l.print.x + h.x, l.print.y + h.y};
    }
    m.stages = l.stages;
    return m;
}

Hit hitTest(const HitMap& m, float x, float y) {
    if (m.menuOpen) {
        for (size_t i = 0; i < m.menuItems.size(); ++i)
            if (inside(m.menuItems[i], x, y)) return {Target::MenuVoice, int(i)};
        if (inside(m.menuSave, x, y)) return {Target::SaveVoice};
        if (inside(m.menuPanel, x, y)) return {Target::Menu};
        return {};
    }
    // Handles first: they sit on top of the print, and the nearest one wins where two overlap.
    int best = -1;
    float bestD2 = kHandleGrabDip * kHandleGrabDip;
    for (int b = 0; b < 8; ++b) {
        if (!m.handleOn[b]) continue;
        const float dx = x - m.handles[b].x, dy = y - m.handles[b].y;
        const float d2 = dx * dx + dy * dy;
        if (d2 <= bestD2) {
            bestD2 = d2;
            best = b;
        }
    }
    if (best >= 0) return {Target::Band, best};
    if (inside(m.mic, x, y)) return {Target::Mic};
    if (inside(m.voice, x, y)) return {Target::Voice};
    if (inside(m.autoPill, x, y)) return {Target::Auto};
    if (inside(m.abA, x, y)) return {Target::AbA};
    if (inside(m.abB, x, y)) return {Target::AbB};
    if (inside(m.power, x, y)) return {Target::Power};
    for (int i = 0; i < kStageCount; ++i)
        if (inside(m.stages[i], x, y)) return {Target::Stage, i};
    if (inside(m.print, x, y)) return {Target::Print};
    return {};
}

void Input::openMenu(int hot) {
    menuOpen_ = true;
    menuHot_ = hot;
    hover_ = {};
}

void Input::openVoiceMenu() { openMenu(int(model_.selectedVoice())); }

Action Input::pickMenuRow(int row) {
    if (!menuOpen_ || row < 0 || row > int(model_.voices().size())) return Action::None;
    return press(row == int(model_.voices().size()) ? Hit{Target::SaveVoice} : Hit{Target::MenuVoice, row});
}

void Input::closeMenu() {
    menuOpen_ = false;
    menuHot_ = -1;
}

Action Input::press(const Hit& h) {
    switch (h.target) {
    case Target::Mic: return Action::OpenMicMenu;
    case Target::Voice: openMenu(-1); break;
    case Target::Auto: return Action::Auto;
    case Target::MenuVoice:
        closeMenu();
        model_.clickVoice(size_t(h.index));
        break;
    case Target::SaveVoice: closeMenu(); return Action::SaveVoice;
    case Target::AbA:
        if (model_.abBypassed()) model_.toggleAB();
        break;
    case Target::AbB:
        if (!model_.abBypassed()) model_.toggleAB();
        break;
    case Target::Power: model_.togglePower(); break;
    default: break;
    }
    return Action::None;
}

Action Input::pointerDown(float x, float y, bool shift) {
    const Hit h = hitTest(map_, x, y);
    focusVisible_ = false;
    if (menuOpen_) {
        // The menu is modal: a row acts, its panel does nothing, anywhere else only closes it.
        if (h.target == Target::Menu) return Action::None;
        if (h.target != Target::MenuVoice && h.target != Target::SaveVoice) {
            closeMenu();
            return Action::None;
        }
        return press(h);
    }
    pressed_ = h;
    if (focusable(h.target)) focus_ = h;
    dragFrom_ = {x, y};
    fine_ = shift;
    if (h.target == Target::Band) {
        model_.selectBand(h.index);
        const PrintMap pm = PrintMap::of(map_.print);
        bandStartX_ = pm.x(model_.params().bands[h.index].freqHz);
        bandStartY_ = map_.handles[h.index].y - map_.print.y;
        bandStartGain_ = model_.params().bands[h.index].gainDb;
        dragging_ = true;
        return Action::None;
    }
    if (h.target == Target::Stage) {
        stageStepsDone_ = 0;
        dragging_ = true;
        return Action::None;
    }
    if (h.target == Target::Print) model_.selectBand(-1);
    return press(h);
}

Cursor Input::pointerMove(float x, float y) {
    if (dragging_ && pressed_.target == Target::Band) {
        const PrintMap pm = PrintMap::of(map_.print);
        const float dy = y - dragFrom_.y;
        const double gain = bandStartGain_ + (pm.gainAt(bandStartY_ + dy) - pm.gainAt(bandStartY_));
        model_.dragBand(pressed_.index, float(pm.freqAt(bandStartX_ + (x - dragFrom_.x))), float(gain));
        return Cursor::Move;
    }
    if (dragging_ && pressed_.target == Target::Stage) {
        const int steps = wholeSteps(dragFrom_.y - y);  // up is more
        if (steps != stageStepsDone_) {
            model_.stepStage(Stage(pressed_.index), steps - stageStepsDone_, fine_);
            stageStepsDone_ = steps;
        }
        return Cursor::UpDown;
    }
    hover_ = hitTest(map_, x, y);
    if (menuOpen_) {
        const int n = int(model_.voices().size());
        if (hover_.target == Target::MenuVoice) menuHot_ = hover_.index;
        if (hover_.target == Target::SaveVoice) menuHot_ = n;
        if (hover_.target == Target::None) menuHot_ = -1;
    }
    switch (hover_.target) {
    case Target::Band: return Cursor::Move;
    case Target::Stage: return Cursor::UpDown;
    case Target::None:
    case Target::Menu:
    case Target::Print: return Cursor::Arrow;
    default: return Cursor::Hand;
    }
}

void Input::pointerUp(float, float) {
    dragging_ = false;
    pressed_ = {};
}

void Input::pointerLeave() {
    if (!dragging_) hover_ = {};
}

void Input::doubleClick(float x, float y) {
    if (menuOpen_) return;
    const Hit h = hitTest(map_, x, y);
    if (h.target == Target::Band) model_.resetBand(h.index);
    if (h.target == Target::Stage) model_.resetStage(Stage(h.index));
}

void Input::wheel(float x, float y, int notches, bool shift) {
    if (menuOpen_) return;
    const Hit h = hitTest(map_, x, y);
    if (h.target == Target::Band) model_.wheelBand(h.index, notches);
    if (h.target == Target::Stage) model_.stepStage(Stage(h.index), notches, shift);
}

std::vector<Focus> Input::tabOrder() const {
    std::vector<Focus> order{{Target::Mic}, {Target::Voice}, {Target::Auto}, {Target::AbA}, {Target::AbB}, {Target::Power}};
    for (int b = 0; b < 8; ++b)
        if (model_.params().bands[b].type != dsp::BandType::Off) order.push_back({Target::Band, b});
    for (int i = 0; i < kStageCount; ++i) order.push_back({Target::Stage, i});
    return order;
}

Action Input::menuKey(int vk, bool shift) {
    const int last = int(model_.voices().size());  // Save
    switch (vk) {
    case VK_ESCAPE: closeMenu(); return Action::None;
    case VK_UP: menuHot_ = std::max(0, menuHot_ - 1); return Action::None;
    case VK_DOWN: menuHot_ = std::min(last, menuHot_ + 1); return Action::None;
    case VK_RETURN:
    case VK_SPACE:
        if (menuHot_ < 0) {
            closeMenu();
            return Action::None;
        }
        return press(menuHot_ == last ? Hit{Target::SaveVoice} : Hit{Target::MenuVoice, menuHot_});
    case VK_TAB:
        closeMenu();
        return key(vk, shift);
    default: return Action::None;
    }
}

Action Input::key(int vk, bool shift) {
    focusVisible_ = true;
    if (menuOpen_) return menuKey(vk, shift);
    const Target t = focus_.target;
    switch (vk) {
    case VK_TAB: {
        const std::vector<Focus> order = tabOrder();
        int at = -1;
        for (size_t i = 0; i < order.size(); ++i)
            if (order[i].target == t && order[i].index == focus_.index) at = int(i);
        const int n = int(order.size());
        const int next = at < 0 ? (shift ? n - 1 : 0) : ((at + (shift ? -1 : 1)) % n + n) % n;
        focus_ = order[size_t(next)];
        if (focus_.target == Target::Band) model_.selectBand(focus_.index);
        return Action::None;
    }
    case VK_RETURN:
    case VK_SPACE:
        if (t == Target::Voice) {
            openMenu(int(model_.selectedVoice()));
            return Action::None;
        }
        return press(focus_);
    case VK_DELETE:
    case VK_BACK:
        if (t == Target::Band) model_.resetBand(focus_.index);
        if (t == Target::Stage) model_.resetStage(Stage(focus_.index));
        return Action::None;
    case VK_LEFT:
    case VK_RIGHT:
    case VK_UP:
    case VK_DOWN: {
        const int right = vk == VK_RIGHT ? 1 : vk == VK_LEFT ? -1 : 0;
        const int up = vk == VK_UP ? 1 : vk == VK_DOWN ? -1 : 0;
        if (t == Target::Voice && vk == VK_DOWN) {
            openMenu(int(model_.selectedVoice()));
        } else if (t == Target::Band) {
            model_.selectBand(focus_.index);
            model_.nudgeBand(right, up, shift);
        } else if (t == Target::Stage && up) {
            model_.stepStage(Stage(focus_.index), up, shift);
        }
        return Action::None;
    }
    default: return Action::None;
    }
}

}  // namespace om::ui
