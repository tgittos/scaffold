#ifndef PROMPT_LOADER_H
#define PROMPT_LOADER_H

#include <limits.h>
#include <stddef.h>

/** Maximum number of AGENTS.md instruction files prompt_loader_agents_files() returns. */
#define PROMPT_LOADER_MAX_AGENTS_FILES 32

/**
 * Load system prompt combining the core system prompt with the user's
 * AGENTS.md instruction files.
 *
 * Instruction files are discovered the way prompt_loader_agents_files()
 * describes and combined broadest-first, each preceded by a `## <path>`
 * source marker. If no file is found or readable, only the core system
 * prompt is returned.
 *
 * @param prompt_content Pointer to store the loaded prompt content (caller must free)
 * @param live_section Text placed right after the core prompt's "# About Scaffold"
 *        section, or NULL
 * @return 0 on success, -1 on failure (memory allocation error)
 */
int load_system_prompt(char **prompt_content, const char *live_section);

/**
 * Resolve the AGENTS.md instruction files that apply to a working directory.
 *
 * Returns existing files in load order (broadest first):
 *  1. User-level defaults, in order: <app_home>/AGENTS.md,
 *     <user_home>/.agents/AGENTS.md, <user_home>/.claude/CLAUDE.md,
 *     <user_home>/.codex/AGENTS.md, <user_home>/.pi/agent/AGENTS.md.
 *  2. <dir>/AGENTS.md for every ancestor of cwd from outermost to cwd,
 *     stopping at the nearest git root (inclusive) or at the filesystem
 *     root when cwd is not inside a repository.
 *
 * Missing files and directories are skipped. A file whose resolved path
 * was already returned (e.g. several defaults symlinked to one dotfiles
 * file) is returned only on first occurrence. At most max files are
 * returned; when capacity is limited, user defaults come first and the
 * ancestors nearest cwd win, so outermost (broadest) files are dropped.
 * The home base directories are canonicalized with realpath when they
 * resolve, so default markers match ancestor markers.
 *
 * @param cwd       Directory to resolve for; NULL skips the ancestor walk
 * @param app_home  Scaffold home directory; NULL skips its default
 * @param user_home User home directory; NULL skips the user defaults
 * @param paths     Output array receiving absolute file paths
 * @param max       Capacity of paths (at most PROMPT_LOADER_MAX_AGENTS_FILES)
 * @return Number of paths written
 */
size_t prompt_loader_agents_files(const char *cwd, const char *app_home,
                                  const char *user_home,
                                  char paths[][PATH_MAX], size_t max);

/**
 * Free memory allocated for prompt content
 *
 * @param prompt_content Pointer to prompt content to free
 */
void cleanup_system_prompt(char **prompt_content);

/**
 * Generate a markdown table of model configs from config.
 *
 * @return Allocated string (caller must free), or NULL on allocation
 *         failure or when no configs are defined
 */
char *generate_model_configs_table(void);

#endif // PROMPT_LOADER_H
