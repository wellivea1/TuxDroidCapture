#define _POSIX_C_SOURCE 200809L

#include "tdc/config_store.h"

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void set_err(char out_err[TDC_STORE_ERROR_MAX], const char *msg, int errnum) {
    if (out_err == NULL) {
        return;
    }
    if (errnum != 0) {
        snprintf(out_err, TDC_STORE_ERROR_MAX, "%s: %s", msg, strerror(errnum));
    } else {
        snprintf(out_err, TDC_STORE_ERROR_MAX, "%s", msg);
    }
}

static bool mkdir_p(const char *dir_path, mode_t mode) {
    char tmp[TDC_STORE_PATH_MAX];
    size_t len = strlen(dir_path);
    if (len == 0 || len >= sizeof(tmp)) {
        errno = ENAMETOOLONG;
        return false;
    }
    memcpy(tmp, dir_path, len + 1);
    while (len > 1 && tmp[len - 1] == '/') {
        tmp[--len] = '\0';
    }
    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
                return false;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
        return false;
    }
    return true;
}

static void fsync_parent_dir(const char *path) {
    char copy[TDC_STORE_PATH_MAX];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(copy)) {
        return;
    }
    memcpy(copy, path, len + 1);
    const char *dir = dirname(copy);
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        (void)fsync(dfd);
        close(dfd);
    }
}

TdcStoreStatus tdc_config_store_default_path(char out_path[TDC_STORE_PATH_MAX],
                                             char out_err[TDC_STORE_ERROR_MAX]) {
    if (out_path == NULL) {
        set_err(out_err, "Output path buffer is NULL", 0);
        return TDC_STORE_INVALID_ARG;
    }
    const char *xdg = getenv("XDG_CONFIG_HOME");
    int n = -1;
    if (xdg != NULL && xdg[0] == '/') {
        n = snprintf(out_path, TDC_STORE_PATH_MAX, "%s/tuxdroid-capture/config.toml", xdg);
    } else {
        const char *home = getenv("HOME");
        if (home == NULL || home[0] != '/') {
            set_err(out_err, "Cannot resolve XDG_CONFIG_HOME or HOME", 0);
            return TDC_STORE_IO_ERROR;
        }
        n = snprintf(out_path, TDC_STORE_PATH_MAX, "%s/.config/tuxdroid-capture/config.toml", home);
    }
    if (n < 0 || (size_t)n >= TDC_STORE_PATH_MAX) {
        set_err(out_err, "Configuration path exceeds limit", 0);
        return TDC_STORE_INVALID_ARG;
    }
    if (out_err != NULL) {
        out_err[0] = '\0';
    }
    return TDC_STORE_OK;
}

TdcStoreStatus tdc_config_store_read(const char *path,
                                     char **out_data,
                                     size_t *out_len,
                                     char out_err[TDC_STORE_ERROR_MAX]) {
    if (path == NULL || out_data == NULL || out_len == NULL) {
        set_err(out_err, "Invalid read arguments", 0);
        return TDC_STORE_INVALID_ARG;
    }
    *out_data = NULL;
    *out_len = 0;

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            if (out_err != NULL) {
                out_err[0] = '\0';
            }
            return TDC_STORE_NOT_FOUND;
        }
        set_err(out_err, "Failed to open config file", errno);
        return TDC_STORE_IO_ERROR;
    }

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        int e = errno;
        close(fd);
        set_err(out_err, "Config path is not a regular file", e);
        return TDC_STORE_IO_ERROR;
    }
    if (st.st_size < 0 || (uint64_t)st.st_size > (uint64_t)TDC_STORE_MAX_BYTES) {
        close(fd);
        set_err(out_err, "Config file exceeds 1 MiB safety limit", 0);
        return TDC_STORE_TOO_LARGE;
    }

    size_t expected = (size_t)st.st_size;
    char *buf = malloc(expected + 1u);
    if (buf == NULL) {
        close(fd);
        set_err(out_err, "Out of memory reading config", ENOMEM);
        return TDC_STORE_IO_ERROR;
    }

    size_t total = 0;
    while (total < expected) {
        ssize_t r = read(fd, buf + total, expected - total);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            int e = errno;
            free(buf);
            close(fd);
            set_err(out_err, "Error reading config file", e);
            return TDC_STORE_IO_ERROR;
        }
        if (r == 0) {
            break;
        }
        total += (size_t)r;
    }
    close(fd);

    buf[total] = '\0';
    *out_data = buf;
    *out_len = total;
    if (out_err != NULL) {
        out_err[0] = '\0';
    }
    return TDC_STORE_OK;
}

