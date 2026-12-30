# Custom Tools

Scaffold's tool system is extensible. You can add custom Python tools and override worker role prompts.

## Python tools

Scaffold includes 10 built-in Python tools (file I/O, shell, web fetch, git history, code structure, package management). You can add your own.

### Adding a custom tool

Place a `.py` file in `~/.local/scaffold/tools/`:

```python
def my_tool(query: str, max_results: int = 10) -> str:
    """Search a custom database.

    Args:
        query: The search query to execute
        max_results: Maximum number of results to return

    Returns:
        JSON string with search results
    """
    # Your implementation here
    import json
    results = do_search(query, max_results)
    return json.dumps(results)
```

Scaffold automatically:
- Discovers the file on startup
- Introspects the function signature and docstring
- Registers it as an LLM-callable tool
- Generates the tool schema from type annotations and docstrings

### Tool conventions

- **One function per file** -- the main function becomes the tool
- **Type annotations** -- used to generate the parameter schema (`str`, `int`, `float`, `bool`)
- **Google-style docstrings** -- `Args:` section defines parameter descriptions, main docstring becomes the tool description
- **Return a string** -- tool results are returned as strings to the LLM
- **`Thread-safe:` directive** -- `Thread-safe: true` in the module docstring lets calls to the tool run concurrently with other thread-safe calls in the same batch; the default is serial. Only set it if the tool keeps no shared mutable state.

### Built-in Python tools

These are extracted to `~/.local/scaffold/tools/` on first run:

| Tool | Description |
|------|-------------|
| `read_file` | Read file contents with optional line range |
| `write_file` | Write content to a file |
| `list_dir` | List directory contents |
| `search_files` | Search for patterns in files |
| `apply_patch` | Apply text patches to files |
| `shell` | Execute shell commands |
| `web_fetch` | Fetch web page content |
| `pip` | Install pure-Python packages or list installed packages |
| `search_history` | Search git history to understand code evolution |
| `show_structure` | Analyze code structure without reading full files |

### Python extensions

Custom tools have access to three C extension modules:

- **`_scaffold_http`** -- HTTP client (get, post, download)
- **`_scaffold_sys`** -- System utilities (get_executable_path, get_app_home, get_config_int)
- **`tools`** -- Call other scaffold tools (`tools.<name>(**kwargs)`, `tools.call(name, ...)`, `tools.list()`); `_scaffold_sys` also exposes `cancelled()` to poll for user interruption

When the user cancels the turn, the running tool function gets `KeyboardInterrupt` at its next Python statement, or once a blocking call such as `time.sleep` returns, and the tool's result is `{"error": "interrupted", "message": "Cancelled by user"}`. Each further Ctrl+C raises it again. Catch it only to clean up, as `shell` does to kill its command.

## Worker role prompts

Workers are assigned roles that control their behavior. Override built-in roles or create new ones.

### Overriding a built-in role

Create a markdown file at `~/.local/scaffold/prompts/<role>.md`:

```markdown
# Implementation Role

You are an implementation worker. Follow these project-specific conventions:

- Use TypeScript strict mode
- All functions must have JSDoc comments
- Use Zod for runtime validation
- Prefer functional programming patterns
- Write tests alongside implementation
```

### Built-in roles

| Role | File to override |
|------|-----------------|
| `implementation` | `~/.local/scaffold/prompts/implementation.md` |
| `testing` | `~/.local/scaffold/prompts/testing.md` |
| `code_review` | `~/.local/scaffold/prompts/code_review.md` |
| `architecture_review` | `~/.local/scaffold/prompts/architecture_review.md` |
| `design_review` | `~/.local/scaffold/prompts/design_review.md` |
| `pm_review` | `~/.local/scaffold/prompts/pm_review.md` |

If no override file exists, scaffold falls back to its built-in prompt for that role.

### Custom roles

Create new roles by adding files with any name. Role names must be alphanumeric with hyphens and underscores (e.g., `security_audit.md`, `performance-review.md`).
