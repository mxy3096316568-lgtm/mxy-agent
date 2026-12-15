/*
 * memory.c —— 会话与交接文档实现
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "memory.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

/* ============================================================
 * 会话号
 * ============================================================ */

int memory_new_session_id(char *out, size_t n) {
    char ts[32], random_hex[33];
    unsigned char bytes[16];
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) return -1;
    int ok = fread(bytes, 1, sizeof(bytes), f) == sizeof(bytes);
    if (fclose(f) != 0 || !ok) return -1;
    for (size_t i = 0; i < sizeof(bytes); i++)
        snprintf(random_hex + 2*i, 3, "%02x", bytes[i]);
    time_now_compact(ts, sizeof(ts));
    return snprintf(out, n, "%s-%s", ts, random_hex) < (int)n ? 0 : -1;
}

/* ============================================================
 * 会话存取
 * ============================================================ */

static int 会话路径(const Config *cfg, const char *sid, char *out, size_t n) {
    char dir[MAX_PATH_LEN];
    config_session_dir(cfg, dir, sizeof(dir));
    if (!sid || !*sid || strchr(sid, '/') || strlen(sid) >= 256) return -1;
    return snprintf(out, n, "%s/%s.json", dir, sid) < (int)n ? 0 : -1;
}

/* Serialize cooperating writers on a stable sidecar, never on the replaced inode. */
/*
 * 加锁的底层动作。
 *
 * /sdcard 是 FUSE (sdcardfs / MediaProvider)，那里 flock() 直接返回
 * ENOSYS（38 Function not implemented）—— 不是「被别人占了」，是「不支持」。
 * 能用的只有 POSIX 记录锁（fcntl F_SETLK / lockf），实测在 sdcard 上可用。
 *
 * 所以这里必须先 flock、失败再退到 fcntl，两边的 errno 含义要分开看：
 *   flock  ENOSYS/EOPNOTSUPP → 这个文件系统不支持，换 fcntl 重试
 *   flock  EWOULDBLOCK        → 真被别人占了，直接报占用
 *   fcntl  EACCES/EAGAIN      → 被别人占了
 *
 * blocking=1 时等待，=0 时立刻返回（拿不到就失败）。
 * 返回 0 成功，-1 失败（errno 已设置），-2 表示该文件系统完全无法加锁。
 */
static int 加锁(int fd, int blocking) {
    int rc;
    do { rc = flock(fd, blocking ? LOCK_EX : (LOCK_EX | LOCK_NB)); }
    while (rc < 0 && errno == EINTR);

    if (rc == 0) return 0;

    /* 不是「不支持」就是真占用（或别的错），别往下走 */
    if (errno != ENOSYS && errno != EOPNOTSUPP && errno != EINVAL) return -1;

    struct flock lock = {
        .l_type = F_WRLCK,
        .l_whence = SEEK_SET,
        .l_start = 0,
        .l_len = 0,
    };
    do { rc = fcntl(fd, blocking ? F_SETLKW : F_SETLK, &lock); }
    while (rc < 0 && errno == EINTR);

    if (rc == 0) return 0;
    /* 记录锁也不支持：这个路径彻底没法互斥，交给调用方决定要不要将就 */
    if (errno == ENOSYS || errno == EOPNOTSUPP || errno == EINVAL) return -2;
    return -1;
}

