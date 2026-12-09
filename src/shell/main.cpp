// sphere-shell - the SphereOS desktop shell (menu bar, dock, Control
// Center, notifications, wallpaper). Apps run as their own processes.
#include "shell/shell.h"

int main(int argc, char** argv) {
    shell::Shell s;
    return s.run(argc, argv);
}
