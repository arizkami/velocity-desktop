#pragma once
// The installed applications, as Launchpad shows them: every .desktop entry
// that wants to be shown (XDG data dirs, Flatpak and Snap exports included)
// plus SphereOS's own apps, with a resolved icon file and a category taken
// from the entry's Categories= key.
#include <string>
#include <vector>

namespace sphere::apps {

enum Category { Productivity = 1, Creativity, Utilities, Developer, Entertainment, Social, Games, Other, CategoryCount };
const char* categoryName(int c);   // English: show it with tr()

struct App {
    std::string id;          // desktop id ("org.gnome.Nautilus.desktop") or "sphere:<appId>"
    std::string name, generic, comment;            // English (the entry's untranslated keys)
    std::string nameTh, genericTh, commentTh;      // Name[th] & co., "" if the entry has none
    // what to show, in the user-interface language (sphere/i18n.h); sort and match on `name`
    const std::string& displayName() const;
    const std::string& displayGeneric() const;
    const std::string& displayComment() const;
    std::string iconPath;    // resolved file ("" = none found)
    std::string themeFile;   // SphereOS icon theme file ("Firefox"), "" = use iconPath
    std::string search;      // lower-case name, generic name, keywords, executable
    std::string exec;        // the executable's file name ("firefox", "sphere-files"), "" if unknown
    int category = Other;
    bool sphere = false;     // one of our own processes (sphereAppId)
    std::string sphereAppId;
};

// Scans on first use; rescan() reads the directories again (an app was
// installed or removed). Cheap enough to run on the UI thread (~10-30 ms).
const std::vector<App>& all();
void rescan();
bool changedOnDisk();        // any applications/ directory newer than the last scan

// Starts a desktop entry. `token` is an xdg-activation token for focus.
bool launch(const App& a, const std::string& token, std::string* error = nullptr);

// An icon name ("org.gnome.Nautilus", "dialog-information") as a file in the
// current icon theme, "" if none.
std::string findIcon(const std::string& name);

// Opens a file/URI in its default application.
bool openUri(const std::string& uri, const std::string& token);

// The most recently opened ids (newest first), kept in ~/.config/sphereos/recent-apps.
std::vector<std::string> recent();
void noteLaunched(const std::string& id);

} // namespace sphere::apps