int memory_lock_target(const char *path) {
    char name[MAX_PATH_LEN * 2 + 32];
    if (snprintf(name, sizeof(name), "%s.lock", path) >= (int)sizeof(name)) return -1;
    int fd = open(name, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    int rc = 加锁(fd, 1);
    if (rc == -2) { close(fd); errno = ENOTSUP; return -1; }
    if (rc < 0) { int error = errno; close(fd); errno = error; return -1; }
    /* 把进程号写进锁文件：出问题时能指出是哪个进程。 */
    if (ftruncate(fd, 0) == 0) {
        char pid[32];
        int n = snprintf(pid, sizeof(pid), "%ld\n", (long)getpid());
        if (n > 0 && lseek(fd, 0, SEEK_SET) == 0) { ssize_t w = write(fd, pid, (size_t)n); (void)w; }
    }
    return fd;
}

/*
 * 关锁。
 *
 * 只 close 不 unlink —— 这里刻意保留 .lock 文件。
 * 原因是 unlink 会引入经典竞态：A 持锁时 B 把文件删了，C 新建一个同名文件，
 * 于是 B 和 C 各持一把「同名不同 inode」的锁，互斥当场失效。
 * 留着的副作用是 .lock 会堆积（内容是最后一次持锁的 pid），
 * 所以另有 memory_prune_locks() 在确认没人在用时把它们扫掉。
 */
void memory_unlock_target(int fd) {
    if (fd >= 0) close(fd);
}

/* 判断某个 pid 还活着 */
static int pid_alive(long pid) {
    if (pid <= 0) return 0;
    char dir[64];
    snprintf(dir, sizeof(dir), "/proc/%ld", pid);
    return access(dir, F_OK) == 0;
}

/*
 * 扫掉没人用的 .lock。
 *
 * 判据必须同时满足才删，缺一不可：
 *   1. 能以 LOCK_EX|LOCK_NB 立刻拿到锁  → 说明真没人在持
 *   2. 锁文件里记的 pid 已经不存在       → 说明是上次异常退出的残留
 * 任何一条不满足就跳过，宁可留垃圾也不误删活锁。
 *
 * 返回删掉的个数。
 */
int memory_prune_locks(const Config *cfg, int *活锁) {
    if (活锁) *活锁 = 0;
    char dir[MAX_PATH_LEN];
    config_session_dir(cfg, dir, sizeof(dir));
    if (!dir_exists(dir)) return 0;

    char **names = NULL;
    int n = 0;
    if (list_dir(dir, &names, &n) != 0) return 0;

    int 删 = 0;
    for (int i = 0; i < n; i++) {
        size_t len = strlen(names[i]);
        if (len < 6 || strcmp(names[i] + len - 5, ".lock")) continue;

        char path[MAX_PATH_LEN * 2];
        if (snprintf(path, sizeof(path), "%s/%s", dir, names[i]) >= (int)sizeof(path)) continue;

        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;

        /*
         * 用和 memory_lock_target() 同一套加锁方式（flock 优先，不支持就 fcntl）。
         * 以前这里只调 flock，在 /sdcard 上永远 ENOSYS，
         * 于是每个锁文件都被当成「有人在用」，一个都清不掉。
         */
        int rc = 加锁(fd, 0);
        if (rc == -1) {                    /* 真有人在用，跳过 */
            if (活锁) (*活锁)++;
            close(fd);
            continue;
        }
        if (rc == -2) {                    /* 这路径压根不支持锁，别乱删 */
            close(fd);
            continue;
        }

        char buf[32] = {0};
        ssize_t r = pread(fd, buf, sizeof(buf) - 1, 0);
        long pid = (r > 0) ? strtol(buf, NULL, 10) : -1;

        if (!pid_alive(pid)) {
            if (unlink(path) == 0) 删++;
        } else if (pid == (long)getpid()) {
            /*
             * pid 是本进程：说明这把锁是这条命令自己刚写的（每次
             * memory_lock_target() 都会把当前 pid 写进去）。这种情况下
             * 已经拿到锁就证明没有别人在用，但直接删会在下一轮又生成，
             * 而且可能误删本进程正持有的别的锁 —— 留着，不计入活锁。
             */
        } else if (活锁) {
            (*活锁)++;
        }
        close(fd);
    }
    free_list(names, n);
    return 删;
}

/*
 * 宽容地读一个会话：只判断「内容是不是一份能用的会话」，不管读的过程中
 * 文件有没有被换过。
 *
 * 为什么要单独来一套：memory_load_version() 里有一句
 *      stat(前) → read → stat(后) → same_version()
 * 目的是给「保存时发现别人抢先改了」用的。放到自检里就成了误报源 ——
 * 写方是「写临时文件 + rename」原子替换，rename 一发生，读方前后两次
 * stat 拿到的是不同 inode，same_version() 必然不成立，于是一份完全正常
 * 的会话被判成损坏。文件越大、写得越勤，越容易撞上。
 *
 * 这里不做版本比对，只做结构和 JSON 校验，读失败就重试几次。
 * 真损坏（截断、非法 JSON、结构不对）每次都会失败，不会因此蒙混过关。
 */
static cJSON *宽容加载(const Config *cfg, const char *sid) {
    char path[MAX_PATH_LEN * 2];
    if (会话路径(cfg, sid, path, sizeof(path))) return NULL;

    for (int 次 = 0; 次 < 8; 次++) {
        if (次) usleep(次 < 3 ? 5000 : 20000);

        size_t len = 0;
        char *content = read_file(path, &len);
        if (!content) continue;                       /* 正被替换，重试 */
        if (memchr(content, 0, len)) { free(content); continue; }   /* 读到半截 */

        cJSON *root = cJSON_ParseWithOpts(content, NULL, 1);
        free(content);
        if (!root) continue;

        cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "会话号");
        cJSON *title = cJSON_GetObjectItemCaseSensitive(root, "标题");
        int 合格 = cJSON_IsObject(root) &&
                   (!title || cJSON_IsString(title)) &&
                   (!id || (cJSON_IsString(id) && !strcmp(id->valuestring, sid))) &&
                   memory_valid_messages(cJSON_GetObjectItemCaseSensitive(root, "消息"));
        if (合格) return root;
        cJSON_Delete(root);
        continue;                                     /* 结构不对，可能是半截，重试 */
    }
    return NULL;
}

