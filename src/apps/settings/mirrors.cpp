// Download servers for apt / pacman behind System Settings (see mirrors.h).
#include "mirrors.h"

#include "sphere/i18n.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

namespace mir {
namespace {

State gS;

const char* rootDir() {
    const char* r = getenv("SPHERE_MIRROR_ROOT");
    return r && *r ? r : nullptr;
}
std::string onDisk(const std::string& path) { return rootDir() ? rootDir() + path : path; }

std::vector<std::string> readLines(const std::string& path) {
    std::vector<std::string> out;
    std::ifstream f(onDisk(path));
    std::string l;
    while (std::getline(f, l)) out.push_back(l);
    return out;
}

std::vector<std::string> words(const std::string& s) {
    std::vector<std::string> w;
    std::istringstream in(s);
    std::string x;
    while (in >> x) w.push_back(x);
    return w;
}

std::string join(const std::vector<std::string>& v, const char* sep = " ") {
    std::string s;
    for (size_t i = 0; i < v.size(); i++) s += (i ? sep : "") + v[i];
    return s;
}

std::string trim(std::string s) {
    size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::string lower(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// URIs compare without a trailing slash
std::string norm(std::string u) {
    while (!u.empty() && u.back() == '/') u.pop_back();
    return u;
}

// ---------------------------------------------------------------- the machine
void readOsRelease() {
    std::map<std::string, std::string> kv;
    for (auto& l : readLines("/etc/os-release")) {
        size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        std::string v = l.substr(eq + 1);
        if (v.size() >= 2 && (v[0] == '"' || v[0] == '\'')) v = v.substr(1, v.size() - 2);
        kv[l.substr(0, eq)] = v;
    }
    std::string id = kv["ID"], like = kv["ID_LIKE"];
    gS.distro = id == "ubuntu" || id == "debian" ? id
              : like.find("ubuntu") != std::string::npos ? "ubuntu"
              : like.find("debian") != std::string::npos ? "debian" : id;
    gS.codename = !kv["UBUNTU_CODENAME"].empty() ? kv["UBUNTU_CODENAME"] : kv["VERSION_CODENAME"];
}

// the country of the time zone (zone.tab), and its name (iso3166.tab)
void readCountry() {
    std::string tz;
    if (const char* e = getenv("TZ"); e && *e) tz = e[0] == ':' ? e + 1 : e;
    if (tz.empty()) {
        char buf[256];
        ssize_t n = readlink("/etc/localtime", buf, sizeof buf - 1);
        if (n > 0) {
            buf[n] = 0;
            std::string p = buf;
            size_t z = p.find("zoneinfo/");
            if (z != std::string::npos) tz = p.substr(z + 9);
        }
    }
    if (tz.empty()) {
        std::ifstream f("/etc/timezone");
        std::getline(f, tz);
    }
    std::string cc;
    std::ifstream zt("/usr/share/zoneinfo/zone.tab");
    for (std::string l; std::getline(zt, l);) {
        if (l.empty() || l[0] == '#') continue;
        auto w = words(l);
        if (w.size() >= 3 && w[2] == tz) cc = w[0];
    }
    if (const char* e = getenv("SPHERE_MIRROR_COUNTRY"); e && *e) cc = e;   // tests
    gS.cc = lower(cc);
    gS.countryName.clear();
    std::ifstream it("/usr/share/zoneinfo/iso3166.tab");
    for (std::string l; std::getline(it, l);) {
        if (l.size() > 3 && l[0] != '#' && lower(l.substr(0, 2)) == gS.cc) gS.countryName = trim(l.substr(3));
    }
    if (gS.countryName.empty()) {
        gS.countryName = cc;
        for (char& c : gS.countryName) c = (char)toupper((unsigned char)c);
    }
}

// ---------------------------------------------------------------- apt: reading
bool oneLineEntry(const std::string& raw, AptEntry& e) {
    std::string l = trim(raw);
    e.enabled = true;
    if (!l.empty() && l[0] == '#') {
        e.enabled = false;
        l = trim(l.substr(std::min(l.size(), l.find_first_not_of('#'))));
    }
    auto w = words(l);
    if (w.empty() || (w[0] != "deb" && w[0] != "deb-src")) return false;
    e.types = {w[0]};
    size_t i = 1;
    if (i < w.size() && w[i][0] == '[') {   // [opt=x opt2=y]
        std::string o;
        while (i < w.size()) {
            o += (o.empty() ? "" : " ") + w[i];
            if (w[i++].back() == ']') break;
        }
        e.options = o;
    }
    if (i + 1 >= w.size() || w[i].find("://") == std::string::npos) return false;
    e.uris = {w[i]};
    e.suites = {w[i + 1]};
    e.comps.assign(w.begin() + (long)i + 2, w.end());
    return true;
}

void readOneLineFile(const std::string& path) {
    AptFile f;
    f.path = path;
    f.orig = f.lines = readLines(path);
    int fi = (int)gS.files.size();
    for (int i = 0; i < (int)f.lines.size(); i++) {
        AptEntry e;
        if (!oneLineEntry(f.lines[(size_t)i], e)) continue;
        e.file = fi;
        e.line = i;
        e.end = i + 1;
        gS.entries.push_back(e);
    }
    gS.files.push_back(std::move(f));
}

void readDeb822File(const std::string& path) {
    AptFile f;
    f.path = path;
    f.deb822 = true;
    f.orig = f.lines = readLines(path);
    int fi = (int)gS.files.size();
    int n = (int)f.lines.size();
    int i = 0;
    while (i < n) {
        while (i < n && trim(f.lines[(size_t)i]).empty()) i++;
        int start = i;
        while (i < n && !trim(f.lines[(size_t)i]).empty()) i++;
        if (start >= i) continue;
        AptEntry e;
        e.file = fi;
        e.line = start;
        e.end = i;
        e.deb822 = true;
        bool any = false;
        for (int k = start; k < i; k++) {
            const std::string& l = f.lines[(size_t)k];
            if (l.empty() || l[0] == ' ' || l[0] == '\t' || l[0] == '#') continue;
            size_t c = l.find(':');
            if (c == std::string::npos) continue;
            std::string key = lower(l.substr(0, c)), v = trim(l.substr(c + 1));
            if (key == "types") { e.types = words(v); any = true; }
            else if (key == "uris") e.uris = words(v);
            else if (key == "suites") e.suites = words(v);
            else if (key == "components") e.comps = words(v);
            else if (key == "enabled") e.enabled = lower(v) != "no";
        }
        if (any && !e.uris.empty()) gS.entries.push_back(e);
    }
    gS.files.push_back(std::move(f));
}

void readApt() {
    gS.files.clear();
    gS.entries.clear();
    readOneLineFile("/etc/apt/sources.list");
    std::vector<std::string> names;
    if (DIR* d = opendir(onDisk("/etc/apt/sources.list.d").c_str())) {
        while (dirent* de = readdir(d)) names.push_back(de->d_name);
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    for (auto& n : names) {
        std::string p = "/etc/apt/sources.list.d/" + n;
        if (n.size() > 5 && n.compare(n.size() - 5, 5, ".list") == 0) readOneLineFile(p);
        else if (n.size() > 8 && n.compare(n.size() - 8, 8, ".sources") == 0) readDeb822File(p);
    }
    // the main server: the address of the first (enabled) entry for the release itself
    gS.primary.clear();
    for (int pass = 0; pass < 2 && gS.primary.empty(); pass++)
        for (auto& e : gS.entries)
            if ((pass || e.enabled) && std::find(e.suites.begin(), e.suites.end(), gS.codename) != e.suites.end() &&
                !e.uris.empty()) {
                gS.primary = norm(e.uris[0]);
                break;
            }
}

// ---------------------------------------------------------------- apt: writing back
void renderEntry(const AptEntry& e) {
    AptFile& f = gS.files[(size_t)e.file];
    if (!e.deb822) {
        std::string l = e.enabled ? "" : "# ";
        l += e.types.empty() ? "deb" : e.types[0];
        if (!e.options.empty()) l += " " + e.options;
        l += " " + (e.uris.empty() ? "" : e.uris[0]) + " " + (e.suites.empty() ? "" : e.suites[0]);
        if (!e.comps.empty()) l += " " + join(e.comps);
        f.lines[(size_t)e.line] = l;
        return;
    }
    // deb822: the fields we change, in place
    auto setField = [&](const char* key, const std::string& value) {
        std::string k = lower(key);
        for (int i = e.line; i < e.end; i++) {
            std::string& l = f.lines[(size_t)i];
            size_t c = l.find(':');
            if (c != std::string::npos && l[0] != ' ' && l[0] != '#' && lower(l.substr(0, c)) == k) {
                l = std::string(key) + ": " + value;
                return true;
            }
        }
        return false;
    };
    setField("URIs", join(e.uris));
    if (!e.comps.empty()) setField("Components", join(e.comps));
    // Enabled: its own line if it has one; else "no" goes on the line after Types (same element, so the
    // other stanzas' line numbers stay)
    if (!setField("Enabled", e.enabled ? "yes" : "no")) {
        for (int i = e.line; i < e.end; i++) {
            std::string& l = f.lines[(size_t)i];
            if (lower(l).rfind("types:", 0) != 0) continue;
            size_t p = l.find("\nEnabled: no");
            if (!e.enabled && p == std::string::npos) l += "\nEnabled: no";
            else if (e.enabled && p != std::string::npos) l.erase(p);
            break;
        }
    }
}

// ---------------------------------------------------------------- pacman
const char* kPacList = "/etc/pacman.d/mirrorlist";
const char* kOurBlock = "## Mirrors chosen in System Settings (SphereOS), tried in this order";
std::vector<std::string> gPacOrig;

// "Server = url" / "#Server = url": the url, and whether it is in use
bool serverLine(const std::string& raw, std::string& url, bool& on) {
    std::string l = trim(raw);
    on = true;
    if (!l.empty() && l[0] == '#') {
        on = false;
        l = trim(l.substr(std::min(l.size(), l.find_first_not_of('#'))));
    }
    if (lower(l).rfind("server", 0) != 0) return false;
    size_t eq = l.find('=');
    if (eq == std::string::npos) return false;
    url = trim(l.substr(eq + 1));
    return url.find("://") != std::string::npos;
}

void addPac(std::vector<PacMirror>& in, std::vector<PacMirror>& out, std::set<std::string>& seen, const std::string& url,
            bool on, const std::string& country) {
    if (!seen.insert(url).second) {   // seen: a later "in use" line still turns it on
        for (auto* list : {&in, &out})   // our own block comes first, without a country: take the file's
            for (auto& m : *list)
                if (m.url == url && m.country == "Other") m.country = country;
        if (on)
            for (auto& m : out)
                if (m.url == url && !m.enabled) {
                    m.enabled = true;
                    in.push_back(m);
                }
        return;
    }
    PacMirror m{url, country, on};
    (on ? in : out).push_back(m);
}

void readPacman() {
    gPacOrig = readLines(kPacList);
    std::vector<PacMirror> in, out;
    std::set<std::string> seen;
    std::string country;
    for (auto& l : gPacOrig) {
        std::string t = trim(l);
        if (t.rfind("## ", 0) == 0 && t.find("Server") == std::string::npos && t != kOurBlock && t.find(':') == std::string::npos)
            country = t.substr(3);
        std::string url;
        bool on;
        if (serverLine(l, url, on)) addPac(in, out, seen, url, on, country.empty() ? "Other" : country);
    }
    out.erase(std::remove_if(out.begin(), out.end(), [&](const PacMirror& m) {
                  return std::any_of(in.begin(), in.end(), [&](const PacMirror& x) { return x.url == m.url; });
              }), out.end());
    gS.pac = in;
    gS.pac.insert(gS.pac.end(), out.begin(), out.end());
    std::set<std::string> cs;
    for (auto& m : gS.pac) cs.insert(m.country);
    gS.countries.assign(cs.begin(), cs.end());
    if (std::find(gS.countries.begin(), gS.countries.end(), gS.countryName) == gS.countries.end() && !gS.countryName.empty())
        gS.countries.push_back(gS.countryName);
    if (gS.country.empty() || std::find(gS.countries.begin(), gS.countries.end(), gS.country) == gS.countries.end())
        gS.country = std::find(cs.begin(), cs.end(), gS.countryName) != cs.end() || !gS.countryName.empty()
                         ? gS.countryName
                         : (gS.countries.empty() ? "" : gS.countries[0]);
}

std::vector<std::string> pacmanText() {
    std::vector<std::string> out = {kOurBlock};
    for (auto& m : gS.pac)
        if (m.enabled) out.push_back("Server = " + m.url);
    out.push_back("");
    // the file as it was, every server line commented out (our own earlier block dropped)
    bool skipping = false;
    for (auto& l : gPacOrig) {
        if (trim(l) == kOurBlock) { skipping = true; continue; }
        if (skipping) {
            if (trim(l).empty()) skipping = false;
            continue;
        }
        std::string url;
        bool on;
        if (serverLine(l, url, on) && on) out.push_back("#Server = " + url);
        else out.push_back(l);
    }
    return out;
}

// ---------------------------------------------------------------- background jobs
struct Job {
    pid_t pid = -1;
    int fd = -1;
    std::string out;
    std::vector<std::string> tmp;     // files to remove afterwards
} gJ;

bool run(const std::string& cmd, Op op) {
    const char* rt = getenv("XDG_RUNTIME_DIR");
    std::string path = std::string(rt && *rt ? rt : "/tmp") + "/sphere-mirrors-" + std::to_string(getpid()) + ".log";
    int w = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    int r = w >= 0 ? open(path.c_str(), O_RDONLY | O_CLOEXEC) : -1;
    unlink(path.c_str());
    if (r < 0) {
        if (w >= 0) close(w);
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(w);
        close(r);
        return false;
    }
    if (pid == 0) {
        setsid();
        dup2(w, 1);
        dup2(w, 2);
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) dup2(nul, 0);
        setenv("LC_ALL", "C", 1);
        execl("/bin/sh", "sh", "-c", cmd.c_str(), (char*)nullptr);
        _exit(127);
    }
    close(w);
    gJ.pid = pid;
    gJ.fd = r;
    gJ.out.clear();
    gS.running = op;
    gS.error.clear();
    gS.info.clear();
    return true;
}

std::string quote(const std::string& s) {
    std::string q = "'";
    for (char c : s) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return q + "'";
}

std::string archName() {
    utsname u{};
    return uname(&u) == 0 ? u.machine : "x86_64";
}

void finished(int code) {
    Op op = gS.running;
    gS.running = Op::None;
    for (auto& t : gJ.tmp) unlink(t.c_str());
    gJ.tmp.clear();
    std::string out = std::move(gJ.out);
    gJ = Job{};
    if (op == Op::Probe) {
        std::map<std::string, int> got;
        std::istringstream in(out);
        for (std::string l; std::getline(in, l);) {
            auto w = words(l);   // "P <url> <http code> <seconds>"
            if (w.size() < 4 || w[0] != "P") continue;
            int http = atoi(w[2].c_str());
            int ms = http >= 200 && http < 400 ? (int)(atof(w[3].c_str()) * 1000) : -1;
            got[w[1]] = ms;
        }
        gS.probes.clear();
        for (auto& [u, ms] : got) gS.probes.push_back({u, ms});
        std::sort(gS.probes.begin(), gS.probes.end(), [](const Probe& a, const Probe& b) {
            if ((a.ms < 0) != (b.ms < 0)) return a.ms >= 0;
            return a.ms < b.ms;
        });
        int ok = (int)std::count_if(gS.probes.begin(), gS.probes.end(), [](const Probe& p) { return p.ms >= 0; });
        if (gS.probes.empty()) gS.error = N_("Couldn't test the servers (is curl installed?).");
        else if (!ok) gS.error = N_("None of the servers answered. Check the network connection.");
        else gS.info = upd::Text(N_("%1 of %2 servers answered."), {std::to_string(ok), std::to_string(gS.probes.size())});
        return;
    }
    if (op == Op::Fetch) {
        if (code != 0) {
            gS.error = N_("Couldn't download the mirror list from archlinux.org.");
            return;
        }
        std::string country = gS.country;
        int added = 0;
        std::istringstream in(out);
        for (std::string l; std::getline(in, l);) {
            std::string t = trim(l);
            if (t.rfind("## ", 0) == 0 && t.find(':') == std::string::npos) country = t.substr(3);
            std::string url;
            bool on;
            if (!serverLine(l, url, on)) continue;
            if (std::any_of(gS.pac.begin(), gS.pac.end(), [&](const PacMirror& m) { return m.url == url; })) continue;
            gS.pac.push_back({url, country, false});
            added++;
        }
        if (std::find(gS.countries.begin(), gS.countries.end(), country) == gS.countries.end()) gS.countries.push_back(country);
        std::sort(gS.countries.begin(), gS.countries.end());
        gS.country = country;
        gS.info = added ? upd::Text(N_("%1 new mirrors in %2."), {std::to_string(added), country})
                        : upd::Text(N_("The list for %1 is up to date."), {country});
        return;
    }
    if (op == Op::Apply) {
        if (code == 126 || code == 127) {
            gS.error = code == 126 ? N_("Authentication was cancelled.") : N_("You aren't allowed to change the system's software sources.");
            return;
        }
        if (code != 0) {
            std::string last;
            std::istringstream in(out);
            for (std::string l; std::getline(in, l);)
                if (l.rfind("E: ", 0) == 0 || l.rfind("error: ", 0) == 0 || l.rfind("install: ", 0) == 0) last = l;
            gS.error = last.empty() ? upd::Text(N_("Couldn't save the changes (exit status %1)."), {std::to_string(code)})
                                    : upd::Text::verbatim(last);
            return;
        }
        bool reloadFailed = out.find("SPHERE-RELOAD-FAILED") != std::string::npos;
        std::vector<Probe> keep = gS.probes;
        std::vector<PacMirror> fetched = gS.pac;
        std::vector<std::string> countries = gS.countries;
        std::string country = gS.country;
        load();
        gS.probes = keep;
        // mirrors fetched from archlinux.org but not taken aren't in the file: still offered
        for (auto& m : fetched)
            if (std::none_of(gS.pac.begin(), gS.pac.end(), [&](const PacMirror& x) { return x.url == m.url; }))
                gS.pac.push_back({m.url, m.country, false});
        if (gS.pm == upd::Pm::Pacman) {
            gS.countries = countries;
            gS.country = country;
        }
        gS.info = reloadFailed ? N_("Saved, but the package lists couldn't be reloaded from the new server.")
                               : N_("Saved. The package lists come from the new servers now.");
        if (reloadFailed) {
            gS.error = gS.info;
            gS.info.clear();
        }
        if (!upd::busy() && upd::detect() != upd::Pm::None) upd::check(false);
    }
}

}  // namespace

const State& state() {
    if (!gS.loaded) load();
    return gS;
}

void load() {
    gS.loaded = true;
    gS.pm = upd::detect();
    readCountry();
    if (gS.pm == upd::Pm::Apt) {
        readOsRelease();
        readApt();
    } else if (gS.pm == upd::Pm::Pacman) {
        readPacman();
    }
}

bool dirty() {
    if (gS.pm == upd::Pm::Apt) {
        for (auto& f : gS.files)
            if (f.lines != f.orig) return true;
        return false;
    }
    if (gS.pm == upd::Pm::Pacman) {
        std::vector<std::string> was;   // in use now vs. on disk
        std::set<std::string> seen;
        for (auto& l : gPacOrig) {
            std::string url;
            bool on;
            if (serverLine(l, url, on) && on && seen.insert(url).second) was.push_back(url);
        }
        std::vector<std::string> now;
        for (auto& m : gS.pac)
            if (m.enabled) now.push_back(m.url);
        return was != now;
    }
    return false;
}

bool busy() { return gJ.pid > 0; }

bool poll() {
    if (gJ.pid <= 0) return false;
    int st = 0;
    bool ended = waitpid(gJ.pid, &st, WNOHANG) == gJ.pid;
    char buf[8192];
    ssize_t n;
    bool changed = false;
    while ((n = read(gJ.fd, buf, sizeof buf)) > 0) {
        gJ.out.append(buf, (size_t)n);
        changed = true;
    }
    if (!ended) return changed;
    close(gJ.fd);
    finished(WIFEXITED(st) ? WEXITSTATUS(st) : 1);
    return true;
}

std::string host(const std::string& url) {
    size_t a = url.find("://");
    a = a == std::string::npos ? 0 : a + 3;
    size_t b = url.find('/', a);
    return url.substr(a, b == std::string::npos ? std::string::npos : b - a);
}

// ---------------------------------------------------------------- apt
std::vector<Preset> aptPresets() {
    std::vector<Preset> p;
    bool ubuntu = gS.distro == "ubuntu";
    std::string main = ubuntu ? "http://archive.ubuntu.com/ubuntu" : "http://deb.debian.org/debian";
    p.push_back({ubuntu ? tr("Main server") : tr("Main server (worldwide)"), main});
    if (!gS.cc.empty()) {
        std::string local = ubuntu ? "http://" + gS.cc + ".archive.ubuntu.com/ubuntu" : "http://ftp." + gS.cc + ".debian.org/debian";
        p.push_back({trf("Server for %1", gS.countryName), local});
    }
    if (!gS.primary.empty() &&
        std::none_of(p.begin(), p.end(), [](const Preset& x) { return norm(x.uri) == norm(gS.primary); }))
        p.insert(p.begin(), {host(gS.primary), gS.primary});
    return p;
}

bool isPrimary(const AptEntry& e) {
    return !gS.primary.empty() && !e.uris.empty() && norm(e.uris[0]) == gS.primary;
}

void setPrimary(const std::string& uriIn) {
    std::string uri = norm(trim(uriIn));
    if (uri.empty() || uri.find("://") == std::string::npos || uri == gS.primary) return;
    for (auto& e : gS.entries) {
        if (!isPrimary(e)) continue;
        e.uris[0] = uri + "/";
        if (e.deb822) e.uris[0] = uri + "/";
        renderEntry(e);
    }
    gS.primary = uri;
}

std::vector<std::string> aptComponents() {
    if (gS.distro == "ubuntu") return {"main", "restricted", "universe", "multiverse"};
    return {"main", "contrib", "non-free", "non-free-firmware"};
}

bool compOn(const std::string& c) {
    bool any = false;
    for (auto& e : gS.entries) {
        if (!isPrimary(e) || !e.enabled || e.types.empty() || e.types[0] != "deb") continue;
        any = true;
        if (std::find(e.comps.begin(), e.comps.end(), c) == e.comps.end()) return false;
    }
    return any;
}

void setComp(const std::string& c, bool on) {
    for (auto& e : gS.entries) {
        if (!isPrimary(e)) continue;
        auto it = std::find(e.comps.begin(), e.comps.end(), c);
        if (on && it == e.comps.end()) {
            // in the distribution's order
            auto order = aptComponents();
            auto rank = [&](const std::string& x) {
                auto p = std::find(order.begin(), order.end(), x);
                return p == order.end() ? 99 : (int)(p - order.begin());
            };
            e.comps.push_back(c);
            std::stable_sort(e.comps.begin(), e.comps.end(), [&](auto& a, auto& b) { return rank(a) < rank(b); });
        } else if (!on && it != e.comps.end() && e.comps.size() > 1) {
            e.comps.erase(it);
        }
        renderEntry(e);
    }
}

void setEntryEnabled(int i, bool on) {
    if (i < 0 || i >= (int)gS.entries.size()) return;
    gS.entries[(size_t)i].enabled = on;
    renderEntry(gS.entries[(size_t)i]);
}

// ---------------------------------------------------------------- pacman
std::vector<int> pacInUse() {
    std::vector<int> v;
    for (int i = 0; i < (int)gS.pac.size(); i++)
        if (gS.pac[(size_t)i].enabled) v.push_back(i);
    return v;
}

void setMirrorEnabled(const std::string& url, bool on) {
    auto it = std::find_if(gS.pac.begin(), gS.pac.end(), [&](const PacMirror& m) { return m.url == url; });
    if (it == gS.pac.end() || it->enabled == on) return;
    PacMirror m = *it;
    m.enabled = on;
    gS.pac.erase(it);
    // in use: after the last one in use; not: back with the others
    auto pos = std::find_if(gS.pac.begin(), gS.pac.end(), [](const PacMirror& x) { return !x.enabled; });
    gS.pac.insert(on ? pos : gS.pac.end(), m);
}

void moveTo(const std::string& url, int pos) {
    auto it = std::find_if(gS.pac.begin(), gS.pac.end(), [&](const PacMirror& m) { return m.url == url; });
    if (it == gS.pac.end()) return;
    PacMirror m = *it;
    m.enabled = true;
    gS.pac.erase(it);
    int inUse = (int)pacInUse().size();
    gS.pac.insert(gS.pac.begin() + std::clamp(pos, 0, inUse), m);
}

void addMirror(const std::string& in) {
    std::string url = trim(in);
    if (url.find("://") == std::string::npos) return;
    if (url.find("$repo") == std::string::npos) url = norm(url) + "/$repo/os/$arch";
    auto it = std::find_if(gS.pac.begin(), gS.pac.end(), [&](const PacMirror& m) { return m.url == url; });
    if (it != gS.pac.end()) {
        setMirrorEnabled(url, true);
        return;
    }
    gS.pac.insert(gS.pac.begin() + (long)pacInUse().size(), PacMirror{url, "Added", true});
    if (std::find(gS.countries.begin(), gS.countries.end(), "Added") == gS.countries.end()) gS.countries.push_back("Added");
}

void setCountry(const std::string& c) { gS.country = c; }

void fetchCountry() {
    if (busy() || gS.pm != upd::Pm::Pacman) return;
    // archlinux.org wants the two-letter code: the machine's, or one from iso3166.tab by name
    std::string code;
    if (gS.country == gS.countryName) code = gS.cc;
    std::ifstream it("/usr/share/zoneinfo/iso3166.tab");
    for (std::string l; code.empty() && std::getline(it, l);)
        if (l.size() > 3 && l[0] != '#' && trim(l.substr(3)) == gS.country) code = l.substr(0, 2);
    if (code.empty()) {
        gS.error = upd::Text(N_("archlinux.org has no list for %1."), {gS.country});
        return;
    }
    for (char& c : code) c = (char)toupper((unsigned char)c);
    std::string url = "https://archlinux.org/mirrorlist/?country=" + code + "&protocol=https&ip_version=4&use_mirror_status=on";
    if (const char* f = getenv("SPHERE_MIRROR_FAKE_FETCH"); f && *f) url = std::string("file://") + f;   // tests
    if (!run("curl -fsS --max-time 20 " + quote(url), Op::Fetch)) gS.error = N_("Couldn't start curl.");
}

// ---------------------------------------------------------------- speed test
void probe() {
    if (busy()) return;
    std::vector<std::string> cands;
    auto add = [&](const std::string& u) {
        std::string n = norm(u);
        if (!n.empty() && std::find(cands.begin(), cands.end(), n) == cands.end()) cands.push_back(n);
    };
    std::string extra;
    if (gS.pm == upd::Pm::Apt) {
        add(gS.primary);
        for (auto& p : aptPresets()) add(p.uri);
        // Ubuntu's own list of mirrors near this address
        if (gS.distro == "ubuntu") extra = "curl -fsS --max-time 6 http://mirrors.ubuntu.com/mirrors.txt 2>/dev/null | head -n 12;";
    } else {
        for (int i : pacInUse()) add(gS.pac[(size_t)i].url);
        int n = 0;
        for (auto& m : gS.pac)
            if (!m.enabled && m.country == gS.country && n++ < 24) add(m.url);
    }
    if (cands.empty() && extra.empty()) return;
    // each candidate timed in parallel: "P <url> <http code> <seconds to the first byte>"
    std::string list;
    for (auto& c : cands) list += c + "\\n";
    std::string pacman = gS.pm == upd::Pm::Pacman ? "1" : "";
    std::string cmd = "{ printf '" + list + "'; " + extra + " } | awk '!seen[$0]++' | head -n 30 | { while read -r u; do "
                      "[ -n \"$u\" ] || continue; u=${u%/}; "
                      "if [ -n '" + pacman + "' ]; then t=$(printf %s \"$u\" | sed -e 's/\\$repo/core/g' -e 's/\\$arch/" + archName() + "/g')/core.db; "
                      "else t=\"$u/dists/" + gS.codename + "/Release\"; fi; "
                      "( r=$(curl -s -o /dev/null -I -L --max-time 5 -w '%{http_code} %{time_starttransfer}' \"$t\"); echo \"P $u $r\" ) & "
                      "done; wait; }";
    if (!run(cmd, Op::Probe)) gS.error = N_("Couldn't start the speed test.");
}

int probeMs(const std::string& url) {
    for (auto& p : gS.probes)
        if (p.url == norm(url)) return p.ms;
    return -2;
}

void useFastest(int n) {
    std::vector<std::string> ok;
    for (auto& p : gS.probes)
        if (p.ms >= 0) ok.push_back(p.url);
    if (ok.empty()) return;
    if (gS.pm == upd::Pm::Apt) {
        setPrimary(ok[0]);
        return;
    }
    // pacman: the n fastest in use, in order; the rest of the tested ones out
    std::vector<std::string> keep(ok.begin(), ok.begin() + std::min<long>(n, (long)ok.size()));
    for (auto& m : gS.pac)
        if (probeMs(m.url) != -2) m.enabled = false;
    for (auto it = keep.rbegin(); it != keep.rend(); ++it) {
        for (auto& m : gS.pac)
            if (norm(m.url) == *it) {
                moveTo(m.url, 0);
                break;
            }
    }
}

// ---------------------------------------------------------------- saving
void apply() {
    if (busy() || !dirty()) return;
    const char* rt = getenv("XDG_RUNTIME_DIR");
    std::string dir = rt && *rt ? rt : "/tmp";
    std::vector<std::pair<std::string, std::vector<std::string>>> out;   // path, text
    if (gS.pm == upd::Pm::Apt) {
        for (auto& f : gS.files)
            if (f.lines != f.orig) out.push_back({f.path, f.lines});
    } else if (gS.pm == upd::Pm::Pacman) {
        out.push_back({kPacList, pacmanText()});
    }
    std::string script = "set -e; ";
    std::vector<std::string> tmps;
    int k = 0;
    for (auto& [path, lines] : out) {
        if (path.find('\'') != std::string::npos) continue;
        std::string tmp = dir + "/sphere-mirrors-" + std::to_string(getpid()) + "-" + std::to_string(k++);
        std::ofstream o(tmp);
        for (auto& l : lines) o << l << "\n";
        o.close();
        tmps.push_back(tmp);
        std::string dst = onDisk(path);
        script += "cp -a " + quote(dst) + " " + quote(dst + ".sphere-bak") + " 2>/dev/null || true; "
                  "install -m 644 " + quote(tmp) + " " + quote(dst) + "; ";
    }
    std::string cmd;
    if (rootDir()) {   // tests: no root, no reload
        cmd = "sh -c " + quote(script);
    } else {
        if (gS.pm == upd::Pm::Apt) script += "apt-get -q update || echo SPHERE-RELOAD-FAILED; ";
        else script += "pacman -Syy --noconfirm --noprogressbar || echo SPHERE-RELOAD-FAILED; ";
        cmd = "pkexec sh -c " + quote(script);
    }
    if (!run(cmd, Op::Apply)) {
        gS.error = N_("Couldn't start pkexec.");
        for (auto& t : tmps) unlink(t.c_str());
        return;
    }
    gJ.tmp = tmps;
}

} // namespace mir
