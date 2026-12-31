# Interactive Mode

Launch scaffold without arguments to enter interactive mode:

```bash
./scaffold
```

In interactive mode, you have a conversation with the orchestrator. Describe what you want, refine the spec, answer clarifying questions, and watch it build.

## Slash commands

Slash commands give you direct access to scaffold's internal state without going through the LLM. Type them at the prompt.

### `/goals` -- Goal progress

View the GOAP goal tree with completion tracking. The list is scoped to the
current project (the nearest `.git` ancestor of the working directory), so goals
from other repositories never appear. Goals created before project scoping have
no project and are not listed.

```
> /goals
Goals (3)
  abc123    active      actions 4/12  state 3/5   Set up Express server with routes [sup]
  def456    stalled     actions 0/4   state 0/4   Build React frontend
  ghi789    planning    actions --    state 0/3   Deploy to production
```

`actions` counts completed/total actions; `state` counts satisfied/total goal-state
assertions. `[sup]` marks a goal with a live supervisor. `stalled` replaces the
status of a planning or active goal whose supervisor is gone or has stopped
heartbeating (more than 30s ago) -- the next `scaffold` launch in that project
respawns it.

If a goal stays `stalled` forever, its recorded PID has been recycled by an
unrelated process, so scaffold sees a live process and refuses to start a second
supervisor. Ask scaffold to pause and restart that goal (`orchestrator`
`pause_goal` then `start_goal`): pausing clears the recorded PID.

Show details for a specific goal:

```
> /goals abc123
Goal: Set up Express server with routes
Status: ACTIVE
Progress: 3/5 assertions satisfied
Supervisor: PID 12345
Log: ~/.local/scaffold/logs/supervisor-abc123.log

World State:
  express_installed: true
  routes_defined: true
  middleware_configured: true
  database_connected: false
  tests_passing: false

Action Tree:
  [completed] Install dependencies
  [completed] Create route handlers
  [completed] Add middleware
  [running]   Connect database
  [pending]   Write integration tests
```

Goal IDs support prefix matching -- you don't need to type the full ID.

### `/tasks` -- Task queue

View the task queue and worker assignments.

```
> /tasks
In Progress:
  task_1  [high]  Implement user authentication endpoint

Pending:
  task_2  [med]   Add input validation to routes
  task_3  [low]   Write API documentation

Completed:
  task_4  [med]   Set up project structure
```

Subcommands:
- `/tasks list` -- List all tasks grouped by status
- `/tasks ready` -- Show unblocked tasks ready for work
- `/tasks show <id>` -- Show task details including blockers

### `/agents` -- Active agents

Monitor running supervisors and workers.

```
> /agents
Supervisors:
  goal_abc123  PID 12345  uptime: 2m 30s

Subagents:
  [running]    agent_1  45s   Implementing auth middleware
  [completed]  agent_2  1m    Created database schema
  [running]    agent_3  12s   Writing unit tests
```

Subcommands:
- `/agents list` -- List all agents with status
- `/agents show <id>` -- Show agent details including output and errors

### `/memory` -- Long-term memory

Manage scaffold's persistent semantic memory.

```
> /memory list
Chunks in 'memory_scaffold_3f9a6c1e8b2d7a40':
  1: [user_preference] "Use TypeScript for all new files"
  2: [fact] "Project uses PostgreSQL 15"
  3: [instruction] "Always run tests before committing"
```

Subcommands:
- `/memory list [index]` -- List memory chunks
- `/memory search <query>` -- Semantic search across memories
- `/memory show <id>` -- Show a memory with its metadata
- `/memory edit <id> <field> <value>` -- Edit a memory (fields: `type`, `source`, `importance`, `content`)
- `/memory indices` -- List all vector indices with capacity stats
- `/memory stats [index]` -- Show index statistics
- `/memory sessions [delete <id> [--confirm] | prune <days> [--include-legacy] [--confirm]]` -- List, delete or prune this project's conversation sessions
- `/memory help` -- Show help

