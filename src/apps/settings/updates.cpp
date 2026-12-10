// Software Update: apt / pacman behind System Settings (see updates.h).
#include "updates.h"

#include "sphere/i18n.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

namespace upd {

std::string Text::str() const {
    if (raw) return en;
    if (args.empty()) return tr(en);
    return i18n::formatv(tr(en), args.data(), args.size());
}

namespace {

Status gS;
bool gDetected = false;

enum class Job { None, List, Refresh, Install };
struct Proc {
    pid_t pid = -1;
    int fd = -1;
    Job job = Job::None;
    std::string buf;    // partial line
    std::string out;    // everything (List)
} gP;

const char* fake() {
    const char* f = getenv("SPHERE_UPDATE_FAKE");
    return f && *f ? f : nullptr;
}

bool exists(const char* path) { return access(path, X_OK) == 0; }

// The command writes into a file the app reads back, not into a pipe: closing System Settings in the
// middle of an install must not take apt / dpkg down with it (SIGPIPE), it carries on and finishes.
std::string outPath() {
    const char* rt = getenv("XDG_RUNTIME_DIR");
    return std::string(rt && *rt ? rt : "/tmp") + "/sphere-software-update-" + std::to_string(getpid()) + ".log";
}

bool start(const std::string& cmd, Job job) {
    std::string path = outPath();
    int w = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (w < 0) return false;
    int r = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    unlink(path.c_str());   // both ends are open: nothing left behind
    if (r < 0) {
        close(w);
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(w);
        close(r);
        return false;
    }
    if (pid == 0) {
        setsid();   // its own session: not hung up with the app
        dup2(w, 1);
        dup2(w, 2);
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) dup2(nul, 0);
        setenv("LC_ALL", "C", 1);   // output to parse
        execl("/bin/sh", "sh", "-c", cmd.c_str(), (char*)nullptr);
        _exit(127);
    }
    close(w);
    gP = Proc{};
    gP.pid = pid;
    gP.fd = r;
    gP.job = job;
    return true;
}

void logLine(const std::string& l) {
    if (l.empty()) return;
    gS.log.push_back(l);
    if (gS.log.size() > 400) gS.log.erase(gS.log.begin(), gS.log.begin() + 100);
}

time_t mtime(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 ? st.st_mtime : 0;
}

void readLastCheck() {
    if (gS.pm == Pm::Apt) {
        gS.lastCheck = mtime("/var/lib/apt/periodic/update-success-stamp");
        if (!gS.lastCheck) gS.lastCheck = mtime("/var/lib/apt/lists");
    } else if (gS.pm == Pm::Pacman) {
        if (!gS.lastCheck) gS.lastCheck = mtime("/var/lib/pacman/sync");
    }
}

bool rebootNeeded() {
    if (fake()) return gS.state == State::Done;
    if (access("/var/run/reboot-required", F_OK) == 0) return true;   // Debian / Ubuntu
    // the running kernel's modules are gone: the kernel was upgraded (Arch removes them)
    utsname u{};
    if (uname(&u) == 0 && gS.pm == Pm::Pacman) {
        std::string m = std::string("/usr/lib/modules/") + u.release;
        struct stat st;
        if (stat(m.c_str(), &st) != 0) return true;
    }
    return false;
}

// "cups-bsd/resolute-security 2.4.16-1ubuntu1.5 amd64 [upgradable from: 2.4.16-1ubuntu1.3]"
void parseApt(const std::string& out) {
    std::istringstream in(out);
    std::string l;
    while (std::getline(in, l)) {
        size_t slash = l.find('/');
        size_t sp = l.find(' ');
        if (slash == std::string::npos || sp == std::string::npos || slash > sp) continue;
        Pkg p;
        p.name = l.substr(0, slash);
        p.repo = l.substr(slash + 1, sp - slash - 1);
        size_t sp2 = l.find(' ', sp + 1);
        p.to = l.substr(sp + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp - 1);
        size_t f = l.find("upgradable from: ");
        if (f != std::string::npos) {
            p.from = l.substr(f + 17);
            if (!p.from.empty() && p.from.back() == ']') p.from.pop_back();
        }
        p.security = p.repo.find("-security") != std::string::npos;
        gS.pkgs.push_back(p);
    }
}

// "linux 6.9.1.arch1-1 -> 6.9.2.arch1-1"
void parsePacman(const std::string& out) {
    std::istringstream in(out);
    std::string l;
    while (std::getline(in, l)) {
        std::istringstream w(l);
        std::string name, from, arrow, to;
        if (!(w >> name >> from >> arrow >> to) || arrow != "->") continue;
        Pkg p{name, from, to, "", false};
        gS.pkgs.push_back(p);
    }
}

void sortPkgs() {
    // security first, then by name (as Software Updater lists them)
    std::stable_sort(gS.pkgs.begin(), gS.pkgs.end(), [](const Pkg& a, const Pkg& b) {
        if (a.security != b.security) return a.security;
        return a.name < b.name;
    });
}

std::string listCmd() {
    if (const char* f = fake()) {
        if (!strcmp(f, "pacman"))
            return "sleep 1; printf 'linux 6.17.1.arch1-1 -> 6.17.2.arch1-1\\nmesa 1:25.2.4-1 -> 1:25.2.5-1\\nfirefox 144.0-1 -> 144.0.1-1\\n'";
        if (!strcmp(f, "none")) return "sleep 1";
        return "sleep 1; printf 'Listing...\\n"
               "cups-bsd/resolute-security 2.4.16-1ubuntu1.5 amd64 [upgradable from: 2.4.16-1ubuntu1.3]\\n"
               "openssl/resolute-security 3.5.3-1ubuntu2 amd64 [upgradable from: 3.5.3-1ubuntu1]\\n"
               "apt/resolute-updates 3.2.2ubuntu0.1 amd64 [upgradable from: 3.2.1ubuntu0.1]\\n"
               "firefox/resolute-updates 1:145.0+build1 amd64 [upgradable from: 1:144.0.2+build1]\\n"
               "linux-firmware/resolute-updates 20251111.git1-0ubuntu1 all [upgradable from: 20251021.git2-0ubuntu1]\\n"
               "mesa-vulkan-drivers/resolute-updates 25.2.5-1ubuntu1 amd64 [upgradable from: 25.2.4-1ubuntu2]\\n'";
    }
    if (gS.pm == Pm::Apt) return "apt list --upgradable 2>/dev/null";
    if (gS.pm == Pm::Pacman)   // checkupdates syncs a copy of the databases as the user: no partial upgrades
        return exists("/usr/bin/checkupdates") ? "checkupdates 2>/dev/null" : "pacman -Qu 2>/dev/null";
    return "true";
}

std::string refreshCmd() {
    if (fake()) return "sleep 1; echo 'Hit:1 http://archive.ubuntu.com/ubuntu resolute InRelease'";
    return "pkexec apt-get -q update";
}

std::string installCmd() {
    if (const char* f = fake()) {
        if (!strcmp(f, "fail")) return "sleep 1; echo 'E: Could not get lock /var/lib/dpkg/lock-frontend. It is held by process 1234 (unattended-upgr)'; exit 100";
        if (!strcmp(f, "pacman"))
            return "echo ':: Retrieving packages...'; sleep 1; echo '(1/3) upgrading linux'; sleep 1; echo '(2/3) upgrading mesa';"
                   "sleep 1; echo '(3/3) upgrading firefox'; sleep 1";
        return "for i in 10 40 70 100; do echo \"dlstatus:$i:$i.0:Downloading file $i\"; sleep 0.4; done;"
               "n=0; for p in cups-bsd openssl apt firefox linux-firmware mesa-vulkan-drivers; do n=$((n+15));"
               " echo \"pmstatus:$p:$n.0:Installing $p\"; sleep ${SPHERE_UPDATE_FAKE_STEP:-0.6}; done";
    }
    if (gS.pm == Pm::Apt)
        // no questions (config files: keep the local version), no removals; Status-Fd for the progress
        return "pkexec env DEBIAN_FRONTEND=noninteractive LC_ALL=C apt-get -y -q "
               "-o Dpkg::Options::=--force-confdef -o Dpkg::Options::=--force-confold -o APT::Status-Fd=1 "
               "upgrade --with-new-pkgs";
    return "pkexec env LC_ALL=C pacman -Syu --noconfirm --noprogressbar";
}

// what the line says about the install's progress
void installLine(const std::string& l) {
    if (l.rfind("dlstatus:", 0) == 0 || l.rfind("pmstatus:", 0) == 0) {
        // dlstatus:N:PERCENT:TEXT / pmstatus:PKG:PERCENT:TEXT (PKG may be "name:arch")
        bool dl = l[0] == 'd';
        size_t b = l.find(':', l.find(':') + 1);   // after N / PKG
        if (b == std::string::npos) return;
        size_t c = l.find(':', b + 1);
        // PKG's ":arch": PERCENT is the next field that is a number
        while (!dl && c != std::string::npos && l.substr(b + 1, c - b - 1).find_first_not_of("0123456789.") != std::string::npos) {
            b = c;
            c = l.find(':', b + 1);
        }
        if (c == std::string::npos) return;
        float pct = (float)atof(l.substr(b + 1, c - b - 1).c_str()) / 100.f;
        std::string text = l.substr(c + 1);
        gS.progress = dl ? 0.35f * pct : 0.35f + 0.65f * pct;
        if (dl) {
            gS.stage = N_("Downloading updates…");
            return;
        }
        // apt's "Unpacking cups-bsd (amd64)": its verb in words of the language, the package as it is
        static const std::pair<const char*, const char*> verbs[] = {
            {"Preparing to configure ", N_("Preparing to configure %1")}, {"Preparing to remove ", N_("Preparing to remove %1")},
            {"Preparing ", N_("Preparing %1")}, {"Unpacking ", N_("Unpacking %1")}, {"Configuring ", N_("Configuring %1")},
            {"Installing ", N_("Installing %1")}, {"Installed ", N_("Installed %1")}, {"Removing ", N_("Removing %1")},
            {"Removed ", N_("Removed %1")}, {"Running ", N_("Running %1")}};
        for (auto& [en, pattern] : verbs)
            if (text.rfind(en, 0) == 0) {
                gS.stage = Text(pattern, {text.substr(strlen(en))});
                return;
            }
        gS.stage = Text::verbatim(text);
        return;
    }
    if (l.rfind("dpkg:", 0) == 0 || l.rfind("E:", 0) == 0 || l.rfind("error:", 0) == 0) logLine(l);
    // pacman: "(3/12) upgrading foo", ":: Retrieving packages..."
    if (l.size() > 3 && l[0] == '(') {
        int n = 0, m = 0;
        char verb[32] = {0}, pkg[128] = {0};
        if (sscanf(l.c_str(), "(%d/%d) %31s %127s", &n, &m, verb, pkg) == 4 && m > 0) {
            std::string v = verb;
            const char* pattern = v == "upgrading"      ? N_("Upgrading %1 (%2 of %3)")
                                : v == "installing"   ? N_("Installing %1 (%2 of %3)")
                                : v == "reinstalling" ? N_("Reinstalling %1 (%2 of %3)")
                                : v == "removing"     ? N_("Removing %1 (%2 of %3)")
                                                      : nullptr;
            if (pattern) {
                gS.progress = 0.35f + 0.65f * n / m;
                gS.stage = Text(pattern, {pkg, std::to_string(n), std::to_string(m)});
            } else if (v == "checking" || v == "loading") {
                gS.stage = N_("Preparing…");
            }
        }
    } else if (l.find("Retrieving packages") != std::string::npos) {
        gS.stage = N_("Downloading updates…");
        if (gS.progress < 0) gS.progress = 0.05f;
    }
}

// the error worth showing: pkexec's refusals, or apt's / pacman's last error line
Text errorFor(int code) {
    if (code == 126) return N_("Authentication was cancelled.");
    if (code == 127) return N_("You aren't allowed to install software, or pkexec isn't available.");
    for (auto it = gS.log.rbegin(); it != gS.log.rend(); ++it)
        if (it->rfind("E: ", 0) == 0 || it->rfind("error: ", 0) == 0) return Text::verbatim(it->substr(it->find(' ') + 1));
    return Text(N_("The package manager stopped with an error (exit status %1)."), {std::to_string(code)});
}

void finished(int code) {
    Proc p = std::move(gP);
    gP = Proc{};
    switch (p.job) {
    case Job::Refresh:
        if (code == 126) {   // cancelled: back to the list we had
            gS.state = State::Ready;
            return;
        }
        if (code != 0) {
            gS.state = State::Failed;
            gS.error = errorFor(code);
            return;
        }
        if (!fake()) readLastCheck();
        else gS.lastCheck = time(nullptr);
        check(false);
        return;
    case Job::List: {
        gS.pkgs.clear();
        bool pacman = fake() ? !strcmp(fake(), "pacman") : gS.pm == Pm::Pacman;
        if (pacman) parsePacman(p.out);
        else parseApt(p.out);
        sortPkgs();
        // checkupdates exits 2 for "none", 1 when it couldn't sync
        if (pacman && code == 1 && gS.pkgs.empty() && !fake()) {
            gS.state = State::Failed;
            gS.error = N_("Couldn't reach the package servers to check for updates.");
            return;
        }
        if (pacman && !fake() && exists("/usr/bin/checkupdates")) gS.lastCheck = time(nullptr);
        gS.state = State::Ready;
        gS.rebootRequired = rebootNeeded();
        return;
    }
    case Job::Install:
        if (code != 0) {
            gS.state = code == 126 ? State::Ready : State::Failed;
            gS.error = code == 126 ? Text() : errorFor(code);
            return;
        }
        gS.installed = (int)gS.pkgs.size();
        gS.state = State::Done;
        gS.progress = 1;
        gS.stage.clear();
        gS.pkgs.clear();
        gS.rebootRequired = rebootNeeded();
        return;
    default:
        return;
    }
}

}  // namespace

