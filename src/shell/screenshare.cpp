// Screen sharing: the "Choose what to share" sheet and the menu bar's indicator.
//
// xdg-desktop-portal-wlr does the recording (PipeWire streams from wlr-screencopy). Our config for
// it (session/xdg-desktop-portal-wlr.conf, installed as /etc/xdg/xdg-desktop-portal-wlr/SphereOS)
// makes it ask us:
//   chooser_cmd = sphere-shell --pick-screen     its "dmenu" chooser: the sources on stdin, one per
//                                                line ("Monitor: eDP-1 BOE 0x0A1F"), the pick on
//                                                stdout, nothing = the user declined
//   exec_before = sphere-shell --send sharing start
//   exec_after  = sphere-shell --send sharing stop   (after the last cast ends)
#include "shell/shell.h"

#include <xkbcommon/xkbcommon-keysyms.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace shell {

using namespace sphere;

namespace {

// "Monitor: eDP-1 BOE 0x0A1F" / "Window: Title (identifier)"; the captions in the user's language
// (the sheet lasts a moment)
SharePicker::Source parseSource(const std::string& line) {
    SharePicker::Source s;
    s.line = line;
    if (line.rfind("Monitor: ", 0) == 0) {
        std::string rest = line.substr(9);
        size_t sp = rest.find(' ');
        s.name = rest.substr(0, sp);
        std::string desc = sp == std::string::npos ? "" : rest.substr(sp + 1);
        auto starts = [&](const char* p) { return s.name.rfind(p, 0) == 0; };
        if (starts("eDP") || starts("LVDS") || starts("DSI")) s.caption = tr("Built-in Display");
        else if (starts("HEADLESS")) s.caption = tr("Display");
        else {
            // "Dell Inc. DELL U2720Q 8LXMZ23 (DP-1)": the model, without the serial number
            s.caption = desc.empty() ? s.name : desc;
            if (auto p = s.caption.find(" ("); p != std::string::npos) s.caption.resize(p);
        }
    } else if (line.rfind("Window: ", 0) == 0) {
        s.window = true;
        std::string rest = line.substr(8);
        size_t p = rest.rfind(" (");
        s.caption = p == std::string::npos ? rest : rest.substr(0, p);
        s.name = p == std::string::npos ? rest : rest.substr(p + 2, rest.size() - p - 3);
        if (s.caption.empty()) s.caption = tr("Untitled Window");
    } else {
        s.name = s.caption = line;
    }
    return s;
}

std::string selfExeDir() {
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path().string();
}

std::string thumbPath() {
    const char* rt = getenv("XDG_RUNTIME_DIR");
    return std::string(rt && *rt ? rt : "/tmp") + "/sphere-share-" + std::to_string(getpid()) + ".png";
}

// xdg-desktop-portal-wlr's processes (ours): ending them ends every cast
std::vector<int> portalPids() {
    std::vector<int> out;
    std::error_code ec;
    uid_t me = getuid();
    for (auto& e : std::filesystem::directory_iterator("/proc", ec)) {
        std::string n = e.path().filename().string();
        if (n.empty() || !isdigit((unsigned char)n[0])) continue;
        struct stat st;
        if (stat(e.path().c_str(), &st) != 0 || st.st_uid != me) continue;
        std::error_code ec2;
        auto exe = std::filesystem::read_symlink(e.path() / "exe", ec2);
        if (!ec2 && exe.filename() == "xdg-desktop-portal-wlr") out.push_back(atoi(n.c_str()));
    }
    return out;
}

} // namespace

// ------------------------------------------------------------ the chooser
int Shell::pickScreenClient() {
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(std::cin, line))
        if (!line.empty()) lines.push_back(line);
    if (lines.empty()) return 0;
    IpcConn c;
    if (!c.connect(ipcPath())) {   // no shell to ask: decline rather than share without asking
        fprintf(stderr, "sphere-shell --pick-screen: no running shell at %s\n", ipcPath().c_str());
        return 0;
    }
    Msg m{"pick-screen"};
    m.insert(m.end(), lines.begin(), lines.end());
    c.send(m);
    bool done = false;
    while (!done) {
        pollfd p{c.fd(), POLLIN, 0};
        if (poll(&p, 1, -1) < 0) break;
        if (!c.read([&](const Msg& r) {
                if (r.size() >= 2 && r[0] == "pick-screen") {
                    if (r[1] == "ok" && r.size() >= 3) {
                        fprintf(stdout, "%s\n", r[2].c_str());
                        fflush(stdout);
                    }
                    done = true;
                }
            }))
            break;
    }
    return 0;
}

