#include "procs.h"
#include "sphere/appindex.h"
#include "sphere/i18n.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <pwd.h>
#include <set>
#include <unistd.h>
#include <unordered_map>

namespace am {

namespace {

double nowSec() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

// a small /proc file, whole ("" if unreadable)
std::string slurp(const std::string& path, size_t max = 65536) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    std::string s;
    char buf[8192];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) break;
        s.append(buf, (size_t)n);
        if (s.size() >= max) break;
    }
    close(fd);
    return s;
}

// "VmRSS:     1234 kB" -> bytes; -1 if missing
long long statusKb(const std::string& status, const char* key) {
    size_t p = status.find(key);
    if (p == std::string::npos) return -1;
    return atoll(status.c_str() + p + strlen(key)) * 1024;
}

std::string baseName(const std::string& p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

// launchers whose name says nothing about the app they start
bool genericExec(const std::string& e) {
    static const std::set<std::string> g = {"flatpak", "env", "sh", "bash", "python", "python3", "perl", "java",
                                            "snap", "gjs", "electron", "xdg-open", "gtk-launch", "gapplication",
                                            "dbus-send", "systemctl", "pkexec", "sudo"};
    return e.empty() || g.count(e);
}

} // namespace

int Memory::level() const {
    if (pressure >= 0) return pressure < 5 ? 0 : pressure < 25 ? 1 : 2;
    if (total <= 0) return 0;
    double avail = (double)(total - used) / (double)total;
    return avail > 0.2 ? 0 : avail > 0.08 ? 1 : 2;
}

Monitor::Monitor() {
    cores_ = std::max(1L, sysconf(_SC_NPROCESSORS_ONLN));
    tick_ = std::max(1L, sysconf(_SC_CLK_TCK));
}

const Proc* Monitor::find(int pid) const {
    for (auto& p : procs_)
        if (p.pid == pid) return &p;
    return nullptr;
}

const std::string& Monitor::userName(uid_t uid) {
    auto it = users_.find(uid);
    if (it != users_.end()) return it->second;
    struct passwd* pw = getpwuid(uid);
    return users_[uid] = pw && pw->pw_name ? pw->pw_name : std::to_string(uid);
}

