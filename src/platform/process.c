#define _GNU_SOURCE

#include "process.h"
#include "platform_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

static void close_fd_safe(int *fd)
{
    if (fd != NULL && *fd >= 0) {
        int f = *fd;
        *fd = -1;
        while (close(f) < 0 && errno == EINTR) {
            /* retry */
        }
    }
}

static bool set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static void child_close_extra_fds(int keep_fd)
{
#ifdef __linux__
    /* Prefer close_range() when available on modern Linux kernels. */
    if (keep_fd < 3) {
        if (close_range(3u, ~0u, 0u) == 0) {
            return;
        }
    } else {
        bool ok1 = (keep_fd == 3) || (close_range(3u, (unsigned int)(keep_fd - 1), 0u) == 0);
        bool ok2 = (close_range((unsigned int)(keep_fd + 1), ~0u, 0u) == 0);
        if (ok1 && ok2) {
            return;
        }
    }
#endif
    /* Fallback: iterate /proc/self/fd or sysconf(_SC_OPEN_MAX). */
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 0 || max_fd > 65536) {
        max_fd = 4096;
    }
    for (int fd = 3; fd < (int)max_fd; ++fd) {
        if (fd != keep_fd) {
            (void)close(fd);
        }
    }
}

bool tdc_process_spawn(const TdcProcessSpawnOpts *opts, TdcProcess *out_proc)
{
    if (opts == NULL || out_proc == NULL || opts->argv == NULL || opts->argv[0] == NULL) {
        return false;
    }

    memset(out_proc, 0, sizeof(*out_proc));
    out_proc->pid = -1;
    out_proc->stdin_fd = -1;
    out_proc->stdout_fd = -1;
    out_proc->stderr_fd = -1;

    int in_pipe[2]  = {-1, -1};
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    int exec_pipe[2] = {-1, -1};

    if (pipe2(exec_pipe, O_CLOEXEC) != 0) {
        return false;
    }
    if (opts->capture_stdin && pipe2(in_pipe, O_CLOEXEC) != 0) {
        goto fail;
    }
    if (opts->capture_stdout && pipe2(out_pipe, O_CLOEXEC) != 0) {
        goto fail;
    }
    if (opts->capture_stderr && pipe2(err_pipe, O_CLOEXEC) != 0) {
        goto fail;
    }

    pid_t parent_pid = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        goto fail;
    }

    if (pid == 0) {
        /* Child process: async-signal-safe operations only. */
        (void)setpgid(0, 0);
        (void)prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent_pid) {
            _exit(127);
        }

        /* Reset SIGPIPE to default in child. */
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = SIG_DFL;
        (void)sigaction(SIGPIPE, &sa, NULL);

        close_fd_safe(&exec_pipe[0]);

        if (opts->capture_stdin) {
            close_fd_safe(&in_pipe[1]);
            if (dup2(in_pipe[0], STDIN_FILENO) < 0) {
                int e = errno;
                (void)write(exec_pipe[1], &e, sizeof(e));
                _exit(127);
            }
            close_fd_safe(&in_pipe[0]);
        } else {
            int devnull = open("/dev/null", O_RDONLY);
            if (devnull >= 0) {
                (void)dup2(devnull, STDIN_FILENO);
                if (devnull > 2) {
                    (void)close(devnull);
                }
            }
        }

        if (opts->capture_stdout) {
            close_fd_safe(&out_pipe[0]);
            if (dup2(out_pipe[1], STDOUT_FILENO) < 0) {
                int e = errno;
                (void)write(exec_pipe[1], &e, sizeof(e));
                _exit(127);
            }
            close_fd_safe(&out_pipe[1]);
        } else {
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                (void)dup2(devnull, STDOUT_FILENO);
                if (devnull > 2) {
                    (void)close(devnull);
                }
            }
        }

        if (opts->capture_stderr) {
            close_fd_safe(&err_pipe[0]);
            if (dup2(err_pipe[1], STDERR_FILENO) < 0) {
                int e = errno;
                (void)write(exec_pipe[1], &e, sizeof(e));
                _exit(127);
            }
            close_fd_safe(&err_pipe[1]);
        } else {
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                (void)dup2(devnull, STDERR_FILENO);
                if (devnull > 2) {
                    (void)close(devnull);
                }
            }
        }

        /* Handle optional inherited fd (e.g. AF_UNIX export socket). */
        int keep_fd = -1;
        if (opts->inherit_fd >= 0) {
            int target = (opts->inherit_target >= 3) ? opts->inherit_target : opts->inherit_fd;
            /* Ensure exec_pipe[1] does not collide with target. */
            if (exec_pipe[1] == target) {
                int moved = fcntl(exec_pipe[1], F_DUPFD_CLOEXEC, target + 1);
                if (moved < 0) {
                    int e = errno;
                    (void)write(exec_pipe[1], &e, sizeof(e));
                    _exit(127);
                }
                (void)close(exec_pipe[1]);
                exec_pipe[1] = moved;
            }
            if (target != opts->inherit_fd) {
                if (dup2(opts->inherit_fd, target) < 0) {
                    int e = errno;
                    (void)write(exec_pipe[1], &e, sizeof(e));
                    _exit(127);
                }
            }
            int fdflags = fcntl(target, F_GETFD, 0);
            if (fdflags >= 0) {
                (void)fcntl(target, F_SETFD, fdflags & ~FD_CLOEXEC);
            }
            keep_fd = target;
        }

        /* Close all other fds except keep_fd and exec_pipe[1] (which is CLOEXEC). */
        int saved_exec_fd = exec_pipe[1];
        if (keep_fd < 3) {
            /* Keep saved_exec_fd open until execvp closes it via CLOEXEC. */
            child_close_extra_fds(saved_exec_fd);
        } else {
            long max_fd = sysconf(_SC_OPEN_MAX);
            if (max_fd < 0 || max_fd > 65536) {
                max_fd = 4096;
            }
            for (int fd = 3; fd < (int)max_fd; ++fd) {
                if (fd != keep_fd && fd != saved_exec_fd) {
                    (void)close(fd);
                }
            }
        }

        /* Apply optional KEY=VAL environment overrides in child before execvp. */
        if (opts->env_overrides != NULL) {
            for (size_t i = 0u; opts->env_overrides[i] != NULL; ++i) {
                const char *kv = opts->env_overrides[i];
                const char *eq = strchr(kv, '=');
                if (eq != NULL && eq > kv && (size_t)(eq - kv) < 128u) {
                    char key[128];
                    size_t klen = (size_t)(eq - kv);
                    memcpy(key, kv, klen);
                    key[klen] = '\0';
                    (void)setenv(key, eq + 1, 1);
                }
            }
        }

        /* POSIX execvp expects char *const *; cast away const safely. */
        char *const *mut_argv = (char *const *)(uintptr_t)opts->argv;
        execvp(opts->argv[0], mut_argv);

        int err = errno;
        (void)write(saved_exec_fd, &err, sizeof(err));
        _exit(127);
    }

    /* Parent process. */
    (void)setpgid(pid, pid); /* Also set from parent to avoid race. */
    close_fd_safe(&exec_pipe[1]);
    close_fd_safe(&in_pipe[0]);
    close_fd_safe(&out_pipe[1]);
    close_fd_safe(&err_pipe[1]);

    /* Wait for execvp result (EOF = success, sizeof(int) = errno). */
    int child_errno = 0;
    ssize_t r;
    do {
        r = read(exec_pipe[0], &child_errno, sizeof(child_errno));
    } while (r < 0 && errno == EINTR);
    close_fd_safe(&exec_pipe[0]);

    if (r > 0) {
        /* execvp failed in child; reap immediately. */
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            /* retry */
        }
        close_fd_safe(&in_pipe[1]);
        close_fd_safe(&out_pipe[0]);
        close_fd_safe(&err_pipe[0]);
        errno = child_errno;
        return false;
    }

    out_proc->pid = pid;
    out_proc->stdin_fd = in_pipe[1];
    out_proc->stdout_fd = out_pipe[0];
    out_proc->stderr_fd = err_pipe[0];
    return true;

