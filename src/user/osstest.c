#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <crypt.h>
#include <shadow.h>

static int fail;

static void ck(int cond, const char *what) {
    if (!cond) { printf("OSSHNTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

static void show_tail(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char buf[4096];
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (size > (long)sizeof buf - 1) fseek(f, size - (sizeof buf - 1), SEEK_SET);
    else fseek(f, 0, SEEK_SET);
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    printf("--- %s ---\n%s\n", path, buf);
}

static int run_capture(const char *path, char *const argv[], char *const envp[],
                       const char *logpath) {
    pid_t p = fork();
    if (p == 0) {
        int fd = open(logpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            if (fd > 2) close(fd);
        }
        execve(path, argv, envp);
        _exit(127);
    }
    if (p < 0) return -1;
    int st = 0;
    if (waitpid(p, &st, 0) != p) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int copy_file(const char *src, const char *dst, mode_t mode) {
    FILE *in = fopen(src, "r");
    if (!in) return -1;
    FILE *out = fopen(dst, "w");
    if (!out) { fclose(in); return -1; }
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { fclose(in); fclose(out); return -1; }
    }
    fclose(in);
    fclose(out);
    chmod(dst, mode);
    return 0;
}

static int read_contains(const char *path, const char *needle) {
    char buf[4096];
    memset(buf, 0, sizeof buf);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    return strstr(buf, needle) != NULL;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("/test/ossh", 0755);
    mkdir("/test/ossh/tmp", 0755);
    chown("/root", 0, 0);
    chmod("/root", 0700);
    mkdir("/root/.ssh", 0700);
    chmod("/root/.ssh", 0700);
    chown("/var/empty", 0, 0);
    chmod("/var/empty", 0755);

    char *envp[] = { "PATH=/usr/local/bin:/usr/local/sbin:/BIN:/usr/bin",
                     "HOME=/root", "TMPDIR=/tmp", NULL };

    char *hk1[] = { "/usr/local/bin/ssh-keygen", "-t", "ed25519", "-N", "",
                    "-f", "/test/ossh/host_key", NULL };
    ck(run_capture(hk1[0], hk1, envp, "/test/ossh/hk1.log") == 0, "host keygen");

    char *hk2[] = { "/usr/local/bin/ssh-keygen", "-t", "ed25519", "-N", "",
                    "-f", "/test/ossh/id", NULL };
    ck(run_capture(hk2[0], hk2, envp, "/test/ossh/hk2.log") == 0, "client keygen");

    ck(copy_file("/test/ossh/id.pub", "/root/.ssh/authorized_keys", 0600) == 0,
       "authorized_keys");

    {
        char *hash = crypt("root", "$6$testsalt123456$");
        FILE *wf = fopen("/etc/shadow", "w");
        ck(wf != NULL && hash != NULL, "runtime shadow write");
        if (wf && hash) {
            fprintf(wf, "root:%s:19700:0:99999:7:::\n", hash);
            fclose(wf);
            chmod("/etc/shadow", 0600);
        } else if (wf) {
            fclose(wf);
        }
    }

    {
        FILE *sf = fopen("/etc/shadow", "r");
        char line[512];
        memset(line, 0, sizeof line);
        int crypt_ok = 0;
        if (sf && fgets(line, sizeof line, sf)) {
            char *c1 = strchr(line, ':');
            char *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
            if (c1 && c2) {
                *c2 = 0;
                const char *hash = c1 + 1;
                char *r = crypt("root", hash);
                crypt_ok = r && !strcmp(r, hash);
                printf("OSSHNPROBE crypt match=%d got=%s\n", crypt_ok, r ? r : "(null)");
            }
        }
        if (sf) fclose(sf);
        ck(crypt_ok, "crypt shadow verify");
    }

    {
        struct spwd *sp = getspnam("root");
        int sp_ok = 0;
        if (sp && sp->sp_pwdp) {
            char *r = crypt("root", sp->sp_pwdp);
            sp_ok = r && !strcmp(r, sp->sp_pwdp);
            printf("OSSHNPROBE getspnam hash=%s match=%d\n", sp->sp_pwdp, sp_ok);
        } else {
            printf("OSSHNPROBE getspnam null\n");
        }
        ck(sp_ok, "getspnam crypt verify");
    }

    FILE *ap = fopen("/test/ossh/askpass.sh", "w");
    ck(ap != NULL, "askpass write");
    if (ap) {
        fputs("#!/BIN/BASH\necho root\n", ap);
        fclose(ap);
        chmod("/test/ossh/askpass.sh", 0755);
    }

    {
        char *apargv[] = { "/test/ossh/askpass.sh", NULL };
        int arc = run_capture(apargv[0], apargv, envp, "/test/ossh/askpass.log");
        ck(arc == 0, "askpass exec exit");
        ck(read_contains("/test/ossh/askpass.log", "root"), "askpass output");
    }

    pid_t srv = fork();
    if (srv == 0) {
        int fd = open("/test/ossh/sshd-std.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            if (fd > 2) close(fd);
        }
        char *argv[] = { "/usr/local/sbin/sshd", "-D", "-E", "/test/ossh/sshd.log",
                         "-o", "HostKey=/test/ossh/host_key",
                         "-o", "Port=2222",
                         "-o", "ListenAddress=127.0.0.1",
                         "-o", "PasswordAuthentication=yes",
                         "-o", "PubkeyAuthentication=yes",
                         "-o", "UsePAM=no",
                         "-o", "PermitRootLogin=yes", NULL };
        execve(argv[0], argv, envp);
        _exit(127);
    }
    ck(srv > 0, "sshd fork");
    usleep(2000000);

    char *pkargv[] = { "/usr/local/bin/ssh", "-i", "/test/ossh/id", "-p", "2222",
                       "-o", "StrictHostKeyChecking=no",
                       "-o", "UserKnownHostsFile=/dev/null",
                       "-o", "BatchMode=yes", "-o", "ConnectTimeout=10",
                       "root@127.0.0.1", "echo OSSHOK", NULL };
    int rc = run_capture(pkargv[0], pkargv, envp, "/test/ossh/pk.log");
    ck(rc == 0, "ssh pubkey exit");
    ck(read_contains("/test/ossh/pk.log", "OSSHOK"), "ssh pubkey output");

    char *pwenvp[] = { "PATH=/usr/local/bin:/usr/local/sbin:/BIN:/usr/bin",
                       "HOME=/root", "TMPDIR=/tmp",
                       "SSH_ASKPASS=/test/ossh/askpass.sh",
                       "SSH_ASKPASS_REQUIRE=force", NULL };
    char *pwargv[] = { "/usr/local/bin/ssh", "-p", "2222",
                       "-o", "StrictHostKeyChecking=no",
                       "-o", "UserKnownHostsFile=/dev/null",
                       "-o", "PreferredAuthentications=password",
                       "-o", "PubkeyAuthentication=no",
                       "-o", "NumberOfPasswordPrompts=1",
                       "-o", "ConnectTimeout=10",
                       "root@127.0.0.1", "echo PWOK", NULL };
    rc = run_capture(pwargv[0], pwargv, pwenvp, "/test/ossh/pw.log");
    ck(rc == 0, "ssh password exit");
    ck(read_contains("/test/ossh/pw.log", "PWOK"), "ssh password output");

    char *ptyargv[] = { "/usr/local/bin/ssh", "-tt", "-i", "/test/ossh/id",
                        "-p", "2222",
                        "-o", "StrictHostKeyChecking=no",
                        "-o", "UserKnownHostsFile=/dev/null",
                        "-o", "BatchMode=yes", "-o", "ConnectTimeout=10",
                        "root@127.0.0.1", "echo PTYOK; test -t 0 && echo ISTTY", NULL };
    rc = run_capture(ptyargv[0], ptyargv, envp, "/test/ossh/pty.log");
    ck(rc == 0, "ssh pty exit");
    ck(read_contains("/test/ossh/pty.log", "PTYOK"), "ssh pty output");
    ck(read_contains("/test/ossh/pty.log", "ISTTY"), "ssh pty isatty");

    FILE *up = fopen("/test/ossh/up.txt", "w");
    ck(up != NULL, "scp source write");
    if (up) {
        fputs("scp-payload-42\n", up);
        fclose(up);
    }
    char *scpargv[] = { "/usr/local/bin/scp", "-i", "/test/ossh/id", "-P", "2222",
                        "-o", "StrictHostKeyChecking=no",
                        "-o", "UserKnownHostsFile=/dev/null",
                        "-o", "BatchMode=yes",
                        "/test/ossh/up.txt", "root@127.0.0.1:/test/ossh/down.txt", NULL };
    rc = run_capture(scpargv[0], scpargv, envp, "/test/ossh/scp.log");
    ck(rc == 0, "scp exit");
    ck(read_contains("/test/ossh/down.txt", "scp-payload-42"), "scp roundtrip content");

    if (srv > 0) kill(srv, SIGTERM);
    if (srv > 0) {
        int st = 0;
        waitpid(srv, &st, 0);
    }

    if (fail) {
        show_tail("/test/ossh/sshd.log");
        show_tail("/test/ossh/sshd-std.log");
        show_tail("/test/ossh/pk.log");
        show_tail("/test/ossh/pw.log");
        show_tail("/test/ossh/pty.log");
        show_tail("/test/ossh/scp.log");
    }
    printf("OSSHNTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
