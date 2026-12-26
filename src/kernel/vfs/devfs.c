#include "kernel/vfs/vfs.h"
#include "kernel/lib/string.h"
#include "graphics/video/video.h"
#include "kernel/mm/vmm/vmm.h"
#include "kernel/uaccess/uaccess.h"
#include "kernel/fd/pty.h"
#include "abi/abi.h"

#define DEVFS_MAX_ENTRIES 16

typedef struct {
    const char *name;
    uint32_t dev_id;
    bool is_dir;
    uint64_t size;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
} devfs_entry_t;

static devfs_entry_t devfs_root_entries[] = {
    { "FB0", DEVFS_DEV_FB0, false, 0, 0600, 0, 0 },
    { "ZERO", DEVFS_DEV_ZERO, false, 0, 0666, 0, 0 },
    { "NULL", DEVFS_DEV_NULL, false, 0, 0666, 0, 0 },
    { "CONSOLE", DEVFS_DEV_CONSOLE, false, 0, 0600, 0, 0 },
    { "TTY0", DEVFS_DEV_TTY0, false, 0, 0600, 0, 0 },
    { "TTY", DEVFS_DEV_TTY, false, 0, 0666, 0, 0 },
    { "RANDOM", DEVFS_DEV_RANDOM, false, 0, 0666, 0, 0 },
    { "URANDOM", DEVFS_DEV_URANDOM, false, 0, 0666, 0, 0 },
    { "PCM0", DEVFS_DEV_PCM0, false, 0, 0666, 0, 0 },
    { "INPUT", DEVFS_DEV_INPUT_DIR, true, 0, 0755, 0, 0 },
    { "PTMX", DEVFS_DEV_PTMX, false, 0, 0666, 0, 0 },
    { "PTS", DEVFS_DEV_PTS_DIR, true, 0, 0755, 0, 0 },
    { "SHM", DEVFS_DEV_SHM_DIR, true, 0, 0755, 0, 0 },
};

static devfs_entry_t devfs_input_entries[] = {
    { "EVENT0", DEVFS_DEV_EVENT0, false, 0, 0600, 0, 0 },
};

static void devfs_fill(fs_node_t *out, const devfs_entry_t *e) {
    for (uint32_t i = 0; i < FS_MAX_NAME; i++) out->name[i] = 0;
    for (uint32_t i = 0; i < FS_MAX_NAME - 1 && e->name[i]; i++) out->name[i] = e->name[i];
    out->attr = e->is_dir ? 0x10 : 0x20;
    out->cluster = 0;
    out->size = (uint32_t)e->size;
    out->is_dir = e->is_dir;
    out->is_root = false;
    out->dir_cluster = 0;
    out->dir_index = 0;
    out->ops = devfs_ops();
    out->dev_id = e->dev_id;
    out->mode = e->mode;
    out->uid = e->uid;
    out->gid = e->gid;
    out->mode_valid = true;
    out->cache_key = 0;
}

static devfs_entry_t *devfs_table(const fs_node_t *dir, uint32_t *n_out) {
    if (!dir || !dir->is_dir) return NULL;
    if (dir->is_root) {
        *n_out = 13;
        return devfs_root_entries;
    }
    if (dir->dev_id == DEVFS_DEV_INPUT_DIR) {
        *n_out = 1;
        return devfs_input_entries;
    }
    return NULL;
}