fail:
    close_fd_safe(&exec_pipe[0]);
    close_fd_safe(&exec_pipe[1]);
    close_fd_safe(&in_pipe[0]);
    close_fd_safe(&in_pipe[1]);
    close_fd_safe(&out_pipe[0]);
    close_fd_safe(&out_pipe[1]);
    close_fd_safe(&err_pipe[0]);
    close_fd_safe(&err_pipe[1]);
    return false;
}

void tdc_process_close_fds(TdcProcess *proc)
{
    if (proc == NULL) {
        return;
    }
    close_fd_safe(&proc->stdin_fd);
    close_fd_safe(&proc->stdout_fd);
    close_fd_safe(&proc->stderr_fd);
}

static void record_wait_status(TdcProcess *proc, int status)
{
    proc->exited = true;
    if (WIFEXITED(status)) {
        proc->exit_code = WEXITSTATUS(status);
        proc->term_signal = 0;
    } else if (WIFSIGNALED(status)) {
        proc->exit_code = 128 + WTERMSIG(status);
        proc->term_signal = WTERMSIG(status);
    } else {
        proc->exit_code = -1;
        proc->term_signal = 0;
    }
}

bool tdc_process_wait(TdcProcess *proc, int timeout_ms)
{
    if (proc == NULL) {
        return false;
    }
    if (proc->exited) {
        return true;
    }
    if (proc->pid <= 0) {
        proc->exited = true;
        return true;
    }

    uint64_t deadline_ns = 0;
    if (timeout_ms > 0) {
        deadline_ns = tdc_clock_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL;
    }

    for (;;) {
        int status = 0;
        int flags = (timeout_ms < 0) ? 0 : WNOHANG;
        pid_t w = waitpid(proc->pid, &status, flags);
        if (w == proc->pid) {
            record_wait_status(proc, status);
            return true;
        }
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == ECHILD) {
                proc->exited = true;
                return true;
            }
            return false;
        }
        /* w == 0 (still running) */
        if (timeout_ms == 0) {
            return false;
        }
        uint64_t now_ns = tdc_clock_monotonic_ns();
        if (now_ns >= deadline_ns) {
            return false;
        }
        uint64_t rem_ms = (deadline_ns - now_ns) / 1000000ULL;
        int sleep_ms = (rem_ms > 10ULL) ? 10 : (rem_ms > 0 ? (int)rem_ms : 1);
        (void)poll(NULL, 0, sleep_ms);
    }
}

