#ifndef SKILLS_H
#define SKILLS_H

#include <limits.h>
#include <stddef.h>

/* Agent Skills spec limit; longer descriptions are truncated. */
#define SKILL_DESCRIPTION_MAX 1024

#define SKILLS_MAX_ROOTS 8

/**
 * Parse `name` and `description` from a SKILL.md YAML frontmatter block.
 * Other keys are ignored. Supports plain, single- and double-quoted values
 * and `>`/`|` block scalars; multi-line values are joined with spaces.
 *
 * @return 0 with both outputs allocated (caller frees), -1 if the
 *         frontmatter is missing, unterminated, or lacks either key
 */
int skill_parse_frontmatter(const char *text, char **name, char **description);

/**
 * Fill roots with skill directories in precedence order: project
 * (.scaffold, .claude, .agents), scaffold home, user (.claude, .agents),
 * /etc/codex/skills, then /zip/skills (built-in skills embedded in the
 * binary). NULL inputs skip their roots.
 *
 * @return number of roots written
 */
size_t skills_default_roots(const char *app_home, const char *user_home,
                            const char *project_root,
                            char roots[SKILLS_MAX_ROOTS][PATH_MAX]);

/**
 * Discover <root>/<skill>/SKILL.md (one level, symlinked skill directories
 * followed) and render the system prompt section listing each skill's name,
 * description and SKILL.md path. On duplicate names the earliest root wins.
 *
 * @return allocated section (caller frees), or NULL when no skill is found
 */
char *skills_prompt_section(const char *const *roots, size_t count);

#endif
