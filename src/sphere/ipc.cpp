#include "sphere/ipc.h"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace sphere {

std::string ipcPath() {
    const char* rt = getenv("XDG_RUNTIME_DIR");
    const char* wd = getenv("WAYLAND_DISPLAY");
    return std::string(rt ? rt : "/tmp") + "/sphere-shell-" + (wd ? wd : "wayland-0") + ".sock";
}

std::string ipcEncode(const Msg& m) {
    std::string out;
    for (size_t i = 0; i < m.size(); i++) {
        if (i) out += '\t';
        for (char c : m[i]) {
            if (c == '\\') out += "\\\\";
            else if (c == '\t') out += "\\t";
            else if (c == '\n') out += "\\n";
            else out += c;
        }
    }
    out += '\n';
    return out;
}

Msg ipcDecode(const std::string& line) {
    Msg m(1);
    for (size_t i = 0; i < line.size(); i++) {
        char c = line[i];
        if (c == '\t') { m.emplace_back(); continue; }
        if (c == '\\' && i + 1 < line.size()) {
            char n = line[++i];
            m.back() += n == 't' ? '\t' : n == 'n' ? '\n' : n;
            continue;
        }
        m.back() += c;
    }
    return m;
}

static bool fillAddr(sockaddr_un& a, const std::string& path) {
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return false;
    memcpy(a.sun_path, path.c_str(), path.size() + 1);
    return true;
}

bool IpcConn::connect(const std::string& path) {
    close();
    sockaddr_un a;
    if (!fillAddr(a, path)) return false;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    if (::connect(fd, (sockaddr*)&a, sizeof a) != 0) {
        ::close(fd);
        return false;
    }
    fd_ = fd;
    return true;
}

void IpcConn::send(const Msg& m) {
    if (fd_ < 0) return;
    std::string s = ipcEncode(m);
    size_t off = 0;
    while (off < s.size()) {
        ssize_t n = ::send(fd_, s.data() + off, s.size() - off, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(); return; }
        off += (size_t)n;
    }
}

bool IpcConn::read(const std::function<void(const Msg&)>& cb) {
    if (fd_ < 0) return false;
    char buf[8192];
    ssize_t n = ::recv(fd_, buf, sizeof buf, MSG_DONTWAIT);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
        close();
        return false;
    }
    if (n > 0) in_.append(buf, (size_t)n);
    size_t pos;
    while ((pos = in_.find('\n')) != std::string::npos) {
        std::string line = in_.substr(0, pos);
        in_.erase(0, pos + 1);
        if (!line.empty()) cb(ipcDecode(line));
    }
    return true;
}

void IpcConn::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    in_.clear();
}

IpcServer::~IpcServer() {
    if (fd_ >= 0) {
        ::close(fd_);
        unlink(path_.c_str());
    }
}

bool IpcServer::listen(const std::string& path) {
    sockaddr_un a;
    if (!fillAddr(a, path)) return false;
    // a stale socket from a crashed shell: replace it, but not a live one
    IpcConn probe;
    if (probe.connect(path)) return false;
    unlink(path.c_str());
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return false;
    if (bind(fd, (sockaddr*)&a, sizeof a) != 0 || ::listen(fd, 16) != 0) {
        ::close(fd);
        return false;
    }
    fd_ = fd;
    path_ = path;
    return true;
}

int IpcServer::accept() {
    if (fd_ < 0) return -1;
    return accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC);
}

} // namespace sphere