void tdc_process_terminate(TdcProcess *proc, int grace_ms)
{
    if (proc == NULL) {
        return;
    }
    tdc_process_close_fds(proc);
    if (proc->exited || proc->pid <= 0) {
        proc->exited = true;
        return;
    }

    if (tdc_process_wait(proc, 0)) {
        return;
    }

    /* Terminate entire child process group first. */
    (void)kill(-proc->pid, SIGTERM);
    (void)kill(proc->pid, SIGTERM);

    if (grace_ms > 0 && tdc_process_wait(proc, grace_ms)) {
        return;
    }

    (void)kill(-proc->pid, SIGKILL);
    (void)kill(proc->pid, SIGKILL);
    (void)tdc_process_wait(proc, 2000);
}

static void drain_fd_into(int *fd, char *buf, size_t cap, size_t *len)
{
    uint8_t tmp[1024];
    for (;;) {
        ssize_t n = read(*fd, tmp, sizeof(tmp));
        if (n > 0) {
            if (buf != NULL && cap > 1u && *len < cap - 1u) {
                size_t avail = (cap - 1u) - *len;
                size_t copy = ((size_t)n < avail) ? (size_t)n : avail;
                memcpy(buf + *len, tmp, copy);
                *len += copy;
                buf[*len] = '\0';
            }
            continue;
        }
        if (n == 0) {
            close_fd_safe(fd);
            return;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        }
        close_fd_safe(fd);
        return;
    }
}