void Monitor::sample(bool withIo, bool withSockets) {
    double t = nowSec();
    dt_ = first_ ? 0 : t - last_;
    last_ = t;

    // which program belongs to which installed app (by its executable's name)
    const auto& all = sphere::apps::all();
    static std::unordered_map<std::string, int> byExec;
    static size_t byExecFor = (size_t)-1;
    if (byExecFor != all.size()) {
        byExec.clear();
        for (size_t i = 0; i < all.size(); i++)
            if (!genericExec(all[i].exec) && !byExec.count(all[i].exec)) byExec[all[i].exec] = (int)i;
        byExecFor = all.size();
    }

    std::vector<Proc> out;
    std::map<std::pair<int, unsigned long long>, Prev> prev;
    std::map<std::pair<int, unsigned long long>, Cached> cache;
    unsigned long long kernelTicks = 0;
    int kernelThreads = 0;
    threads = 0;
    uid_t me = getuid();

    DIR* d = opendir("/proc");
    while (struct dirent* de = d ? readdir(d) : nullptr) {
        if (de->d_name[0] < '1' || de->d_name[0] > '9') continue;
        int pid = atoi(de->d_name);
        std::string dir = std::string("/proc/") + de->d_name;
        std::string stat = slurp(dir + "/stat", 4096);
        size_t lp = stat.find('('), rp = stat.rfind(')');
        if (lp == std::string::npos || rp == std::string::npos || rp + 2 >= stat.size()) continue;   // gone
        Proc p;
        p.pid = pid;
        p.comm = stat.substr(lp + 1, rp - lp - 1);
        // fields after "(comm) ": state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt
        // utime stime cutime cstime priority nice num_threads itrealvalue starttime vsize rss
        char st = '?';
        int ppid = 0;
        unsigned long flags = 0;
        unsigned long long ut = 0, stm = 0, start = 0;
        long nthreads = 0;
        if (sscanf(stat.c_str() + rp + 2, "%c %d %*d %*d %*d %*d %lu %*u %*u %*u %*u %llu %llu %*d %*d %*d %*d %ld %*d %llu",
                   &st, &ppid, &flags, &ut, &stm, &nthreads, &start) < 7)
            continue;
        p.state = st;
        p.ppid = ppid;
        p.ticks = ut + stm;
        p.start = start;
        p.threads = (int)nthreads;
        auto key = std::make_pair(pid, start);
        unsigned long long before = 0;
        bool known = false;
        if (auto it = prev_.find(key); it != prev_.end()) {
            before = it->second.ticks;
            known = true;
        }
        prev[key] = {p.ticks};
        double cpu = known && dt_ > 0 ? (double)(p.ticks - std::min(before, p.ticks)) / tick_ / dt_ * 100.0 : 0;
        threads += p.threads;
        if (flags & 0x00200000) {   // PF_KTHREAD: the kernel's own
            kernelTicks += p.ticks;
            kernelThreads++;
            continue;
        }
        p.cpu = cpu;

        std::string status = slurp(dir + "/status", 8192);
        if (size_t u = status.find("\nUid:"); u != std::string::npos) p.uid = (uid_t)atol(status.c_str() + u + 5);
        p.user = userName(p.uid);
        p.rss = statusKb(status, "\nVmRSS:");
        long long anon = statusKb(status, "\nRssAnon:"), shm = statusKb(status, "\nRssShmem:");
        p.anon = anon < 0 ? -1 : anon + std::max(0LL, shm);
        p.swap = statusKb(status, "\nVmSwap:");

        // the slow parts are read once per process
        Cached c;
        if (auto it = cache_.find(key); it != cache_.end()) c = it->second;
        else {
            std::string cl = slurp(dir + "/cmdline", 16384);
            std::string arg0 = cl.substr(0, cl.find('\0'));
            std::replace(cl.begin(), cl.end(), '\0', ' ');
            while (!cl.empty() && cl.back() == ' ') cl.pop_back();
            c.cmdline = cl;
            char buf[4096];
            ssize_t n = readlink((dir + "/exe").c_str(), buf, sizeof buf - 1);
            if (n > 0) {
                buf[n] = 0;
                c.exe = buf;
                if (c.exe.size() > 10 && c.exe.compare(c.exe.size() - 10, 10, " (deleted)") == 0) c.exe.resize(c.exe.size() - 10);
            }
            // the kernel cuts names to 15 characters: the program's full name if it starts the same
            std::string b0 = baseName(arg0);
            if (size_t sp = b0.find(' '); sp != std::string::npos) b0.resize(sp);   // "sshd: user@pts/0"
            if (!b0.empty() && b0.rfind(p.comm, 0) == 0) c.name = b0;
            else if (!c.exe.empty() && baseName(c.exe).rfind(p.comm, 0) == 0) c.name = baseName(c.exe);
            else c.name = p.comm;
            auto app = byExec.find(c.exe.empty() ? c.name : baseName(c.exe));
            if (app == byExec.end()) app = byExec.find(c.name);
            c.app = app == byExec.end() ? -1 : app->second;
        }
        cache[key] = c;
        p.cmdline = c.cmdline;
        p.exe = c.exe;
        p.name = c.name;
        p.app = c.app;

        if (withIo && p.uid == me) {
            std::string io = slurp(dir + "/io", 4096);
            if (size_t r = io.find("read_bytes:"); r != std::string::npos) p.readBytes = atoll(io.c_str() + r + 11);
            if (size_t w = io.find("\nwrite_bytes:"); w != std::string::npos) p.writtenBytes = atoll(io.c_str() + w + 13);
        }
        if (withSockets && p.uid == me) {
            if (DIR* fd = opendir((dir + "/fd").c_str())) {
                p.sockets = 0;
                char buf[64];
                while (struct dirent* f = readdir(fd)) {
                    if (f->d_name[0] == '.') continue;
                    ssize_t n = readlinkat(dirfd(fd), f->d_name, buf, sizeof buf - 1);
                    if (n > 7 && memcmp(buf, "socket:", 7) == 0) p.sockets++;
                }
                closedir(fd);
            }
        }
        out.push_back(std::move(p));
    }
    if (d) closedir(d);

    // an app's main process shows as the app (its helpers, started by it, keep their names)
    std::unordered_map<int, size_t> byPid;
    for (size_t i = 0; i < out.size(); i++) byPid[out[i].pid] = i;
    for (auto& p : out) {
        if (p.app < 0) continue;
        auto par = byPid.find(p.ppid);
        if (par != byPid.end() && out[par->second].app == p.app) continue;
        p.name = all[p.app].displayName();   // in the user-interface language
    }

    // the kernel's threads, as one row
    Proc k;
    k.pid = 0;
    k.name = k.comm = "kernel_task";
    k.user = userName(0);
    k.kernel = true;
    k.state = 'R';
    k.threads = kernelThreads;
    k.ticks = kernelTicks;
    k.cpu = !first_ && dt_ > 0 ? (double)(kernelTicks - std::min(kernelPrev_, kernelTicks)) / tick_ / dt_ * 100.0 : 0;
    kernelPrev_ = kernelTicks;
    out.push_back(k);

    processes = (int)out.size();
    procs_ = std::move(out);
    prev_ = std::move(prev);
    cache_ = std::move(cache);

    readCpu();
    readMemory();
    readDisk();
    readNet();
    Point pt;
    pt.user = (float)(user / 100);
    pt.system = (float)(system / 100);
    pt.mem = mem.total > 0 ? (float)mem.used / (float)mem.total : 0;
    pt.memLevel = mem.level();
    pt.diskRead = (float)diskRate.bytesA;
    pt.diskWrite = (float)diskRate.bytesB;
    pt.netIn = (float)netRate.bytesA;
    pt.netOut = (float)netRate.bytesB;
    if (!first_) history.push_back(pt);   // the first has no rates yet
    while (history.size() > kHistory) history.pop_front();
    first_ = false;
}