Pm detect() {
    if (!gDetected) {
        gDetected = true;
        if (const char* f = fake()) gS.pm = !strcmp(f, "pacman") ? Pm::Pacman : Pm::Apt;
        else if (exists("/usr/bin/apt-get") && exists("/usr/bin/dpkg")) gS.pm = Pm::Apt;
        else if (exists("/usr/bin/pacman")) gS.pm = Pm::Pacman;
        gS.refreshable = gS.pm == Pm::Apt || fake() || exists("/usr/bin/checkupdates");
        readLastCheck();
        if (fake()) gS.lastCheck = time(nullptr) - 3 * 3600;
    }
    return gS.pm;
}

const char* pmName(Pm p) { return p == Pm::Apt ? "apt" : p == Pm::Pacman ? "pacman" : ""; }
const Status& status() { return gS; }
bool busy() { return gP.pid > 0; }

void check(bool refresh) {
    if (detect() == Pm::None || busy()) return;
    gS.error.clear();
    gS.state = State::Checking;
    // pacman: checkupdates syncs by itself; apt: the lists are refreshed as root first
    bool aptRefresh = refresh && (fake() ? strcmp(fake(), "pacman") != 0 : gS.pm == Pm::Apt);
    if (!start(aptRefresh ? refreshCmd() : listCmd(), aptRefresh ? Job::Refresh : Job::List)) {
        gS.state = State::Failed;
        gS.error = N_("Couldn't start the package manager.");
    }
}

