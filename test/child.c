#define _DEFAULT_SOURCE

#include "child.h"

#include "../src/driver.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

static size_t
describe_child(pid_t pid, char *out, size_t cap)
{
    size_t n = (size_t)snprintf(out, cap, "child %d is stuck:\n", (int)pid);
    static const char *const files[] = { "stat", "wchan", "syscall" };
    for (size_t k = 0; k < sizeof files / sizeof files[0] && n + 1 < cap; k++) {
        char path[64];
        snprintf(path, sizeof path, "/proc/%d/%s", (int)pid, files[k]);
        int fd = open(path, O_RDONLY);
        if (fd < 0) {
            continue;
        }
        n += (size_t)snprintf(out + n, cap - n, "%s: ", files[k]);
        ssize_t got = n + 1 < cap ? read(fd, out + n, cap - 1 - n) : 0;
        n += got > 0 ? (size_t)got : 0;
        n += n + 1 < cap ? (size_t)snprintf(out + n, cap - n, "\n") : 0;
        close(fd);
    }
    return n < cap ? n : cap - 1;
}

int
child_run(const char *dir, char **argv, ChildKind kind, char *out, size_t cap)
{
    int fds[2];
    if (pipe(fds) != 0) {
        return -1;
    }

    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        setrlimit(RLIMIT_CORE, &(struct rlimit){ 1, 1 });
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        close(fds[0]);
        close(fds[1]);
        if (dir && chdir(dir) != 0) {
            _exit(127);
        }
        if (kind != CHILD_PROGRAM) {
            sigaltstack(&(stack_t){ .ss_flags = SS_DISABLE, .ss_size = SIGSTKSZ }, NULL);
            int argc = 0;
            while (argv[argc]) {
                argc++;
            }
            int status = driver_run(stdout, stderr, argc, argv, kind == CHILD_LAST_DRIVER);
            fflush(NULL);
            _exit(status);
        }
        execv(argv[0], argv);
        _exit(127);
    }
    close(fds[1]);

    size_t n = 0;
    char rest[4096];
    for (;;) {
        struct pollfd ready = { fds[0], POLLIN, 0 };
        if (poll(&ready, 1, 8000) == 0) {
            n += describe_child(pid, out + n, cap - n);
            kill(pid, SIGKILL);
            break;
        }
        bool keep = n + 1 < cap;
        ssize_t got = read(fds[0], keep ? out + n : rest, keep ? cap - 1 - n : sizeof rest);
        if (got <= 0) {
            break;
        }
        n += keep ? (size_t)got : 0;
    }
    out[n] = '\0';
    close(fds[0]);

    int status = -1;
    waitpid(pid, &status, 0);
    return status;
}