void Monitor::readCpu() {
    // cpu  user nice system idle iowait irq softirq steal
    std::string s = slurp("/proc/stat", 4096);
    unsigned long long v[8] = {};
    if (sscanf(s.c_str(), "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
               &v[7]) < 4)
        return;
    unsigned long long d[8], total = 0;
    for (int i = 0; i < 8; i++) {
        d[i] = v[i] - std::min(cpuPrev_[i], v[i]);
        total += d[i];
        cpuPrev_[i] = v[i];
    }
    if (first_ || !total) return;
    user = 100.0 * (double)(d[0] + d[1]) / (double)total;
    system = 100.0 * (double)(d[2] + d[5] + d[6] + d[7]) / (double)total;
    idle = std::max(0.0, 100.0 - user - system);
}

void Monitor::readMemory() {
    std::string s = "\n" + slurp("/proc/meminfo", 16384);   // every key after a newline, the first one too
    auto kb = [&](const char* key) {
        std::string k = std::string("\n") + key + ":";
        size_t p = s.find(k);
        if (p == std::string::npos) return 0LL;
        return atoll(s.c_str() + p + k.size()) * 1024;
    };
    Memory m;
    m.total = kb("MemTotal");
    long long avail = kb("MemAvailable");
    m.used = std::max(0LL, m.total - avail);
    m.cached = kb("Cached") + kb("Buffers") + kb("SReclaimable");
    m.wired = kb("SUnreclaim") + kb("KernelStack") + kb("PageTables");
    m.compressed = kb("Zswap");
    m.app = std::max(0LL, m.used - m.wired - m.compressed);
    m.swapTotal = kb("SwapTotal");
    m.swapUsed = std::max(0LL, m.swapTotal - kb("SwapFree"));
    std::string psi = slurp("/proc/pressure/memory", 1024);
    if (size_t p = psi.find("avg10="); p != std::string::npos) m.pressure = atof(psi.c_str() + p + 6);
    mem = m;
}

