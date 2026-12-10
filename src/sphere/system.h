#pragma once
// What System Settings and Control Center read and change on the real
// machine, through the standard Linux services:
//   Wi-Fi, network       NetworkManager (D-Bus)
//   Bluetooth            BlueZ (D-Bus)
//   Battery, power mode  UPower, power-profiles-daemon (D-Bus)
//   Brightness           sysfs backlight, written through logind SetBrightness
//   Displays             Mutter DisplayConfig (read), GNOME night light
//   Sound                PulseAudio protocol (PipeWire's pipewire-pulse); the outputs the hardware
//                        has come from ALSA (cards, PCMs, jacks, the monitor's name from its ELD)
//   Date & time, locale, hostname   systemd timedated / localed / hostnamed
//   Users                AccountsService
//   Appearance, keyboard, mouse, trackpad, lock screen, privacy...
//                        GSettings (org.gnome.desktop.*), the desktop-wide
//                        settings store every GNOME-compatible compositor reads
//   Login items          XDG autostart (~/.config/autostart)
//   Printers             CUPS (lpstat)
// Reads come from a cache filled by refresh() (the UI is redrawn every frame
// and must not hit D-Bus each time); changes are sent at once and refresh
// the cache. Slow operations (joining a network, pairing) are asynchronous:
// their callbacks run from pump(), which the app calls every tick.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace sphere::sys {

using Done = std::function<void(bool ok, const std::string& error)>;

void pump();                 // run pending async callbacks
void refresh();              // re-read everything into the cache
void refreshAudio();         // just the sound state (cheap, for sliders)
// one area each (refresh() = all of them)
void refreshNetwork();
void refreshBluetooth();
void refreshPower();
void refreshMachine();
// just what the menu bar and Control Center show (Wi-Fi on + SSID, Bluetooth
// on, volume): a handful of quick D-Bus reads, fine to call every few seconds
void refreshStatus();

// ---------------------------------------------------------------- Wi-Fi
struct WifiNet { std::string ssid; int strength = 0; bool secure = false, known = false, active = false; };
struct Wifi {
    bool present = false, enabled = false, connecting = false;
    std::string current, device;   // SSID, interface
    std::vector<WifiNet> nets;     // strongest first, one entry per SSID
};
const Wifi& wifi();
// the three-tier Wi-Fi symbol for a signal strength (0-100): wifi.1, wifi.2, wifi (full)
inline const char* wifiSymbol(int strength) { return strength >= 67 ? "wifi" : strength >= 34 ? "wifi.2" : "wifi.1"; }
void setWifiEnabled(bool on);
void wifiScan();
// known network: activates its profile; else creates one (password for WPA)
void wifiConnect(const std::string& ssid, const std::string& password, Done done);
void wifiDisconnect();
void wifiForget(const std::string& ssid);

// -------------------------------------------------------------- network
struct NetDev {
    std::string iface, kind, state, ip4, mac, connection;
    bool connected = false;
};
const std::vector<NetDev>& netDevices();
bool networkingEnabled();
void setNetworkingEnabled(bool on);

// ------------------------------------------------------------ Bluetooth
struct BtDev {
    std::string path, name, icon, address;
    bool paired = false, connected = false, busy = false;
    int battery = -1;
};
struct Bluetooth {
    bool present = false, powered = false, discovering = false;
    std::string alias;
    std::vector<BtDev> devices;    // paired first
};
const Bluetooth& bluetooth();
void setBluetoothPowered(bool on);
void setBluetoothDiscovering(bool on);
void btConnect(const std::string& path, bool connect, Done done);
void btPair(const std::string& path, Done done);
void btRemove(const std::string& path);

// ---------------------------------------------------------------- power
struct Power {
    bool hasBattery = false, charging = false, onAC = true, full = false;
    float percent = 0, health = -1;        // health = capacity %, -1 unknown
    int64_t secondsLeft = 0;               // to empty (discharging) or to full
    int cycles = -1;
    std::string profile;                   // power-saver | balanced | performance
    std::vector<std::string> profiles;
};
const Power& power();
void setPowerProfile(const std::string& p);

