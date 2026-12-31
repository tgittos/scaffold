# Configuration

Scaffold uses a layered configuration system. Settings are resolved in priority order:

1. CLI flags (highest priority)
2. Local config file (`scaffold.config.json` in the project; only its `mcpServers` key is read, see [MCP Servers](mcp.md))
3. User config file (`~/.local/scaffold/config.json`)
4. Environment variables
5. Built-in defaults (lowest priority)

## Config file

Create a `scaffold.config.json` in your project directory or `~/.local/scaffold/config.json` for global settings:

```json
{
  "api_url": "https://api.openai.com/v1/chat/completions",
  "model": "gpt-4o",
  "openai_api_key": "sk-...",
  "context_window": 128000,
  "enable_streaming": true,
  "check_updates": true
}
```

### All config keys

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `api_url` | string | `https://api.openai.com/v1/chat/completions` | LLM API endpoint |
| `model` | string | `gpt-5-mini-2025-08-07` | Default model |
| `openai_api_key` | string | | OpenAI API key; `${VAR}` and `${VAR:-default}` expand from the environment |
| `anthropic_api_key` | string | | Anthropic API key; `${VAR}` and `${VAR:-default}` expand from the environment |
| `openai_api_url` | string | | Custom OpenAI-compatible endpoint |
| `embedding_api_url` | string | | Embedding service endpoint (defaults to the OpenAI embeddings API) |
| `embedding_model` | string | | Model for embeddings |
| `system_prompt` | string | | Custom system prompt override |
| `context_window` | number | `8192` | Context window size in tokens |
| `tool_result_max_bytes` | number | `32768` | Cap on each tool result sent to the model; longer results keep head and tail around an omission marker naming a file with the full output (`$TMPDIR/scaffold-tool-output/<pid>/<tool_call_id>.txt`, deleted when the session ends, or at the next start if the process died). Also caps the output a REPL `!`/`!!` command streams and shares with the model |
| `max_tokens` | number | `-1` | Max output tokens (`-1` = unlimited) |
| `effort` | string | unset | Reasoning effort sent to the provider: `low`, `medium`, `high`, `xhigh`, or `max`. Unset sends nothing; an invalid value is rejected with a warning and behaves as unset. See [Reasoning effort](#reasoning-effort) |
| `enable_streaming` | boolean | `true` | Enable real-time response streaming |
| `check_updates` | boolean | `true` | Check for updates on startup |
| `shell_max_timeout` | number | `300` | Upper bound in seconds on the `shell` tool's `timeout`; also bounds a REPL `!`/`!!` command |
| `check_timeout` | number | `shell_max_timeout` | Seconds a goal's check command may run before it is killed and fails |
| `check_output_tail_bytes` | number | `8192` | Bytes of output kept from the end of each goal check run |
| `media_transport` | string | `"auto"` | How a media view's frames reach the terminal: `auto` (raw shared-memory pixels when the terminal is local, kitty-capable and shm works; PNG otherwise), `raw` (the same: raw whenever shm works), or `png` (always PNG, the escape hatch for a terminal that mishandles raw frames). An invalid value is rejected with a warning and the previous value is kept. See [Plugins](plugins.md#capabilities) |
| `plugin_unrestricted` | array of strings | `[]` | Plugin executable names (basenames, no `/`) that get unlimited hard resource limits at spawn so they can raise their own soft limits; `media` is always included. Invalid entries, and a value that is not an array, are ignored with a warning. See [Plugins](plugins.md#environment-and-limits) |
| `mcpServers` | object | none | MCP servers to connect. Read from `~/.local/scaffold/config.json` and from the project's `scaffold.config.json`, and also from the project's `.mcp.json` and `~/.claude.json`; later sources replace same-named servers, and project sources need a one-time trust answer. Each HTTP server may carry an `oauth` object (`clientId`, `clientSecret`, `scope`) for sign-in. See [MCP Servers](mcp.md) |

#### API retry settings

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `api_max_retries` | number | `3` | Number of retry attempts on failure |
| `api_retry_delay_ms` | number | `1000` | Initial retry delay in milliseconds |
| `api_backoff_factor` | number | `2.0` | Exponential backoff multiplier |

#### Orchestration settings

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `max_subagents` | number | `5` | Maximum concurrent subagents |
| `subagent_timeout` | number | `3600` | Subagent (worker) timeout in seconds (60 minutes); `0` disables the timeout, any positive integer up to `INT_MAX` (2147483647) is used as given; larger, negative, fractional or non-numeric values are ignored, leaving the current value (the default) in place |
| `max_workers_per_goal` | number | `3` | Max workers per GOAP goal (1-20) |

#### Terminal UI settings

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `theme` | string | `default` | `default`, `mono`, or the name of `themes/<name>.json` in the scaffold home |
| `color` | string | `auto` | Colour depth: `auto`, `never`, `16`, `256` or `truecolor` |
| `keybindings` | object | | `{"<context>": {"<chord>": "<action>" \| null}}`; `null` unbinds a default. Contexts: `input`, `select`, `scroll`, `global`. In `input`, `enter` is `input.submit` (steers a running turn), `shift+enter`/`alt+enter`/`ctrl+j` are `input.newline`, `tab` is `input.complete` (completes the highlighted slash command; falls through to `focus.next` when no list is shown) and `escape` is `input.dismiss` (hides the slash command list) |

A theme file is `{"extends": "<theme>", "tokens": {"<token>": <style>}, "scheme": "dark" | "light", "background": "#rrggbb" | null}`, where a style is a colour (`"#rrggbb"`, a name such as `"bright_cyan"`, or a 0-255 palette index) or an object with `fg`, `bg`, `bold`, `dim`, `italic`, `underline`, `inverse` and `strikethrough`. Tokens include `accent`, `thinking`, `error`, `warning`, `success`, `prompt`, `user_message_bg`, `heading`, `link`, `code.border` and `syntax.*`. `user_message_bg` is the full-width band behind your own messages in the transcript; the default `#373737` suits a dark terminal, so on a light one set it to a light grey such as `{"bg": "#f0f0f0"}`. At 16 colours a background given as `#rrggbb` or a palette index of 16 or above is not drawn. `scheme` (default `"dark"`) and `background` (default `null`) are optional top-level keys inherited through `extends`; `background: null` clears an inherited colour. They describe the theme to media views (`media/theme`), never the terminal itself. An unusable theme file, or a binding to an action no context binds, prints a warning and keeps the default.

#### Model configs

Named presets for models, in the `model_configs` object of the user config
(`$SCAFFOLD_HOME/config.json` only; project `scaffold.config.json` does not
contribute them). The picker lists them in config-file order:

```json
{
  "model_configs": {
    "local-qwen": {
      "model": "qwen3-27b",
      "api_url": "http://localhost:11434/v1/chat/completions",
      "context_window": 131072
    },
    "openai-frontier": {
      "model": "gpt-5.2-2025-12-11",
      "api_url": "https://api.openai.com/v1/chat/completions"
    },
    "claude-sonnet": {
      "model": "claude-sonnet-4-20250514"
    }
  }
}
```

Each entry is keyed by name, matched exactly and case-sensitively, and has:

| Field | Required | Meaning |
|-------|----------|---------|
| `model` | yes | Model ID sent to the provider |
| `api_url` | no | API URL for this preset; omit to keep the current URL |
| `context_window` | no | Positive-integer context window for this preset |

Unknown fields in an entry are ignored. An entry that is not an object,
lacks a string `model`, has a non-string `api_url`, or has a
non-number/non-positive `context_window` is skipped with a warning and
never appears in the picker. So is an entry whose `api_url` contains
`chatgpt.com/backend-api/codex`: that provider is not supported.

`/model <name>` resolves a name to its entry first; anything else is
treated as a raw model ID. A live pick applies the entry's `model`,
`api_url` (when set) and `context_window` (when set, otherwise the
model registry's window for the session), validates the model ID
against the resulting URL's provider, and writes the top-level `model`,
`api_url` and `context_window` keys to the config file when it was
loaded. Registry-derived windows are not written back. `--model` at
startup applies only the entry's `model`, `api_url` (when set) and
`context_window` (when set, otherwise the configured `context_window`;
8192, the not-configured sentinel, is replaced by the registry window
for the resulting model). Startup does no provider validation and does
not write the entry back to the config file, and `--context-window`
wins over the entry's window at startup. A `models` key left in an
older config file is silently ignored.

## Environment variables

| Variable | Description |
|----------|-------------|
| `OPENAI_API_KEY` | OpenAI API key (overrides config file) |
| `ANTHROPIC_API_KEY` | Anthropic API key (overrides config file) |
| `EMBEDDING_API_URL` | Embedding service endpoint (overrides config file) |
| `EMBEDDING_MODEL` | Embedding model (overrides config file) |

Environment variables take precedence over config file values.

## Provider detection

Scaffold auto-detects your LLM provider from the API URL:

| URL pattern | Provider |
|-------------|----------|
| `api.anthropic.com` | Anthropic |
| `api.openai.com` | OpenAI |
| `localhost:*` | Local AI (LM Studio, Ollama, etc.) |

### Using local models

Point scaffold at a local OpenAI-compatible server:

```json
{
  "api_url": "http://localhost:1234/v1/chat/completions",
  "model": "local-model-name"
}
```

This works with LM Studio, Ollama (with OpenAI compatibility), and any server implementing the OpenAI chat completions API.

### Using Anthropic

```json
{
  "api_url": "https://api.anthropic.com/v1/messages",
  "model": "claude-sonnet-4-20250514",
  "anthropic_api_key": "sk-ant-..."
}
```

## Reasoning effort

Set `effort` to pass a reasoning-effort hint to the provider: `low`, `medium`, `high`, `xhigh`, or `max`. It maps to each provider's own field:

| Provider | Field |
|----------|-------|
| Anthropic | `output_config.effort` |
| OpenAI (chat) | `reasoning_effort` |

Leaving it unset sends nothing; the request body is unchanged either way. An unrecognized value is ignored with a warning instead of being sent. There is no per-model override: `model_configs` entries carry only `model`, `api_url` and `context_window`.

## Near-limit notice

When a round of a tool-calling turn is in the last tenth of the per-turn iteration cap (180 of 200 onward) or its prompt uses at least 80% of the context window, scaffold adds a line like `[harness notice] iteration 182/200 · context 41200/200000 tokens` to that round's outgoing request, so the model can wrap up or save findings before a limit. After a tool result it is sent as its own user message, never inside the tool output. The context segment is left out when the context window is unknown. The line is attached to the request only — it is never written to conversation history, memory, or the system prompt, and there is no config key for it.

## Tool execution

Scaffold runs every tool call as the LLM issues it. There is no approval prompt, allowlist or category configuration: file writes, shell commands, network requests and MCP, Python and plugin tools all execute directly. An `approval_gates` section left in an older config file is ignored.

## Skills

Scaffold supports [Agent Skills](https://agentskills.io): directories holding a `SKILL.md` with `name` and `description` frontmatter. At startup it lists each skill's name, description and `SKILL.md` path in the system prompt; the model reads the full `SKILL.md` only when a task calls for it.

Skills are found one level deep in these directories. When two skills share a name, the first one listed wins:

1. `<project>/.scaffold/skills/`
2. `<project>/.claude/skills/`
3. `<project>/.agents/skills/`
4. `<scaffold home>/skills/` (default `~/.local/scaffold/skills/`)
5. `~/.claude/skills/`
6. `~/.agents/skills/`
7. `/etc/codex/skills/`
8. `/zip/skills/`: skills built into the binary

The built-in `scaffold-docs` skill points scaffold at these docs, which are embedded in the binary under `/zip/docs/` and match its version. A skill named `scaffold-docs` in any earlier directory replaces it.

`<project>` is the git root of the current directory, or the directory itself outside a repository. Symlinked skill directories are followed. A `SKILL.md` missing `name` or `description` is skipped with a warning. `-p`/`--prompt` drops the skill list along with the default prompt and `AGENTS.md`.

## Project-specific prompts (AGENTS.md)

Scaffold reads every `AGENTS.md` that applies to the working directory and appends them to the system prompt. Files are combined broadest first, each introduced by a `## <path>` line naming its source, so the nearest file is the most specific:

1. User-level files, in this order (missing files are skipped):
   1. `<scaffold home>/AGENTS.md` (default `~/.local/scaffold/AGENTS.md`)
   2. `~/.agents/AGENTS.md`
   3. `~/.claude/CLAUDE.md`
   4. `~/.codex/AGENTS.md`
   5. `~/.pi/agent/AGENTS.md`
2. `<dir>/AGENTS.md` for the current directory and its ancestors, outermost first. The walk stops at the nearest git root (inclusive), or at the filesystem root when the current directory is not inside a repository.

A file whose resolved path was already read is skipped, so user-level locations that are symlinks to one dotfiles `AGENTS.md` are read once. At most 32 files are loaded; when that cap binds, user-level files come first and the ancestors nearest the current directory are kept, dropping the outermost ones. `-p`/`--prompt` drops all of them along with the default prompt and skills.

Use it to give scaffold project-specific context:

```markdown
# Project: My App

## Stack
- Frontend: React with TypeScript
- Backend: Express with PostgreSQL
- Testing: Jest

## Conventions
- Use functional components with hooks
- API responses follow JSON:API format
- All endpoints need input validation
```

### File references

Reference other files in an `AGENTS.md` with `@filename` syntax:

```markdown
See @ARCHITECTURE.md for system design.
Review @API_SPEC.md for endpoint definitions.
```

Relative paths are resolved against the directory containing that `AGENTS.md` first, then the current directory. Referenced files are expanded inline and wrapped in XML tags. Within a single file, each referenced path is expanded only once, matched by its literal token spelling.
