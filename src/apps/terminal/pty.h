// SphereOS Terminal: a program on a pseudo-terminal (forkpty).
#pragma once

#include <string>
#include <sys/types.h>
#include <vector>

namespace term {

class Pty {
public:
    Pty() = default;
    Pty(const Pty&) = delete;
    Pty& operator=(const Pty&) = delete;
    ~Pty();

    // starts argv[0] (looked up on PATH) in `cwd` on a new PTY of cols x rows; argv0 is what the
    // program sees as its name ("-zsh" for a login shell). false with *error set if it can't.
    bool spawn(const std::vector<std::string>& argv, const std::string& argv0, const std::string& cwd, int cols, int rows,
               std::string* error);
    int fd() const { return fd_; }
    pid_t pid() const { return pid_; }

    // what the program wrote: > 0 bytes, 0 nothing now, -1 the PTY closed (it exited)
    ssize_t read(char* buf, size_t n);
    // to the program; what doesn't fit now waits for flush()
    void write(const std::string& s);
    void flush();
    bool pending() const { return !out_.empty(); }
    void resize(int cols, int rows, int pxW, int pxH);

    // it ended: true once, with its exit status
    bool reap(int* status);
    bool exited() const { return exited_; }
    void hangup();   // SIGHUP to its process group, then the PTY closes

    // the program in the foreground now (the shell, or what it runs): its name and directory
    std::string foregroundName() const;
    std::string foregroundCwd() const;
    bool busy() const;   // something other than the shell runs in the foreground

private:
    int fd_ = -1;
    pid_t pid_ = -1;
    bool exited_ = false;
    std::string out_;
};

// the user's login shell (SHELL, or the password database, or /bin/sh)
std::string userShell();
// the shells installed (bash, zsh, fish... from /etc/shells and PATH), the user's first
std::vector<std::string> installedShells();
// a command on PATH (and the usual per-user bin directories): its full path, or ""
std::string findOnPath(const std::string& cmd);

} // namespace term
