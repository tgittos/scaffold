#define LOG_MODULE     LOG_MOD_AGENT
#define LOG_MODULE_STR "agent"

#include "skills.h"
#include "log.h"
#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Frontmatter sits at the top of SKILL.md; the body is never needed here. */
#define SKILL_READ_MAX (64 * 1024)

static const char *SKILLS_HEADER =
    "\n# Skills\n"
    "Each skill is a SKILL.md with instructions for one kind of task. When a skill "
    "applies, read its SKILL.md with read_file before acting, and resolve relative "
    "paths in it against the SKILL.md's directory.\n";

typedef struct {
    char *data;
    size_t len;
} Buf;

static bool buf_append(Buf *b, const char *s, size_t n) {
    char *grown = realloc(b->data, b->len + n + 1);
    if (grown == NULL) return false;
    memcpy(grown + b->len, s, n);
    b->data = grown;
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

static bool buf_append_str(Buf *b, const char *s) {
    return buf_append(b, s, strlen(s));
}

typedef struct {
    const char *start;
    size_t len;
} Line;

static const char *next_line(const char *p, Line *line) {
    const char *nl = strchr(p, '\n');
    const char *end = nl ? nl : p + strlen(p);
    line->start = p;
    line->len = (size_t)(end - p);
    if (line->len > 0 && line->start[line->len - 1] == '\r') line->len--;
    return nl ? nl + 1 : NULL;
}

static void trim(Line *l) {
    while (l->len > 0 && (l->start[0] == ' ' || l->start[0] == '\t')) {
        l->start++;
        l->len--;
    }
    while (l->len > 0 && (l->start[l->len - 1] == ' ' || l->start[l->len - 1] == '\t')) l->len--;
}

static bool is_fence(Line l) {
    trim(&l);
    return l.len == 3 && strncmp(l.start, "---", 3) == 0;
}

static bool is_continuation(Line l) {
    if (l.len == 0) return true;
    if (l.start[0] == ' ' || l.start[0] == '\t') return true;
    trim(&l);
    return l.len == 0;
}

static char *unquote(const char *raw) {
    char quote = raw[0];
    Buf out = {0};
    if (!buf_append(&out, "", 0)) return NULL;
    for (const char *p = raw + 1; *p != '\0'; p++) {
        if (quote == '"' && *p == '\\' && p[1] != '\0') {
            p++;
            char c = (*p == 'n' || *p == 't') ? ' ' : *p;
            if (!buf_append(&out, &c, 1)) break;
            continue;
        }
        if (*p == quote) {
            if (quote == '\'' && p[1] == '\'') {
                p++;
                if (!buf_append(&out, "'", 1)) break;
                continue;
            }
            return out.data;
        }
        if (!buf_append(&out, p, 1)) break;
    }
    free(out.data);
    return NULL;
}

static char *plain_scalar(char *raw) {
    char *comment = strstr(raw, " #");
    if (comment != NULL) *comment = '\0';
    size_t len = strlen(raw);
    while (len > 0 && (raw[len - 1] == ' ' || raw[len - 1] == '\t')) raw[--len] = '\0';
    return strdup(raw);
}

/* first is the text after "key:"; rest points at the line after the key. */
static char *parse_value(Line first, const char *rest, const char *fm_end) {
    trim(&first);
    bool block = first.len > 0 && (first.start[0] == '>' || first.start[0] == '|');

    Buf raw = {0};
    if (!buf_append(&raw, block ? "" : first.start, block ? 0 : first.len)) return NULL;

    Line l;
    for (const char *p = rest; p != NULL && p < fm_end; ) {
        p = next_line(p, &l);
        if (!is_continuation(l)) break;
        trim(&l);
        if (l.len == 0) continue;
        if ((raw.len > 0 && !buf_append(&raw, " ", 1)) || !buf_append(&raw, l.start, l.len)) {
            free(raw.data);
            return NULL;
        }
    }

    char *value;
    if (block) {
        value = raw.data;
        raw.data = NULL;
    } else if (raw.data[0] == '"' || raw.data[0] == '\'') {
        value = unquote(raw.data);
    } else {
        value = plain_scalar(raw.data);
    }
    free(raw.data);

    if (value != NULL && value[0] == '\0') {
        free(value);
        value = NULL;
    }
    return value;
}

static void truncate_utf8(char *s, size_t max) {
    size_t len = strlen(s);
    if (len <= max) return;
    len = max;
    while (len > 0 && ((unsigned char)s[len] & 0xC0) == 0x80) len--;
    s[len] = '\0';
}

int skill_parse_frontmatter(const char *text, char **name, char **description) {
    if (text == NULL || name == NULL || description == NULL) return -1;
    *name = NULL;
    *description = NULL;

    Line l;
    const char *body = next_line(text, &l);
    if (body == NULL || !is_fence(l)) return -1;

    const char *fm_end = NULL;
    for (const char *p = body; p != NULL; ) {
        const char *line_start = p;
        p = next_line(p, &l);
        if (is_fence(l)) {
            fm_end = line_start;
            break;
        }
    }
    if (fm_end == NULL) return -1;

    char *n = NULL;
    char *d = NULL;
    for (const char *p = body; p != NULL && p < fm_end; ) {
        p = next_line(p, &l);
        char **slot = NULL;
        size_t key_len = 0;
        if (l.len >= 5 && strncmp(l.start, "name:", 5) == 0) {
            slot = &n;
            key_len = 5;
        } else if (l.len >= 12 && strncmp(l.start, "description:", 12) == 0) {
            slot = &d;
            key_len = 12;
        }
        if (slot == NULL) continue;

        char *copy = strndup(l.start + key_len, l.len - key_len);
        if (copy == NULL) break;
        Line first = {copy, strlen(copy)};
        free(*slot);
        *slot = parse_value(first, p, fm_end);
        free(copy);
    }

    if (n == NULL || d == NULL) {
        free(n);
        free(d);
        return -1;
    }
    truncate_utf8(d, SKILL_DESCRIPTION_MAX);
    *name = n;
    *description = d;
    return 0;
}

size_t skills_default_roots(const char *app_home, const char *user_home,
                            const char *project_root,
                            char roots[SKILLS_MAX_ROOTS][PATH_MAX]) {
    const struct { const char **base; const char *suffix; } layout[SKILLS_MAX_ROOTS] = {
        {&project_root, "/.scaffold/skills"},
        {&project_root, "/.claude/skills"},
        {&project_root, "/.agents/skills"},
        {&app_home, "/skills"},
        {&user_home, "/.claude/skills"},
        {&user_home, "/.agents/skills"},
        {NULL, "/etc/codex/skills"},
        {NULL, "/zip/skills"},
    };

    size_t n = 0;
    for (size_t i = 0; i < SKILLS_MAX_ROOTS; i++) {
        const char *base = layout[i].base ? *layout[i].base : "";
        if (base == NULL) continue;
        int w = snprintf(roots[n], PATH_MAX, "%s%s", base, layout[i].suffix);
        if (w > 0 && w < PATH_MAX) n++;
    }
    return n;
}

typedef struct {
    char *name;
    char *description;
    char *path;
} Skill;

typedef struct {
    Skill *items;
    size_t count;
} SkillList;

static void skill_list_free(SkillList *list) {
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i].name);
        free(list->items[i].description);
        free(list->items[i].path);
    }
    free(list->items);
}

