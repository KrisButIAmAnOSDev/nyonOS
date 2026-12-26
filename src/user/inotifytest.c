#define _GNU_SOURCE 1
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/inotify.h>

static int fail;
static unsigned char pend[4096];
static size_t plen;

static void ck(int cond, const char *what) {
    if (!cond) { printf("INOTIFYTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

static int get_event(int fd, struct inotify_event *ev, char *name, size_t cap) {
    for (;;) {
        if (plen >= sizeof(struct inotify_event)) {
            struct inotify_event hdr;
            memcpy(&hdr, pend, sizeof hdr);
            size_t total = sizeof hdr + hdr.len;
            if (plen < total) {
                /* need more data */
            } else {
                *ev = hdr;
                name[0] = 0;
                if (hdr.len) {
                    size_t n = hdr.len;
                    if (n >= cap) n = cap - 1;
                    memcpy(name, pend + sizeof hdr, n);
                    name[n] = 0;
                }
                memmove(pend, pend + total, plen - total);
                plen -= total;
                return 0;
            }
        }
        struct pollfd pfd = { fd, POLLIN, 0 };
        int pr = poll(&pfd, 1, 2000);
        if (pr <= 0) return -1;
        ssize_t r = read(fd, pend + plen, sizeof pend - plen);
        if (r <= 0) return -1;
        plen += (size_t)r;
    }
}

static int wait_mask(int fd, unsigned want, const char *want_name,
                     struct inotify_event *out) {
    for (int i = 0; i < 20; i++) {
        struct inotify_event ev;
        char name[256];
        if (get_event(fd, &ev, name, sizeof name) != 0) return 0;
        if ((ev.mask & want) == want &&
            (!want_name || !strcmp(name, want_name))) {
            if (out) *out = ev;
            return 1;
        }
    }
    return 0;
}

static int write_file(const char *path, const char *data) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    ssize_t w = write(fd, data, strlen(data));
    close(fd);
    return w == (ssize_t)strlen(data) ? 0 : -1;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("/tmp/ino-dir", 0755);

    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    ck(ifd >= 0, "inotify_init1");

    struct pollfd pfd = { ifd, POLLIN, 0 };
    ck(poll(&pfd, 1, 50) == 0, "empty inotify not readable");

    int wd = inotify_add_watch(ifd, "/tmp/ino-dir",
        IN_CREATE | IN_DELETE | IN_MODIFY | IN_OPEN | IN_CLOSE_WRITE |
        IN_ATTRIB | IN_MOVED_FROM | IN_MOVED_TO);
    ck(wd >= 0, "add watch on directory");

    ck(write_file("/tmp/ino-dir/f", "one") == 0, "create f");
    ck(wait_mask(ifd, IN_CREATE, "f", NULL), "CREATE f");
    ck(wait_mask(ifd, IN_CLOSE_WRITE, "f", NULL), "CLOSE_WRITE f");

    ck(chmod("/tmp/ino-dir/f", 0600) == 0, "chmod f");
    ck(wait_mask(ifd, IN_ATTRIB, "f", NULL), "ATTRIB f");

    ck(rename("/tmp/ino-dir/f", "/tmp/ino-dir/g") == 0, "rename f->g");
    struct inotify_event from, to;
    ck(wait_mask(ifd, IN_MOVED_FROM, "f", &from), "MOVED_FROM f");
    ck(wait_mask(ifd, IN_MOVED_TO, "g", &to), "MOVED_TO g");
    ck(from.cookie != 0 && from.cookie == to.cookie, "move cookie matches");

    ck(unlink("/tmp/ino-dir/g") == 0, "unlink g");
    ck(wait_mask(ifd, IN_DELETE, "g", NULL), "DELETE g");

    ck(inotify_rm_watch(ifd, wd) == 0, "rm_watch dir");
    ck(wait_mask(ifd, IN_IGNORED, NULL, NULL), "IGNORED dir");

    ck(write_file("/tmp/ino-dir/h", "two") == 0, "create h");
    int fwd = inotify_add_watch(ifd, "/tmp/ino-dir/h",
                                IN_MODIFY | IN_DELETE_SELF);
    ck(fwd >= 0, "add watch on file");
    ck(write_file("/tmp/ino-dir/h", "three") == 0, "modify h");
    ck(wait_mask(ifd, IN_MODIFY, NULL, NULL), "MODIFY file has no name");
    ck(unlink("/tmp/ino-dir/h") == 0, "unlink h");
    ck(wait_mask(ifd, IN_DELETE_SELF, NULL, NULL), "DELETE_SELF h");
    ck(wait_mask(ifd, IN_IGNORED, NULL, NULL), "IGNORED h");

    ck(poll(&pfd, 1, 20) == 0, "queue drained");

    close(ifd);

    printf("INOTIFYTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}