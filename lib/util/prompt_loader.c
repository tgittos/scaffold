#include "prompt_loader.h"
#include "config.h"
#include "app_home.h"
#include "project_scope.h"
#include "skills.h"
#include <prompt_data.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdarg.h>
#include <ctype.h>
#include <sys/utsname.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits.h>

static const char *SYSTEM_PROMPT_PART2 = "\n# User Instructions (from AGENTS.md)\n";


static char *get_platform_info(void) {
    struct utsname uname_info;
    char cwd[PATH_MAX];

    memset(&uname_info, 0, sizeof(uname_info));  // Zero-initialize for valgrind
    memset(cwd, 0, sizeof(cwd));

    const char *arch = "unknown";
    const char *os_name = "unknown";
    const char *cwd_str = ".";

    if (uname(&uname_info) == 0) {
        arch = uname_info.machine;
        os_name = uname_info.sysname;
    }

    if (getcwd(cwd, sizeof(cwd)) != NULL) {
        cwd_str = cwd;
    }

    const char *format =
        "\n## Platform Information:\n"
        "- Architecture: %s\n"
        "- Operating System: %s\n"
        "- Working Directory: %s\n";

    int size = snprintf(NULL, 0, format, arch, os_name, cwd_str);
    if (size < 0) {
        return NULL;
    }

    char *result = malloc((size_t)size + 1);
    if (result == NULL) {
        return NULL;
    }

    snprintf(result, (size_t)size + 1, format, arch, os_name, cwd_str);
    return result;
}

static bool is_valid_filename_char(char c) {
    return isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.' || c == '/';
}

static bool looks_like_file_path(const char *str, size_t len) {
    if (len == 0) return false;

    bool has_dot = false;
    for (size_t i = 0; i < len; i++) {
        if (str[i] == '.') {
            has_dot = true;
            break;
        }
    }
    return has_dot;
}

static char *read_file_content(const char *filepath) {
    FILE *file = fopen(filepath, "r");
    if (file == NULL) {
        return NULL;
    }

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }

    long file_size = ftell(file);
    if (file_size == -1 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }

    char *content = malloc((size_t)file_size + 1);
    if (content == NULL) {
        fclose(file);
        return NULL;
    }

    size_t bytes_read = fread(content, 1, (size_t)file_size, file);
    fclose(file);

    if (bytes_read != (size_t)file_size) {
        free(content);
        return NULL;
    }

    content[file_size] = '\0';
    return content;
}

typedef struct {
    char *data;
    size_t len;
    size_t capacity;
} StringBuffer;

static bool strbuf_init(StringBuffer *buf, size_t initial_capacity) {
    buf->data = malloc(initial_capacity);
    if (buf->data == NULL) return false;
    buf->data[0] = '\0';
    buf->len = 0;
    buf->capacity = initial_capacity;
    return true;
}

static bool strbuf_append(StringBuffer *buf, const char *str, size_t len) {
    if (len == 0) return true;

    size_t new_len = buf->len + len;
    if (new_len + 1 > buf->capacity) {
        size_t new_capacity = buf->capacity * 2;
        while (new_capacity < new_len + 1) {
            new_capacity *= 2;
        }
        char *new_data = realloc(buf->data, new_capacity);
        if (new_data == NULL) return false;
        buf->data = new_data;
        buf->capacity = new_capacity;
    }

    memcpy(buf->data + buf->len, str, len);
    buf->len = new_len;
    buf->data[buf->len] = '\0';
    return true;
}

static bool strbuf_append_str(StringBuffer *buf, const char *str) {
    return strbuf_append(buf, str, strlen(str));
}

static void strbuf_free(StringBuffer *buf) {
    free(buf->data);
    buf->data = NULL;
    buf->len = 0;
    buf->capacity = 0;
}

#define MAX_EXPANDED_FILES 32

