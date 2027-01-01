#include "media_views.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cJSON.h>

static MediaView g_views[MEDIA_MAX_VIEWS];
static int g_next_view_id;

static char *dup_text(const char *text) {
    const size_t len = strlen(text);
    char *out = malloc(len + 1);
    if (out != NULL) memcpy(out, text, len + 1);
    return out;
}

static void free_fields(MediaView *v) {
    free(v->spec);
    free(v->title);
    free(v->frame_png);
    free(v->snap_png);
    memset(v, 0, sizeof(*v));
}

void media_views_reset(void) {
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        free_fields(&g_views[i]);
    }
    g_next_view_id = 0;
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

MediaView *media_views_alloc_snap(const MediaView *base) {
    if (base == NULL || base->id[0] == '\0') return NULL;
    char id[sizeof(base->id)];
    snprintf(id, sizeof(id), "%.*s-snap", (int)(sizeof(base->id) - 6), base->id);
    if (media_views_find(id) != NULL) return NULL;
    char *spec = dup_text(base->spec != NULL ? base->spec : "");
    char *title = dup_text(base->title != NULL ? base->title : "");
    if (spec == NULL || title == NULL) {
        free(spec);
        free(title);
        return NULL;
    }
    for (int i = 0; i < MEDIA_MAX_VIEWS; i++) {
        if (g_views[i].used) continue;
        MediaView *v = &g_views[i];
        memset(v, 0, sizeof(*v));
        v->used = true;
        v->kind = base->kind;
        v->spec = spec;
        v->title = title;
        snprintf(v->id, sizeof(v->id), "%s", id);
        return v;
    }
    free(spec);
    free(title);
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
        /* One counter across all kinds: chart-1, web-2, image-3, … */
        snprintf(v->id, sizeof(v->id), "%s-%d", media_kind_name(kind), ++g_next_view_id);
        return v;
    }
    return NULL;
}

void media_views_hold_frame(MediaView *view, const char *png, int width, int height, unsigned long long frame_no) {
    if (view == NULL || png == NULL) return;
    char *copy = malloc(strlen(png) + 1);
    if (copy == NULL) return;
    memcpy(copy, png, strlen(png) + 1);
    free(view->frame_png);
    view->frame_png = copy;
    view->frame_width = width;
    view->frame_height = height;
    view->frame_no = frame_no;
}

void media_views_free(MediaView *view) {
    if (view == NULL) return;
    free_fields(view);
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
        snprintf(err, errlen, "media_web needs a url");
        return NULL;
    }
    char *spec = spec_with_string("url", url);
    if (spec == NULL) snprintf(err, errlen, "out of memory");
    return spec;
}

char *media_spec_chart(const cJSON *spec_in, char *err, size_t errlen) {
    if (spec_in == NULL) {
        snprintf(err, errlen, "media_chart needs a JSON object or array in spec");
        return NULL;
    }
    cJSON *chart = NULL;
    if (cJSON_IsString(spec_in) && spec_in->valuestring != NULL) {
        if (spec_in->valuestring[0] == '\0') {
            snprintf(err, errlen, "media_chart needs a JSON object or array in spec");
            return NULL;
        }
        chart = cJSON_Parse(spec_in->valuestring);
    } else {
        chart = cJSON_Duplicate(spec_in, 1);
    }
    if (chart == NULL || (!cJSON_IsObject(chart) && !cJSON_IsArray(chart))) {
        cJSON_Delete(chart);
        snprintf(err, errlen, "media_chart needs a JSON object or array in spec");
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
        snprintf(err, errlen, "media_image needs a path");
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

char *media_title_web(const char *url) { return dup_text(url); }
char *media_title_chart(void) { return dup_text("chart"); }

char *media_title_image(const char *path) {
    const char *slash = strrchr(path, '/');
    return dup_text(slash != NULL ? slash + 1 : path);
}

char *media_title_custom(const char *title) {
    size_t len = strlen(title);
    if (len > MEDIA_TITLE_MAX) len = MEDIA_TITLE_MAX;
    char *out = malloc(len + 1);
    if (out == NULL) return NULL;
    memcpy(out, title, len);
    out[len] = '\0';
    return out;
}
