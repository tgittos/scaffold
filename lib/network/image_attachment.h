#ifndef IMAGE_ATTACHMENT_H
#define IMAGE_ATTACHMENT_H

#include <stddef.h>

#define IMAGE_ATTACHMENT_MAX_SIZE (20 * 1024 * 1024) /* 20 MB */

typedef struct {
    char *filename;     /* basename for placeholder text */
    char *mime_type;    /* "image/png", "image/jpeg", etc. */
    char *base64_data;  /* base64-encoded file contents */
} ImageAttachment;

typedef struct {
    ImageAttachment *items;
    size_t count;
    char *cleaned_text; /* user message with @refs replaced by [image: filename] */
} ImageParseResult;

int image_attachment_parse(const char *text, ImageParseResult *result);
void image_attachment_cleanup(ImageParseResult *result);
void image_attachment_free(ImageAttachment *img);

/* Load the image a tool result names ({"image": {"path", "mime_type"}}, as
 * read_file returns for image files) into out. 0 on success; -1 when the
 * result names no supported image or the file can't be read. */
int image_attachment_from_tool_result(const char *content, ImageAttachment *out);

/* Upper bound on the base64 bytes the image a tool result names adds to a
 * request; 0 when it names none. */
size_t image_attachment_tool_result_size(const char *content);

/* "data:<mime>;base64,<data>"; caller frees. */
char *image_attachment_data_uri(const ImageAttachment *img);

#endif /* IMAGE_ATTACHMENT_H */
