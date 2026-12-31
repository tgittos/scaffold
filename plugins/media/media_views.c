#include "media_views.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cJSON.h>

static MediaView g_views[MEDIA_MAX_VIEWS];

void media_views_reset(void) {
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        free(g_views[i].spec);
        free(g_views[i].title);
        memset(&g_views[i], 0, sizeof(g_views[i]));
    }
}

int media_views_count(void) {
    int n = 0;
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        if (g_views[i].used) n++;
    }
    return n;
}

MediaView *media_views_at(int index) {
    if (index < 0 || index >= MEDIA_MAX_VIEWS) return NULL;
    return g_views[index].used ? &g_views[index] : NULL;
}

MediaView *media_views_find(const char *id) {
    if (id == NULL) return NULL;
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        if (g_views[i].used && strcmp(g_views[i].id, id) == 0) return &g_views[i];
    }
    return NULL;
}

MediaView *media_views_alloc(MediaKind kind, char *spec, char *title) {
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        if (g_views[i].used) continue;
        MediaView *v = &g_views[i];
        memset(v, 0, sizeof(*v));
        v->used = true;
        v->kind = kind;
        v->spec = spec;
        v->title = title;
        snprintf(v->id, sizeof(v->id), "v%d", i + 1);
        return v;
    }
    return NULL;
}

void media_views_free(MediaView *view) {
    if (view == NULL) return;
    free(view->spec);
    free(view->title);
    memset(view, 0, sizeof(*view));
}

const char *media_kind_name(MediaKind kind) {
    switch (kind) {
        case MEDIA_KIND_WEB: return "web";
        case MEDIA_KIND_CHART: return "chart";
        case MEDIA_KIND_IMAGE: return "image";
    }
    return "media";
}

/* Wrap `key` with a JSON value into a one-key spec object. */
static char *spec_with_string(const char *key, const char *value) {
    cJSON *spec = cJSON_CreateObject();
    if (spec == NULL) return NULL;
    if (!cJSON_AddStringToObject(spec, key, value)) {
        cJSON_Delete(spec);
        return NULL;
    }
    char *text = cJSON_PrintUnformatted(spec);
    cJSON_Delete(spec);
    return text;
}

char *media_spec_web(const char *url, char *err, size_t errlen) {
    if (url == NULL || url[0] == '\0') {
        snprintf(err, errlen, "usage: /web <url>");
        return NULL;
    }
    char *spec = spec_with_string("url", url);
    if (spec == NULL) snprintf(err, errlen, "out of memory");
    return spec;
}

char *media_spec_chart(const char *json, char *err, size_t errlen) {
    if (json == NULL || json[0] == '\0') {
        snprintf(err, errlen, "usage: /chart <chart json option>, e.g. /chart {\"series\":[]}");
        return NULL;
    }
    cJSON *chart = cJSON_Parse(json);
    if (chart == NULL || (!cJSON_IsObject(chart) && !cJSON_IsArray(chart))) {
        cJSON_Delete(chart);
        snprintf(err, errlen, "/chart needs a JSON object or array");
        return NULL;
    }
    cJSON *spec = cJSON_CreateObject();
    if (spec == NULL) {
        cJSON_Delete(chart);
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    cJSON_AddItemToObject(spec, "chart", chart);
    char *text = cJSON_PrintUnformatted(spec);
    cJSON_Delete(spec);
    if (text == NULL) snprintf(err, errlen, "out of memory");
    return text;
}

char *media_spec_image(const char *path, char *err, size_t errlen) {
    if (path == NULL || path[0] == '\0') {
        snprintf(err, errlen, "usage: /image <path>");
        return NULL;
    }
    char resolved[4096];
    if (realpath(path, resolved) == NULL) {
        snprintf(err, errlen, "no such file: %s", path);
        return NULL;
    }
    struct stat st;
    if (stat(resolved, &st) != 0 || !S_ISREG(st.st_mode)) {
        snprintf(err, errlen, "not a regular file: %s", path);
        return NULL;
    }
    if (access(resolved, R_OK) != 0) {
        snprintf(err, errlen, "cannot read %s", path);
        return NULL;
    }
    char *spec = spec_with_string("image", resolved);
    if (spec == NULL) snprintf(err, errlen, "out of memory");
    return spec;
}

static char *dup_text(const char *text) {
    const size_t len = strlen(text);
    char *out = malloc(len + 1);
    if (out != NULL) memcpy(out, text, len + 1);
    return out;
}

char *media_title_web(const char *url) { return dup_text(url); }
char *media_title_chart(void) { return dup_text("chart"); }

char *media_title_image(const char *path) {
    const char *slash = strrchr(path, '/');
    return dup_text(slash != NULL ? slash + 1 : path);
}