static inline char devfs_fold(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static bool devfs_find(const fs_node_t *dir, const char *name, fs_node_t *out) {
    if (!dir || !out) return false;

    uint32_t n;
    devfs_entry_t *tab = devfs_table(dir, &n);
    if (!tab) return false;

    for (uint32_t i = 0; i < n; i++) {
        const char *a = tab[i].name;
        const char *b = name;
        uint32_t j = 0;
        while (a[j] && b[j] && devfs_fold(a[j]) == devfs_fold(b[j])) j++;
        if (!a[j] && !b[j]) {
            devfs_fill(out, &tab[i]);
            return true;
        }
    }
    return false;
}

static bool devfs_iterate(const fs_node_t *dir, uint32_t index, fs_node_t *out) {
    if (!dir || !out) return false;

    if (!dir->is_root && dir->dev_id == DEVFS_DEV_PTS_DIR) {
        uint32_t idx = 0;
        if (!pty_index_at(index, &idx)) return false;
        devfs_entry_t e;
        char numbuf[12];
        uint32_t nn = 0;
        uint32_t v = idx;
        char rev[12];
        uint32_t rn = 0;
        do { rev[rn++] = (char)('0' + (v % 10)); v /= 10; } while (v);
        while (rn) numbuf[nn++] = rev[--rn];
        numbuf[nn] = 0;
        e.name = numbuf;
        e.dev_id = DEVFS_DEV_PTS_SLAVE;
        e.is_dir = false;
        e.size = 0;
        e.mode = 0666;
        e.uid = 0;
        e.gid = 0;
        devfs_fill(out, &e);
        out->cluster = idx;
        return true;
    }

    uint32_t n;
    devfs_entry_t *tab = devfs_table(dir, &n);
    if (!tab) return false;

    if (index >= n) return false;
    devfs_fill(out, &tab[index]);
    return true;
}

static bool devfs_lookup(const char *path, fs_node_t *out) {
    if (!out) return false;

    fs_node_t cur;
    cur.name[0] = 0;
    cur.attr = 0x10;
    cur.cluster = 0;
    cur.size = 0;
    cur.is_dir = true;
    cur.is_root = true;
    cur.dir_cluster = 0;
    cur.dir_index = 0;
    cur.ops = devfs_ops();
    cur.dev_id = 0;
    cur.mode = 0755;
    cur.uid = 0;
    cur.gid = 0;
    cur.mode_valid = true;
    cur.cache_key = 0;

    const char *p = path;
    while (*p == '/') p++;
    if (!*p) {
        *out = cur;
        return true;
    }

    char comp[FS_MAX_NAME + 2];
    for (;;) {
        uint32_t n = 0;
        while (p[n] && p[n] != '/') n++;
        if (n == 0 || n >= FS_MAX_NAME + 1) return false;
        memcpy(comp, p, n);
        comp[n] = 0;
        p += n;
        while (*p == '/') p++;

        fs_node_t found;
        if (!cur.is_root && cur.dev_id == DEVFS_DEV_PTS_DIR) {
            uint32_t idx = 0;
            bool numeric = true;
            for (uint32_t i = 0; comp[i]; i++) {
                if (comp[i] < '0' || comp[i] > '9') { numeric = false; break; }
                idx = idx * 10 + (uint32_t)(comp[i] - '0');
            }
            if (!numeric || !pty_index_used(idx)) return false;
            devfs_entry_t e;
            e.name = comp;
            e.dev_id = DEVFS_DEV_PTS_SLAVE;
            e.is_dir = false;
            e.size = 0;
            devfs_fill(&found, &e);
            found.cluster = idx;
            cur = found;
        } else {
            if (!devfs_find(&cur, comp, &found)) return false;
            cur = found;
        }

        if (!*p) {
            *out = cur;
            return true;
        }
        if (!cur.is_dir) return false;
    }
}

static bool devfs_read(const fs_node_t *node, uint32_t offset, void *buf, uint32_t len) {
    if (!node || !buf) return false;
    if (node->is_dir) return false;
    if (len == 0) return true;

    switch (node->dev_id) {
        case DEVFS_DEV_ZERO: {
            uint8_t *b = (uint8_t *)buf;
            memset(b, 0, len);
            return true;
        }
        case DEVFS_DEV_NULL:
            return false;
        case DEVFS_DEV_FB0: {
            struct sys_fb info;
            if (!video_query(&info)) return false;
            uint64_t total = (uint64_t)info.pitch * info.height;
            if ((uint64_t)offset >= total) return false;
            if ((uint64_t)len > total - offset) len = (uint32_t)(total - offset);
            const uint8_t *fb = (const uint8_t *)(vmm_hhdm_offset + info.phys);
            memcpy(buf, fb + offset, len);
            return true;
        }
        default:
            return false;
    }
}

static int devfs_write(fs_node_t *node, uint32_t offset, const void *buf, uint32_t len) {
    if (!node || !buf) return -1;
    if (node->is_dir) return -1;

    switch (node->dev_id) {
        case DEVFS_DEV_ZERO:
        case DEVFS_DEV_NULL:
            return (int)len;
        case DEVFS_DEV_FB0: {
            struct sys_fb info;
            if (!video_query(&info)) return -1;
            uint64_t total = (uint64_t)info.pitch * info.height;
            if ((uint64_t)offset >= total) return -1;
            if ((uint64_t)len > total - offset) len = (uint32_t)(total - offset);
            uint8_t *fb = (uint8_t *)(vmm_hhdm_offset + info.phys);
            memcpy(fb + offset, buf, len);
            return (int)len;
        }
        default:
            return -1;
    }
}

static devfs_entry_t *devfs_entry_by_id(uint32_t dev_id) {
    for (uint32_t i = 0; i < 13; i++)
        if (devfs_root_entries[i].dev_id == dev_id) return &devfs_root_entries[i];
    for (uint32_t i = 0; i < 1; i++)
        if (devfs_input_entries[i].dev_id == dev_id) return &devfs_input_entries[i];
    return NULL;
}

static int devfs_chmod(fs_node_t *node, uint32_t mode) {
    if (!node) return ABI_EINVAL;
    devfs_entry_t *e = devfs_entry_by_id(node->dev_id);
    if (!e) return ABI_EINVAL;
    e->mode = mode & 07777u;
    node->mode = e->mode;
    return 0;
}

static int devfs_chown(fs_node_t *node, int uid, int gid) {
    if (!node) return ABI_EINVAL;
    devfs_entry_t *e = devfs_entry_by_id(node->dev_id);
    if (!e) return ABI_EINVAL;
    if (uid >= 0) e->uid = (uint32_t)uid;
    if (gid >= 0) e->gid = (uint32_t)gid;
    node->uid = e->uid;
    node->gid = e->gid;
    return 0;
}

static const struct fs_ops devfs_ops_table = {
    .iterate = devfs_iterate,
    .lookup = devfs_lookup,
    .read = devfs_read,
    .write = devfs_write,
    .chmod = devfs_chmod,
    .chown = devfs_chown,
};

const struct fs_ops *devfs_ops(void) {
    return &devfs_ops_table;
}

bool devfs_init(void) {
    return vfs_mount("/DEV", &devfs_ops_table);
}