/*
 * 稳妥地读一个会话：自检用。
 *
 * 加锁 + 宽容加载。锁在 /sdcard 上基本不管用（flock 直接 ENOSYS），
 * 留着只是为了在支持的路径上多一层保障。
 */
cJSON *memory_load_locked(const Config *cfg, const char *sid, struct stat *version) {
    char path[MAX_PATH_LEN * 2];
    if (会话路径(cfg, sid, path, sizeof(path))) return NULL;

    /* 记住锁文件原本在不在：不在的话说明是本函数刚创建的，用完要删掉，
     * 否则自检每跑一次就给每个会话留一个垃圾锁文件。 */
    char lock[MAX_PATH_LEN * 2 + 32];
    int 原本有 = 0;
    if (snprintf(lock, sizeof(lock), "%s.lock", path) < (int)sizeof(lock)) {
        原本有 = access(lock, F_OK) == 0;
    } else {
        lock[0] = '\0';
    }

    int fd = memory_lock_target(path);
    cJSON *root = 宽容加载(cfg, sid);
    memory_unlock_target(fd);

    /* 只在「原本没有 + 锁已释放」时才删，绝不碰别人的锁 */
    if (!原本有 && lock[0] && fd >= 0) unlink(lock);

    /* version 交给调用方时要真实 stat，不能沿用宽容读取里的那次 */
    if (root && version) {
        struct stat st;
        if (stat(path, &st) == 0) *version = st;
        else memset(version, 0, sizeof(*version));
    }
    return root;
}

/* Verify staged bytes before publishing. A short write, fsync, close or rename
 * failure leaves the target unchanged. The temp file is on the same mount. */
static int stage_write(int fd, const char *data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    if (fsync(fd) || lseek(fd, 0, SEEK_SET) < 0) return -1;
    char buf[8192];
    off = 0;
    while (off < len) {
        size_t want = len - off < sizeof(buf) ? len - off : sizeof(buf);
        ssize_t n = read(fd, buf, want);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || memcmp(data + off, buf, (size_t)n)) return -1;
        off += (size_t)n;
    }
    return read(fd, buf, 1) == 0 ? 0 : -1;
}

int memory_atomic_write(const char *path, const char *data, size_t len) {
    char tmp[MAX_PATH_LEN * 2 + 32];
    if (!data || snprintf(tmp, sizeof(tmp), "%s.tmp.XXXXXX", path) >= (int)sizeof(tmp)) return -1;
    int fd = mkstemp(tmp);
    if (fd < 0) return -1;
    int rc = stage_write(fd, data, len);
    if (close(fd) != 0) rc = -1;
    if (rc == 0) rc = rename(tmp, path);
    if (rc != 0) unlink(tmp);
    return rc;
}

static int same_version(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
           a->st_mtim.tv_sec == b->st_mtim.tv_sec && a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
           a->st_ctim.tv_sec == b->st_ctim.tv_sec && a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

/* FNV-1a：只用来判断“磁盘内容和上次写的是不是同一份” */
static unsigned long long 内容哈希(const char *s, size_t n) {
    unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) { h ^= (unsigned char)s[i]; h *= 1099511628211ULL; }
    return h;
}