When you edit the `content` field, scaffold automatically re-embeds the chunk so semantic search stays accurate.

### `/model` -- Model selection

View or switch the active LLM model, from the `model_configs` presets in
your config file (see [Configuration](configuration.md)).

```
> /model
  local-qwen: qwen3-27b · localhost
  openai-frontier: gpt-5.2-2025-12-11 · api.openai.com
  claude-sonnet: claude-sonnet-4-20250514

> /model list
  local-qwen : qwen3-27b (http://localhost:11434/v1/chat/completions) (131072)
  openai-frontier : gpt-5.2-2025-12-11 (https://api.openai.com/v1/chat/completions) (active)
  claude-sonnet : claude-sonnet-4-20250514

> /model claude-sonnet
Switched to claude-sonnet
```

Bare `/model` opens a picker over the configured entries; with no
terminal sink (or no entries) it prints the current model and URL and
the entry list instead. `/model <name>` applies an entry by name, or a
raw model ID keeping the current URL. A pick is rejected, changing
nothing, when the model ID does not fit the resulting URL's provider
(a `claude` ID needs an Anthropic URL, and an Anthropic URL needs a
`claude` ID). A successful pick persists the top-level `model`,
`api_url` and `context_window` keys to the config file when the config
file was loaded; registry-derived windows are not written back.

### `/mode` -- Behavioral modes

Switch scaffold's behavioral mode to change how it approaches tasks.

```
> /mode
Current mode: default

> /mode list
  default  General-purpose assistant
  plan     Plan and structure before acting
  explore  Read and understand code without modifying
  debug    Diagnose and fix bugs systematically
  review   Review code for correctness and quality

> /mode debug
Switched to debug mode
```

**Mode descriptions:**

| Mode | Behavior |
|------|----------|
| `default` | General-purpose -- no behavioral overlay |
| `plan` | Breaks tasks into steps, identifies files to change, calls out risks, asks clarifying questions |
| `explore` | Reads broadly, traces call chains, searches more than one way before calling something absent, reports findings with file:line references, does NOT modify files |
| `debug` | Reproduces problems first, checks every caller of the code it changes, fixes root causes, reruns the reproduction to confirm the fix |
| `review` | Reads the code around a change (callers, callees, writers of the data it reads), checks it against AGENTS.md, verifies each candidate issue itself and reports only confirmed ones, ranked by severity |

### `/mcp` -- MCP servers

