#include <stdio.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

int main(void) {
    const char *p = "/test/chmodtarget";
    int fd = open(p, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) { printf("CHMOD: create failed\n"); return 1; }
    close(fd);

    struct stat st;
    stat(p, &st);
    printf("CHMOD: initial=%o\n", (unsigned)(st.st_mode & 0777));

    if (chmod(p, 0000) != 0) { printf("CHMOD: chmod failed\n"); return 1; }
    stat(p, &st);
    printf("CHMOD: after 0000=%o\n", (unsigned)(st.st_mode & 0777));

    chmod(p, 0644);
    stat(p, &st);
    printf("CHMOD: after 0644=%o\n", (unsigned)(st.st_mode & 0777));
    return 0;
}