// Expands @FILENAME references by inlining file contents wrapped in XML tags.
// Relative names are resolved against base_dir first, then the current
// directory. Non-recursive: files included this way are not scanned for
// further @references. De-duplicates within this content by literal token
// spelling: each file is expanded only on first occurrence.
static char *expand_file_references(const char *content, const char *base_dir) {
    if (content == NULL) return NULL;

    StringBuffer buf;
    if (!strbuf_init(&buf, strlen(content) + 1024)) {
        return NULL;
    }

    char *expanded_files[MAX_EXPANDED_FILES];
    int expanded_count = 0;

    const char *p = content;
    while (*p != '\0') {
        if (*p == '@') {
            const char *start = p + 1;
            const char *end = start;

            while (*end != '\0' && is_valid_filename_char(*end)) {
                end++;
            }

            size_t filename_len = (size_t)(end - start);

            if (filename_len > 0 && looks_like_file_path(start, filename_len)) {
                char *filename = malloc(filename_len + 1);
                if (filename == NULL) {
                    for (int i = 0; i < expanded_count; i++) free(expanded_files[i]);
                    strbuf_free(&buf);
                    return NULL;
                }
                memcpy(filename, start, filename_len);
                filename[filename_len] = '\0';

                bool already_expanded = false;
                for (int i = 0; i < expanded_count; i++) {
                    if (strcmp(expanded_files[i], filename) == 0) {
                        already_expanded = true;
                        break;
                    }
                }

                if (already_expanded) {
                    free(filename);
                    p = end;
                    continue;
                }

                char *file_content = NULL;
                if (filename[0] == '/') {
                    file_content = read_file_content(filename);
                } else if (base_dir != NULL && base_dir[0] != '\0') {
                    char joined[PATH_MAX];
                    const char *sep = base_dir[strlen(base_dir) - 1] == '/' ? "" : "/";
                    int written = snprintf(joined, sizeof(joined), "%s%s%s",
                                           base_dir, sep, filename);
                    if (written > 0 && (size_t)written < sizeof(joined)) {
                        file_content = read_file_content(joined);
                    }
                    if (file_content == NULL) {
                        file_content = read_file_content(filename);
                    }
                } else {
                    file_content = read_file_content(filename);
                }

                if (file_content != NULL) {
                    if (!strbuf_append_str(&buf, "<file name=\"") ||
                        !strbuf_append_str(&buf, filename) ||
                        !strbuf_append_str(&buf, "\">\n") ||
                        !strbuf_append_str(&buf, file_content) ||
                        !strbuf_append_str(&buf, "\n</file>")) {
                        free(filename);
                        free(file_content);
                        for (int i = 0; i < expanded_count; i++) free(expanded_files[i]);
                        strbuf_free(&buf);
                        return NULL;
                    }
                    free(file_content);

                    if (expanded_count < MAX_EXPANDED_FILES) {
                        expanded_files[expanded_count++] = filename;
                    } else {
                        free(filename);
                    }

                    p = end;
                    continue;
                } else {
                    free(filename);
                    if (!strbuf_append(&buf, p, 1)) {
                        for (int i = 0; i < expanded_count; i++) free(expanded_files[i]);
                        strbuf_free(&buf);
                        return NULL;
                    }
                    p++;
                    continue;
                }
            } else {
                if (!strbuf_append(&buf, p, 1)) {
                    for (int i = 0; i < expanded_count; i++) free(expanded_files[i]);
                    strbuf_free(&buf);
                    return NULL;
                }
                p++;
                continue;
            }
        } else {
            if (!strbuf_append(&buf, p, 1)) {
                for (int i = 0; i < expanded_count; i++) free(expanded_files[i]);
                strbuf_free(&buf);
                return NULL;
            }
            p++;
        }
    }

    for (int i = 0; i < expanded_count; i++) free(expanded_files[i]);

    char *result = buf.data;
    buf.data = NULL;
    return result;
}

