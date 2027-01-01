#define _GNU_SOURCE 1
#include "snapshot.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cJSON.h>

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

unsigned char *snapshot_base64_decode(const char *text, size_t *out_len) {
    if (text == NULL || out_len == NULL) return NULL;
    const size_t n = strlen(text);
    if (n == 0 || n % 4 != 0) return NULL;
    unsigned char *out = malloc(n / 4 * 3);
    if (out == NULL) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < n; i += 4) {
        const int last = i + 4 == n;
        int v[4];
        for (int k = 0; k < 4; k++) {
            const char c = text[i + k];
            if (c == '=') {
                if (!last || k < 2) {
                    free(out);
                    return NULL;
                }
                v[k] = -1;
            } else {
                v[k] = b64_val(c);
                if (v[k] < 0) {
                    free(out);
                    return NULL;
                }
            }
        }
        if (v[2] < 0 && v[3] >= 0) { /* "x=y=" is malformed */
            free(out);
            return NULL;
        }
        const unsigned triple = ((unsigned)v[0] << 18) | ((unsigned)v[1] << 12) |
                                ((unsigned)(v[2] < 0 ? 0 : v[2]) << 6) | (unsigned)(v[3] < 0 ? 0 : v[3]);
        const size_t take = 3 - (size_t)(v[2] < 0) - (size_t)(v[3] < 0);
        for (size_t k = 0; k < take; k++) out[o++] = (unsigned char)(triple >> (16 - 8 * k));
    }
    *out_len = o;
    return out;
}

/* mkdir -p for the snapshot directory. */
static void mkdir_parents(const char *path) {
    char tmp[4096];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(tmp, 0700);
        *p = '/';
    }
    mkdir(tmp, 0700);
}

static int write_all(int fd, const unsigned char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = write(fd, data + sent, len - sent);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return -1;
    }
    return 0;
}

const unsigned char SNAPSHOT_PNG_SIGNATURE[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};

int snapshot_is_png(const unsigned char *data, size_t len) {
    return data != NULL && len >= sizeof(SNAPSHOT_PNG_SIGNATURE) &&
           memcmp(data, SNAPSHOT_PNG_SIGNATURE, sizeof(SNAPSHOT_PNG_SIGNATURE)) == 0;
}

/* A PNG's IHDR is always its first chunk: the 8-byte signature, a 4-byte
 * length, "IHDR", then the width and height as big-endian 32-bit integers. */
int snapshot_png_size(const unsigned char *data, size_t len, int *width, int *height) {
    if (!snapshot_is_png(data, len) || len < 24) return -1;
    if (memcmp(data + 12, "IHDR", 4) != 0) return -1;
    const unsigned char *p = data + 16;
    const unsigned long w = ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16) |
                            ((unsigned long)p[2] << 8) | (unsigned long)p[3];
    const unsigned long h = ((unsigned long)p[4] << 24) | ((unsigned long)p[5] << 16) |
                            ((unsigned long)p[6] << 8) | (unsigned long)p[7];
    if (w == 0 || h == 0) return -1;
    if (width != NULL) *width = (int)w;
    if (height != NULL) *height = (int)h;
    return 0;
}

int snapshot_fit(int want_w, int want_h, int nat_w, int nat_h, int *out_w, int *out_h) {
    if (nat_w <= 0 || nat_h <= 0) return -1;
    double scale = 1.0;
    if (want_w > 0) {
        const double s = (double)want_w / (double)nat_w;
        if (s < scale) scale = s;
    }
    if (want_h > 0) {
        const double s = (double)want_h / (double)nat_h;
        if (s < scale) scale = s;
    }
    int w = (int)((double)nat_w * scale + 0.5);
    int h = (int)((double)nat_h * scale + 0.5);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (out_w != NULL) *out_w = w;
    if (out_h != NULL) *out_h = h;
    return 0;
}

/* One-line reason for the caller's tool reply, when `err` is usable. */
static void set_error(char *err, size_t errlen, const char *view, const char *what) {
    if (err == NULL || errlen == 0) return;
    snprintf(err, errlen, "snapshot of view %s: %s", view != NULL ? view : "?", what);
}

int snapshot_write_b64(const char *dir, const char *view, int request, const char *b64, char *out_path,
                       size_t out_path_len, int *out_w, int *out_h, char *err, size_t errlen) {
    if (dir == NULL || dir[0] == '\0' || view == NULL || b64 == NULL || out_path == NULL) return -1;
    size_t len = 0;
    unsigned char *png = snapshot_base64_decode(b64, &len);
    if (png == NULL) {
        set_error(err, errlen, view, "the png field is not valid base64");
        return -1;
    }
    if (!snapshot_is_png(png, len)) {
        free(png);
        set_error(err, errlen, view, "the png field is not a PNG");
        return -1;
    }
    if (snapshot_png_size(png, len, out_w, out_h) != 0) {
        free(png);
        set_error(err, errlen, view, "the png field has no readable IHDR");
        return -1;
    }
    mkdir_parents(dir);
    snprintf(out_path, out_path_len, "%s/%s-%d.png", dir, view, request);
    const int fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        free(png);
        set_error(err, errlen, view, "the file could not be created");
        return -1;
    }
    const int rc = write_all(fd, png, len);
    close(fd);
    free(png);
    if (rc != 0) {
        remove(out_path);
        set_error(err, errlen, view, "the file could not be written");
        return -1;
    }
    return 0;
}

char *snapshot_result_json(const char *view, const char *path, int width, int height, const SnapshotLayout *layout,
                           const char *warning, const char *embed, const char *note) {
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return NULL;
    cJSON_AddStringToObject(root, "view", view != NULL ? view : "");
    cJSON *image = cJSON_AddObjectToObject(root, "image");
    if (image == NULL) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON_AddStringToObject(image, "path", path != NULL ? path : "");
    cJSON_AddNumberToObject(root, "width", width);
    cJSON_AddNumberToObject(root, "height", height);
    if (layout != NULL) {
        cJSON *lay = cJSON_AddObjectToObject(root, "layout");
        if (lay != NULL) {
            cJSON_AddNumberToObject(lay, "cols", layout->cols);
            cJSON_AddNumberToObject(lay, "rows", layout->rows);
            cJSON_AddNumberToObject(lay, "ratio", layout->ratio);
            cJSON_AddNumberToObject(lay, "css_width", layout->css_width);
            cJSON_AddNumberToObject(lay, "css_height", layout->css_height);
        }
    }
    if (warning != NULL && warning[0] != '\0') cJSON_AddStringToObject(root, "warning", warning);
    if (embed != NULL) {
        cJSON_AddStringToObject(root, "embed", embed);
        if (note != NULL) cJSON_AddStringToObject(root, "note", note);
    }
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return text;
}

void snapshot_prune(const char *dir, int max_age_days) {
    if (dir == NULL || dir[0] == '\0' || max_age_days <= 0) return;
    DIR *d = opendir(dir);
    if (d == NULL) return;
    const time_t cutoff = time(NULL) - (time_t)max_age_days * 86400;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *name = ent->d_name;
        const size_t len = strlen(name);
        if (len < 5 || strcmp(name + len - 4, ".png") != 0) continue;
        char path[4096];
        snprintf(path, sizeof(path), "%s/%s", dir, name);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (st.st_mtime < cutoff) remove(path);
    }
    closedir(d);
}