void Shell::pickScreen(Client& c, const std::vector<std::string>& lines) {
    if (share_.open && share_.ownerFd >= 0)   // a newer request replaces an older one
        for (auto& x : clients_)
            if (x.fd == share_.ownerFd) x.conn->send({"pick-screen", "cancel"});
    share_ = SharePicker{};
    share_.ownerFd = c.fd;
    for (auto& l : lines) {
        SharePicker::Source s = parseSource(l);
        if (!s.name.empty()) share_.sources.push_back(s);
    }
    if (share_.sources.empty()) {
        c.conn->send({"pick-screen", "cancel"});
        return;
    }
    // who asks: the portal doesn't say, but it is the app that was just clicked ("Share screen")
    if (Client* a = activeClient()) {
        share_.app = a->name.empty() ? a->appId : a->name;
        share_.icon = appMenus_.info(a->appId).icon;
    } else if (const platform::ForeignToplevel* t = activeForeign()) {
        AppMenus::Info inf = appMenus_.info(t->appId);
        share_.app = inf.name.empty() ? t->appId : inf.name;
        share_.icon = inf.icon;
    }
    if (share_.app.empty()) share_.app = tr("An app");
    // a picture of the screens for the tiles, taken before the sheet covers them
    share_.thumb = thumbPath();
    auto done = std::make_shared<std::atomic<bool>>(false);
    shareThumbDone_ = done;
    std::string path = share_.thumb, exe = selfExeDir() + "/sphere-screenshot";
    for (auto& v : views_)
        if (v.r) v.r->dropImage(path);
    std::thread([done, path, exe] {
        pid_t pid = fork();
        if (pid == 0) {
            int nul = open("/dev/null", O_WRONLY);
            if (nul >= 0) { dup2(nul, 1); dup2(nul, 2); }
            execl(exe.c_str(), exe.c_str(), path.c_str(), (char*)nullptr);
            execlp("sphere-screenshot", "sphere-screenshot", path.c_str(), (char*)nullptr);
            _exit(127);
        }
        if (pid > 0)
            for (int i = 0; i < 300; i++) {   // at most 3 s
                if (waitpid(pid, nullptr, WNOHANG) == pid) break;
                usleep(10000);
            }
        done->store(true);
    }).detach();
    share_.open = true;
    redrawAll();
}

void Shell::closeSharePicker(bool share) {
    if (!share_.open) return;
    std::string pick;
    if (share && share_.sel >= 0 && share_.sel < (int)share_.sources.size()) {
        const auto& s = share_.sources[share_.sel];
        pick = s.line;
        sharePending_[0] = share_.app;
        sharePending_[1] = share_.icon;
        sharePending_[2] = s.caption;
    }
    for (auto& x : clients_)
        if (x.fd == share_.ownerFd) x.conn->send(pick.empty() ? Msg{"pick-screen", "cancel"} : Msg{"pick-screen", "ok", pick});
    share_.open = false;
    share_.ownerFd = -1;
    redrawAll();
}

void Shell::shareClick(const std::string& h) {
    if (h == "share:cancel") closeSharePicker(false);
    else if (h == "share:ok") closeSharePicker(true);
    else if (h.rfind("share:src:", 0) == 0) {
        static std::string prevHit;
        static float prevAt = -10;
        int i = atoi(h.c_str() + 10);
        bool again = i == share_.sel && prevHit == h && now() - prevAt < 0.4f;
        prevHit = h;
        prevAt = now();
        share_.sel = i;
        if (again) closeSharePicker(true);   // a double click shares it
        redrawAll();
    }
}

void Shell::shareKey(const platform::InputEvent& e) {
    int n = (int)share_.sources.size();
    if (e.keysym == XKB_KEY_Escape) closeSharePicker(false);
    else if (e.keysym == XKB_KEY_Return || e.keysym == XKB_KEY_KP_Enter) closeSharePicker(true);
    else if (e.keysym == XKB_KEY_Left || e.keysym == XKB_KEY_Up || (e.keysym == XKB_KEY_ISO_Left_Tab)) share_.sel = (share_.sel + n - 1) % n;
    else if (e.keysym == XKB_KEY_Right || e.keysym == XKB_KEY_Down || e.keysym == XKB_KEY_Tab) share_.sel = (share_.sel + 1) % n;
    redrawAll();
}

// ------------------------------------------------------------- the indicator
void Shell::sharingState(const std::string& state) {
    if (state == "start") {
        sharing_.active = true;
        sharing_.app = sharePending_[0].empty() ? tr("An app") : sharePending_[0];
        sharing_.icon = sharePending_[1];
        // "Your screen" stays English: the menu bar's indicator compares it (and words it itself)
        sharing_.what = sharePending_[2].empty() ? "Your screen" : sharePending_[2];
        sharing_.checked = now();
    } else if (state == "stop") {
        sharing_ = Sharing{};
        for (auto& p : sharePending_) p.clear();
        if (dockMenuFor_ == "status:share") dockMenuFor_.clear();
    }
    redrawAll();
}

void Shell::stopSharing() {
    // the portal has no "stop" for us: ending its process ends the streams (D-Bus starts it again
    // for the next request)
    for (int pid : portalPids()) kill(pid, SIGTERM);
    sharingState("stop");
}

// exec_after doesn't run when the portal dies: notice that
// Screen sharing (Discord, Chrome, OBS...) goes through xdg-desktop-portal's ScreenCast, which our
// portals.conf hands to xdg-desktop-portal-wlr. Without that backend apps just fail to share, silently:
// say so once per login. "" when it's there.
std::string screenCastProblem() {
    std::string dirs = getenv("XDG_DATA_DIRS") ? getenv("XDG_DATA_DIRS") : "/usr/local/share:/usr/share";
    size_t p = 0;
    while (p <= dirs.size()) {
        size_t q = dirs.find(':', p);
        std::string d = dirs.substr(p, q == std::string::npos ? std::string::npos : q - p);
        if (!d.empty() && access((d + "/xdg-desktop-portal/portals/wlr.portal").c_str(), R_OK) == 0) return "";
        if (q == std::string::npos) break;
        p = q + 1;
    }
    return tr("Install xdg-desktop-portal-wlr, then log in again.");   // apt install xdg-desktop-portal-wlr
}

void Shell::checkSharing() {
    if (!sharing_.active || now() - sharing_.checked < 2) return;
    sharing_.checked = now();
    if (portalPids().empty()) sharingState("stop");
}

} // namespace shell
