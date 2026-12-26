#ifndef VFS_H
#define VFS_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

struct task;

#define FS_MAX_NAME  256
#define FS_PATH_MAX  1024
#define VFS_MAX_MOUNTS 8

typedef struct {
    char prefix[FS_MAX_NAME];
    size_t plen;
    const struct fs_ops *ops;
} vfs_mount_t;

typedef struct mount_ns {
    vfs_mount_t mounts[VFS_MAX_MOUNTS];
    uint32_t mount_count;
    const struct fs_ops *default_ops;
    uint32_t refcount;
} mount_ns_t;

struct mount_ns *mount_ns_kernel(void);
struct mount_ns *mount_ns_clone(struct mount_ns *ns);
void mount_ns_unref(struct mount_ns *ns);

typedef struct {
    char name[FS_MAX_NAME];
    uint8_t attr;
    uint32_t cluster;
    uint32_t size;
    bool is_dir;
    bool is_root;
    uint32_t dir_cluster;
    uint32_t dir_index;
    const struct fs_ops *ops;
    uint32_t dev_id;
    uint64_t cache_key;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    bool mode_valid;
    int64_t atime;
    int64_t mtime;
    int64_t ctime;
} fs_node_t;

typedef struct {
    uint64_t total_blocks;
    uint64_t free_blocks;
    uint64_t total_inodes;
    uint64_t free_inodes;
    uint32_t block_size;
    uint32_t name_max;
} fs_statfs_t;

struct fs_ops {
    bool (*iterate)(const fs_node_t *dir, uint32_t index, fs_node_t *out);
    bool (*lookup)(const char *path, fs_node_t *out);
    bool (*lstat)(const char *path, fs_node_t *out);
    bool (*read)(const fs_node_t *node, uint32_t offset, void *buf, uint32_t len);
    int (*write)(fs_node_t *node, uint32_t offset, const void *buf, uint32_t len);
    int (*truncate)(fs_node_t *node);
    int (*resize)(fs_node_t *node, uint32_t size);
    int (*create)(const char *path, fs_node_t *out, uint32_t mode, uint32_t uid, uint32_t gid);
    int (*mkdir)(const char *path, fs_node_t *out);
    int (*unlink)(const char *path);
    int (*rmdir)(const char *path);
    int (*utimens)(const char *path, int64_t atime, int64_t mtime);
    int (*node_utimens)(fs_node_t *node, int64_t atime, int64_t mtime);
    bool (*sync)(void);
    bool (*readlink)(const char *path, char *buf, uint32_t size);
    int (*chmod)(fs_node_t *node, uint32_t mode);
    int (*symlink)(const char *target, const char *path, fs_node_t *out);
    int (*link)(const char *oldpath, const char *newpath);
    int (*rename)(const char *oldpath, const char *newpath);
    int (*chown)(fs_node_t *node, int uid, int gid);
    int (*statfs)(fs_statfs_t *out);
    int (*open)(const fs_node_t *node);
    void (*release)(const fs_node_t *node);
};

bool vfs_mount(const char *prefix, const struct fs_ops *ops);
bool vfs_set_default(const struct fs_ops *ops);
uint32_t fs_node_read_all(const fs_node_t *node, void *buf, uint32_t max);
uint64_t fs_node_lock_key(const fs_node_t *node);

bool fs_lookup(const char *path, fs_node_t *out);
bool fs_iterate(const fs_node_t *dir, uint32_t index, fs_node_t *out);
bool fs_node_read(const fs_node_t *node, uint32_t offset, void *buf, uint32_t len);
int fs_node_write(fs_node_t *node, uint32_t offset, const void *buf, uint32_t len);
int fs_node_truncate(fs_node_t *node);
int fs_node_resize(fs_node_t *node, uint32_t size);
int fs_create(const char *path, fs_node_t *out, uint32_t mode, uint32_t uid, uint32_t gid);
int fs_mkfifo(const char *path, fs_node_t *out, uint32_t mode, uint32_t uid, uint32_t gid);
int fs_mkdir(const char *path, fs_node_t *out);
int fs_unlink(const char *path);
int fs_rmdir(const char *path);
int fs_utimens(const char *path, int64_t atime, int64_t mtime);
int fs_node_utimens(fs_node_t *node, int64_t atime, int64_t mtime);
bool fs_sync(void);
int vfs_permission(const fs_node_t *node, int want, struct task *t);

int fs_node_chattr(fs_node_t *node, uint32_t mode);
int fs_symlink(const char *target, const char *path);
int fs_readlink(const char *path, char *buf, uint32_t size);
int fs_link(const char *oldpath, const char *newpath);
int fs_rename(const char *oldpath, const char *newpath);
int fs_chown(const char *path, int uid, int gid);
int fs_node_chown(fs_node_t *node, int uid, int gid);
int fs_statfs(fs_statfs_t *out);
int fs_node_opened(const fs_node_t *node);
void fs_node_released(const fs_node_t *node);
fs_node_t *fs_node_ref(const fs_node_t *n);
void fs_node_unref(fs_node_t *n);
bool vfs_lookup(const char *path, fs_node_t *out);
bool vfs_lstat(const char *path, fs_node_t *out);
bool vfs_iterate(const fs_node_t *dir, uint32_t index, fs_node_t *out);
bool vfs_read(const fs_node_t *node, uint32_t offset, void *buf, uint32_t len);
int vfs_write(fs_node_t *node, uint32_t offset, const void *buf, uint32_t len);
int vfs_truncate(fs_node_t *node);
int vfs_resize(fs_node_t *node, uint32_t size);
int vfs_create(const char *path, fs_node_t *out, uint32_t mode, uint32_t uid, uint32_t gid);
int vfs_mkdir(const char *path, fs_node_t *out);
int vfs_unlink(const char *path);
int vfs_rmdir(const char *path);
int vfs_utimens(const char *path, int64_t atime, int64_t mtime);
int vfs_node_utimens(fs_node_t *node, int64_t atime, int64_t mtime);
bool vfs_sync(void);
void vfs_path_flush(void);
bool vfs_readlink(const char *path, char *buf, uint32_t size);
int vfs_symlink(const char *target, const char *path);
int vfs_link(const char *oldpath, const char *newpath);
int vfs_rename(const char *oldpath, const char *newpath);
int vfs_chown(const char *path, int uid, int gid);
int vfs_node_chown(fs_node_t *node, int uid, int gid);
int vfs_statfs(fs_statfs_t *out);
int vfs_statfs_at(const char *path, fs_statfs_t *out);

bool devfs_init(void);
bool proc_init(void);
bool tmpfs_init(void);
const struct fs_ops *proc_ops(void);
const struct fs_ops *devfs_ops(void);


#define DEVFS_DEV_FB0   1
#define DEVFS_DEV_EVENT0 2
#define DEVFS_DEV_ZERO  3
#define DEVFS_DEV_NULL  4
#define DEVFS_DEV_CONSOLE 5
#define DEVFS_DEV_TTY0 6
#define DEVFS_DEV_TTY 7
#define DEVFS_DEV_RANDOM 8
#define DEVFS_DEV_URANDOM 9
#define DEVFS_DEV_PCM0   10
#define DEVFS_DEV_INPUT_DIR 11
#define DEVFS_DEV_PTMX      12
#define DEVFS_DEV_PTS_DIR   13
#define DEVFS_DEV_PTS_SLAVE 14
#define DEVFS_DEV_SHM_DIR   15

#endif