Opens a panel in place of the prompt listing each configured MCP server with its status (connecting, connected with tool count, needs sign-in, failed, skipped), the reason when there is one and the config file it came from. Up/Down and Enter pick a server, which offers Sign in (browser OAuth flow), Sign out (delete stored tokens and disconnect) and Reconnect; Esc closes. While a sign-in is pending the panel shows the authorization URL and a Cancel entry. See [MCP Servers](mcp.md#signing-in).

Where the terminal UI is not available, `/mcp` prints the plain listing below, including the path of each stdio server's stderr log.

```
> /mcp
MCP servers
  docs  connected (4 tools)
    Source: /home/me/.local/scaffold/config.json
    Log: /home/me/.local/scaffold/logs/mcp-docs.log
  files  failed
    Reason: server closed the connection
```

### `/plugins` -- Plugin status

View loaded plugins and their status.

```
> /plugins
Plugins:
  my-linter     RUNNING  PID 54321  tools: 2
  code-metrics  RUNNING  PID 54322  tools: 1
```

### `/clear` -- New session

Start a new conversation session without restarting. `/new` is an alias.

```
> /clear
Started a new session (5cc8221d-2348-4fa7-a2ef-0fd99317f150); dropped 12 messages.
```

The in-memory history and rolling summary are emptied, and the next message gets repository context again. Typed during a running turn, it runs after the turn ends. Stored history is kept: the next start of scaffold replays the last 10 answered turns, cleared ones included.

### `/compact` -- Summarize the conversation

Summarize every message older than the 10 most recent into the rolling summary, then drop them from the in-memory history. This makes one model call. It prints `Compacted N messages into the summary: ~B -> ~A tokens.`, with estimated conversation-plus-summary tokens before and after. If the summary call fails, the messages are still dropped and the line starts `Summary failed; dropped N messages`.

A conversation of 10 messages or fewer prints `Nothing to compact`. Typed during a running turn, it runs after the turn ends. Stored history is untouched.

### `/web`, `/chart`, `/image` -- Media views

These come from the `media` plugin (see [Plugins](plugins.md), `### Media`): `/web <url>` opens a web page, `/chart <json>` an ECharts option and `/image <path>` an image file, each as a live block in the transcript rendered through tgk's `tg serve`. Each command replies at once (`opening <url> in view v1`, `rendering chart in view v1`, `showing <path> in view v1`) and the block fills in as frames arrive. They need `tg` on `PATH`; without it the command prints the plugin's install hint. They only work in the interactive terminal REPL, not in `--json` or one-shot runs.

## Image attachments

Attach images to your messages using the `@` prefix:

```
> Describe what's in this screenshot @/path/to/screenshot.png
```

Supported formats: PNG, JPEG, GIF, WebP.

The image is base64-encoded and sent to the LLM alongside your message. This requires a model that supports vision (most modern models do).

The model can also look at an image itself: `read_file` on a PNG, JPEG, GIF or WebP file (up to 20 MB) attaches the image to its result.

## Session controls

| Action | Key/Command |
|--------|-------------|
| Exit | `quit`, `exit`, or `Ctrl+D` |
| Run a shell command | `!command` (output shared with the model) or `!!command` (local only) |
| Steer the running turn | `Enter` |
| New line in the prompt | `Shift+Enter`, `Alt+Enter` or `Ctrl+J` |
| Cancel current operation | `Ctrl+C` (cancels the turn, its subagents and background tasks, returning queued lines to the prompt; with a `!` command running, cancels only the command; at an idle prompt clears the input and stops any subagents or tasks still running) |
| Debug HTTP traffic | Launch with `--debug` flag |

Prefix a command with `!` to run it in the shell without asking the model first: the command is shown in the transcript and its output streams live while it runs, the footer shows the running command with its elapsed time, and the output is appended to the conversation as a user message so the model gets a turn when the command finishes. Use `!!` when the output should stay local — shown in the transcript but never sent to the model. Output is capped at `tool_result_max_bytes` (a truncation note appears when it is cut) and a command is killed after `shell_max_timeout` seconds. Input typed while a command runs waits until it finishes. A `!` line typed while a turn runs waits until the turn ends. Ctrl+C during a `!` command cancels only the command and keeps what you have typed; timed-out and interrupted commands are shown but start no turn.

While a turn runs, a line sent with Enter steers it: it is shown above the prompt as a dimmed user message tagged `· steering` and enters the conversation as a user message before the model's next request, once the current tool calls finish. If the turn ends first, it runs as the next turn. Ctrl+C cancels the turn: lines not yet sent go back into the prompt so nothing typed is lost, and the subagents and background tasks the turn started are stopped (the footer says how many, and their completion notices never wake the agent again). One press is enough. At an idle prompt Ctrl+C clears the input and also stops any subagents or background tasks still running. Up and Down browse earlier input and skip lines that are still waiting to be sent. Shift+Enter needs a terminal that supports the kitty keyboard protocol or xterm modifyOtherKeys (both are requested automatically) or sends it as Alt+Enter (`ESC CR`); Ctrl+J works everywhere.

## Status line

A status line is always shown above the prompt. The left side shows activity: the busy label, active agents, or the last response's token count with the session total. The right side shows context usage as `pct%/window` and the active model name, e.g. `12.3%/200k  claude-sonnet-4-5`.

- Usage is `?` until the first response, and again after compaction until the next response.
- Usage turns yellow above 70% and red above 90%.
- The model name and window follow `/model` switches.

A non-default behavioral mode is shown in the prompt as `[mode] >`.