int memory_save_version(const Config *cfg, const char *sid, cJSON *messages,
                        const char *title, struct stat *version, int *conflict,
                        unsigned long long *last_hash) {
    char path[MAX_PATH_LEN * 2], dir[MAX_PATH_LEN], now[32];
    if (会话路径(cfg, sid, path, sizeof(path)) || !memory_valid_messages(messages)) return -1;
    /* 空会话不落盘：以前每开一次 /new 就留一个空壳文件，删了还会再长出来 */
    if (cJSON_GetArraySize(messages) == 0 && access(path, F_OK) != 0) return 0;
    config_session_dir(cfg, dir, sizeof(dir));
    if (mkdir_p(dir)) return -1;
    time_now_str(now, sizeof(now));
    char *json = NULL;
    cJSON *root = cJSON_CreateObject();
    if (root && cJSON_AddStringToObject(root, "会话号", sid) &&
        cJSON_AddStringToObject(root, "标题", title ? title : "") &&
        cJSON_AddStringToObject(root, "更新时间", now)) {
        cJSON *copy = cJSON_Duplicate(messages, 1);
        if (copy && cJSON_AddItemToObject(root, "消息", copy)) json = cJSON_Print(root);
        else cJSON_Delete(copy);
    }
    cJSON_Delete(root);
    if (!json) return -1;
    char *clean = utf8_清洗(json);
    cJSON_free(json);
    if (!clean) return -1;
    int rc = -1, fd = memory_lock_target(path);
    if (fd >= 0) {
        struct stat current;
        int exists = stat(path, &current) == 0;
        int changed = exists && (!version || !same_version(version, &current));
        /*
         * stat 变了不等于别人改过：/sdcard 是 FUSE，rename 后 mtime/ctime 会抖。
         * 内容一样就当作没变，避免每次存盘都误报。
         */
        if (changed && last_hash && *last_hash) {
            size_t dl = 0;
            char *disk = read_file(path, &dl);
            if (disk) {
                if (内容哈希(disk, dl) == *last_hash) changed = 0;
                free(disk);
            }
        }
        /* A new session has no observed disk version and cannot claim an existing ID. */
        int collision = exists && version && version->st_mode == 0;
        /* 不做任何自动备份：用户自己整包备份工作区，这里只覆盖 */
        if (!collision && (exists || errno == ENOENT)) {
            rc = memory_atomic_write(path, clean, strlen(clean));
            if (rc == 0 && version && stat(path, version) != 0) memset(version, 0, sizeof(*version));
            if (rc == 0 && last_hash) *last_hash = 内容哈希(clean, strlen(clean));
            if (rc == 0 && conflict) *conflict = changed;
        }
        memory_unlock_target(fd);
    }
    free(clean);
    return rc;
}

int memory_save_session(const Config *cfg, const char *sid, cJSON *messages, const char *title) {
    return memory_save_version(cfg, sid, messages, title, NULL, NULL, NULL);
}

/* Android 共享存储可能禁止硬链接，因此原始字节另写一份。 */
static int 写完整备份(int fd, const char *bytes, size_t len) {
    FILE *file = fdopen(fd, "wb");
    if (!file) { close(fd); return 0; }
    int ok = fwrite(bytes, 1, len, file) == len && fflush(file) == 0 && fsync(fd) == 0;
    return fclose(file) == 0 && ok;
}

