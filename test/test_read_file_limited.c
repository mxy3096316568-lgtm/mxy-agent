#define _GNU_SOURCE
#include "../src/util.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void write_all(FILE *f, const void *data, size_t len) {
    assert(fwrite(data, 1, len, f) == len);
    assert(fflush(f) == 0);
}

int main(void) {
    /* 9.1.32：不写死 Termux 目录 —— 认 TMPDIR，退到底下的 .mxy 临时目录 */
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
    char path[512];
    snprintf(path, sizeof(path), "%s/mxy-read-limit-XXXXXX", tmpdir);
    int fd = mkstemp(path);
    assert(fd >= 0);
    FILE *f = fdopen(fd, "wb");
    assert(f != NULL);

    const char content[] = "abcdef";
    write_all(f, content, sizeof(content) - 1);
    assert(fclose(f) == 0);

    size_t n = 999;
    int truncated = 9;
    char *s = read_file_limited(path, 3, &n, &truncated);
    assert(s != NULL && strcmp(s, "abc") == 0);
    assert(n == 3 && truncated == 1);
    free(s);

    n = 999; truncated = 9;
    s = read_file_limited(path, 6, &n, &truncated);
    assert(s != NULL && strcmp(s, content) == 0);
    assert(n == 6 && truncated == 0);
    free(s);

    n = 999; truncated = 9;
    s = read_file_limited(path, 0, &n, &truncated);
    assert(s != NULL && strcmp(s, "") == 0);
    assert(n == 0 && truncated == 1);
    free(s);

    n = 999;
    s = read_file(path, &n);
    assert(s != NULL && strcmp(s, content) == 0 && n == 6);
    free(s);

    /* 文件远大于读取预算时，仍只取前缀。 */
    assert(truncate(path, 256 * 1024 * 1024) == 0);
    s = read_file_limited(path, 6, &n, &truncated);
    assert(s != NULL && strcmp(s, content) == 0);
    assert(n == 6 && truncated == 1);
    free(s);

    assert(unlink(path) == 0);
    puts("read_file_limited: all tests passed");
    return 0;
}
