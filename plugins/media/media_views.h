/*
 * media_views — the plugin's registry of open media views and the mapping
 * from a slash command to a `tg serve` `open` spec.
 *
 * A view id is the same string on both sides ("v1", "v2", …), and matches what
 * both core and tg accept: [A-Za-z0-9_-]{1,64}. A view is allocated when a
 * command arrives, before core's media/ready has granted its cell budget; the
 * budget from media/ready (and later media/resize) is what reaches tg as
 * `open {cols, rows}` and `resize {cols, rows}`.
 */
#ifndef MEDIA_VIEWS_H
#define MEDIA_VIEWS_H

#include <stdbool.h>
#include <stddef.h>

#define MEDIA_MAX_VIEWS 4
/* The budget a command asks core for; core clamps it to the transcript. */
#define MEDIA_ASK_COLS 60
#define MEDIA_ASK_ROWS 12

typedef enum { MEDIA_KIND_WEB, MEDIA_KIND_CHART, MEDIA_KIND_IMAGE } MediaKind;

typedef struct {
    bool used;
    char id[8];
    MediaKind kind;
    char *spec;     /* the tg `open` spec object, as JSON text */
    char *title;    /* what media/open shows for the block */
    int cols;       /* the granted budget: 0 until media/ready */
    int rows;
    bool ready;     /* media/ready arrived */
    bool graphics;  /* media/ready granted graphics */
    bool opened;    /* the tg `open` request was sent */
} MediaView;

void media_views_reset(void);
int media_views_count(void);
MediaView *media_views_at(int index);

/* Claim a view slot for `spec` and `title` (both owned by the registry after
 * the call). Returns NULL when all MEDIA_MAX_VIEWS slots are in use. */
MediaView *media_views_alloc(MediaKind kind, char *spec, char *title);
MediaView *media_views_find(const char *id);

/* Send the view's `close` bookkeeping and release its slot. */
void media_views_free(MediaView *view);

const char *media_kind_name(MediaKind kind);

/* Command → tg `open` spec. Each returns a malloc'd JSON object string, or
 * NULL with `err` set to a one-line message for the user. */
char *media_spec_web(const char *url, char *err, size_t errlen);
char *media_spec_chart(const char *json, char *err, size_t errlen);
char *media_spec_image(const char *path, char *err, size_t errlen);

/* The block title for a command's argument (malloc'd). */
char *media_title_web(const char *url);
char *media_title_chart(void);
char *media_title_image(const char *path);

#endif
