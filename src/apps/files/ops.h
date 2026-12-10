#pragma once
// What Finder does to files: open, trash / put back, new folder, rename, copy and move
// (in the background), and a clipboard shared by every Finder window.
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace files {

// ---- names
std::string baseName(const std::string& path);
std::string parentOf(const std::string& path);
std::string join(const std::string& dir, const std::string& name);
// a name not taken in dir: "untitled folder", "untitled folder 2"... With copy, "x copy.txt", "x copy 2.txt"
std::string freeName(const std::string& dir, const std::string& name, bool copy);
// the Mac rule for a new name: not empty, no '/', not "." / ".."
std::string checkName(const std::string& name);   // "" if fine, else why not

// ---- simple operations (return "" or the error)
std::string makeFolder(const std::string& dir, std::string* made);
std::string renameTo(const std::string& path, const std::string& newName, std::string* newPath);
std::string trash(const std::vector<std::string>& paths);
std::string trashFiles();                   // ~/.local/share/Trash/files
bool inTrash(const std::string& path);
std::string trashOrigin(const std::string& trashed);   // where it came from, "" if unknown
std::string putBack(const std::string& trashed);
std::string emptyTrash();
size_t trashCount();

// ---- opening (token: xdg-activation, so the app may take focus)
std::string contentType(const std::string& path, bool dir);
std::string kindName(const std::string& contentType);   // "PNG image", "Folder"
std::string open(const std::string& path, const std::string& token);
struct Opener { std::string id, name; bool isDefault = false; };
std::vector<Opener> openers(const std::string& path);   // apps that can open it, default first
std::string openWith(const std::string& path, const std::string& appId, const std::string& token);
std::string iconFile(const std::string& contentType);  // the icon theme's file for it, "" if none

// ---- copy / move in the background
struct Transfer {
    bool move = false;
    std::atomic<bool> done{false};
    std::atomic<int> finished{0};   // items
    int count = 0;
    std::mutex m;
    std::string error;                       // first failure
    std::vector<std::string> created;        // the new paths (selected when it ends)
    std::string dest;
};
// Copies (or moves) into dir. Dropping into the folder an item already lives in duplicates it on copy.
std::shared_ptr<Transfer> transfer(const std::vector<std::string>& paths, const std::string& dir, bool move);

// ---- clipboard (a file in $XDG_RUNTIME_DIR, shared by all Finder windows)
void clipSet(const std::vector<std::string>& paths, bool cut);
bool clipGet(std::vector<std::string>& paths, bool& cut);
void clipClear();

} // namespace files
