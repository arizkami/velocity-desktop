// Mission Control, Golden Gate style (WacOS measured macOS 26/27): the menu
// bar gives way to the Spaces bar, the desktop dims, and every window is laid
// out without overlapping in the area 20 px from the sides, from y = 80 down
// to ~104 above the bottom (the Dock stays on top and usable). Hovering a
// window outlines it in the accent colour and shows its title in a capsule
// underneath; clicking brings it forward, clicking the desktop or Esc leaves.
//
// The pictures: a Wayland client can't capture other clients' windows, so
// each SphereOS app sends a picture of its own window when asked ("snapshot"
// over the shell IPC). Other programs' windows aren't visible to the shell on
// GNOME (Shell.Introspect is restricted to GNOME itself); that needs the
// SphereOS compositor (docs/compositor-plan.md).
#include "shell/shell.h"
#include "shell/appmenus.h"   // compositorCtl
#include "sphere/sysinfo.h"

#include <algorithm>
#include <cmath>
#include <unistd.h>

namespace shell {

using namespace text;
using namespace sphere;

namespace {
std::string runtimeDir() {
    const char* r = getenv("XDG_RUNTIME_DIR");
    return r && *r ? r : "/tmp";
}
}

void Shell::openMissionControl() {
    if (mcOpen_) return;
    // sphere-compositor has every window's picture: its Mission Control (src/compositor/overview.cpp)
    if (compositorCtl("mission-control")) {
        closeLaunchpad();
        menuOpen_ = -1;
        dockMenuFor_.clear();
        ccOpen_ = false;
        ncOpen_ = false;
        redrawAll();
        return;
    }
    closeLaunchpad();
    menuOpen_ = -1;
    dockMenuFor_.clear();
    ccOpen_ = false;
    ncOpen_ = false;
    mcOpen_ = true;
    for (auto& c : clients_) {
        if (c.appId.empty() || !c.conn) continue;
        std::string path = runtimeDir() + "/sphere-snap-" + std::to_string(c.pid) + "-" + std::to_string(++snapSeq_) + ".png";
        c.snapPending = true;
        c.conn->send({"snapshot", path});
    }
    redrawAll();
}

void Shell::closeMissionControl(int activateFd) {
    if (!mcOpen_) return;
    mcOpen_ = false;
    if (activateFd >= 0) {
        for (auto& c : clients_)
            if (c.fd == activateFd) {
                c.focusSeq = ++focusSeq_;   // stays first in the order next time
                platform::Surface* from = views_[single_ ? PWall : POverlay].surf;
                dpy_.activationToken(from, "org.sphere." + c.appId, [this, activateFd](std::string token) {
                    for (auto& x : clients_)
                        if (x.fd == activateFd) x.conn->send({"activate", token});
                });
            }
    }
    redrawAll();
}

void Shell::snapshotReady(Client& c, const Msg& m) {
    // {"snapshot", path, ok, w, h}
    c.snapPending = false;
    if (m.size() < 5) return;
    if (m[2] != "1") { unlink(m[1].c_str()); return; }
    if (!c.snapPath.empty() && c.snapPath != m[1]) {
        for (auto& v : views_)
            if (v.r) v.r->dropImage(c.snapPath);
        unlink(c.snapPath.c_str());
    }
    c.snapPath = m[1];
    c.snapW = (float)atof(m[3].c_str());
    c.snapH = (float)atof(m[4].c_str());
    redrawAll();
}

void Shell::missionClick(const std::string& h) {
    if (h.rfind("mc:win:", 0) == 0) {
        closeMissionControl(std::stoi(h.substr(7)));
    } else if (h.rfind("dock:", 0) == 0) {
        closeMissionControl();
        dockClick(h);
    } else if (h != "mc:spaces") {
        closeMissionControl();
    }
}

void Shell::drawMissionControl() {
    mcAppear_ = tweenTo(mcTw_, mcOpen_, motion::kQuick, motion::kMove);
    if (mcAppear_ <= 0) return;
    float e = mcAppear_;
    BlurFx fx{this, 1 - e};   // blurs in as it appears, out as it goes
    auto& hits = cur_->hits;
    hits.push_back({"mc:bg", {0, 0, W_, H_}});

    // the desktop dims a little behind the windows
    R().rect({0, 0, W_, H_}, 0, Color::black(0.28f * e));

    // ---- Spaces bar (collapsed): the desktops by name; GNOME's workspaces
    // can't be switched from a client, so there is the current one
    R().setOpacity(e);
    {
        const std::string& name = tr("Desktop");
        float tw = ts_.measure(Semibold, 13, name);
        Rect pill{std::round(W_ / 2 - tw / 2 - 14), 10, tw + 28, 26};
        R().glass(pill, 13, menuGlass());
        popoverBorder(R(), pill, 13);
        ts_.drawIn(R(), Semibold, 13, pill, name, Color::white(0.95f), 1);
        hits.push_back({"mc:spaces", pill});
    }

    // ---- the windows, most recently used first
    std::vector<Client*> wins;
    for (auto& c : clients_)
        if (!c.appId.empty()) wins.push_back(&c);
    std::stable_sort(wins.begin(), wins.end(), [](Client* a, Client* b) { return a->focusSeq > b->focusSeq; });
    size_t n = wins.size();
    if (n == 0) {
        ts_.drawIn(R(), Medium, 15, {0, H_ / 2 - 40, W_, 24}, tr("No Windows"), Color::white(0.60f), 1);
        R().setOpacity(1);
        return;
    }
    auto ww = [&](size_t i) { return wins[i]->snapW > 0 ? wins[i]->snapW : 800.f; };
    auto wh = [&](size_t i) { return wins[i]->snapH > 0 ? wins[i]->snapH : 560.f; };
    float bottomGap = std::max(104.f, (float)dockExclusive() + 30);
    Rect area{20, 80, W_ - 40, H_ - 80 - bottomGap};
    const float gap = 34;
    // rows: the count that shows the windows largest (WacOS's search)
    int bestRows = 1;
    float bestScore = -1;
    for (int rows = 1; rows <= (int)n; rows++) {
        int cols = (int)((n + rows - 1) / rows);
        float cw = (area.w - gap * (cols - 1)) / cols, ch = (area.h - gap * (rows - 1)) / rows;
        if (cw <= 0 || ch <= 0) continue;
        float score = 0;
        for (size_t i = 0; i < n; i++) {
            float k = std::min({cw / ww(i), ch / wh(i), 0.86f});
            score += ww(i) * wh(i) * k * k;
        }
        if (score > bestScore * 1.02f) { bestScore = score; bestRows = rows; }
    }
    int rows = bestRows, cols = (int)((n + rows - 1) / rows);
    float cw = (area.w - gap * (cols - 1)) / cols, ch = (area.h - gap * (rows - 1)) / rows;
    std::vector<Rect> to(n);
    for (int r = 0; r < rows; r++) {
        size_t a = (size_t)r * cols, b = std::min(n, a + cols);
        if (a >= n) break;
        std::vector<float> ks;
        float total = 0;
        for (size_t j = a; j < b; j++) {
            ks.push_back(std::min({cw / ww(j), ch / wh(j), 0.86f}));
            total += ww(j) * ks.back();
        }
        total += gap * (b - a - 1);
        float x = area.x + (area.w - total) / 2, yc = area.y + r * (ch + gap) + ch / 2;
        // rows that don't fill the height sit in the middle of the area
        yc += (area.h - rows * ch - (rows - 1) * gap) / 2;
        for (size_t j = a; j < b; j++) {
            float w2 = ww(j) * ks[j - a], h2 = wh(j) * ks[j - a];
            to[j] = {std::round(x), std::round(yc - h2 / 2), std::round(w2), std::round(h2)};
            x += w2 + gap;
        }
    }

    std::string hovered;
    for (size_t i = 0; i < n; i++) {
        Client& c = *wins[i];
        // they arrive slightly larger and settle (the original positions aren't known to a client)
        float z = 1.06f - 0.06f * e;
        Rect f = to[i];
        Rect d{f.cx() - f.w * z / 2, f.cy() - f.h * z / 2, f.w * z, f.h * z};
        float k = d.w / ww(i), rad = std::max(6.f, 16 * k);
        std::string id = "mc:win:" + std::to_string(c.fd);
        bool hot = hover_ == id;
        R().shadow(d.offset(0, 10 * k + 4), rad, 30 * k + 8, Color::black(0.45f));
        gfx::Texture t;
        if (!c.snapPath.empty()) t = R().loadImage(c.snapPath);
        if (t) {
            R().image(d, t.id, rad);
        } else {   // no picture yet (or the window is minimised): a card with the app's icon
            R().glass(d, rad, menuGlass());
            popoverBorder(R(), d, rad);
            const AppDesc* ad = findApp(c.appId);
            float s = std::min(96.f, d.h * 0.4f);
            appIcon({d.cx() - s / 2, d.cy() - s / 2 - 10, s, s}, ad ? ad->procIcon : 8, ad ? ad->iconFile : "");
            ts_.drawIn(R(), Semibold, 13, {d.x, d.cy() + s / 2, d.w, 20}, tr(c.name), Color::white(0.85f), 1);
        }
        if (hot) {
            R().rim(d.inset(-3.5f), rad + 3.5f, 3, Color::rgb(10, 132, 255), 1, 1);
            hovered = id;
            // the title in a capsule under the window
            std::string title = c.title.empty() ? tr(c.name) : c.title;
            title = ts_.ellipsize(Medium, 12.5f, title, 360);
            float tw = ts_.measure(Medium, 12.5f, title);
            Rect cap{std::round(d.cx() - (tw + 46) / 2), d.y + d.h + 10, tw + 46, 26};
            R().glass(cap, 13, menuGlass());
            popoverBorder(R(), cap, 13);
            const AppDesc* ad = findApp(c.appId);
            appIcon({cap.x + 7, cap.y + 4, 18, 18}, ad ? ad->procIcon : 8, ad ? ad->iconFile : "");
            ts_.drawIn(R(), Medium, 12.5f, {cap.x + 30, cap.y, tw + 4, cap.h}, title, Color::white(0.95f), 0);
        }
        hits.push_back({id, d});
    }
    R().setOpacity(1);
}

} // namespace shell
