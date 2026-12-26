#define _GNU_SOURCE 1
#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

static int fail;

static void ck(int cond, const char *what) {
    if (!cond) { printf("TMPFSTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

static int read_at(const char *path, char *buf, size_t cap) {
    memset(buf, 0, cap);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    return n < 0 ? -1 : (int)n;
}

static int write_file(const char *path, const char *data) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    size_t len = strlen(data);
    ssize_t w = write(fd, data, len);
    close(fd);
    return w == (ssize_t)len ? 0 : -1;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    char buf[256];
    struct stat st;

    ck(write_file("/tmp/t1.txt", "hello tmpfs") == 0, "create+write file");
    ck(stat("/tmp/t1.txt", &st) == 0 && st.st_size == 11, "stat size 11");
    ck(read_at("/tmp/t1.txt", buf, sizeof buf) > 0 &&
       !strcmp(buf, "hello tmpfs"), "read back content");

    int fd = open("/tmp/t1.txt", O_WRONLY);
    ck(fd >= 0, "open for gap write");
    if (fd >= 0) {
        ck(pwrite(fd, "XY", 2, 13) == 2, "gap pwrite");
        close(fd);
    }
    memset(buf, 0, sizeof buf);
    ck(read_at("/tmp/t1.txt", buf, sizeof buf) == 15, "size 15 after gap");
    ck(buf[5] == ' ' && buf[10] == 's' && buf[11] == 0 && buf[12] == 0 &&
       buf[13] == 'X' && buf[14] == 'Y',
       "gap is zero-filled");

    ck(mkdir("/tmp/d1", 0755) == 0, "mkdir");
    ck(write_file("/tmp/d1/f.txt", "nested") == 0, "write in subdir");
    ck(rename("/tmp/d1/f.txt", "/tmp/d1/g.txt") == 0, "rename in dir");
    ck(stat("/tmp/d1/f.txt", &st) < 0, "old name gone");
    ck(read_at("/tmp/d1/g.txt", buf, sizeof buf) > 0 &&
       !strcmp(buf, "nested"), "renamed content");

    ck(link("/tmp/t1.txt", "/tmp/t1hard.txt") == 0, "hardlink");
    ck(write_file("/tmp/t1hard.txt", "via hard") == 0, "write via hardlink");
    ck(read_at("/tmp/t1.txt", buf, sizeof buf) > 0 &&
       !strcmp(buf, "via hard"), "hardlink shares content");

    ck(symlink("t1hard.txt", "/tmp/link1") == 0, "symlink create");
    memset(buf, 0, sizeof buf);
    ssize_t rl = readlink("/tmp/link1", buf, sizeof buf - 1);
    ck(rl > 0 && !strcmp(buf, "t1hard.txt"), "readlink target");
    ck(read_at("/tmp/link1", buf, sizeof buf) > 0 &&
       !strcmp(buf, "via hard"), "open follows symlink");

    for (int i = 0; i < 50; i++) {
        char sl[64], tgt[32];
        snprintf(sl, sizeof sl, "/tmp/sl%d", i);
        snprintf(tgt, sizeof tgt, "t1hard.txt");
        if (symlink(tgt, sl) != 0) { ck(0, "loop symlink"); break; }
        memset(buf, 0, sizeof buf);
        ssize_t lr = readlink(sl, buf, sizeof buf - 1);
        if (lr != (ssize_t)strlen(tgt) || strcmp(buf, tgt) != 0) {
            printf("TMPFSTEST loop readlink i=%d lr=%d buf=[%s]\n", i, (int)lr, buf);
            ck(0, "loop readlink");
            break;
        }
        if (unlink(sl) != 0) { ck(0, "loop unlink"); break; }
    }

    ck(mkdir("/tmp/realdir", 0755) == 0, "mkdir realdir");
    ck(write_file("/tmp/realdir/inner.txt", "deep") == 0, "write deep file");
    ck(symlink("realdir", "/tmp/dirlink") == 0, "symlink dir");
    ck(read_at("/tmp/dirlink/inner.txt", buf, sizeof buf) > 0 &&
       !strcmp(buf, "deep"), "path through dirlink");

    fd = open("/tmp/t1.txt", O_RDWR);
    ck(fd >= 0, "open rw for truncate");
    if (fd >= 0) {
        ck(ftruncate(fd, 2) == 0, "ftruncate to 2");
        close(fd);
    }
    ck(stat("/tmp/t1.txt", &st) == 0 && st.st_size == 2, "size 2 after truncate");

    ck(write_file("/tmp/todelete.txt", "first") == 0, "create todelete");
    fd = open("/tmp/todelete.txt", O_RDWR);
    ck(fd >= 0, "open todelete");
    if (fd >= 0) {
        ck(unlink("/tmp/todelete.txt") == 0, "unlink while open");
        ck(stat("/tmp/todelete.txt", &st) < 0, "unlinked name gone");
        ck(pwrite(fd, "X", 1, 5) == 1, "write after unlink");
        char b2[32];
        memset(b2, 0, sizeof b2);
        ck(pread(fd, b2, 6, 0) == 6 && !memcmp(b2, "firstX", 6),
           "unlinked content still readable");
        close(fd);
    }

    ck(mkfifo("/tmp/fifo1", 0644) == 0, "mkfifo");
    fd = open("/tmp/fifo1", O_RDWR);
    ck(fd >= 0, "open fifo rdwr");
    if (fd >= 0) {
        ck(write(fd, "fifo!", 5) == 5, "fifo write");
        memset(buf, 0, sizeof buf);
        ck(read(fd, buf, 5) == 5 && !memcmp(buf, "fifo!", 5), "fifo read");
        close(fd);
    }

    ck(write_file("/dev/shm/shm.txt", "shm data") == 0, "write /dev/shm");
    ck(read_at("/dev/shm/shm.txt", buf, sizeof buf) > 0 &&
       !strcmp(buf, "shm data"), "read /dev/shm");
    ck(stat("/tmp/shm.txt", &st) < 0, "/dev/shm separate from /tmp");

    ck(write_file("/run/run.txt", "run data") == 0, "write /run");
    ck(read_at("/run/run.txt", buf, sizeof buf) > 0 &&
       !strcmp(buf, "run data"), "read /run");
    ck(stat("/tmp/run.txt", &st) < 0, "/run separate from /tmp");
    ck(read_at("/var/run/run.txt", buf, sizeof buf) > 0 &&
       !strcmp(buf, "run data"), "/var/run reaches /run");

    struct statvfs sv;
    ck(statvfs("/tmp", &sv) == 0, "statvfs /tmp");
    ck(sv.f_bsize == 4096 && sv.f_blocks > 0 && sv.f_bavail <= sv.f_blocks,
       "statvfs fields sane");
    struct statvfs shm;
    ck(statvfs("/dev/shm", &shm) == 0, "statvfs /dev/shm");
    ck(shm.f_blocks > 0 && shm.f_blocks < sv.f_blocks,
       "/dev/shm has its own smaller limit");
    struct statvfs runfs;
    ck(statvfs("/run", &runfs) == 0, "statvfs /run");
    ck(runfs.f_blocks > 0 && runfs.f_blocks < shm.f_blocks,
       "/run has its own smaller limit");

    DIR *dir = opendir("/tmp");
    ck(dir != NULL, "opendir /tmp");
    int found = 0;
    if (dir) {
        struct dirent *de;
        while ((de = readdir(dir)) != NULL) {
            if (!strcmp(de->d_name, "t1hard.txt")) found = 1;
        }
        closedir(dir);
    }
    ck(found, "readdir lists hardlink");

    ck(unlink("/tmp/t1hard.txt") == 0, "unlink hardlink original");
    ck(read_at("/tmp/t1.txt", buf, sizeof buf) > 0, "content survives via other link");

    printf("TMPFSTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