// ------------------------------------------------------------- displays
bool hasBacklight();
float brightness();                        // 0..1, -1 without a backlight
void setBrightness(float v);               // via logind (no root needed)
struct DisplayMode {
    std::string id;                        // Mutter mode id, e.g. "2880x1800@120.001"
    int width = 0, height = 0;
    double refresh = 0, preferredScale = 1;
    std::vector<double> scales;            // supported by this mode
    bool current = false, preferred = false, variable = false;   // variable = VRR
};
struct Monitor {
    std::string connector, vendor, product, serial, mode;
    int width = 0, height = 0;             // current mode
    double refresh = 0, scale = 1;
    int x = 0, y = 0;
    unsigned transform = 0;                // 0 normal, 1 90°, 2 180°, 3 270° (counter-clockwise)
    bool builtin = false, primary = false, active = false;
    std::vector<DisplayMode> modes;
};
const std::vector<Monitor>& monitors();
void refreshMonitors();
// Changing monitors goes through Mutter (org.gnome.Mutter.DisplayConfig).
// Mutter, or the SphereOS session (Weston), where changes are saved and apply at the next login.
bool canConfigureDisplays();
bool displaysApplyAtLogin();   // SphereOS on Weston: saved, used at the next login
bool displaysLive();           // SphereOS on labwc: applied right away (sphere-displays)
struct DisplayChange {
    std::string connector;
    std::string mode;                      // "" = keep
    double scale = 0;                      // 0 = keep (snapped to a supported scale)
    int transform = -1;                    // -1 = keep
    bool makePrimary = false;
};
// verify = ask Mutter whether it would work without applying anything.
// Otherwise the change is applied persistently; GNOME Shell then asks the
// user to keep it and reverts by itself after 20 s.
bool applyDisplay(const DisplayChange& c, bool verify, std::string* error = nullptr);

// ---------------------------------------------------------------- sound
struct AudioDev {
    std::string name, description;
    bool isDefault = false;
    int alsaCard = -1, alsaDevice = -1;    // the ALSA PCM it plays on, when it is one
    std::string alsaPath;                  // or the PCM it was opened with ("hw:CARD=x,DEV=3")
};
// A playback device as ALSA sees it: every card's PCMs (speakers / headphones, each HDMI and
// DisplayPort output, USB interfaces), whether or not the sound server has opened it.
// The same for capture (Audio::alsaIn): the built-in microphones (DMIC), the mic / headset jack,
// USB interfaces; there `sink` is the sound server's source.
struct AlsaOutput {
    int card = -1, device = -1;
    std::string pcm;                       // "hw:CARD=sofhdadsp,DEV=3"
    std::string name;                      // "Speakers", "Headphones", "HDMI 1", "Scarlett 2i2 USB"
    std::string detail;                    // the monitor on an HDMI port ("DELL U2720Q"), the card
    enum Kind { Speaker, Headphones, Hdmi, Usb, Other, BuiltInMic, MicJack } kind = Other;
    bool capture = false;                  // an input (Audio::alsaIn)
    bool plugged = true;                   // something is connected (HDMI: a monitor with audio; the mic jack)
    std::string sink;                      // the sound server's sink for it, "" = not opened
    bool active = false;                   // the default output plays on it
};
struct Audio {
    bool ok = false;
    float volume = 0, inputVolume = 0;     // default sink / source, 0..1 (1 = 100 %)
    bool muted = false, inputMuted = false;
    std::vector<AudioDev> outputs, inputs;
    std::vector<AlsaOutput> alsa;          // read even without a sound server
    std::vector<AlsaOutput> alsaIn;        // the same for inputs
};
using AlsaInput = AlsaOutput;
const Audio& audio();
void setVolume(float v);
void setMuted(bool m);
void setInputVolume(float v);
void setInputMuted(bool m);
void setDefaultOutput(const std::string& name);
// Play on this ALSA output: its sink if the sound server has one, else the server opens the PCM
// (module-alsa-sink, "sphere_alsa_<card>_<dev>"), which becomes the default; the outputs opened
// that way for earlier picks are closed again (so a DAW can have the device)
bool setAlsaOutput(const AlsaOutput& o, std::string* error = nullptr);
// the output to come back to after the sound server restarted ("" = none): reopened when it is
// not open and the default output is the server's dummy one
void restoreAlsaOutput(const std::string& pcm);
// the card's hardware controls on the way to `o` to 0 dB and on (done by refreshAudio for the ALSA
// outputs SphereOS opened itself); the dB gained. dry: print what it would do, change nothing
float alsaHardwareGain(const AlsaOutput& o, bool dry);
void setDefaultInput(const std::string& name);
// Record from this ALSA input: its source if the server has one, else the server opens the PCM
// (module-alsa-source, "sphere_alsa_in_<card>_<dev>"), which becomes the default input; the
// inputs opened that way for earlier picks are closed again
bool setAlsaInput(const AlsaInput& i, std::string* error = nullptr);
// like restoreAlsaOutput, for the input picked last
void restoreAlsaInput(const std::string& pcm);

