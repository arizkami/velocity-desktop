// System Settings ▸ Privacy & Security: what apps were allowed through xdg-desktop-portal (the
// camera, microphone, location, screenshots, running in the background...). The portal keeps the
// answers to its "Allow … ?" dialogs in its permission store (org.freedesktop.impl.portal.PermissionStore,
// xdg-permission-store); this reads them (at most every 2 s: pages are built every frame) and
// changes them.
#pragma once

#include <string>
#include <vector>

namespace appaccess {

struct Kind {
    const char *table, *id, *label, *symbol;   // "devices", "camera", "Camera", "camera.fill" (label: English, tr() it to show)
};
const std::vector<Kind>& kinds();

struct Grant {
    std::string table, id, app;            // "devices", "camera", "org.mozilla.firefox"
    std::vector<std::string> value;        // as stored: ["yes"], ["no"], ["EXACT", "1733..."]
    bool allowed() const;
};

const std::vector<Grant>& grants();        // cached
std::vector<Grant> grantsFor(const Kind& k);
void set(const Grant& g, bool allow);
void remove(const Grant& g);               // ask again next time
std::string error();                       // why the store couldn't be read ("" = fine)

} // namespace appaccess