static bool write_all(int fd, const char *data, size_t len) {
    size_t offset = 0;
    while (offset < len) {
        ssize_t w = write(fd, data + offset, len - offset);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        offset += (size_t)w;
    }
    return true;
}

TdcStoreStatus tdc_config_store_write_atomic(const char *path,
                                             const char *data,
                                             size_t len,
                                             char out_err[TDC_STORE_ERROR_MAX]) {
    if (path == NULL || (data == NULL && len > 0) || len > TDC_STORE_MAX_BYTES) {
        set_err(out_err, "Invalid write arguments", 0);
        return TDC_STORE_INVALID_ARG;
    }

    char dir_copy[TDC_STORE_PATH_MAX];
    size_t path_len = strlen(path);
    if (path_len == 0 || path_len >= sizeof(dir_copy)) {
        set_err(out_err, "Config path too long", 0);
        return TDC_STORE_INVALID_ARG;
    }
    memcpy(dir_copy, path, path_len + 1);
    const char *parent = dirname(dir_copy);
    if (!mkdir_p(parent, 0700)) {
        set_err(out_err, "Failed to create config directory", errno);
        return TDC_STORE_IO_ERROR;
    }

    char tmp_path[TDC_STORE_PATH_MAX];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", path, (long)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp_path)) {
        set_err(out_err, "Temporary config path too long", 0);
        return TDC_STORE_INVALID_ARG;
    }

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        set_err(out_err, "Failed to create temporary config file", errno);
        return TDC_STORE_IO_ERROR;
    }

    bool ok = write_all(fd, data, len) && (fsync(fd) == 0);
    int saved_err = ok ? 0 : errno;
    if (close(fd) != 0 && ok) {
        ok = false;
        saved_err = errno;
    }
    if (!ok) {
        unlink(tmp_path);
        set_err(out_err, "Failed writing temporary config file", saved_err);
        return TDC_STORE_IO_ERROR;
    }
    if (rename(tmp_path, path) != 0) {
        saved_err = errno;
        unlink(tmp_path);
        set_err(out_err, "Failed replacing config file atomically", saved_err);
        return TDC_STORE_IO_ERROR;
    }
    fsync_parent_dir(path);
    if (out_err != NULL) {
        out_err[0] = '\0';
    }
    return TDC_STORE_OK;
}

TdcStoreStatus tdc_config_store_backup(const char *path,
                                       uint32_t from_version,
                                       char out_err[TDC_STORE_ERROR_MAX]) {
    if (path == NULL) {
        set_err(out_err, "Invalid backup path", 0);
        return TDC_STORE_INVALID_ARG;
    }
    char bak_path[TDC_STORE_PATH_MAX];
    int n = snprintf(bak_path, sizeof(bak_path), "%s.v%u.bak", path, (unsigned)from_version);
    if (n < 0 || (size_t)n >= sizeof(bak_path)) {
        set_err(out_err, "Backup path too long", 0);
        return TDC_STORE_INVALID_ARG;
    }

    char *data = NULL;
    size_t len = 0;
    TdcStoreStatus rd = tdc_config_store_read(path, &data, &len, out_err);
    if (rd != TDC_STORE_OK) {
        return rd;
    }

    int fd = open(bak_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        int e = errno;
        free(data);
        if (e == EEXIST) {
            if (out_err != NULL) {
                out_err[0] = '\0';
            }
            return TDC_STORE_OK;
        }
        set_err(out_err, "Failed to create migration backup", e);
        return TDC_STORE_IO_ERROR;
    }

    bool ok = write_all(fd, data, len) && (fsync(fd) == 0);
    int saved_err = ok ? 0 : errno;
    if (close(fd) != 0 && ok) {
        ok = false;
        saved_err = errno;
    }
    free(data);
    if (!ok) {
        unlink(bak_path);
        set_err(out_err, "Failed writing migration backup", saved_err);
        return TDC_STORE_IO_ERROR;
    }
    fsync_parent_dir(bak_path);
    if (out_err != NULL) {
        out_err[0] = '\0';
    }
    return TDC_STORE_OK;
}
