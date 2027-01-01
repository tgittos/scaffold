/*
 * media_views — the plugin's registry of media views and the mapping from a
 * model tool's arguments to a `tg serve` `open` spec.
 *
 * A view id is the same string on both sides ("chart-1", "web-2", "image-3",
 * …), taken from one counter so every open gets a distinct id, and matches
 * what both core and tg accept: [A-Za-z0-9_-]{1,64}. A view is allocated when
 * a tool call arrives, before core's media/ready has granted its cell budget;
 * the budget from media/ready (and later media/resize) is the block's box in
 * the REPL, cut down to the terminal (or to the pixel size a tool call asked
 * for), and that is what reaches tg as `open {cols, rows}` and
 * `resize {cols, rows}`.
 *
 * The registry has more slots than core's 4-view cap so a contested open can
 * still be sent: core answers the fifth `media/open` with
 * `media/close {view, reason:"too many views"}`, and the plugin then forgets
 * the view. The id counter is never reset by a close, so ids stay distinct.
 */
#ifndef MEDIA_VIEWS_H
#define MEDIA_VIEWS_H

#include <stdbool.h>
#include <stddef.h>

#include <cJSON.h>

/* Core's cap is 4 live views; the plugin keeps a few extra transient slots
 * for views core is about to refuse with media/close. */
#define MEDIA_MAX_VIEWS 8
/* The budget a command asks core for: the default view box (the headless
 * default's 100x30 cells). Core grants it in media/ready and the plugin cuts
 * it down to the terminal (and to the pixel size a tool call asked for). */
#define MEDIA_ASK_COLS 100
#define MEDIA_ASK_ROWS 30
/* A view title is at most 120 display cells (D16). */
#define MEDIA_TITLE_MAX 120

typedef enum { MEDIA_KIND_WEB, MEDIA_KIND_CHART, MEDIA_KIND_IMAGE } MediaKind;

typedef struct {
    bool used;
    char id[32];
    MediaKind kind;
    char *spec;     /* the tg `open` spec object, as JSON text */
    char *title;    /* what media/open shows for the block */
    int cols;       /* the granted budget: 0 until media/ready */
    int rows;
    bool ready;     /* media/ready arrived (always true for headless views) */
    bool graphics;  /* media/ready granted graphics: forward frames and acks */
    bool opened;    /* the tg `open` request was sent */
    bool focused;   /* the keyboard-focused view: media/ready's `focused`, then media/input focus */
    bool headless;  /* non-repl snapshot view: no core block, no media/open */
    bool wants_snapshot;  /* the tool call asked for snapshot: true */
    bool hidden_activity; /* open tg with activity:"hidden" (plain-sink snapshot) */
    /* The last media/activity core sent for this view, "" until the first one.
     * Only tg's four activity words are kept (anything else is dropped); the
     * view's tg `open` carries it, so an activity core sends before the open
     * has gone out is still honoured. */
    char activity[16];

    /* The newest tg `frame` PNG held for this view, the snapshot deadline
     * fallback. `frame_no` is that frame's tg sequence number, which is also
     * the last frame number forwarded to core: a `media/ack` without a `frame`
     * field echoes it verbatim to tg. */
    char *frame_png; /* base64 */
    int frame_width; /* source pixels, from the frame event */
    int frame_height;
    unsigned long long frame_no;

    /* The view's pending snapshot request, 0 when none. An answer is routed
     * by (view, request); an answer for anything else is a late reply for a
     * request already given up on and is ignored. */
    int snap_request;
    bool snap_sent;
    int snap_state; /* 0 waiting, 1 got the png, 2 failed */
    char *snap_png; /* base64 from the snapshot event */
    int snap_width; /* source pixels, from the snapshot event */
    int snap_height;
    char snap_error[256];

    /* The pixel size a tool call asked for (width/height arguments; 0 = not
     * given) and the width the snapshot op asks tg for. A view that has one
     * gets its cell box from it before its tg open (see `snapshot_box()` in
     * main.c), so its layout renders the view at that size; `sized` records
     * that the box was computed (the default box for a view without one). */
    int want_w;
    int want_h;
    int snap_w;
    bool sized;
    bool box_clamped; /* the sized box was cut to the terminal's width */
    /* A sized view boxes itself on the content's own pixels once tg reports
     * them (a `layout` event's `natural`): an image is fitted into its box,
     * so its size is decided by the content's aspect, not the box's. 1 once
     * that first layout was acted on; `snap_resize_pending` is the tg
     * `resize` sent from there, which the snapshot op waits behind. */
    bool nat_sized;
    bool snap_resize_pending;
    int box_cols; /* the box the natural-size resize asked for */
    int box_rows;
    long opened_ms; /* when the tg `open` went out; 0 until then */
} MediaView;

void media_views_reset(void);
int media_views_count(void);
MediaView *media_views_at(int index);

/* Claim a view slot for `spec` and `title` (both owned by the registry after
 * the call). Returns NULL when every slot is in use. */
MediaView *media_views_alloc(MediaKind kind, char *spec, char *title);
MediaView *media_views_find(const char *id);

/* Keep `png` (base64) as the view's newest held frame, replacing an older
 * one. The registry keeps its own copy. */
void media_views_hold_frame(MediaView *view, const char *png, int width, int height, unsigned long long frame_no);

/* Send the view's `close` bookkeeping and release its slot. */
void media_views_free(MediaView *view);

const char *media_kind_name(MediaKind kind);

/* Tool arguments → tg `open` spec. Each returns a malloc'd JSON object string,
 * or NULL with `err` set to a one-line message. */
char *media_spec_web(const char *url, char *err, size_t errlen);
char *media_spec_chart(const cJSON *spec, char *err, size_t errlen);
char *media_spec_image(const char *path, char *err, size_t errlen);

/* The default block title for a tool's arguments, and the model's `title`
 * argument (cut to MEDIA_TITLE_MAX bytes). Both malloc'd. */
char *media_title_web(const char *url);
char *media_title_chart(void);
char *media_title_image(const char *path);
char *media_title_custom(const char *title);

#endif
