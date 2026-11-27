#define _GNU_SOURCE
#include <stdio.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/wait.h>

int main(void) {
    printf("PERM: uid=%d euid=%d gid=%d egid=%d\n",
           (int)getuid(), (int)geteuid(), (int)getgid(), (int)getegid());

    uid_t r, e, s;
    if (getresuid(&r, &e, &s) == 0)
        printf("PERM: resuid=%d,%d,%d\n", (int)r, (int)e, (int)s);

    mode_t old = umask(0);
    printf("PERM: umask was %o\n", (unsigned)old);
    umask(old);

    int fd = open("/test/permfile", O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (fd < 0) { printf("PERM: create failed errno=%d\n", errno); return 1; }
    write(fd, "secret", 6);
    close(fd);
    struct stat st;
    if (stat("/test/permfile", &st) == 0)
        printf("PERM: create mode=%o uid=%d gid=%d\n",
               (unsigned)(st.st_mode & 0777), (int)st.st_uid, (int)st.st_gid);
    chmod("/test/permfile", 0000);
    if (stat("/test/permfile", &st) == 0)
        printf("PERM: chmod mode=%o\n", (unsigned)(st.st_mode & 0777));

    if (seteuid(2000) == 0) {
        printf("PERM: seteuid(2000) ok, euid=%d\n", (int)geteuid());
        fd = open("/test/permfile", O_RDONLY);
        printf("PERM: non-owner read = %d (%s)\n", fd, fd < 0 ? "denied" : "allowed");
        if (fd >= 0) close(fd);
        seteuid(0);
    } else {
        printf("PERM: seteuid failed errno=%d\n", errno);
    }

    printf("PERM: back to uid=%d euid=%d\n", (int)getuid(), (int)geteuid());

    if (seteuid(2000) == 0) {
        pid_t kid = fork();
        if (kid == 0) {
            execl("/test/hello_tcc.c", "hello_tcc.c", NULL);
            _exit(50);
        }
        int st = 0;
        waitpid(kid, &st, 0);
        printf("PERM: nonroot exec 644 file status=%d (denied=%d)\n",
               st, WIFEXITED(st) && WEXITSTATUS(st) == 50);
        seteuid(0);
    }
    return 0;
}
