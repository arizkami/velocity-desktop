#include "sphere/permissions.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sys/stat.h>

namespace sphere::perms {

std::string path() {
    const char* x = getenv("XDG_CONFIG_HOME");
    std::string base = x && *x ? x : std::string(getenv("HOME") ? getenv("HOME") : "/tmp") + "/.config";
    return base + "/sphereos/permissions.conf";
}

std::vector<Entry> load() {
    std::vector<Entry> out;
    std::ifstream f(path());
    std::string l;
    while (std::getline(f, l)) {
        if (l.empty() || l[0] == '#') continue;
        std::string part[4];
        size_t p = 0;
        for (int i = 0; i < 4; i++) {
            size_t q = i < 3 ? l.find('\t', p) : std::string::npos;
            part[i] = l.substr(p, q == std::string::npos ? std::string::npos : q - p);
            if (q == std::string::npos) break;
            p = q + 1;
        }
        if (part[0].empty() || part[1].empty()) continue;
        out.push_back({part[0], part[1], part[3], part[2] == "allow"});
    }
    return out;
}

static std::string clean(std::string s) {   // one line, no field separators
    for (char& c : s)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return s;
}

void save(const std::vector<Entry>& all) {
    std::string p = path();
    std::string dir = p.substr(0, p.rfind('/'));
    mkdir(dir.substr(0, dir.rfind('/')).c_str(), 0700);
    mkdir(dir.c_str(), 0700);
    std::string tmp = p + ".part";
    {
        std::ofstream f(tmp, std::ios::trunc);
        f << "# SphereOS: what you allowed (System Settings > Privacy & Security)\n";
        for (auto& e : all)
            f << clean(e.kind) << '\t' << clean(e.id) << '\t' << (e.allow ? "allow" : "deny") << '\t' << clean(e.label) << '\n';
        if (!f) return;
    }
    rename(tmp.c_str(), p.c_str());
}

std::string lookup(const std::string& kind, const std::string& id) {
    for (auto& e : load())
        if (e.kind == kind && e.id == id) return e.allow ? "allow" : "deny";
    return "";
}

void remember(const std::string& kind, const std::string& id, bool allow, const std::string& label) {
    auto all = load();
    bool found = false;
    for (auto& e : all)
        if (e.kind == kind && e.id == id) {
            e.allow = allow;
            if (!label.empty()) e.label = label;
            found = true;
        }
    if (!found) all.push_back({kind, id, label, allow});
    save(all);
}

void forget(const std::string& kind, const std::string& id) {
    auto all = load();
    std::vector<Entry> keep;
    for (auto& e : all)
        if (!(e.kind == kind && e.id == id)) keep.push_back(e);
    save(keep);
}

} // namespace sphere::perms
