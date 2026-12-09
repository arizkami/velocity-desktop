#pragma once
// Shell <-> app messages over a Unix socket in $XDG_RUNTIME_DIR. One message
// per line, fields separated by tabs ('\t', '\n' and '\\' are escaped).
//
// app -> shell                          shell -> app
//   hello  <appId> <name> <pid>           action <id>        menu item chosen
//   focus  0|1                            activate <token>   raise yourself
//   title  <text>                         hide | quit
//   menus  <title> <item>... (see app.cpp) settings          settings.conf changed
//   notify <title> <body> <iconFile>
//   open   <appId> [arg]                  (shell launches it)
//   settings                              (I changed settings.conf)
#include <functional>
#include <string>
#include <vector>

namespace sphere {

using Msg = std::vector<std::string>;

std::string ipcPath();
std::string ipcEncode(const Msg& m);
Msg ipcDecode(const std::string& line);

class IpcConn {
public:
    IpcConn() = default;
    explicit IpcConn(int fd) : fd_(fd) {}
    ~IpcConn() { close(); }
    IpcConn(const IpcConn&) = delete;
    IpcConn& operator=(const IpcConn&) = delete;

    bool connect(const std::string& path);
    bool connected() const { return fd_ >= 0; }
    int fd() const { return fd_; }
    void send(const Msg& m);
    // Reads what is available; calls `cb` per complete message. Returns
    // false when the peer went away (the connection is then closed).
    bool read(const std::function<void(const Msg&)>& cb);
    void close();

private:
    int fd_ = -1;
    std::string in_;
};

class IpcServer {
public:
    ~IpcServer();
    bool listen(const std::string& path);
    int fd() const { return fd_; }
    int accept();   // -1 if none pending

private:
    int fd_ = -1;
    std::string path_;
};

} // namespace sphere