bool tdc_process_run_capture_env(const char *const *argv,
                                 const char *const *env_overrides,
                                 const uint8_t *stdin_data,
                                 size_t stdin_len,
                                 int timeout_ms,
                                 const volatile int *cancel_flag,
                                 char *stdout_buf,
                                 size_t stdout_cap,
                                 char *stderr_buf,
                                 size_t stderr_cap,
                                 TdcProcessCaptureResult *out_res)
{
    if (out_res != NULL) {
        memset(out_res, 0, sizeof(*out_res));
    }
    if (stdout_buf != NULL && stdout_cap > 0u) {
        stdout_buf[0] = '\0';
    }
    if (stderr_buf != NULL && stderr_cap > 0u) {
        stderr_buf[0] = '\0';
    }
    if (argv == NULL || argv[0] == NULL) {
        return false;
    }

    TdcProcessSpawnOpts opts = {
        .argv = argv,
        .env_overrides = env_overrides,
        .capture_stdin = (stdin_data != NULL && stdin_len > 0u),
        .capture_stdout = (stdout_buf != NULL && stdout_cap > 0u),
        .capture_stderr = (stderr_buf != NULL && stderr_cap > 0u),
        .inherit_fd = -1,
        .inherit_target = -1,
    };

    TdcProcess proc;
    if (!tdc_process_spawn(&opts, &proc)) {
        return false;
    }

    if (out_res != NULL) {
        out_res->spawned = true;
    }

    if (proc.stdin_fd >= 0) {
        (void)set_nonblocking(proc.stdin_fd);
    }
    if (proc.stdout_fd >= 0) {
        (void)set_nonblocking(proc.stdout_fd);
    }
    if (proc.stderr_fd >= 0) {
        (void)set_nonblocking(proc.stderr_fd);
    }

    /* Ignore SIGPIPE during pipe write (restore/handle via EPIPE safely). */
    struct sigaction ign_sa, old_sa;
    memset(&ign_sa, 0, sizeof(ign_sa));
    ign_sa.sa_handler = SIG_IGN;
    bool sigpipe_saved = (sigaction(SIGPIPE, &ign_sa, &old_sa) == 0);

    size_t stdin_off = 0u;
    size_t out_len = 0u;
    size_t err_len = 0u;

    uint64_t deadline_ns = 0;
    if (timeout_ms > 0) {
        deadline_ns = tdc_clock_monotonic_ns() + (uint64_t)timeout_ms * 1000000ULL;
    }

    bool timed_out = false;
    bool canceled = false;

    while (proc.stdin_fd >= 0 || proc.stdout_fd >= 0 || proc.stderr_fd >= 0) {
        if (cancel_flag != NULL && *cancel_flag != 0) {
            canceled = true;
            break;
        }

        int wait_ms = 50;
        if (timeout_ms > 0) {
            uint64_t now_ns = tdc_clock_monotonic_ns();
            if (now_ns >= deadline_ns) {
                timed_out = true;
                break;
            }
            uint64_t rem_ms = (deadline_ns - now_ns) / 1000000ULL;
            wait_ms = (rem_ms > 50ULL) ? 50 : (rem_ms > 0 ? (int)rem_ms : 1);
        }

        struct pollfd pfds[3];
        nfds_t nfds = 0;
        int idx_in = -1, idx_out = -1, idx_err = -1;

        if (proc.stdin_fd >= 0) {
            idx_in = (int)nfds;
            pfds[nfds].fd = proc.stdin_fd;
            pfds[nfds].events = POLLOUT;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (proc.stdout_fd >= 0) {
            idx_out = (int)nfds;
            pfds[nfds].fd = proc.stdout_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (proc.stderr_fd >= 0) {
            idx_err = (int)nfds;
            pfds[nfds].fd = proc.stderr_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        int pr = poll(pfds, nfds, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (pr == 0) {
            continue;
        }

        if (idx_in >= 0 && (pfds[idx_in].revents & (POLLOUT | POLLERR | POLLHUP))) {
            if (pfds[idx_in].revents & (POLLERR | POLLHUP)) {
                close_fd_safe(&proc.stdin_fd);
            } else {
                ssize_t w = write(proc.stdin_fd, stdin_data + stdin_off, stdin_len - stdin_off);
                if (w > 0) {
                    stdin_off += (size_t)w;
                    if (stdin_off >= stdin_len) {
                        close_fd_safe(&proc.stdin_fd);
                    }
                } else if (w < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                    close_fd_safe(&proc.stdin_fd);
                }
            }
        }
        if (idx_out >= 0 && (pfds[idx_out].revents & (POLLIN | POLLHUP | POLLERR))) {
            drain_fd_into(&proc.stdout_fd, stdout_buf, stdout_cap, &out_len);
        }
        if (idx_err >= 0 && (pfds[idx_err].revents & (POLLIN | POLLHUP | POLLERR))) {
            drain_fd_into(&proc.stderr_fd, stderr_buf, stderr_cap, &err_len);
        }
    }

    if (sigpipe_saved) {
        (void)sigaction(SIGPIPE, &old_sa, NULL);
    }

    if (timed_out || canceled) {
        tdc_process_terminate(&proc, 100);
    } else {
        int rem_ms = 500;
        if (timeout_ms > 0) {
            uint64_t now_ns = tdc_clock_monotonic_ns();
            if (now_ns >= deadline_ns) {
                timed_out = true;
            } else {
                uint64_t left = (deadline_ns - now_ns) / 1000000ULL;
                rem_ms = (left > 5000ULL) ? 5000 : (int)left;
            }
        }
        if (timed_out || !tdc_process_wait(&proc, rem_ms)) {
            timed_out = true;
            tdc_process_terminate(&proc, 100);
        }
    }

    tdc_process_close_fds(&proc);

    if (out_res != NULL) {
        out_res->timed_out = timed_out;
        out_res->canceled = canceled;
        out_res->exit_code = proc.exit_code;
        out_res->term_signal = proc.term_signal;
        out_res->stdout_len = out_len;
        out_res->stderr_len = err_len;
    }
    return true;
}

bool tdc_process_run_capture(const char *const *argv,
                             const uint8_t *stdin_data,
                             size_t stdin_len,
                             int timeout_ms,
                             const volatile int *cancel_flag,
                             char *stdout_buf,
                             size_t stdout_cap,
                             char *stderr_buf,
                             size_t stderr_cap,
                             TdcProcessCaptureResult *out_res)
{
    return tdc_process_run_capture_env(argv, NULL, stdin_data, stdin_len,
                                       timeout_ms, cancel_flag,
                                       stdout_buf, stdout_cap,
                                       stderr_buf, stderr_cap, out_res);
}