void install() {
    if (detect() == Pm::None || busy()) return;
    gS.error.clear();
    gS.log.clear();
    gS.state = State::Installing;
    gS.progress = -1;
    gS.stage = N_("Waiting for authentication…");
    if (!start(installCmd(), Job::Install)) {
        gS.state = State::Failed;
        gS.error = N_("Couldn't start the package manager.");
    }
}

bool poll() {
    if (gP.pid <= 0) return false;
    bool changed = false;
    // done already? then whatever is in the file is all there is
    int st = 0;
    bool ended = waitpid(gP.pid, &st, WNOHANG) == gP.pid;
    char buf[8192];
    ssize_t n;
    while ((n = read(gP.fd, buf, sizeof buf)) > 0) {
        changed = true;
        if (gP.job == Job::List) gP.out.append(buf, (size_t)n);
        gP.buf.append(buf, (size_t)n);
        size_t nl;
        while ((nl = gP.buf.find_first_of("\r\n")) != std::string::npos) {
            std::string line = gP.buf.substr(0, nl);
            gP.buf.erase(0, nl + 1);
            if (gP.job == Job::Install) installLine(line);
            if (line.rfind("dlstatus:", 0) != 0 && line.rfind("pmstatus:", 0) != 0) logLine(line);
        }
    }
    if (!ended) return changed;
    close(gP.fd);
    if (!gP.buf.empty()) {
        if (gP.job == Job::Install) installLine(gP.buf);
        logLine(gP.buf);
    }
    finished(WIFEXITED(st) ? WEXITSTATUS(st) : 1);
    return true;
}

}  // namespace upd
