// System Settings ▸ General ▸ Software Update: the distribution's package manager behind it.
//   Debian / Ubuntu: apt (list from the cached indexes; refresh and install through pkexec apt-get)
//   Arch: pacman (checkupdates from pacman-contrib needs no root; install through pkexec pacman -Syu)
// Commands run as child processes; poll() (every tick) reads their output for the list and progress.
// SPHERE_UPDATE_FAKE=apt|pacman runs canned scripts instead (headless tests: nothing is installed).
#pragma once

#include <ctime>
#include <string>
#include <sys/types.h>
#include <vector>

namespace upd {

// A sentence kept until it is shown: its English text (a catalogue msgid, marked with N_ where it is
// set) and the values of its %1 %2 ...; str() translates it then, so it follows a change of language.
// raw: text from the package manager itself (apt's own messages), shown as it is.
struct Text {
    std::string en;
    std::vector<std::string> args;
    bool raw = false;
    Text() = default;
    Text(const char* s) : en(s) {}
    Text(std::string s, std::vector<std::string> a = {}) : en(std::move(s)), args(std::move(a)) {}
    static Text verbatim(std::string s) { Text t(std::move(s)); t.raw = true; return t; }
    bool empty() const { return en.empty(); }
    void clear() { en.clear(); args.clear(); raw = false; }
    std::string str() const;
};

enum class Pm { None, Apt, Pacman };
enum class State { Idle, Checking, Ready, Installing, Done, Failed };

struct Pkg {
    std::string name, from, to, repo;
    bool security = false;
};

struct Status {
    Pm pm = Pm::None;
    State state = State::Idle;
    std::vector<Pkg> pkgs;          // what can be upgraded (after a check)
    Text error;                     // Failed: what went wrong, in a sentence
    Text stage;                     // Installing: "Downloading…", "Installing cups (12 of 48)"
    float progress = -1;            // 0..1, -1 = not known yet
    std::vector<std::string> log;   // the command's output, last lines
    time_t lastCheck = 0;           // when the package lists were last refreshed (0 = never)
    bool rebootRequired = false;
    int installed = 0;              // Done: how many were upgraded
    bool refreshable = true;        // a "Check Now" refresh exists (pacman needs checkupdates)
};

Pm detect();
const char* pmName(Pm p);           // "apt", "pacman"
const Status& status();
bool busy();
// list what can be upgraded; refresh = fetch the package lists first (apt: asks for the password)
void check(bool refresh);
void install();                     // asks for the password
// reads the running command's output; true when something changed (redraw)
bool poll();

} // namespace upd