static bool skill_list_has(const SkillList *list, const char *name) {
    for (size_t i = 0; i < list->count; i++) {
        if (strcmp(list->items[i].name, name) == 0) return true;
    }
    return false;
}

static char *read_head(const char *path) {
    FILE *f = fopen(path, "r");
    if (f == NULL) return NULL;
    char *buf = malloc(SKILL_READ_MAX + 1);
    if (buf != NULL) {
        size_t n = fread(buf, 1, SKILL_READ_MAX, f);
        if (ferror(f)) {
            free(buf);
            buf = NULL;
        } else {
            buf[n] = '\0';
        }
    }
    fclose(f);
    return buf;
}

static int visible_entry(const struct dirent *e) {
    return e->d_name[0] != '.';
}

static void scan_root(const char *root, SkillList *list) {
    struct dirent **entries = NULL;
    int n = scandir(root, &entries, visible_entry, alphasort);
    if (n < 0) return;

    for (int i = 0; i < n; i++) {
        char path[PATH_MAX];
        struct stat st;
        int w = snprintf(path, sizeof(path), "%s/%s/SKILL.md", root, entries[i]->d_name);
        free(entries[i]);
        if (w < 0 || (size_t)w >= sizeof(path)) continue;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        char *text = read_head(path);
        char *name = NULL;
        char *description = NULL;
        if (text == NULL) {
            LOG_WARN("Skipping unreadable skill %s", path);
            continue;
        }
        int rc = skill_parse_frontmatter(text, &name, &description);
        free(text);
        if (rc != 0) {
            LOG_WARN("Skipping skill %s: frontmatter needs name and description", path);
            continue;
        }
        if (skill_list_has(list, name)) {
            LOG_DEBUG("Skill %s at %s shadowed by an earlier root", name, path);
            free(name);
            free(description);
            continue;
        }

        Skill *grown = realloc(list->items, (list->count + 1) * sizeof(Skill));
        char *path_copy = strdup(path);
        if (grown == NULL || path_copy == NULL) {
            if (grown != NULL) list->items = grown;
            free(path_copy);
            free(name);
            free(description);
            continue;
        }
        list->items = grown;
        list->items[list->count++] = (Skill){name, description, path_copy};
    }
    free(entries);
}

static int compare_skills(const void *a, const void *b) {
    return strcmp(((const Skill *)a)->name, ((const Skill *)b)->name);
}

char *skills_prompt_section(const char *const *roots, size_t count) {
    SkillList list = {0};
    for (size_t i = 0; roots != NULL && i < count; i++) {
        if (roots[i] != NULL) scan_root(roots[i], &list);
    }
    if (list.count == 0) {
        skill_list_free(&list);
        return NULL;
    }

    qsort(list.items, list.count, sizeof(Skill), compare_skills);

    Buf out = {0};
    bool ok = buf_append_str(&out, SKILLS_HEADER);
    for (size_t i = 0; ok && i < list.count; i++) {
        const Skill *s = &list.items[i];
        ok = buf_append_str(&out, "- ") && buf_append_str(&out, s->name) &&
             buf_append_str(&out, " (") && buf_append_str(&out, s->path) &&
             buf_append_str(&out, "): ") && buf_append_str(&out, s->description) &&
             buf_append_str(&out, "\n");
    }
    skill_list_free(&list);
    if (!ok) {
        free(out.data);
        return NULL;
    }
    return out.data;
}