// ------------------------------------------------- date, locale, machine
struct Machine {
    std::string hostname, prettyName, chassis, os, vendor, model, kernel;
    std::string timezone, locale, keymap;
    bool ntp = false, canNtp = false;
};
const Machine& machine();
void setNtp(bool on);
void setTimezone(const std::string& tz);
std::vector<std::string> timezones();
void setHostname(const std::string& name, Done done);   // asks polkit

// ---------------------------------------------------------------- users
struct User {
    std::string login, name, icon;
    bool admin = false, current = false;
    uint64_t uid = 0;
};
const std::vector<User>& users();

// -------------------------------------------------------------- storage
struct Volume { std::string mount, device, fs; uint64_t total = 0, free = 0; };
const std::vector<Volume>& volumes();

// ---------------------------------------------------------- login items
struct LoginItem { std::string id, name, exec; bool enabled = true; };
const std::vector<LoginItem>& loginItems();
void setLoginItemEnabled(const std::string& id, bool on);

// ------------------------------------------------------------- printers
struct Printer { std::string name, state; bool isDefault = false; };
const std::vector<Printer>& printers();
void setDefaultPrinter(const std::string& name);

// ------------------------------------------------- notifications, input
// apps that have sent notifications (GNOME's per-app list) and their switch
std::vector<std::string> notificationApps();
std::string appDisplayName(const std::string& id);   // from its .desktop file
bool notificationsEnabled(const std::string& app);
void setNotificationsEnabled(const std::string& app, bool on);
// keyboard layouts, e.g. {"xkb","us"}, {"xkb","th"}
std::vector<std::pair<std::string, std::string>> inputSources();

// ------------------------------------------------------------ wallpaper
// the desktop-wide picture (org.gnome.desktop.background, light and dark)
void setWallpaper(const std::string& path);
// pictures to offer: SphereOS's own (share/sphereos/wallpapers, CC-licensed), ~/Pictures/Wallpapers (all),
// ~/Pictures (top level), a local wallpapers/, /usr/share/backgrounds
std::vector<std::string> wallpaperChoices();
bool isPicture(const std::string& path);   // by extension: jpg jpeg png webp bmp gif tif tiff avif heic

// The desktop's file chooser (xdg-desktop-portal FileChooser.OpenFile). `done` runs from pump() with the
// chosen local paths (empty when cancelled); false if there is no portal. mimeTypes: e.g. {"image/*"}.
bool pickFiles(const std::string& title, const std::vector<std::string>& mimeTypes, const std::string& folder,
               bool multiple, std::function<void(std::vector<std::string>)> done);

// ------------------------------------------------------------ GSettings
// Missing schemas/keys read as `def` and ignore writes (not every desktop
// ships every schema).
bool gsHas(const char* schema, const char* key);
bool gsBool(const char* schema, const char* key, bool def = false);
void gsSetBool(const char* schema, const char* key, bool v);
int gsInt(const char* schema, const char* key, int def = 0);          // i or u
void gsSetInt(const char* schema, const char* key, int v);
double gsDouble(const char* schema, const char* key, double def = 0);
void gsSetDouble(const char* schema, const char* key, double v);
std::string gsString(const char* schema, const char* key, const std::string& def = "");  // s or enum
void gsSetString(const char* schema, const char* key, const std::string& v);
std::vector<std::string> gsChoices(const char* schema, const char* key);    // enum values

// -------------------------------------------------------------- session
enum class SessionAction { Sleep, Restart, ShutDown, LogOut, Lock };
// GNOME's session manager (org.gnome.SessionManager) asks for confirmation
// itself for Restart / Shut Down / Log Out; without it the request goes
// straight to logind, so callers confirm first.
bool hasSessionManager();
void sessionAction(SessionAction a, Done done = nullptr);

// ----------------------------------------------------------------- trash
size_t trashCount();
size_t emptyTrash();            // returns how many items were removed

}  // namespace sphere::sys
