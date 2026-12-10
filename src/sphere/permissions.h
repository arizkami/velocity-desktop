#pragma once
// What the user allowed outside xdg-desktop-portal's own store: disks (USB sticks, SD cards)
// that may be mounted without asking again. ~/.config/sphereos/permissions.conf, one line each:
//   disk <TAB> <id> <TAB> allow|deny <TAB> <label>
// The shell asks and writes; System Settings ▸ Privacy & Security lists and forgets.
#include <string>
#include <vector>

namespace sphere::perms {

struct Entry {
    std::string kind, id, label;   // "disk", the volume's UUID (or device), "SanDisk Ultra"
    bool allow = false;
};

std::string path();
std::vector<Entry> load();
void save(const std::vector<Entry>& all);
// "" = never decided, else "allow" / "deny"
std::string lookup(const std::string& kind, const std::string& id);
void remember(const std::string& kind, const std::string& id, bool allow, const std::string& label);
void forget(const std::string& kind, const std::string& id);

} // namespace sphere::perms
