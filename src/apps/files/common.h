#pragma once
// Shared by Finder's windows (sphere-files): the browser, Quick Look and Get Info.
#include "sphere/app.h"

#include <cstdint>
#include <string>
#include <vector>

namespace finder {

const std::string kAppsPlace = "applications:";   // Applications: the installed apps, not a folder

struct FileEntry {
    std::string name, path, type;   // type: content type ("image/png", "inode/directory")
    bool dir = false;
    uintmax_t size = 0;
    long long mtime = 0;
    int app = -1;   // Applications: index into apps::all()
};
FileEntry entryFor(const std::string& path);   // one file, read from disk

std::string dateOf(long long t);                 // "Today at 11:12", "Dec 3, 2026 at 16:03"
std::string longDate(long long t);               // "Thursday, December 10, 2026 at 11:12"
std::string humanBytes(uintmax_t b);             // "443.6 KB"
std::string lower(std::string s);
std::string utf8(uint32_t c);
std::string tilde(const std::string& path);      // $HOME -> ~
bool isText(const FileEntry& e);                 // plain text / source code Quick Look can show

// One-line text field: the text, the caret and the selection.
struct TextEdit {
    std::string text;
    size_t caret = 0, anchor = 0;   // byte offsets; the selection is between them

    void set(const std::string& t, size_t selFrom, size_t selTo);
    size_t a() const { return caret < anchor ? caret : anchor; }
    size_t b() const { return caret < anchor ? anchor : caret; }
    size_t prev(size_t i) const;
    size_t next(size_t i) const;
    void replace(const std::string& s);
    bool key(const platform::InputEvent& e);   // true if it was an editing key
};

// A Finder window: knows how to draw a file's icon (theme folders, app icons, picture thumbnails,
// the icon theme's document icons).
class FinderApp : public sphere::App {
public:
    FinderApp(int w, int h);

protected:
    // big: icon view / previews (pictures show themselves); thumbs = false: never a thumbnail
    void drawIcon(const FileEntry& e, const Rect& f, bool big, bool thumbs = true);
    // draws the text field `t` in `f` (caret blinks from t0)
    void drawField(const TextEdit& t, const Rect& f, float size, int align, float t0, bool active);
};

int runQuickLook(int argc, char** argv);   // sphere-files --quicklook [--follow] PATH...
int runInfo(int argc, char** argv);        // sphere-files --info PATH
int runPortal(int argc, char** argv);      // sphere-files --portal: the xdg-desktop-portal FileChooser backend

} // namespace finder