void Monitor::readDisk() {
    // major minor name reads merged sectors ms writes merged sectors ...
    std::string s = slurp("/proc/diskstats", 1 << 20);
    Totals t;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t end = s.find('\n', pos);
        if (end == std::string::npos) end = s.size();
        std::string line = s.substr(pos, end - pos);
        pos = end + 1;
        char name[64] = {0};
        unsigned long long rd = 0, rsec = 0, wr = 0, wsec = 0;
        if (sscanf(line.c_str(), " %*u %*u %63s %llu %*u %llu %*u %llu %*u %llu", name, &rd, &rsec, &wr, &wsec) < 5) continue;
        std::string n = name;
        // whole disks only (partitions, loop devices and device-mapper / RAID volumes would count twice)
        if (n.rfind("loop", 0) == 0 || n.rfind("ram", 0) == 0 || n.rfind("zram", 0) == 0 || n.rfind("dm-", 0) == 0 ||
            n.rfind("md", 0) == 0 || n.rfind("sr", 0) == 0 || n.rfind("fd", 0) == 0)
            continue;
        if (access(("/sys/block/" + n).c_str(), F_OK) != 0) continue;
        t.a += rd;
        t.b += wr;
        t.bytesA += rsec * 512;
        t.bytesB += wsec * 512;
    }
    if (!first_ && dt_ > 0) {
        auto per = [&](unsigned long long now, unsigned long long was) {
            return (unsigned long long)std::llround((double)(now - std::min(was, now)) / dt_);
        };
        diskRate = {per(t.a, diskPrev_.a), per(t.b, diskPrev_.b), per(t.bytesA, diskPrev_.bytesA), per(t.bytesB, diskPrev_.bytesB)};
    }
    disk = diskPrev_ = t;
}

void Monitor::readNet() {
    // Inter-|   Receive: bytes packets errs drop fifo frame compressed multicast | Transmit: bytes packets ...
    std::string s = slurp("/proc/net/dev", 1 << 18);
    Totals t;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t end = s.find('\n', pos);
        if (end == std::string::npos) end = s.size();
        std::string line = s.substr(pos, end - pos);
        pos = end + 1;
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string ifname = line.substr(0, colon);
        ifname.erase(0, ifname.find_first_not_of(' '));
        if (ifname == "lo") continue;
        unsigned long long rb = 0, rp = 0, tb = 0, tp = 0;
        if (sscanf(line.c_str() + colon + 1, " %llu %llu %*u %*u %*u %*u %*u %*u %llu %llu", &rb, &rp, &tb, &tp) < 4) continue;
        t.a += rp;
        t.b += tp;
        t.bytesA += rb;
        t.bytesB += tb;
    }
    if (!first_ && dt_ > 0) {
        auto per = [&](unsigned long long now, unsigned long long was) {
            return (unsigned long long)std::llround((double)(now - std::min(was, now)) / dt_);
        };
        netRate = {per(t.a, netPrev_.a), per(t.b, netPrev_.b), per(t.bytesA, netPrev_.bytesA), per(t.bytesB, netPrev_.bytesB)};
    }
    net = netPrev_ = t;
}

// ------------------------------------------------------------------- formatting

std::string bytes(long long b) {
    if (b < 0) return "—";
    if (b < 1024) return trn("%1 byte", "%1 bytes", b);
    const char* units[] = {"KB", "MB", "GB", "TB", "PB"};
    double v = (double)b / 1024;
    int u = 0;
    while (v >= 1024 && u < 4) {
        v /= 1024;
        u++;
    }
    char buf[32];
    snprintf(buf, sizeof buf, v >= 100 ? "%.0f %s" : "%.1f %s", v, units[u]);
    return buf;
}

std::string rate(double bps) {
    long long b = bps < 1 ? 0 : std::llround(bps);
    return b < 1024 ? trn("%1 byte/s", "%1 bytes/s", b) : bytes(b) + "/s";
}

std::string count(unsigned long long n) {
    std::string s = std::to_string(n), out;
    int k = 0;
    for (auto it = s.rbegin(); it != s.rend(); ++it) {
        if (k && k % 3 == 0) out += ',';
        out += *it;
        k++;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::string cpuTime(unsigned long long ticks, long hz) {
    unsigned long long cs = ticks * 100 / (unsigned long long)std::max(1L, hz);   // hundredths
    unsigned long long h = cs / 360000, m = cs / 6000 % 60, sec = cs / 100 % 60, c = cs % 100;
    char buf[48];
    if (h) snprintf(buf, sizeof buf, "%llu:%02llu:%02llu.%02llu", h, m, sec, c);
    else snprintf(buf, sizeof buf, "%llu:%02llu.%02llu", m, sec, c);
    return buf;
}

std::string percent(double p, int decimals) {
    char buf[32];
    snprintf(buf, sizeof buf, "%.*f%%", decimals, p);
    return buf;
}

} // namespace am