static int 普通备份(int dirfd, const char *name, struct stat *status) {
    return fstatat(dirfd, name, status, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(status->st_mode);
}

static char *读普通备份(int dirfd, const char *name, struct stat *status) {
    if (!普通备份(dirfd, name, status)) return NULL;
    int fd = openat(dirfd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    const size_t max = (size_t)-1;
    if (fstat(fd, status) != 0 || !S_ISREG(status->st_mode) ||
        status->st_size <= 0 || (uintmax_t)status->st_size >= max) {
        close(fd);
        return NULL;
    }

    FILE *file = fdopen(fd, "rb");
    if (!file) { close(fd); return NULL; }
    size_t len = (size_t)status->st_size;
    char *bytes = malloc(len + 1);
    int complete = bytes && fread(bytes, 1, len, file) == len &&
                   fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (!complete) { free(bytes); return NULL; }
    bytes[len] = '\0';
    return bytes;
}

static int 保留原始备份(int dirfd, const char *name, const char *bytes, size_t len) {
    int fd = openat(dirfd, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        /* 上次可能已保留原件但还没完成修复。只复用字节完全相同的一份。 */
        if (errno != EEXIST) return 0;
        struct stat status;
        char *saved = 读普通备份(dirfd, name, &status);
        int same = saved && (size_t)status.st_size == len && memcmp(saved, bytes, len) == 0;
        free(saved);
        return same;
    }
    if (写完整备份(fd, bytes, len)) return 1;
    unlinkat(dirfd, name, 0);
    return 0;
}

static void 修复旧备份(int dirfd, const char *name) {
    struct stat before;
    char *bytes = 读普通备份(dirfd, name, &before);
    if (!bytes) return;
    size_t len = (size_t)before.st_size;
    char *clean = NULL;
    /* 内含 NUL 或另有 JSON 结构损坏的文件应保留，供手动恢复。 */
    if (memchr(bytes, '\0', len)) goto 完成;
    clean = utf8_清洗(bytes);
    if (!clean || memcmp(bytes, clean, len) == 0) goto 完成;

    cJSON *root = cJSON_ParseWithOpts(clean, NULL, 1);
    int session = cJSON_IsObject(root) &&
                  cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(root, "消息"));
    cJSON_Delete(root);
    if (!session) goto 完成;

    char raw[512], tmp[512];
    if (snprintf(raw, sizeof(raw), ".mxy-original-%s", name) >= (int)sizeof(raw) ||
        snprintf(tmp, sizeof(tmp), ".mxy-repair-%ld-%s", (long)getpid(), name) >= (int)sizeof(tmp))
        goto 完成;
    int fd = openat(dirfd, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, before.st_mode & 0777);
    if (fd < 0) goto 完成;

    struct stat current;
    if (写完整备份(fd, clean, len) && 保留原始备份(dirfd, raw, bytes, len) &&
        普通备份(dirfd, name, &current) && current.st_dev == before.st_dev &&
        current.st_ino == before.st_ino && current.st_size == before.st_size &&
        current.st_mtim.tv_sec == before.st_mtim.tv_sec &&
        current.st_mtim.tv_nsec == before.st_mtim.tv_nsec &&
        current.st_ctim.tv_sec == before.st_ctim.tv_sec &&
        current.st_ctim.tv_nsec == before.st_ctim.tv_nsec &&
        renameat(dirfd, tmp, dirfd, name) == 0) {
        log_debug("已清洗会话备份 %s（原始字节保存在 %s）", name, raw);
    } else {
        unlinkat(dirfd, tmp, 0);
    }

完成:
    free(clean);
    free(bytes);
}

long memory_other_instance(const Config *cfg) {
    char dir[MAX_PATH_LEN];
    config_session_dir(cfg, dir, sizeof(dir));
    DIR *d = opendir(dir);
    if (!d) return 0;
    long 找到 = 0;
    struct dirent *e;
    while (!找到 && (e = readdir(d)) != NULL) {
        size_t 长 = strlen(e->d_name);
        if (长 < 5 || strcmp(e->d_name + 长 - 5, ".lock")) continue;
        char 全[MAX_PATH_LEN * 2];
        if (snprintf(全, sizeof(全), "%s/%s", dir, e->d_name) >= (int)sizeof(全)) continue;
        FILE *f = fopen(全, "r");
        if (!f) continue;
        long pid = 0;
        if (fscanf(f, "%ld", &pid) != 1) pid = 0;
        fclose(f);
        if (pid > 0 && pid != (long)getpid() && kill((pid_t)pid, 0) == 0) 找到 = pid;
    }
    closedir(d);
    return 找到;
}

int memory_archive_conflict_backups(const Config *cfg, int keep, int *总数) {
    if (总数) *总数 = 0;
    if (keep < 1) keep = 20;
    char dir[MAX_PATH_LEN];
    config_session_dir(cfg, dir, sizeof(dir));
    DIR *d = opendir(dir);
    if (!d) return 0;

    struct 条目 { char 名[256]; long 时间; };
    struct 条目 *项 = NULL;
    int n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *名字 = e->d_name;
        if (名字[0] == '.' || !strstr(名字, ".json.external-")) continue;
        if (n >= cap) {
            cap = cap ? cap * 2 : 32;
            struct 条目 *新 = realloc(项, sizeof(*项) * (size_t)cap);
            if (!新) break;
            项 = 新;
        }
        char 全[MAX_PATH_LEN * 2];
        if (snprintf(全, sizeof(全), "%s/%s", dir, 名字) >= (int)sizeof(全)) continue;
        struct stat st;
        if (stat(全, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        snprintf(项[n].名, sizeof(项[n].名), "%s", 名字);
        项[n].时间 = (long)st.st_mtime;
        n++;
    }
    closedir(d);
    if (总数) *总数 = n;
    if (n <= keep) { free(项); return 0; }

    /* 按时间旧的在前，保留最新 keep 个 */
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (项[j].时间 < 项[i].时间) { struct 条目 t = 项[i]; 项[i] = 项[j]; 项[j] = t; }

    char 归档[MAX_PATH_LEN];
    snprintf(归档, sizeof(归档), "%s/05-交接/会话备份", cfg->workspace);
    int 移 = 0;
    for (int i = 0; i < n - keep; i++) {
        char 源[MAX_PATH_LEN * 2], 目标[MAX_PATH_LEN * 2];
        if (snprintf(源, sizeof(源), "%s/%s", dir, 项[i].名) >= (int)sizeof(源)) continue;
        if (mkdir_p(归档)) break;
        if (snprintf(目标, sizeof(目标), "%s/%s", 归档, 项[i].名) >= (int)sizeof(目标)) continue;
        struct stat 已存;
        if (stat(目标, &已存) == 0) continue;          /* 绝不覆盖已有备份 */
        if (rename(源, 目标) == 0) 移++;
    }
    free(项);
    return 移;
}

void memory_repair_legacy_backups(const Config *cfg) {
    char path[MAX_PATH_LEN];
    config_session_dir(cfg, path, sizeof(path));
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return; }

    struct dirent *entry;
    while ((entry = readdir(dir))) {
        const char *name = entry->d_name;
        const char *suffix = strstr(name, ".json.bak");
        if (name[0] == '.' || !suffix || suffix == name) continue;
        suffix += sizeof(".json.bak") - 1;
        if (*suffix == '\0' || (*suffix == '.' && suffix[1] != '\0' &&
                              suffix[1 + strspn(suffix + 1, "0123456789")] == '\0'))
            修复旧备份(fd, name);
    }
    closedir(dir);
}

int memory_valid_messages(const cJSON *messages) {
    if (!cJSON_IsArray(messages)) return 0;
    const cJSON *m;
    cJSON_ArrayForEach(m, messages) {
        const char *role = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "role"));
        const cJSON *content = cJSON_GetObjectItemCaseSensitive(m, "content");
        const cJSON *calls = cJSON_GetObjectItemCaseSensitive(m, "tool_calls");
        if (!cJSON_IsObject(m) || !role) return 0;
        if (strcmp(role, "assistant") && strcmp(role, "user") && strcmp(role, "tool") &&
            strcmp(role, "system") && strcmp(role, "developer")) return 0;
        if (calls) {
            if (strcmp(role, "assistant") || !cJSON_IsArray(calls)) return 0;
            const cJSON *call;
            cJSON_ArrayForEach(call, calls) {
                cJSON *fn = cJSON_GetObjectItemCaseSensitive(call, "function");
                if (!cJSON_IsString(cJSON_GetObjectItemCaseSensitive(call, "id")) ||
                    !cJSON_IsString(cJSON_GetObjectItemCaseSensitive(fn, "name")) ||
                    !cJSON_IsString(cJSON_GetObjectItemCaseSensitive(fn, "arguments"))) return 0;
            }
        }
        if (!cJSON_IsString(content) && !cJSON_IsArray(content) &&
            !((!content || cJSON_IsNull(content)) && cJSON_GetArraySize(calls) > 0)) return 0;
        if (!strcmp(role, "tool") && !cJSON_IsString(cJSON_GetObjectItemCaseSensitive(m, "tool_call_id"))) return 0;
    }
    return 1;
}