static bool is_regular_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static void copy_path(char *dst, const char *src) {
    size_t len = strlen(src);
    if (len >= PATH_MAX) len = PATH_MAX - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

// Adds candidate when it is an existing file whose resolved path has not been
// seen yet; seen/seen_count track the resolved paths already returned.
static void add_agents_candidate(char paths[][PATH_MAX], size_t max, size_t *count,
                                 char seen[][PATH_MAX], size_t *seen_count,
                                 const char *candidate) {
    if (*count >= max || *seen_count >= max) return;
    if (!is_regular_file(candidate)) return;

    char resolved[PATH_MAX];
    if (realpath(candidate, resolved) == NULL) return;

    for (size_t i = 0; i < *seen_count; i++) {
        if (strcmp(seen[i], resolved) == 0) return;
    }

    size_t candidate_len = strlen(candidate);
    if (candidate_len >= PATH_MAX) return;
    memcpy(paths[*count], candidate, candidate_len + 1);
    memcpy(seen[*seen_count], resolved, strlen(resolved) + 1);
    (*count)++;
    (*seen_count)++;
}

size_t prompt_loader_agents_files(const char *cwd, const char *app_home,
                                  const char *user_home,
                                  char paths[][PATH_MAX], size_t max) {
    if (paths == NULL || max == 0) return 0;
    if (max > PROMPT_LOADER_MAX_AGENTS_FILES) max = PROMPT_LOADER_MAX_AGENTS_FILES;

    char (*seen)[PATH_MAX] = calloc(max, sizeof(*seen));
    if (seen == NULL) return 0;

    size_t count = 0;
    size_t seen_count = 0;

    char resolved_app_home[PATH_MAX];
    const char *app_base = app_home;
    if (app_home != NULL && app_home[0] != '\0' &&
        realpath(app_home, resolved_app_home) != NULL) {
        app_base = resolved_app_home;
    }

    char resolved_user_home[PATH_MAX];
    const char *user_base = user_home;
    if (user_home != NULL && user_home[0] != '\0' &&
        realpath(user_home, resolved_user_home) != NULL) {
        user_base = resolved_user_home;
    }

    const struct { const char *base; const char *suffix; } defaults[] = {
        {app_base, "/AGENTS.md"},
        {user_base, "/.agents/AGENTS.md"},
        {user_base, "/.claude/CLAUDE.md"},
        {user_base, "/.codex/AGENTS.md"},
        {user_base, "/.pi/agent/AGENTS.md"},
    };
    for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); i++) {
        if (defaults[i].base == NULL || defaults[i].base[0] == '\0') continue;
        char candidate[PATH_MAX];
        int written = snprintf(candidate, sizeof(candidate), "%s%s",
                               defaults[i].base, defaults[i].suffix);
        if (written > 0 && (size_t)written < sizeof(candidate)) {
            add_agents_candidate(paths, max, &count, seen, &seen_count, candidate);
        }
    }

    if (cwd != NULL && cwd[0] != '\0' && count < max) {
        char resolved_cwd[PATH_MAX];
        const char *start = realpath(cwd, resolved_cwd) ? resolved_cwd : cwd;
        if (start[0] == '/') {
            char git_root[PATH_MAX];
            const char *stop_dir = "/";
            if (project_scope_git_root(start, git_root, sizeof(git_root)) == 0) {
                stop_dir = git_root;
            }

            // Only max - count ancestor files can fit. Collect ancestors
            // innermost-first so that when the cap binds the nearest files are
            // kept and the outermost (broadest) ones are dropped, then emit the
            // collected set outermost-first.
            size_t capacity = max - count;
            char (*ancestors)[PATH_MAX] = calloc(capacity, sizeof(*ancestors));
            if (ancestors != NULL) {
                size_t depth = 0;
                copy_path(ancestors[depth++], start);
                while (depth < capacity) {
                    const char *cur = ancestors[depth - 1];
                    if (strcmp(cur, "/") == 0 || strcmp(cur, stop_dir) == 0) break;

                    char parent[PATH_MAX];
                    copy_path(parent, cur);
                    char *slash = strrchr(parent, '/');
                    if (slash == NULL) break;
                    if (slash == parent) parent[1] = '\0';
                    else *slash = '\0';
                    copy_path(ancestors[depth++], parent);
                }

                for (size_t i = depth; i > 0 && count < max; i--) {
                    const char *dir = ancestors[i - 1];
                    char candidate[PATH_MAX];
                    int written;
                    if (strcmp(dir, "/") == 0) {
                        written = snprintf(candidate, sizeof(candidate), "/AGENTS.md");
                    } else {
                        written = snprintf(candidate, sizeof(candidate), "%s/AGENTS.md", dir);
                    }
                    if (written > 0 && (size_t)written < sizeof(candidate)) {
                        add_agents_candidate(paths, max, &count, seen, &seen_count, candidate);
                    }
                }
                free(ancestors);
            }
        }
    }

    free(seen);
    return count;
}

static void trim_trailing_whitespace(char *buffer, size_t *len) {
    while (*len > 0 && (buffer[*len - 1] == '\n' || buffer[*len - 1] == '\r' ||
                        buffer[*len - 1] == ' ' || buffer[*len - 1] == '\t')) {
        buffer[*len - 1] = '\0';
        (*len)--;
    }
}

static char *load_user_instructions(void) {
    char cwd[PATH_MAX];
    const char *cwd_ptr = getcwd(cwd, sizeof(cwd)) != NULL ? cwd : NULL;

    char (*files)[PATH_MAX] = calloc(PROMPT_LOADER_MAX_AGENTS_FILES, sizeof(*files));
    if (files == NULL) return NULL;

    size_t count = prompt_loader_agents_files(cwd_ptr, app_home_get(), getenv("HOME"),
                                              files, PROMPT_LOADER_MAX_AGENTS_FILES);

    StringBuffer out;
    if (!strbuf_init(&out, 1024)) {
        free(files);
        return NULL;
    }

    bool any = false;
    for (size_t i = 0; i < count; i++) {
        char *content = read_file_content(files[i]);
        if (content == NULL) continue;

        size_t content_len = strlen(content);
        trim_trailing_whitespace(content, &content_len);
        if (content_len == 0) {
            free(content);
            continue;
        }

        char dir[PATH_MAX];
        copy_path(dir, files[i]);
        char *slash = strrchr(dir, '/');
        if (slash != NULL) {
            if (slash == dir) dir[1] = '\0';
            else *slash = '\0';
        } else {
            dir[0] = '\0';
        }

        char *expanded = expand_file_references(content, dir);
        const char *body = expanded != NULL ? expanded : content;

        bool ok = true;
        if (any) ok = strbuf_append_str(&out, "\n\n");
        if (ok) {
            ok = strbuf_append_str(&out, "## ") &&
                 strbuf_append_str(&out, files[i]) &&
                 strbuf_append_str(&out, "\n") &&
                 strbuf_append_str(&out, body);
        }
        free(expanded);
        free(content);
        if (!ok) {
            strbuf_free(&out);
            free(files);
            return NULL;
        }
        any = true;
    }

    free(files);
    if (!any) {
        strbuf_free(&out);
        return NULL;
    }
    return out.data;
}

