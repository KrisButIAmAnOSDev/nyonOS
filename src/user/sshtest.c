#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>

static int fail;

static void ck(int cond, const char *what) {
    if (!cond) { printf("SSHTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

static int run_wait(const char *path, char *const argv[]) {
    pid_t p = fork();
    if (p == 0) {
        execve(path, argv, NULL);
        _exit(127);
    }
    if (p < 0) return -1;
    int st = 0;
    if (waitpid(p, &st, 0) != p) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int write_pubkey(void) {
    int pfd[2];
    if (pipe(pfd) < 0) return -1;
    pid_t p = fork();
    if (p == 0) {
        dup2(pfd[1], 1);
        close(pfd[0]);
        close(pfd[1]);
        char *argv[] = { "/BIN/dropbearkey", "-y", "-f", "/test/ssh_client_key", NULL };
        execve(argv[0], argv, NULL);
        _exit(127);
    }
    close(pfd[1]);
    if (p < 0) { close(pfd[0]); return -1; }
    char buf[1024];
    ssize_t n = read(pfd[0], buf, sizeof buf - 1);
    close(pfd[0]);
    int st = 0;
    waitpid(p, &st, 0);
    if (n <= 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) return -1;
    buf[n] = 0;
    const char *line = strstr(buf, "ssh-ed25519 ");
    if (!line) return -1;
    const char *eol = strchr(line, '\n');
    size_t len = eol ? (size_t)(eol - line) : strlen(line);
    FILE *out = fopen("/root/.ssh/authorized_keys", "w");
    if (!out) return -1;
    fwrite(line, 1, len, out);
    fputc('\n', out);
    fclose(out);
    return 0;
}

static void show_tail(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    printf("--- %s ---\n%s\n", path, buf);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    unlink("/test/ssh_client_key");
    unlink("/test/ssh_host_key");
    chown("/root", 0, 0);
    chmod("/root", 0700);
    mkdir("/root/.ssh", 0700);

    char *ckargv[] = { "/BIN/dropbearkey", "-t", "ed25519", "-f", "/test/ssh_client_key", NULL };
    ck(run_wait("/BIN/dropbearkey", ckargv) == 0, "client keygen");
    ck(write_pubkey() == 0, "authorized_keys");
    chmod("/root/.ssh/authorized_keys", 0600);

    char *kargv[] = { "/BIN/dropbearkey", "-t", "ed25519", "-f", "/test/ssh_host_key", NULL };
    ck(run_wait("/BIN/dropbearkey", kargv) == 0, "dropbearkey");

    pid_t srv = fork();
    if (srv == 0) {
        int fd = open("/test/ssh_server.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            if (fd > 2) close(fd);
        }
        char *argv[] = { "/BIN/dropbear", "-F", "-E", "-r", "/test/ssh_host_key",
                         "-p", "127.0.0.1:2222", NULL };
        execve(argv[0], argv, NULL);
        _exit(127);
    }
    ck(srv > 0, "server fork");
    usleep(1500000);

    int outfd = open("/test/ssh_out", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    pid_t cli = fork();
    if (cli == 0) {
        if (outfd >= 0) {
            dup2(outfd, 1);
            dup2(outfd, 2);
            if (outfd > 2) close(outfd);
        }
        char *argv[] = { "/BIN/dbclient", "-tt", "-y", "-y", "-i", "/test/ssh_client_key",
                         "-p", "2222", "root@127.0.0.1", "echo SSHOK", NULL };
        execve(argv[0], argv, NULL);
        _exit(127);
    }
    ck(cli > 0, "client fork");

    int st = 0;
    int cli_ok = 0;
    if (cli > 0 && waitpid(cli, &st, 0) == cli) {
        printf("SSHTEST dbclient status=%d exited=%d code=%d sig=%d\n", st,
               WIFEXITED(st) ? 1 : 0, WIFEXITED(st) ? WEXITSTATUS(st) : -1,
               WIFSIGNALED(st) ? WTERMSIG(st) : 0);
        cli_ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    }
    ck(cli_ok, "dbclient exit");

    if (srv > 0) kill(srv, SIGTERM);
    if (srv > 0) waitpid(srv, &st, 0);

    char buf[256];
    memset(buf, 0, sizeof buf);
    FILE *f = fopen("/test/ssh_out", "r");
    ck(f != NULL, "ssh_out open");
    if (f) {
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        buf[n] = 0;
        fclose(f);
    }
    ck(strstr(buf, "SSHOK") != NULL, "SSHOK in output");

    show_tail("/test/ssh_out");
    show_tail("/test/ssh_server.log");
    printf("SSHTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