cJSON *memory_load_version(const Config *cfg, const char *sid, struct stat *version) {
    char path[MAX_PATH_LEN * 2];
    if (会话路径(cfg, sid, path, sizeof(path))) return NULL;
    struct stat st, after;
    if (stat(path, &st) || !S_ISREG(st.st_mode)) return NULL;
    size_t len;
    char *content = read_file(path, &len);
    if (!content) return NULL;
    cJSON *root = NULL;
    if (!memchr(content, 0, len) && stat(path, &after) == 0 && same_version(&st, &after))
        root = cJSON_ParseWithOpts(content, NULL, 1);
    free(content);
    cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "会话号");
    cJSON *title = cJSON_GetObjectItemCaseSensitive(root, "标题");
    if (!cJSON_IsObject(root) || (title && !cJSON_IsString(title)) ||
        (id && (!cJSON_IsString(id) || strcmp(id->valuestring, sid))) ||
        !memory_valid_messages(cJSON_GetObjectItemCaseSensitive(root, "消息"))) {
        cJSON_Delete(root);
        return NULL;
    }
    if (version) *version = st;
    return root;
}

cJSON *memory_load_session(const Config *cfg, const char *sid) {
    return memory_load_version(cfg, sid, NULL);
}

static int 按时间倒序(const void *a, const void *b) {
    const cJSON *ja = *(const cJSON **)a;
    const cJSON *jb = *(const cJSON **)b;
    cJSON *ta = cJSON_GetObjectItem(ja, "time");
    cJSON *tb = cJSON_GetObjectItem(jb, "time");
    const char *sa = cJSON_IsString(ta) ? ta->valuestring : "";
    const char *sb = cJSON_IsString(tb) ? tb->valuestring : "";
    return strcmp(sb, sa);   /* 倒序 */
}

