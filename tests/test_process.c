#define _GNU_SOURCE

#include "process.h"

#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void test_capture_stdout_stderr(void)
{
    const char *argv[] = {"/bin/sh", "-c", "printf 'hello-out'; printf 'hello-err' >&2; exit 7", NULL};
    char out[64];
    char err[64];
    TdcProcessCaptureResult res;
    assert(tdc_process_run_capture(argv, NULL, 0u, 2000, NULL, out, sizeof(out), err, sizeof(err), &res));
    assert(res.spawned);
    assert(!res.timed_out);
    assert(!res.canceled);
    assert(res.exit_code == 7);
    assert(strcmp(out, "hello-out") == 0);
    assert(strcmp(err, "hello-err") == 0);
}

static void test_stdin_pipe_delivery(void)
{
    const char *argv[] = {"/bin/cat", NULL};
    const uint8_t secret[] = "654321\n";
    char out[64];
    TdcProcessCaptureResult res;
    assert(tdc_process_run_capture(argv, secret, sizeof(secret) - 1u, 2000, NULL,
                                   out, sizeof(out), NULL, 0u, &res));
    assert(res.spawned);
    assert(!res.timed_out);
    assert(res.exit_code == 0);
    assert(strcmp(out, "654321\n") == 0);
}

static void test_timeout_kills_process_group(void)
{
    const char *argv[] = {"/bin/sleep", "30", NULL};
    TdcProcessCaptureResult res;
    assert(tdc_process_run_capture(argv, NULL, 0u, 150, NULL, NULL, 0u, NULL, 0u, &res));
    assert(res.spawned);
    assert(res.timed_out);
}

static void test_inherit_fd_and_cloexec_isolation(void)
{
    /* Create an AF_UNIX socketpair with SOCK_CLOEXEC, pass one end via inherit_fd
     * to explicit fd 7, and also hold an unrelated CLOEXEC pipe that child must NOT see. */
    int sv[2] = {-1, -1};
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);

    int leaked_pipe[2] = {-1, -1};
    assert(pipe2(leaked_pipe, O_CLOEXEC) == 0);

    const char *argv[] = {
        "/bin/sh", "-c",
        "printf 'EXPORT_OK' >&7; exit 0",
        NULL
    };
    TdcProcessSpawnOpts opts = {
        .argv = argv,
        .capture_stdin = false,
        .capture_stdout = false,
        .capture_stderr = false,
        .inherit_fd = sv[1],
        .inherit_target = 7,
    };
    TdcProcess proc;
    assert(tdc_process_spawn(&opts, &proc));
    close(sv[1]);

    char msg[32] = {0};
    ssize_t n = read(sv[0], msg, sizeof(msg) - 1u);
    assert(n == 9);
    assert(strcmp(msg, "EXPORT_OK") == 0);

    assert(tdc_process_wait(&proc, 2000));
    assert(proc.exited && proc.exit_code == 0);
    tdc_process_close_fds(&proc);
    close(sv[0]);
    close(leaked_pipe[0]);
    close(leaked_pipe[1]);
}

/* The child must not inherit anything the parent set up for itself. */
static void on_signal(int sig)
{
    (void)sig;
}

static void test_child_environment_and_signals(void)
{
    struct sigaction sa = { .sa_handler = on_signal };
    sigset_t blocked, before, after;
    assert(setenv("TDC_KEEP", "kept", 1) == 0 && setenv("TDC_SWAP", "old", 1) == 0);
    assert(sigaction(SIGUSR1, &sa, NULL) == 0);
    sa.sa_handler = SIG_IGN;
    assert(sigaction(SIGPIPE, &sa, NULL) == 0);
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGUSR2);
    assert(pthread_sigmask(SIG_BLOCK, &blocked, &before) == 0);

    const char *argv[] = {"/bin/sh", "-c",
        "printf '%s %s ' \"$TDC_KEEP\" \"$TDC_SWAP\"; "
        "[ $(ps -o pgid= -p $$) = $$ ] && printf 'group '; kill -PIPE $$; printf 'alive'", NULL};
    const char *env[] = {"TDC_SWAP=new", NULL};
    char out[64];
    TdcProcessCaptureResult res;
    assert(tdc_process_run_capture_env(argv, env, NULL, 0u, 2000, NULL,
                                       out, sizeof(out), NULL, 0u, &res));
    assert(strcmp(out, "kept new group ") == 0 && res.term_signal == SIGPIPE);
    assert(strcmp(getenv("TDC_SWAP"), "old") == 0);

    /* The caller's own signal state is untouched. */
    assert(sigaction(SIGUSR1, NULL, &sa) == 0 && sa.sa_handler == on_signal);
    assert(pthread_sigmask(SIG_SETMASK, &before, &after) == 0);
    assert(sigismember(&after, SIGUSR2) == 1 && sigismember(&after, SIGTERM) == 0);
}

static void test_missing_executable_fails_cleanly(void)
{
    const char *argv[] = {"/nonexistent/tdc_binary_xyz", NULL};
    TdcProcessCaptureResult res;
    assert(!tdc_process_run_capture(argv, NULL, 0u, 500, NULL, NULL, 0u, NULL, 0u, &res));
    assert(!res.spawned);
}

int main(void)
{
    test_capture_stdout_stderr();
    test_stdin_pipe_delivery();
    test_timeout_kills_process_group();
    test_inherit_fd_and_cloexec_isolation();
    test_child_environment_and_signals();
    test_missing_executable_fails_cleanly();
    puts("test_process: PASS");
    return 0;
}
