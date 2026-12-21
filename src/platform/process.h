#ifndef TDC_PROCESS_H
#define TDC_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/*
 * Safe Linux subprocess runner (owned by Agent A).
 *
 * Security & lifecycle invariants:
 *   - Never invokes a shell; executes argv directly via execvp().
 *   - Places each child in its own process group (setpgid(0, 0)) so teardown
 *     terminates the entire subtree via kill(-pgid, SIGTERM/SIGKILL).
 *   - Sets PR_SET_PDEATHSIG(SIGTERM) with immediate getppid() race check.
 *   - Closes all unintended file descriptors >= 3 in the child, preserving
 *     only an optional explicitly inherited fd (e.g. AF_UNIX --export-fd).
 */

typedef struct TdcProcessSpawnOpts {
    const char *const *argv;           /* NULL-terminated argv (argv[0] = exe) */
    const char *const *env_overrides;  /* Optional NULL-terminated "KEY=VAL" pairs */
    bool               capture_stdin;  /* Create writable stdin pipe */
    bool               capture_stdout; /* Create readable stdout pipe */
    bool               capture_stderr; /* Create readable stderr pipe */
    int                inherit_fd;     /* Optional fd to keep open (-1 if none) */
    int                inherit_target; /* Child fd number for inherit_fd (or -1 to keep same) */
} TdcProcessSpawnOpts;

typedef struct TdcProcess {
    pid_t pid;
    int   stdin_fd;
    int   stdout_fd;
    int   stderr_fd;
    bool  exited;
    int   exit_code;
    int   term_signal;
} TdcProcess;

typedef struct TdcProcessCaptureResult {
    bool   spawned;
    bool   timed_out;
    bool   canceled;
    int    exit_code;
    int    term_signal;
    size_t stdout_len;
    size_t stderr_len;
} TdcProcessCaptureResult;

/* Spawns a child process directly (no shell). Caller owns returned TdcProcess
 * and must call tdc_process_close_fds() / tdc_process_terminate(). */
bool tdc_process_spawn(const TdcProcessSpawnOpts *opts, TdcProcess *out_proc);

/* Closes any open parent-side pipe fds without terminating the child. */
void tdc_process_close_fds(TdcProcess *proc);

/* Non-blocking or bounded wait (timeout_ms == 0 polls once, < 0 waits indefinitely).
 * Returns true if the child has exited (or already exited). */
bool tdc_process_wait(TdcProcess *proc, int timeout_ms);

/* Sends SIGTERM to the child's process group, waits up to grace_ms, then sends
 * SIGKILL and reaps the child. Always leaves proc->exited == true. */
void tdc_process_terminate(TdcProcess *proc, int grace_ms);

/* Runs a short-lived command (e.g. adb devices / adb pair) synchronously with
 * optional stdin payload (delivered over pipe then closed), bounded timeout,
 * optional atomic cancel flag, and bounded stdout/stderr capture (always NUL-terminated
 * when cap > 0). Never logs or retains stdin_data. */
bool tdc_process_run_capture(const char *const *argv,
                             const uint8_t *stdin_data,
                             size_t stdin_len,
                             int timeout_ms,
                             const volatile int *cancel_flag,
                             char *stdout_buf,
                             size_t stdout_cap,
                             char *stderr_buf,
                             size_t stderr_cap,
                             TdcProcessCaptureResult *out_res);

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
                                 TdcProcessCaptureResult *out_res);

#endif /* TDC_PROCESS_H */
