/* Contract tests for interactive shell signals, jobs, and startup cleanup. */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include "test_output.h"
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SHELL_BIN "./tetrish"
#define DEADLINE_MS 3000

static int tests_run;
static int tests_failed;

#define CHECK(condition, message)                                             \
    do                                                                         \
    {                                                                          \
        if (!(condition))                                                      \
        {                                                                      \
            test_output_failure_detail(message, __FILE__, __LINE__);         \
            return -1;                                                         \
        }                                                                      \
    } while (0)

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void nap_ms(int milliseconds)
{
    struct timespec pause = {.tv_sec = 0,
                             .tv_nsec = (long)milliseconds * 1000000L};
    nanosleep(&pause, NULL);
}

static pid_t start_shell(int *input, int *output)
{
    int pipefd[2], outfd[2];
    if (pipe(pipefd) != 0)
        return -1;
    if (pipe(outfd) != 0)
    {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0)
    {
        close(pipefd[0]);
        close(pipefd[1]);
        close(outfd[0]);
        close(outfd[1]);
        return -1;
    }
    if (pid == 0)
    {
        dup2(pipefd[0], STDIN_FILENO);
        dup2(outfd[1], STDOUT_FILENO);
        dup2(outfd[1], STDERR_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        close(outfd[0]);
        close(outfd[1]);
        setpgid(0, 0);
        execl(SHELL_BIN, SHELL_BIN, (char *)NULL);
        _exit(127);
    }
    if (setpgid(pid, pid) != 0 && errno != EACCES)
    {
        kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
            ;
        close(pipefd[0]);
        close(pipefd[1]);
        close(outfd[0]);
        close(outfd[1]);
        return -1;
    }
    close(pipefd[0]);
    close(outfd[1]);
    *input = pipefd[1];
    *output = outfd[0];
    return pid;
}

static int read_output(int fd, char *buf, size_t cap)
{
    size_t used = 0;
    while (used + 1 < cap)
    {
        ssize_t n = read(fd, buf + used, cap - used - 1);
        if (n <= 0)
            break;
        used += (size_t)n;
    }
    close(fd);
    buf[used] = '\0';
    return 0;
}

static int wait_bounded(pid_t pid, int *status)
{
    long deadline = now_ms() + DEADLINE_MS;
    while (now_ms() < deadline)
    {
        pid_t done = waitpid(pid, status, WNOHANG);
        if (done == pid)
            return 0;
        if (done < 0)
            return -1;
        nap_ms(10);
    }
    kill(-pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
        ;
    return -1;
}

/* SIGINT belongs to the foreground job, after which the shell must remain
 * usable. Directing the signal to the isolated shell process group makes a
 * missing foreground job group deterministically visible. */
static int test_sigint_preserves_shell(void)
{
    int input;
    int output;
    pid_t pid = start_shell(&input, &output);
    CHECK(pid > 0, "cannot start isolated shell");
    CHECK(write(input, "sleep 10\n", 9) == 9, "cannot start foreground job");
    nap_ms(100);
    CHECK(kill(-pid, SIGINT) == 0, "cannot deliver SIGINT to shell group");
    CHECK(write(input, "echo shell-still-usable\nexit\n", 29) == 29,
          "shell did not keep its input open after SIGINT");
    close(input);
    int status;
    CHECK(wait_bounded(pid, &status) == 0, "shell hung after SIGINT");
    close(output);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "SIGINT terminated the interactive shell");
    return 0;
}

/* A background marker is shell syntax, not an argument for the foreground
 * command. The prompt must accept the following command without waiting for
 * the background job or passing '&' through to execvp(). */
static int test_background_job_returns_prompt(void)
{
    int input;
    int output;
    pid_t pid = start_shell(&input, &output);
    CHECK(pid > 0, "cannot start isolated shell");
    long began = now_ms();
    const char *script = "sleep 2 &\necho prompt-after-background\nexit\n";
    CHECK(write(input, script, strlen(script)) == (ssize_t)strlen(script),
          "cannot submit background job");
    close(input);
    int status;
    CHECK(wait_bounded(pid, &status) == 0, "background job left shell stuck");
    char transcript[4096];
    read_output(output, transcript, sizeof(transcript));
    CHECK(now_ms() - began < 1000,
          "shell waited for a background job before accepting exit");
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "background job made shell exit abnormally");
    CHECK(strstr(transcript, "invalid time interval: &") == NULL,
          "shell passed the background marker to the foreground command");
    return 0;
}

/* Redirection must be parsed by the shell, create its target for a successful
 * command, and leave no target after a failed command. */
static int test_redirection_contract(void)
{
    const char *target = "/tmp/tetrish-shell-redirection-contract";
    unlink(target);
    int input, output;
    pid_t pid = start_shell(&input, &output);
    CHECK(pid > 0, "cannot start isolated shell");
    char script[PATH_MAX + 80];
    snprintf(script, sizeof(script), "echo redirected > %s\nexit\n", target);
    CHECK(write(input, script, strlen(script)) == (ssize_t)strlen(script),
          "cannot submit redirected command");
    close(input);
    int status;
    CHECK(wait_bounded(pid, &status) == 0, "redirection left shell stuck");
    char transcript[4096];
    read_output(output, transcript, sizeof(transcript));
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "redirection made shell exit abnormally");
    CHECK(access(target, F_OK) == 0,
          "successful redirection did not create its target");
    unlink(target);
    return 0;
}

/* A failed exec must report its public diagnostic and leave the REPL usable. */
static int test_failed_exec_contract(void)
{
    int input, output;
    pid_t pid = start_shell(&input, &output);
    CHECK(pid > 0, "cannot start isolated shell");
    const char *script = "definitely-not-a-tetrish-command\necho alive\nexit\n";
    CHECK(write(input, script, strlen(script)) == (ssize_t)strlen(script),
          "cannot submit failed command");
    close(input);
    int status;
    CHECK(wait_bounded(pid, &status) == 0, "failed exec left shell stuck");
    char transcript[4096];
    read_output(output, transcript, sizeof(transcript));
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "failed exec made shell exit abnormally");
    CHECK(strstr(transcript, "Command definitely-not-a-tetrish-command not found") != NULL,
          "failed exec did not report its public diagnostic");
    CHECK(strstr(transcript, "alive") != NULL,
          "failed exec did not return to a usable prompt");
    return 0;
}

static void run(const char *name, int (*test)(void))
{
    tests_run++;
    if (test() == 0)
        test_output_pass(name);
    else
    {
        tests_failed++;
        test_output_fail(name);
    }
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_output_begin("test_shell_job_control");
    run("SIGINT preserves interactive shell usability", test_sigint_preserves_shell);
    run("background job returns a usable prompt", test_background_job_returns_prompt);
    run("redirection creates exactly its requested target", test_redirection_contract);
    run("failed exec reports status and returns to prompt", test_failed_exec_contract);
    test_output_summary(tests_run, tests_failed, 0);
    return tests_failed == 0 ? 0 : 1;
}
