#include "sphere/settings.h"
#include "sphere/sysinfo.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace sphere {

static const std::map<std::string, float>& defaults() {
    static const std::map<std::string, float> d = {
        {"dock.size", 48}, {"dock.magnify", 1}, {"dock.indicators", 1}, {"dock.minimizeToApp", 0},
        {"display.brightness", 0.72f}, {"sound.volume", 0.45f},
        {"wifi", 1}, {"bluetooth", 1}, {"nearby", 0}, {"focus", 0}, {"menubar.spotlight", 1},
    };
    return d;
}

std::string Settings::path() {
    const char* x = getenv("XDG_CONFIG_HOME");
    std::string base = x && *x ? x : sysinfo::homeDir() + "/.config";
    return base + "/sphereos/settings.conf";
}

void Settings::load() {
    v_ = defaults();
    s_.clear();
    std::ifstream f(path());
    std::string line;
    while (std::getline(f, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos || line[0] == '#') continue;
        std::string k = line.substr(0, eq), val = line.substr(eq + 1);
        while (!k.empty() && k.back() == ' ') k.pop_back();
        while (!val.empty() && val.front() == ' ') val.erase(0, 1);
        while (!val.empty() && (val.back() == ' ' || val.back() == '\r')) val.pop_back();
        char* end = nullptr;
        float x = strtof(val.c_str(), &end);
        if (!val.empty() && end && *end == 0) v_[k] = x;   // a number
        else s_[k] = val;                                   // text
    }
}

void Settings::save() const {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path()).parent_path(), ec);
    std::string tmp = path() + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f) return;
    fprintf(f, "# SphereOS desktop settings\n");
    for (auto& [k, v] : v_) fprintf(f, "%s = %g\n", k.c_str(), v);
    for (auto& [k, v] : s_) fprintf(f, "%s = %s\n", k.c_str(), v.c_str());
    fclose(f);
    std::filesystem::rename(tmp, path(), ec);
}

float Settings::num(const std::string& key) const {
    if (auto it = v_.find(key); it != v_.end()) return it->second;
    if (auto it = defaults().find(key); it != defaults().end()) return it->second;
    return 0;
}

void Settings::set(const std::string& key, float v) { v_[key] = v; }

std::string Settings::str(const std::string& key) const {
    auto it = s_.find(key);
    return it == s_.end() ? std::string() : it->second;
}

void Settings::setStr(const std::string& key, const std::string& v) {
    if (v.empty()) s_.erase(key);
    else s_[key] = v;
}

} // namespace sphere
