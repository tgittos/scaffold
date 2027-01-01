/*
 * snapshot — tg's `snapshot` answer turned into a file the model can see.
 *
 * The plugin waits for a `snapshot` event, base64-decodes its `png`, writes
 * `$SCAFFOLD_HOME/cache/media-snapshots/<view>-<request>.png` (mode 0600) and
 * replies with a JSON result of the shape `image_attachment_from_tool_result()`
 * accepts (`{"view":…,"image":{"path":…},"width":…,"height":…}`). The files
 * are pruned by mtime at plugin start (SNAPSHOT_MAX_AGE_DAYS) and are never
 * deleted when a view closes.
 */
#ifndef SNAPSHOT_H
#define SNAPSHOT_H

#include <stddef.h>

/* Snapshot files older than this are removed at plugin start (D18). */
#define SNAPSHOT_MAX_AGE_DAYS 14

/* Strict base64 decode into malloc'd bytes (`*out_len` set). NULL on a
 * malformed string (bad length, stray character or misplaced padding). */
unsigned char *snapshot_base64_decode(const char *text, size_t *out_len);

/* The 8 bytes every PNG starts with. */
extern const unsigned char SNAPSHOT_PNG_SIGNATURE[8];

/* True when `data` (`len` bytes) starts with the PNG signature. */
int snapshot_is_png(const unsigned char *data, size_t len);

/* Decode `b64` and write it to `<dir>/<view>-<request>.png` (the dir is
 * created on demand as 0700, the file as 0600). `out_path` receives the full
 * path. A payload that does not start with the PNG signature is refused
 * before any file is created, so a non-PNG `png` field never becomes an
 * `image.path` the core sends to the model as `image/png`. Returns 0 on
 * success, -1 otherwise, with a one-line reason in `err` when it is non-NULL
 * and `errlen` is non-zero. */
int snapshot_write_b64(const char *dir, const char *view, int request, const char *b64, char *out_path,
                       size_t out_path_len, char *err, size_t errlen);

/* The result text the model receives, a malloc'd JSON string:
 * {"view":…,"image":{"path":…},"width":W,"height":H}, plus "embed" and
 * "note" when `embed` is non-NULL (the `![title](media:<view>)` line the
 * reply must carry, and what happens to a view it never embeds). */
char *snapshot_result_json(const char *view, const char *path, int width, int height, const char *embed,
                           const char *note);

/* Remove snapshot files in `dir` whose mtime is older than max_age_days. A
 * missing directory is not an error. */
void snapshot_prune(const char *dir, int max_age_days);

#endif
