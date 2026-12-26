#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <sys/mman.h>
#include <signal.h>
#include <time.h>
#include "utmp.h"

static long sys_unshare_ns(void) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(102L)
                     : "rcx", "r11", "memory");
    return ret;
}

struct account {
    char name[64];
    char pass[64];
    uid_t uid;
    gid_t gid;
    char home[256];
    char shell[256];
};

static int read_line(FILE *f, char *buf, size_t cap) {
    if (!fgets(buf, cap, f)) return 0;
    size_t n = strlen(buf);
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
    return 1;
}

static int find_account(const char *name, struct account *out) {
    FILE *f = fopen("/etc/passwd", "r");
    if (!f) return 0;
    char line[512], found = 0;
    while (read_line(f, line, sizeof line)) {
        char *fields[8];
        int nf = 0;
        char *s = line;
        fields[nf++] = s;
        char *colon;
        while ((colon = strchr(s, ':')) && nf < 8) {
            *colon = 0;
            s = colon + 1;
            fields[nf++] = s;
        }
        if (nf >= 7 && !strcmp(fields[0], name)) {
            snprintf(out->name, sizeof out->name, "%s", fields[0]);
            out->uid = (uid_t)strtoul(fields[2], 0, 10);
            out->gid = (gid_t)strtoul(fields[3], 0, 10);
            snprintf(out->home, sizeof out->home, "%s", fields[5]);
            snprintf(out->shell, sizeof out->shell, "%s", fields[6]);
            found = 1;
            break;
        }
    }
    fclose(f);
    if (!found) return 0;

    f = fopen("/etc/accounts", "r");
    if (!f) return 0;
    int have_pass = 0;
    while (read_line(f, line, sizeof line)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        if (!strcmp(line, name)) {
            snprintf(out->pass, sizeof out->pass, "%s", colon + 1);
            have_pass = out->pass[0] != '\0';
            break;
        }
    }
    fclose(f);
    return have_pass;
}

int main(void) {
    {
        int tfd = open("/dev/tty", O_RDWR);
        if (tfd >= 0) {
            dup2(tfd, 0);
            dup2(tfd, 1);
            dup2(tfd, 2);
            if (tfd > 2) close(tfd);
        } else {
            setsid();
            int cfd = open("/dev/console", O_RDWR);
            if (cfd >= 0) {
                ioctl(cfd, TIOCSCTTY, 0);
                dup2(cfd, 0);
                dup2(cfd, 1);
                dup2(cfd, 2);
                if (cfd > 2) close(cfd);
            }
        }
    }

    for (int attempt = 0; attempt < 3; attempt++) {
        char name[64];
        printf("login: ");
        fflush(stdout);
        if (!read_line(stdin, name, sizeof name)) { printf("\nlogin: no input\n"); return 1; }

        struct account ac;
        memset(&ac, 0, sizeof ac);
        int have = find_account(name, &ac);

        char *pass = getpass("Password: ");
        if (!have || !pass || !ac.pass[0] || strcmp(pass, ac.pass)) {
            printf("Login incorrect\n");
            continue;
        }

        {
            int ufd = shm_open(UTMP_PATH, O_CREAT | O_RDWR, 0600);
            if (ufd >= 0 && ftruncate(ufd, UTMP_SIZE) == 0) {
                struct flock fl;
                memset(&fl, 0, sizeof fl);
                fl.l_type = F_WRLCK;
                fl.l_whence = SEEK_SET;
                int locked = fcntl(ufd, F_SETLKW, &fl) == 0;
                struct utmp_entry *u = mmap(0, UTMP_SIZE, PROT_READ | PROT_WRITE,
                                            MAP_SHARED, ufd, 0);
                if (u != MAP_FAILED) {
                    struct utmp_entry *me = 0;
                    for (int i = 0; i < UTMP_SLOTS; i++)
                        if (u[i].pid == 0) { me = &u[i]; break; }
                    if (!me)
                        for (int i = 0; i < UTMP_SLOTS; i++)
                            if (u[i].pid && kill(u[i].pid, 0) < 0 && errno == ESRCH) { me = &u[i]; break; }
                    if (me) {
                        me->uid = ac.uid;
                        me->start = (int64_t)time(0);
                        snprintf(me->name, UTMP_NAME, "%s", ac.name);
                        snprintf(me->tty, UTMP_TTY, "%s", "tty0");
                        __atomic_store_n(&me->pid, (int)getpid(), __ATOMIC_RELEASE);
                    }
                    munmap(u, UTMP_SIZE);
                }
                if (locked) {
                    fl.l_type = F_UNLCK;
                    fcntl(ufd, F_SETLK, &fl);
                }
                close(ufd);
            }
        }

        if (sys_unshare_ns() != 0) printf("login: warning: unshare_ns failed\n");
        if (setgid(ac.gid) != 0) { printf("login: setgid failed\n"); return 1; }
        if (setuid(ac.uid) != 0) { printf("login: setuid failed\n"); return 1; }
        if (chdir(ac.home) != 0) {
            printf("login: chdir %s failed errno=%d\n", ac.home, errno);
            if (chdir("/") != 0) return 1;
        }
        setenv("HOME", ac.home, 1);
        setenv("USER", ac.name, 1);
        setenv("LOGNAME", ac.name, 1);
        setenv("SHELL", ac.shell, 1);
        setenv("PATH", "/usr/local/sbin:/usr/local/bin:/BIN:/usr/bin", 1);
        setenv("TMPDIR", "/tmp", 1);
        setenv("TERM", "nyon", 1);

        char *argv[2] = { ac.shell, 0 };
        static char e_home[320], e_user[320], e_log[320], e_shell[320], e_path[320], e_tmp[320], e_term[320], e_ps1[320];
        char *envp[9];
        snprintf(e_home, sizeof e_home, "HOME=%s", ac.home);
        snprintf(e_user, sizeof e_user, "USER=%s", ac.name);
        snprintf(e_log, sizeof e_log, "LOGNAME=%s", ac.name);
        snprintf(e_shell, sizeof e_shell, "SHELL=%s", ac.shell);
        snprintf(e_path, sizeof e_path, "PATH=/usr/local/sbin:/usr/local/bin:/BIN:/usr/bin");
        snprintf(e_tmp, sizeof e_tmp, "TMPDIR=/tmp");
        snprintf(e_term, sizeof e_term, "TERM=nyon");
        snprintf(e_ps1, sizeof e_ps1, "PS1=\\[\\e[1;36m\\]nyon\\[\\e[0m\\] \\e[35m\\w\\e[0m # ");
        envp[0] = e_home; envp[1] = e_user; envp[2] = e_log;
        envp[3] = e_shell; envp[4] = e_path; envp[5] = e_tmp; envp[6] = e_term; envp[7] = e_ps1; envp[8] = 0;

        execve(ac.shell, argv, envp);
        printf("login: exec %s failed errno=%d\n", ac.shell, errno);
        return 1;
    }
    printf("Too many login attempts\n");
    return 1;
}