static bool append_fmt(char **buf, size_t *len, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int needed = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (needed < 0) return false;

    char *grown = realloc(*buf, *len + (size_t)needed + 1);
    if (!grown) return false;

    va_start(ap, fmt);
    vsnprintf(grown + *len, (size_t)needed + 1, fmt, ap);
    va_end(ap);
    *buf = grown;
    *len += (size_t)needed;
    return true;
}

char *generate_model_configs_table(void) {
    if (config_model_config_count() == 0) return NULL;

    char *result = NULL;
    size_t len = 0;
    if (!append_fmt(&result, &len,
                    "\n## Model Configs\n"
                    "Select a model config when spawning subagents via the \"model\" parameter (a config name or a raw model ID).\n"
                    "| Name | Model |\n"
                    "|------|-------|\n")) {
        free(result);
        return NULL;
    }
    for (size_t i = 0; i < config_model_config_count(); i++) {
        const model_config_t *entry = config_model_config_at(i);
        if (!entry || !entry->name || !entry->model) continue;
        if (!append_fmt(&result, &len, "| %s | %s |\n", entry->name, entry->model)) {
            free(result);
            return NULL;
        }
    }
    return result;
}

static char *load_skills_section(void) {
    char cwd[PATH_MAX];
    char project[PATH_MAX];
    const char *project_root = NULL;
    if (getcwd(cwd, sizeof(cwd)) != NULL) {
        project_root = project_scope_git_root(cwd, project, sizeof(project)) == 0 ? project : cwd;
    }

    char roots[SKILLS_MAX_ROOTS][PATH_MAX];
    size_t n = skills_default_roots(app_home_get(), getenv("HOME"), project_root, roots);
    const char *root_ptrs[SKILLS_MAX_ROOTS];
    for (size_t i = 0; i < n; i++) root_ptrs[i] = roots[i];
    return skills_prompt_section(root_ptrs, n);
}

int load_system_prompt(char **prompt_content, const char *live_section) {
    if (prompt_content == NULL) {
        return -1;
    }

    *prompt_content = NULL;

    char *user_prompt = load_user_instructions();

    char *platform_info = get_platform_info();
    size_t platform_len = platform_info ? strlen(platform_info) : 0;

    char *model_table = generate_model_configs_table();
    size_t model_table_len = model_table ? strlen(model_table) : 0;

    char *skills = load_skills_section();
    size_t skills_len = skills ? strlen(skills) : 0;

    const char *base_prompt = SYSTEM_PROMPT_TEXT;

    size_t part1_len = strlen(base_prompt) + (live_section ? strlen(live_section) : 0);
    size_t part2_len = strlen(SYSTEM_PROMPT_PART2);
    size_t user_len = user_prompt ? strlen(user_prompt) : 0;
    size_t total_len = part1_len + platform_len + model_table_len + skills_len + part2_len + user_len + 1;

    char *combined_prompt = malloc(total_len);
    if (combined_prompt == NULL) {
        free(user_prompt);
        free(platform_info);
        free(model_table);
        free(skills);
        return -1;
    }

    strcpy(combined_prompt, base_prompt);
    if (live_section != NULL) {
        strcat(combined_prompt, live_section);
    }

    if (platform_info != NULL) {
        strcat(combined_prompt, platform_info);
        free(platform_info);
    }

    if (model_table != NULL) {
        strcat(combined_prompt, model_table);
        free(model_table);
    }

    if (skills != NULL) {
        strcat(combined_prompt, skills);
        free(skills);
    }

    strcat(combined_prompt, SYSTEM_PROMPT_PART2);

    if (user_prompt != NULL) {
        strcat(combined_prompt, user_prompt);
        free(user_prompt);
    }

    *prompt_content = combined_prompt;
    return 0;
}

void cleanup_system_prompt(char **prompt_content) {
    if (prompt_content != NULL && *prompt_content != NULL) {
        free(*prompt_content);
        *prompt_content = NULL;
    }
}
