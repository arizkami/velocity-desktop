// System Settings ▸ General ▸ Software Update ▸ Download Server: where the package manager downloads from.
//   apt     /etc/apt/sources.list and sources.list.d/*.list (one-line) and *.sources (deb822): the
//           distribution's main server (every entry on the same address as the release's own), its
//           components (main / universe...), and the other sources (PPAs, vendors) on or off.
//   pacman  /etc/pacman.d/mirrorlist: the servers in use, in order (Server = lines, first is tried
//           first), the rest by country; a fresh list for a country from archlinux.org.
// A speed test (curl, in the background) times each candidate; the fastest can be taken.
// Changes stay in memory until apply(): the files are written as root (pkexec) with a .sphere-bak copy
// next to each, then the package lists are reloaded (apt-get update / pacman -Syy).
// SPHERE_MIRROR_ROOT=dir reads and writes the files under dir, without pkexec or reloading (tests).
#pragma once

#include <string>
#include <vector>

#include "updates.h"

namespace mir {

struct AptFile {
    std::string path;                 // as on the system (/etc/apt/...)
    bool deb822 = false;
    std::vector<std::string> orig, lines;
};

struct AptEntry {
    int file = 0;
    int line = 0, end = 0;            // one-line: its line; deb822: the stanza's lines [line, end)
    bool deb822 = false, enabled = true;
    std::vector<std::string> types, uris, suites, comps;
    std::string options;              // one-line: "[signed-by=...]"
};

struct PacMirror {
    std::string url, country;
    bool enabled = false;
};

struct Probe {
    std::string url;
    int ms = -1;                      // time to the first byte; -1: no answer
};

enum class Op { None, Apply, Probe, Fetch };

struct State {
    upd::Pm pm = upd::Pm::None;
    bool loaded = false;
    upd::Text error, info;            // the last operation's outcome, in a sentence (translated when shown)
    Op running = Op::None;
    std::string cc, countryName;      // this machine's country (from the time zone): "th", "Thailand"
    std::vector<Probe> probes;        // the last speed test, fastest first
    // apt
    std::string distro, codename;     // "ubuntu", "resolute"
    std::string primary;              // the main server now (with changes)
    std::vector<AptFile> files;
    std::vector<AptEntry> entries;
    // pacman
    std::vector<PacMirror> pac;       // in use first, in their order; then the others in file order
    std::vector<std::string> countries;
    std::string country;              // the country whose mirrors are listed
};

const State& state();
void load();                          // read the files again (changes are dropped)
bool dirty();                         // there are changes to apply
bool busy();
bool poll();                          // true when something changed (redraw)
std::string host(const std::string& url);

// apt
struct Preset { std::string label, uri; };
std::vector<Preset> aptPresets();     // main server, this country's, the current one
void setPrimary(const std::string& uri);
std::vector<std::string> aptComponents();   // the distribution's: main restricted universe multiverse
bool compOn(const std::string& c);
void setComp(const std::string& c, bool on);
bool isPrimary(const AptEntry& e);
void setEntryEnabled(int index, bool on);

// pacman
std::vector<int> pacInUse();          // indices into pac, in order
void setMirrorEnabled(const std::string& url, bool on);
void moveTo(const std::string& url, int pos);   // into use, at pos in the order
void addMirror(const std::string& url);   // "https://host/archlinux/$repo/os/$arch" (completed if only the base is given)
void setCountry(const std::string& c);
void fetchCountry();                  // archlinux.org's current list for `country`

void probe();                         // speed test: apt candidates, or pacman mirrors in use + the country's
void useFastest(int n);               // apt: the fastest becomes the main server; pacman: the n fastest in use
int probeMs(const std::string& url);  // -2: not tested
void apply();                         // write as root, reload the package lists

} // namespace mir
