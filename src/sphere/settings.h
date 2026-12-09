#pragma once
// Desktop settings shared by the shell and System Settings:
// ~/.config/sphereos/settings.conf, "key = value" lines.
#include <map>
#include <string>

namespace sphere {

class Settings {
public:
    void load();
    void save() const;
    static std::string path();

    float num(const std::string& key) const;
    bool flag(const std::string& key) const { return num(key) != 0; }
    void set(const std::string& key, float v);
    void setFlag(const std::string& key, bool v) { set(key, v ? 1.f : 0.f); }
    void toggle(const std::string& key) { setFlag(key, !flag(key)); }
    // text values (e.g. "wallpaper = /path/to/photo.jpg"); "" when unset
    std::string str(const std::string& key) const;
    void setStr(const std::string& key, const std::string& v);

private:
    std::map<std::string, float> v_;
    std::map<std::string, std::string> s_;
};

} // namespace sphere
