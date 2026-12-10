#include "sphere/sysinfo.h"
#include "sphere/i18n.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <pwd.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace sysinfo {

static std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = s.find_first_not_of(" \t");
    return i == std::string::npos ? "" : s.substr(i);
}

std::string cpuModel() {
    std::ifstream f("/proc/cpuinfo");
    std::string line;
    int cores = 0;
    std::string model;
    while (std::getline(f, line)) {
        if (line.rfind("model name", 0) == 0) {
            cores++;
            if (model.empty()) model = trim(line.substr(line.find(':') + 1));
        }
    }
    if (model.empty()) return tr("Unknown CPU");
    return trf("%1 (%2 threads)", model, cores);
}

std::string memoryTotal() {
    std::ifstream f("/proc/meminfo");
    std::string key;
    long kb = 0;
    while (f >> key >> kb) {
        if (key == "MemTotal:") {
            char buf[64];
            snprintf(buf, sizeof buf, "%.0f GB", kb / 1024.0 / 1024.0);
            return buf;
        }
        f.ignore(256, '\n');
    }
    return tr("Unknown");
}

std::string kernel() {
    utsname u{};
    uname(&u);
    return std::string(u.sysname) + " " + u.release + " " + u.machine;
}

std::string hostname() {
    char buf[256] = {0};
    gethostname(buf, sizeof buf - 1);
    std::string h = buf;
    auto dot = h.find('.');
    return dot == std::string::npos ? h : h.substr(0, dot);
}

std::string username() {
    if (const char* u = getenv("USER")) return u;
    if (passwd* p = getpwuid(getuid())) return p->pw_name;
    return "user";
}

std::string homeDir() {
    if (const char* h = getenv("HOME")) return h;
    if (passwd* p = getpwuid(getuid())) return p->pw_dir;
    return "/";
}

int batteryPercent() {
    for (const char* b : {"BAT0", "BAT1", "BATT", "battery"}) {
        std::ifstream f(std::string("/sys/class/power_supply/") + b + "/capacity");
        int v;
        if (f >> v) return v;
    }
    return -1;
}

bool batteryCharging() {
    for (const char* b : {"BAT0", "BAT1", "BATT", "battery"}) {
        std::ifstream f(std::string("/sys/class/power_supply/") + b + "/status");
        std::string v;
        if (f >> v) return v == "Charging" || v == "Full";
    }
    return false;
}

static std::string shellQuote(const std::string& s) {
    std::string o = "'";
    for (char c : s) {
        if (c == '\'') o += "'\\''";
        else o += c;
    }
    return o + "'";
}

std::string runCommand(const std::string& cwd, const std::string& cmd, int timeoutSec) {
    std::string full = "cd " + shellQuote(cwd) + " && timeout " + std::to_string(timeoutSec) +
                       " sh -c " + shellQuote(cmd) + " 2>&1 </dev/null";
    FILE* p = popen(full.c_str(), "r");
    if (!p) return "sh: failed to start command\n";
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0 && out.size() < 256 * 1024) out.append(buf, n);
    int rc = pclose(p);
    if (WIFEXITED(rc) && WEXITSTATUS(rc) == 124) out += "[timed out after " + std::to_string(timeoutSec) + "s]\n";
    return out;
}

} // namespace sysinfo
