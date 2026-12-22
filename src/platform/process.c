#define _GNU_SOURCE

#include "process.h"
#include "platform_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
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

/* Worker threads run commands concurrently, so the disposition cannot be
 * swapped around each write: one thread would restore the default while another
 * is still writing. Set it once. Children reset it before exec. */
static void ignore_sigpipe(void)
{
    struct sigaction sa;
    if (sigaction(SIGPIPE, NULL, &sa) == 0 && sa.sa_handler == SIG_DFL) {
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = SIG_IGN;
        (void)sigaction(SIGPIPE, &sa, NULL);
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

/* Everything except the standard streams closes on exec. */
static void child_close_extra_fds(void)
{
#ifdef CLOSE_RANGE_CLOEXEC
    if (close_range(3u, ~0u, CLOSE_RANGE_CLOEXEC) == 0) {
        return;
    }
#endif
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 0 || max_fd > 65536) {
        max_fd = 4096;
    }
    for (int fd = 3; fd < (int)max_fd; ++fd) {
        (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
}

typedef struct ChildPlan {
    const TdcProcessSpawnOpts *opts;
    char *const *envp;
    int in, out, err; /* Child ends of the pipes, or -1 for /dev/null */
    int failure;      /* Receives errno if the program cannot be started */
    pid_t parent;
    sigset_t mask;
} ChildPlan;

static bool child_stdio(int fd, int standard)
{
    int source = fd >= 0 ? fd
                         : open("/dev/null", standard == STDIN_FILENO ? O_RDONLY : O_WRONLY);
    if (source < 0) {
        return fd < 0; /* Without /dev/null the inherited stream has to do. */
    }
    if (source == standard) {
        return fcntl(source, F_SETFD, 0) == 0;
    }
    return dup2(source, standard) >= 0;
}

/*
 * Runs in the parent's memory while the calling thread is suspended. Only
 * async-signal-safe calls are allowed, and no parent memory may be written.
 */
__attribute__((noreturn, noinline)) static void child_main(const ChildPlan *plan)
{
    const TdcProcessSpawnOpts *opts = plan->opts;
    int failure = plan->failure;
    int error;

    /* A handler of the parent must not run here. exec() keeps ignored signals
     * ignored, so SIGPIPE is restored as well. */
    for (int sig = 1; sig < NSIG; ++sig) {
        struct sigaction sa;
        if (sigaction(sig, NULL, &sa) == 0
            && (sig == SIGPIPE ? sa.sa_handler != SIG_DFL
                               : sa.sa_handler != SIG_DFL && sa.sa_handler != SIG_IGN)) {
            memset(&sa, 0, sizeof(sa));
            sa.sa_handler = SIG_DFL;
            (void)sigaction(sig, &sa, NULL);
        }
    }

    (void)setpgid(0, 0);
    (void)prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (getppid() != plan->parent) {
        _exit(127);
    }

    if (!child_stdio(plan->in, STDIN_FILENO)
        || !child_stdio(plan->out, STDOUT_FILENO)
        || !child_stdio(plan->err, STDERR_FILENO)) {
        goto fail;
    }

    child_close_extra_fds();

    /* Optional inherited fd (e.g. AF_UNIX export socket). */
    if (opts->inherit_fd >= 0) {
        if (failure == opts->inherit_target
            && (failure = fcntl(failure, F_DUPFD_CLOEXEC, failure + 1)) < 0) {
            _exit(127);
        }
        int keep = (opts->inherit_target >= 3) ? opts->inherit_target : opts->inherit_fd;
        if ((keep != opts->inherit_fd && dup2(opts->inherit_fd, keep) < 0)
            || fcntl(keep, F_SETFD, 0) < 0) {
            goto fail;
        }
    }

    (void)pthread_sigmask(SIG_SETMASK, &plan->mask, NULL);
    /* POSIX execvp expects char *const *; cast away const safely. */
    execvpe(opts->argv[0], (char *const *)(uintptr_t)opts->argv, plan->envp);

fail:
    error = errno;
    (void)!write(failure, &error, sizeof(error));
    _exit(127);
}

/* The current environment with KEY=VAL overrides applied. Free the array only. */
static char **merge_environment(const char *const *overrides)
{
    size_t count = 0u, extra = 0u, n = 0u;
    while (environ != NULL && environ[count] != NULL) {
        ++count;
    }
    while (overrides != NULL && overrides[extra] != NULL) {
        ++extra;
    }

    char **merged = (char **)calloc(count + extra + 1u, sizeof(*merged));
    if (merged == NULL) {
        return NULL;
    }
    for (size_t i = 0u; i < count; ++i) {
        bool replaced = false;
        for (size_t k = 0u; k < extra && !replaced; ++k) {
            const char *eq = strchr(overrides[k], '=');
            replaced = eq != NULL && eq > overrides[k]
                       && strncmp(environ[i], overrides[k],
                                  (size_t)(eq - overrides[k]) + 1u) == 0;
        }
        if (!replaced) {
            merged[n++] = environ[i];
        }
    }
    for (size_t k = 0u; k < extra; ++k) {
        const char *eq = strchr(overrides[k], '=');
        if (eq != NULL && eq > overrides[k]) {
            merged[n++] = (char *)(uintptr_t)overrides[k];
        }
    }
    return merged;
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
    int error = 0;
    pid_t pid = -1;
    ChildPlan plan = { .opts = opts, .parent = getpid() };

    char **envp = merge_environment(opts->env_overrides);
    if (envp != NULL && pipe2(exec_pipe, O_CLOEXEC) == 0
        && (!opts->capture_stdin || pipe2(in_pipe, O_CLOEXEC) == 0)
        && (!opts->capture_stdout || pipe2(out_pipe, O_CLOEXEC) == 0)
        && (!opts->capture_stderr || pipe2(err_pipe, O_CLOEXEC) == 0)) {
        sigset_t all;
        int state;

        plan.envp = envp;
        plan.in = in_pipe[0];
        plan.out = out_pipe[1];
        plan.err = err_pipe[1];
        plan.failure = exec_pipe[1];

        /* vfork, not fork. Copying this process takes milliseconds, holds the
         * locks of every malloc arena and write-protects all memory. The app
         * polls ADB during capture, and each poll delayed video frames. */
        (void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &state);
        sigfillset(&all);
        (void)pthread_sigmask(SIG_SETMASK, &all, &plan.mask);
        pid = vfork();
        if (pid == 0) {
            child_main(&plan);
        }
        if (pid < 0) {
            error = errno;
        }
        (void)pthread_sigmask(SIG_SETMASK, &plan.mask, NULL);
        (void)pthread_setcancelstate(state, NULL);
    } else {
        error = errno;
    }
    free(envp);

    close_fd_safe(&in_pipe[0]);
    close_fd_safe(&out_pipe[1]);
    close_fd_safe(&err_pipe[1]);
    close_fd_safe(&exec_pipe[1]);

    /* End of file means that exec() closed the pipe, so the program runs. */
    ssize_t got = 0;
    while (pid > 0 && (got = read(exec_pipe[0], &error, sizeof(error))) < 0
           && errno == EINTR) {
        /* retry */
    }
    close_fd_safe(&exec_pipe[0]);

    if (pid > 0 && got > 0) {
        /* The program could not be started. Reap the child immediately. */
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            /* retry */
        }
        pid = -1;
    }
    if (pid < 0) {
        close_fd_safe(&in_pipe[1]);
        close_fd_safe(&out_pipe[0]);
        close_fd_safe(&err_pipe[0]);
        errno = error;
        return false;
    }

    out_proc->pid = pid;
    out_proc->stdin_fd = in_pipe[1];
    out_proc->stdout_fd = out_pipe[0];
    out_proc->stderr_fd = err_pipe[0];
    return true;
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

    static pthread_once_t sigpipe_once = PTHREAD_ONCE_INIT;
    (void)pthread_once(&sigpipe_once, ignore_sigpipe);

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
