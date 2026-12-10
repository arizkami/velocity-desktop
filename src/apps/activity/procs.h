#pragma once
// Activity Monitor's numbers, read from /proc: every process (CPU, memory, disk), and the system's
// CPU load, memory, disk and network totals, with a short history for the graphs.
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <sys/types.h>
#include <vector>

namespace am {

struct Proc {
    int pid = 0, ppid = 0;
    uid_t uid = 0;
    std::string name;            // as listed: the app's name for an app's main process, else the program's
    std::string comm;            // the kernel's (15 characters at most)
    std::string cmdline, exe;    // "" when unreadable
    std::string user;
    char state = '?';            // R running, S sleeping, D disk wait, Z zombie, T stopped, I idle
    unsigned long long ticks = 0;    // user + system CPU time, clock ticks
    unsigned long long start = 0;    // start time, ticks after boot
    int threads = 0;
    long long rss = -1, anon = -1, swap = -1;    // bytes; -1 unknown
    long long readBytes = -1, writtenBytes = -1;   // storage I/O since it started (only our own: -1 otherwise)
    int sockets = -1;            // open network sockets (only our own: -1 otherwise)
    double cpu = 0;              // % of one core over the last interval (a busy 4-thread process: up to 400)
    int app = -1;                // index into sphere::apps::all(), -1 = not an app
    bool kernel = false;         // the kernel's own threads, as one "kernel_task" (pid 0)
};

struct Memory {
    long long total = 0, used = 0, app = 0, wired = 0, compressed = 0, cached = 0;
    long long swapTotal = 0, swapUsed = 0;
    double pressure = -1;        // /proc/pressure/memory "some" avg10 (%), -1 if the kernel has no PSI
    int level() const;           // 0 green, 1 yellow, 2 red (memory pressure)
};

struct Totals {                  // since boot
    unsigned long long a = 0, b = 0, bytesA = 0, bytesB = 0;   // disk: reads / writes; network: packets in / out
};

// One point of the graphs.
struct Point {
    float user = 0, system = 0;  // CPU, 0..1 of all cores
    float mem = 0;               // used / total
    int memLevel = 0;
    float diskRead = 0, diskWrite = 0, netIn = 0, netOut = 0;   // bytes per second
};

class Monitor {
public:
    Monitor();
    // Reads everything again. withIo: each process's disk bytes; withSockets: its sockets (both cost
    // more, so only for the tab that shows them).
    void sample(bool withIo, bool withSockets);

    const std::vector<Proc>& procs() const { return procs_; }
    const Proc* find(int pid) const;
    int cores() const { return cores_; }
    double interval() const { return dt_; }   // seconds between the last two samples

    // system, over the last interval (percent of all cores)
    double user = 0, system = 0, idle = 100;
    int threads = 0, processes = 0;
    Memory mem;
    Totals disk, net;            // since boot
    Totals diskRate, netRate;    // per second
    std::deque<Point> history;   // oldest first
    static constexpr size_t kHistory = 180;

private:
    struct Prev { unsigned long long ticks; };
    std::map<std::pair<int, unsigned long long>, Prev> prev_;   // (pid, start) -> last sample
    struct Cached { std::string name, cmdline, exe; int app = -1; };
    std::map<std::pair<int, unsigned long long>, Cached> cache_;
    std::map<uid_t, std::string> users_;
    std::vector<Proc> procs_;
    unsigned long long cpuPrev_[8] = {}, kernelPrev_ = 0;
    bool first_ = true;
    double last_ = 0, dt_ = 0;
    int cores_ = 1;
    long tick_ = 100;
    Totals diskPrev_, netPrev_;

    const std::string& userName(uid_t uid);
    void readCpu();
    void readMemory();
    void readDisk();
    void readNet();
};

// ---- formatting
std::string bytes(long long b);              // "1.2 GB", "—" when < 0
std::string rate(double bytesPerSec);        // "1.2 MB/s"
std::string count(unsigned long long n);     // 12,345,678
std::string cpuTime(unsigned long long ticks, long tickHz);   // "2:33.45", "1:02:03.45"
std::string percent(double p, int decimals = 1);

} // namespace am