cJSON *memory_list_sessions(const Config *cfg) {
    char dir[MAX_PATH_LEN];
    config_session_dir(cfg, dir, sizeof(dir));

    cJSON *arr = cJSON_CreateArray();
    if (!dir_exists(dir)) return arr;

    char **names = NULL;
    int n = 0;
    if (list_dir(dir, &names, &n) != 0) return arr;

    cJSON **items = calloc((size_t)(n > 0 ? n : 1), sizeof(cJSON *));
    int 有效 = 0;

    for (int i = 0; i < n; i++) {
        if (!str_ends(names[i], ".json")) continue;

        char *full = path_join(dir, names[i]);
        char *content = read_file(full, NULL);
        free(full);
        if (!content) continue;

        cJSON *root = cJSON_Parse(content);
        free(content);
        if (!root) continue;

        cJSON *item = cJSON_CreateObject();

        /* sid = 去掉 .json */
        char sid[256];
        snprintf(sid, sizeof(sid), "%s", names[i]);
        size_t l = strlen(sid);
        if (l > 5) sid[l - 5] = '\0';
        cJSON_AddStringToObject(item, "sid", sid);

        cJSON *t = cJSON_GetObjectItem(root, "标题");
        cJSON_AddStringToObject(item, "title",
                                cJSON_IsString(t) ? t->valuestring : "");

        cJSON *u = cJSON_GetObjectItem(root, "更新时间");
        cJSON_AddStringToObject(item, "time",
                                cJSON_IsString(u) ? u->valuestring : "");

        cJSON *msgs = cJSON_GetObjectItem(root, "消息");
        cJSON_AddNumberToObject(item, "count",
                                cJSON_IsArray(msgs) ? cJSON_GetArraySize(msgs) : 0);

        cJSON_Delete(root);
        items[有效++] = item;
    }

    if (有效 > 1) qsort(items, (size_t)有效, sizeof(cJSON *), 按时间倒序);
    for (int i = 0; i < 有效; i++) cJSON_AddItemToArray(arr, items[i]);
    free(items);
    free_list(names, n);

    return arr;
}

