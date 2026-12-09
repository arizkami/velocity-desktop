#pragma once
#include <string>

namespace sysinfo {
std::string cpuModel();
std::string memoryTotal();
std::string kernel();
std::string hostname();
std::string username();
std::string homeDir();
int batteryPercent();
bool batteryCharging();          // -1 when there is no battery
std::string runCommand(const std::string& cwd, const std::string& cmd, int timeoutSec = 3);
}
