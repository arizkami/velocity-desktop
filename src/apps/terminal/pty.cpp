// SphereOS Terminal: a program on a pseudo-terminal (see pty.h).
#include "pty.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <pty.h>
#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

namespace term {

Pty::~Pty() { hangup(); }

bool Pty::spawn(const std::vector<std::string>& argv, const std::string& argv0, const std::string& cwd, int cols, int rows,
                std::string* error) {
    if (argv.empty()) {
        if (error) *error = "nothing to run";   // English: main.cpp's spawnError() translates these two
        return false;
    }
    std::string prog = argv[0].find('/') == std::string::npos ? findOnPath(argv[0]) : argv[0];
    if (prog.empty() || access(prog.c_str(), X_OK) != 0) {
        if (error) *error = argv[0] + ": command not found";
        return false;
    }
    winsize ws{};
    ws.ws_col = (unsigned short)cols;
    ws.ws_row = (unsigned short)rows;
    termios tio{};
    // a sane line discipline: UTF-8 input, erase = DEL (what Backspace sends)
    cfmakeraw(&tio);
    tio.c_iflag = ICRNL | IXON | IUTF8 | BRKINT;
    tio.c_oflag = OPOST | ONLCR;
    tio.c_cflag = CS8 | CREAD;
    tio.c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | IEXTEN | ECHOCTL | ECHOKE;
    tio.c_cc[VINTR] = 0x03;
    tio.c_cc[VQUIT] = 0x1c;
    tio.c_cc[VERASE] = 0x7f;
    tio.c_cc[VKILL] = 0x15;
    tio.c_cc[VEOF] = 0x04;
    tio.c_cc[VSTART] = 0x11;
    tio.c_cc[VSTOP] = 0x13;
    tio.c_cc[VSUSP] = 0x1a;
    tio.c_cc[VWERASE] = 0x17;
    tio.c_cc[VLNEXT] = 0x16;
    tio.c_cc[VREPRINT] = 0x12;
    tio.c_cc[VMIN] = 1;
    tio.c_cc[VTIME] = 0;
    cfsetispeed(&tio, B38400);
    cfsetospeed(&tio, B38400);

    int master = -1;
    pid_t pid = forkpty(&master, nullptr, &tio, &ws);
    if (pid < 0) {
        if (error) *error = std::string("forkpty: ") + strerror(errno);
        return false;
    }
    if (pid == 0) {
        // the child: the new session's leader, on the PTY
        if (!cwd.empty() && chdir(cwd.c_str()) != 0) {
            if (const char* h = getenv("HOME")) (void)!chdir(h);
        }
        setenv("TERM", "xterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);
        setenv("TERM_PROGRAM", "SphereTerminal", 1);
        setenv("TERM_PROGRAM_VERSION", "2.0", 1);
        if (!cwd.empty()) setenv("PWD", cwd.c_str(), 1);
        unsetenv("COLUMNS");
        unsetenv("LINES");
        unsetenv("SPHERE_TEST");
        const char* lang = getenv("LANG");
        if (!lang || !*lang || !strstr(lang, "UTF-8")) setenv("LANG", "C.UTF-8", 1);
        // signals back to their defaults (the app may ignore some)
        for (int s : {SIGCHLD, SIGINT, SIGQUIT, SIGTERM, SIGHUP, SIGPIPE, SIGTSTP, SIGTTIN, SIGTTOU})
            signal(s, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        std::vector<char*> args;
        args.push_back(const_cast<char*>(argv0.empty() ? argv[0].c_str() : argv0.c_str()));
        for (size_t i = 1; i < argv.size(); i++) args.push_back(const_cast<char*>(argv[i].c_str()));
        args.push_back(nullptr);
        execv(prog.c_str(), args.data());
        fprintf(stderr, "%s: %s\r\n", argv[0].c_str(), strerror(errno));
        _exit(127);
    }
    fd_ = master;
    pid_ = pid;
    fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL) | O_NONBLOCK);
    fcntl(fd_, F_SETFD, FD_CLOEXEC);
    return true;
}

ssize_t Pty::read(char* buf, size_t n) {
    if (fd_ < 0) return -1;
    ssize_t r = ::read(fd_, buf, n);
    if (r > 0) return r;
    if (r < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
    return -1;   // EIO: the other side is gone
}

void Pty::write(const std::string& s) {
    if (fd_ < 0 || s.empty()) return;
    out_ += s;
    flush();
}

void Pty::flush() {
    while (fd_ >= 0 && !out_.empty()) {
        ssize_t w = ::write(fd_, out_.data(), std::min<size_t>(out_.size(), 4096));
        if (w > 0) {
            out_.erase(0, (size_t)w);
            continue;
        }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && errno == EAGAIN) {
            // the program isn't reading: wait a little, the rest goes on the next flush
            pollfd p{fd_, POLLOUT, 0};
            if (poll(&p, 1, 20) > 0) continue;
            return;
        }
        out_.clear();   // closed
        return;
    }
}

void Pty::resize(int cols, int rows, int pxW, int pxH) {
    if (fd_ < 0) return;
    winsize ws{};
    ws.ws_col = (unsigned short)std::max(1, cols);
    ws.ws_row = (unsigned short)std::max(1, rows);
    ws.ws_xpixel = (unsigned short)std::max(0, pxW);
    ws.ws_ypixel = (unsigned short)std::max(0, pxH);
    ioctl(fd_, TIOCSWINSZ, &ws);
}

bool Pty::reap(int* status) {
    if (pid_ <= 0 || exited_) return false;
    int st = 0;
    pid_t r = waitpid(pid_, &st, WNOHANG);
    if (r != pid_) return false;
    exited_ = true;
    if (status) *status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    return true;
}

void Pty::hangup() {
    if (pid_ > 0 && !exited_) {
        kill(-pid_, SIGHUP);   // the session's process group
        kill(pid_, SIGHUP);
        int st;
        if (waitpid(pid_, &st, WNOHANG) == pid_) exited_ = true;
    }
    if (fd_ >= 0) {
        close(fd_);
        fd_ = -1;
    }
}

static std::string readFile(const std::string& path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

std::string Pty::foregroundName() const {
    if (fd_ < 0) return "";
    pid_t pg = tcgetpgrp(fd_);
    if (pg <= 0) pg = pid_;
    return readFile("/proc/" + std::to_string(pg) + "/comm");
}

std::string Pty::foregroundCwd() const {
    if (fd_ < 0) return "";
    pid_t pg = tcgetpgrp(fd_);
    if (pg <= 0) pg = pid_;
    char buf[4096];
    ssize_t n = readlink(("/proc/" + std::to_string(pg) + "/cwd").c_str(), buf, sizeof buf - 1);
    if (n <= 0) n = readlink(("/proc/" + std::to_string(pid_) + "/cwd").c_str(), buf, sizeof buf - 1);
    return n > 0 ? std::string(buf, n) : "";
}

bool Pty::busy() const {
    if (fd_ < 0 || exited_) return false;
    pid_t pg = tcgetpgrp(fd_);
    return pg > 0 && pg != pid_;
}

// ------------------------------------------------------------------ shells

std::string userShell() {
    if (const char* s = getenv("SHELL"); s && *s && access(s, X_OK) == 0) return s;
    if (passwd* pw = getpwuid(getuid()); pw && pw->pw_shell && access(pw->pw_shell, X_OK) == 0) return pw->pw_shell;
    return "/bin/sh";
}

std::string findOnPath(const std::string& cmd) {
    if (cmd.empty()) return "";
    if (cmd.find('/') != std::string::npos) return access(cmd.c_str(), X_OK) == 0 ? cmd : "";
    std::vector<std::string> dirs;
    const char* path = getenv("PATH");
    std::string p = path ? path : "/usr/local/bin:/usr/bin:/bin";
    size_t pos = 0;
    while (pos <= p.size()) {
        size_t c = p.find(':', pos);
        if (c == std::string::npos) c = p.size();
        if (c > pos) dirs.push_back(p.substr(pos, c - pos));
        pos = c + 1;
    }
    // where per-user installers put things (agents: npm, bun, cargo, pipx...), even when the
    // desktop session's PATH doesn't have them
    if (const char* h = getenv("HOME")) {
        std::string home = h;
        for (const char* d : {"/.local/bin", "/.npm-global/bin", "/.bun/bin", "/.cargo/bin", "/.deno/bin", "/go/bin",
                              "/.opencode/bin", "/.claude/local"})
            dirs.push_back(home + d);
    }
    for (auto& d : dirs) {
        std::string f = d + "/" + cmd;
        struct stat st;
        if (stat(f.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(f.c_str(), X_OK) == 0) return f;
    }
    return "";
}

std::vector<std::string> installedShells() {
    std::vector<std::string> out;
    auto add = [&](const std::string& s) {
        if (s.empty() || access(s.c_str(), X_OK) != 0) return;
        std::string name = s.substr(s.rfind('/') + 1);
        for (auto& o : out)
            if (o.substr(o.rfind('/') + 1) == name) return;   // one of each (/bin/bash and /usr/bin/bash)
        out.push_back(s);
    };
    add(userShell());
    for (const char* n : {"bash", "zsh", "fish", "nu", "elvish", "xonsh", "pwsh", "sh"}) {
        std::string f = findOnPath(n);
        if (!f.empty() && (std::string(n) != "sh" || out.empty())) add(f);
    }
    return out;
}

} // namespace term