char *memory_guess_title(cJSON *messages) {
    if (!cJSON_IsArray(messages)) return str_dup("（无标题）");

    cJSON *m = NULL;
    cJSON_ArrayForEach(m, messages) {
        cJSON *role = cJSON_GetObjectItem(m, "role");
        if (!cJSON_IsString(role) || strcmp(role->valuestring, "user") != 0) continue;

        cJSON *c = cJSON_GetObjectItem(m, "content");
        if (!cJSON_IsString(c) || !c->valuestring) continue;

        /* 跳过交接注入的那条，它不是用户说的话 */
        if (str_starts(c->valuestring, "[上一轮的交接记录")) continue;

        /* 按 UTF-8 边界截断，绝不能切断中文字符 */
        size_t n = utf8_safe_len(c->valuestring, 60);
        char *t = str_dup_n(c->valuestring, n);
        /* 换行换成空格 */
        for (char *p = t; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
        return t;
    }
    return str_dup("（无标题）");
}

/* ============================================================
 * 交接文档
 * ============================================================ */

static void 交接文件(Config *cfg, char *out, size_t n) {
    char dir[MAX_PATH_LEN];
    config_handoff_dir(cfg, dir, sizeof(dir));
    snprintf(out, n, "%s/AGENTS.md", dir);
}

void memory_init_handoff(const Config *cfg) {
    char dir[MAX_PATH_LEN];
    config_handoff_dir(cfg, dir, sizeof(dir));
    mkdir_p(dir);

    char path[MAX_PATH_LEN];
    交接文件((Config *)cfg, path, sizeof(path));
    if (file_exists(path)) return;

    StrBuf sb;
    sb_init(&sb);
    sb_append(&sb, "# 全局交接\n\n");
    sb_append(&sb, "> 这份文件是给下一个窗口的 AI 看的。\n");
    sb_append(&sb, "> 每次开新对话会自动读进上下文，你不用重复交代背景。\n\n");
    sb_append(&sb, "## 当前在做什么\n\n（还没开始）\n\n");
    sb_append(&sb, "## 最近完成\n\n（暂无）\n\n");
    sb_append(&sb, "## 下一步\n\n（暂无）\n\n");
    sb_append(&sb, "## 重要约定\n\n");
    sb_printf(&sb, "- 工作区：%s\n", cfg->workspace);
    sb_append(&sb, "- 源码放 01-源码，文档放 02-文档，临时文件放 03-临时，成品放 04-成品\n");
    sb_append(&sb, "- 做完一件事，主动更新本文件的「最近完成」和「下一步」\n");

    int lock = memory_lock_target(path);
    if (lock >= 0) {
        if (access(path, F_OK) != 0 && errno == ENOENT && sb.data)
            memory_atomic_write(path, sb.data, sb.len);
        memory_unlock_target(lock);
    }
    sb_free(&sb);
}

char *memory_read_handoff(const Config *cfg) {
    char path[MAX_PATH_LEN];
    交接文件((Config *)cfg, path, sizeof(path));

    if (!file_exists(path)) return str_dup("");

    char *content = read_file(path, NULL);
    if (!content) return str_dup("");

    /*
     * 太长截断。上限可配（HANDOFF_MAX_BYTES，默认 12000）。
     *
     * 老版本硬编码 6000，交接文档一长就会把「重要约定 / 硬规则」这类
     * 最该看见的内容切掉，而且被切掉的部分不会有任何提示。
     * 现在默认放宽到 12000，并保留 utf8_safe_len() 保证不切出半个汉字。
     */
    size_t 上限 = (cfg->handoff_max_bytes > 0) ? (size_t)cfg->handoff_max_bytes : 6000;
    if (strlen(content) > 上限) {
        content[utf8_safe_len(content, 上限)] = '\0';
        char *r = str_dup(content);
        free(content);
        StrBuf sb;
        sb_init(&sb);
        sb_append(&sb, r);
        sb_printf(&sb, "\n...（交接文档超过 %zu 字节，已截断）", 上限);
        free(r);
        return sb_take(&sb);
    }
    return content;
}

char *memory_read_full_handoff(const Config *cfg) {
    char path[MAX_PATH_LEN * 2];
    交接文件((Config *)cfg, path, sizeof(path));
    size_t len;
    char *old = read_file(path, &len);
    if (!old && errno == ENOENT) return str_dup("");
    if (old && memchr(old, 0, len)) { free(old); return NULL; }
    return old;
}

int memory_replace_handoff(const Config *cfg, const char *expected, const char *content) {
    if (!content || strlen(content) < 20) return -1;
    char dir[MAX_PATH_LEN], path[MAX_PATH_LEN * 2], backup[MAX_PATH_LEN * 2 + 8];
    config_handoff_dir(cfg, dir, sizeof(dir));
    if (mkdir_p(dir) != 0) return -1;
    交接文件((Config *)cfg, path, sizeof(path));
    snprintf(backup, sizeof(backup), "%s.bak", path);
    int fd = memory_lock_target(path);
    if (fd < 0) return -1;
    int rc = -1;
    struct stat st;
    int exists = stat(path, &st) == 0;
    if (exists || errno == ENOENT) {
        char *old = memory_read_full_handoff(cfg);
        if (old && (!expected || !strcmp(expected, old)) &&
            (!exists || memory_atomic_write(backup, old, strlen(old)) == 0))
            rc = memory_atomic_write(path, content, strlen(content));
        free(old);
    }
    memory_unlock_target(fd);
    return rc;
}

int memory_write_handoff(const Config *cfg, const char *content) {
    return memory_replace_handoff(cfg, NULL, content);
}

/* ============================================================
 * 工作区快照
 * ============================================================ */

static void 遍历快照(StrBuf *sb, const char *root, const char *rel,
                     int depth, int *lines, int max_lines) {
    if (*lines >= max_lines) return;

    char *full = rel[0] ? path_join(root, rel) : str_dup(root);

    char **names = NULL;
    int n = 0;
    if (list_dir(full, &names, &n) != 0) {
        free(full);
        return;
    }

    /* 排序 */
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (strcmp(names[i], names[j]) > 0) {
                char *t = names[i]; names[i] = names[j]; names[j] = t;
            }

    for (int i = 0; i < n && *lines < max_lines; i++) {
        if (names[i][0] == '.') continue;
        if (!strcmp(names[i], "04-成品") && depth == 0) { /* 照样列 */ }

        char *child_rel = rel[0] ? path_join(rel, names[i]) : str_dup(names[i]);
        char *child_full = path_join(root, child_rel);

        if (dir_exists(child_full)) {
            for (int k = 0; k < depth; k++) sb_append(sb, "  ");
            sb_printf(sb, "%s/\n", names[i]);
            (*lines)++;
            if (depth < 2) 遍历快照(sb, root, child_rel, depth + 1, lines, max_lines);
        } else {
            for (int k = 0; k < depth; k++) sb_append(sb, "  ");
            sb_printf(sb, "%s\n", names[i]);
            (*lines)++;
        }

        free(child_rel);
        free(child_full);
    }

    free_list(names, n);
    free(full);
}

char *memory_workspace_snapshot(const Config *cfg, int max_lines) {
    StrBuf sb;
    sb_init(&sb);
    int lines = 0;
    遍历快照(&sb, cfg->workspace, "", 0, &lines, max_lines);

    if (lines == 0) {
        sb_free(&sb);
        return str_dup("（空工作区）");
    }
    if (lines >= max_lines) sb_append(&sb, "...（目录太多，已截断）\n");
    return sb_take(&sb);
}
