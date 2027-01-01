# Plugins

Scaffold supports a subprocess-based plugin system. Plugins are standalone executables that communicate with scaffold over stdin/stdout using JSON-RPC 2.0. They can hook into the agent pipeline and provide custom tools.

Plugins are standalone executables that speak the protocol. Since scaffold is a zero-dependency binary, plugins should be written in C and compiled with [Cosmopolitan](https://github.com/jart/cosmopolitan) to produce cross-platform binaries that work everywhere scaffold does.

## Installation

The primary way to install plugins is by downloading pre-built binaries from GitHub Releases:

```bash
# Download a plugin from its GitHub Release
curl -L -o ~/.local/scaffold/plugins/session-transcript \
  https://github.com/tgittos/scaffold/releases/download/plugin-session-transcript-v0.0.1/session-transcript
chmod +x ~/.local/scaffold/plugins/session-transcript
```

To keep installed plugins up to date, use `scaffold --update-plugins`.

Alternatively, drop any executable into `~/.local/scaffold/plugins/`:

```bash
cp my-plugin ~/.local/scaffold/plugins/
chmod +x ~/.local/scaffold/plugins/my-plugin
```

Scaffold discovers plugins on startup. Restart scaffold after adding or removing plugins. Use `/plugins` in interactive mode to see what's loaded.

## Distribution & Updates

### Plugin versioning

Each plugin is versioned independently using namespaced git tags in the format `plugin-<name>-v*` (e.g., `plugin-session-transcript-v1.2.0`). The build system compiles the version from the git tag into the plugin binary, making it available in the plugin's manifest during the initialize handshake.

### Plugin protocol

Scaffold sends its plugin protocol version in `initialize`; this scaffold sends `3`. A plugin that needs a newer protocol than the one it is sent answers `initialize` with a JSON-RPC error and is not loaded; scaffold prints `Warning: plugin <path> not loaded: <message>`. A plugin names the protocol it needs in its manifest's `protocol_version`.

| Protocol | Adds |
|----------|------|
| 1 | Hooks, tools, `priority` |
| 2 | Commands, plugin-initiated messages (`input/submit`, `status/set`, `notice`), `notice` in replies, `notifications/cancelled` and `notifications/interrupt` |
| 3 | Capabilities manifest field (`capabilities`), `media/*` notifications, id-less host-to-plugin notifications, gated plugin rlimits (`plugin_unrestricted`), extra environment variables (`SCAFFOLD_HOME`, terminal and display variables) |

### GitHub Releases

Each plugin version gets its own GitHub Release, tagged with the namespaced tag. Release assets include cross-platform Cosmopolitan binaries ready for installation. Scaffold releases do not include plugins. Plugin releases are never marked as the repository's latest release, which `scaffold --update` reads. Each release's notes end with a `Plugin protocol: <n>` line, the plugin's manifest `protocol_version` (1 when it names none).

### Update checking

Scaffold checks for plugin updates at startup by querying GitHub Releases for each installed plugin. A release whose `Plugin protocol` is newer than scaffold's is passed over for the newest release scaffold can load. Users can also check and update manually:

- `scaffold --check-plugin-updates` — Query GitHub Releases for newer versions of all installed plugins and report available updates.
- `scaffold --update-plugins` — Download and install the latest versions of all plugins from GitHub Releases, replacing the existing binaries in `~/.local/scaffold/plugins/`.

## How it works

1. Scaffold scans `~/.local/scaffold/plugins/` for executable files (hidden files are skipped)
2. Each plugin is spawned as a child process with stdin/stdout pipes. Its environment holds only `PATH`, `HOME`, `LANG`, `LC_ALL`, `TERM`, `USER`, `LOGNAME`, `TMPDIR`, `TZ`, `HERDR_ENV`, `HERDR_SOCKET_PATH`, `HERDR_PANE_ID`, `XDG_RUNTIME_DIR`, `PULSE_SERVER`, `TERM_PROGRAM`, `TERM_PROGRAM_VERSION`, `COLORTERM`, `KITTY_WINDOW_ID`, `LC_TERMINAL`, `SSH_CONNECTION`, `SSH_TTY`, `DISPLAY`, `WAYLAND_DISPLAY` and `SCAFFOLD_HOME` (always set to scaffold's home directory); stderr goes to `/dev/null`
3. Scaffold sends an `initialize` request; the plugin responds with its manifest (name, hooks, tools, commands, capabilities, priority)
4. Plugin-provided tools are registered in the tool registry as `plugin_<name>_<tool>`
5. During the agent loop, scaffold dispatches hook events to subscribed plugins
6. On shutdown, scaffold sends a `shutdown` message, then SIGTERM, then SIGKILL if needed

## Protocol

All messages are JSON-RPC 2.0, newline-terminated, over stdin/stdout. One JSON object per line.

### Initialize handshake

Scaffold sends:

```json
{"jsonrpc":"2.0","method":"initialize","params":{"protocol_version":3,"mode":"repl","session_id":"3f2c..."},"id":1}
```

`mode` is the kind of session the plugin runs in; `session_id` is the session's UUID. Both are omitted when unknown (for example, when scaffold starts plugins only to check for updates).

| `mode` | Session |
|--------|---------|
| `repl` | Interactive terminal REPL |
| `oneshot` | Single message from the command line, then exit |
| `json` | Interactive or one-shot run with `--json` |
| `subagent` | Subagent process |
| `worker` | Work-queue worker process |
| `supervisor` | GOAP goal supervisor process |

A plugin that only makes sense in an interactive session should do nothing unless `mode` is `repl`.

A plugin that needs a newer protocol than `params.protocol_version` (absent means 1) answers with an error instead of a manifest:

```json
{"jsonrpc":"2.0","id":1,"error":{"code":-32602,"message":"needs a newer scaffold (plugin protocol 2); run scaffold --update"}}
```

Plugin responds with its manifest:

```json
{"jsonrpc":"2.0","id":1,"result":{
  "name":"my-plugin",
  "version":"1.0.0",
  "protocol_version":3,
  "description":"What this plugin does",
  "hooks":["context_enhance","post_user_input"],
  "tools":[
    {
      "name":"my_tool",
      "description":"What the tool does",
      "parameters":[
        {"name":"query","type":"string","description":"Search query","required":true},
        {"name":"limit","type":"number","description":"Max results","required":false}
      ]
    }
  ],
  "capabilities":{
    "media":{"status":"missing","hint":"install tgk with brew install --cask tgk, then restart scaffold; tg doctor checks the install"}
  },
  "priority":500
}}
```

Manifest fields:

| Field | Required | Default | Description |
|-------|----------|---------|-------------|
| `name` | yes | -- | Plugin identifier. Must not contain underscores. |
| `version` | no | `"0.0.0"` | Semantic version string |
| `protocol_version` | no | `1` | Plugin protocol the plugin needs (see [Plugin protocol](#plugin-protocol)) |
| `description` | no | `""` | Human-readable description |
| `hooks` | no | `[]` | Hook names this plugin subscribes to |
| `tools` | no | `[]` | Tools this plugin provides |
| `commands` | no | `[]` | Slash commands this plugin provides |
| `capabilities` | no | `{}` | Named capabilities and their status (see [Capabilities](#capabilities)) |
| `priority` | no | `500` | Execution order (lower runs first) |

### Capabilities

A plugin declares what it can do as a `capabilities` object in its manifest. Each key is a capability name (1–32 bytes) and its value an object:

```json
{
  "capabilities": {
    "media": {"status": "partial", "hint": "install tgk with brew install --cask tgk, then restart scaffold; tg doctor checks the install"}
  }
}
```

| Field | Required | Default | Description |
|-------|----------|---------|-------------|
| `status` | no | `"missing"` | One of `ready`, `partial`, `missing`, `disabled`. Anything else drops that capability entry |
| `hint` | no | `""` | One line, at most 200 bytes: what the user can do about a capability that is not ready |

At most 8 capabilities are read. Core never prints or interprets a capability name for hints: a name is reported back to the model and the user as the plugin gave it. The one name scaffold acts on is `media`, which gates `media/*` notifications (below).

- A plugin whose first capability that is not `ready` carries a non-empty `hint` has ` — <hint>` appended to its line in the system prompt's plugin list.
- In an interactive terminal session, scaffold prints `<plugin>: <hint>` once at startup for each such plugin. `--json`, one-shot, subagents and non-terminal runs print nothing.
- A plugin re-probes at any time and reports the new state with `media/status` (see [Plugin-initiated messages](#plugin-initiated-messages)); scaffold's frame host handles that notification and updates the stored status (its entries are in the `ui_media_*` C API declared in `lib/ui/tui/app/ui.h`, which is the contract the `media/*` messages implement).

Core admits `media/*` notifications only from a plugin whose manifest declares a `capabilities.media` object; a `media/*` line from any other plugin is dropped. A media line must be one JSON object on one line with the keys in the order `jsonrpc`, `method`, `params`, so the line starts exactly with `{"jsonrpc":"2.0","method":"media/`: scaffold matches that prefix before parsing JSON. Anything else goes through the normal notification path. The frame host's C API is declared in `lib/ui/tui/app/ui.h` (`ui_media_supported`, `ui_media_open`, `ui_media_layout`, `ui_media_frame_png`, `ui_media_frame_rejected`, `ui_media_close`, `ui_media_status`); it is fire-and-forget and receives these messages from the interactive UI only.

### Commands

A plugin can add slash commands (`/deploy`) through the manifest's `commands` array:

```json
{
  "commands": [
    {"name":"deploy","description":"Deploy the thing","turn":false,"timeout_ms":5000}
  ]
}
```

| Field | Required | Default | Description |
|-------|----------|---------|-------------|
| `name` | yes | -- | Letter-start, 1-64 chars, `[a-zA-Z0-9-]` (same rules as tools) |
| `description` | no | `""` | Shown in the slash picker |
| `turn` | no | `false` | When true the command runs on the async executor as an unsaved turn (like `/recap`): output is printed at the end, no streaming |
| `timeout_ms` | no | `5000` | Timeout for the `command/execute` request. Capped at `120000` with `turn: true`, `5000` otherwise: a non-turn command blocks the REPL while it runs |

- Built-in commands win name collisions; plugin-vs-plugin and intra-plugin duplicates are first-registered-wins. A refused registration prints a warning and the plugin keeps the rest of its manifest.
- Commands are registered when the REPL starts (including `--json`). One-shot runs get no plugin commands, consistent with built-ins.

### Hook events

Scaffold sends a hook event as a JSON-RPC request. The plugin responds with an action and any modified data.

```json
{"jsonrpc":"2.0","method":"hook/post_user_input","params":{"message":"user text"},"id":2}
```

```json
{"jsonrpc":"2.0","id":2,"result":{"action":"continue","message":"modified text"}}
```

Actions:

| Action | Meaning |
|--------|---------|
| `continue` | Pass to the next plugin, then proceed normally |
| `stop` | Halt the hook chain. For `pre_tool_execute`, the plugin provides the tool result. |
| `skip` | Discard the event entirely (`post_user_input` only) |

Any hook response may add `"notice":"text"`. Scaffold prints it once as `<plugin name>: <notice>` in the transcript, as a warning: the first line only, cut to 512 bytes, with control characters removed (a tab becomes a space) and invalid UTF-8 replaced. An empty or non-string `notice` is ignored. It is independent of `action` and of the hook's other fields, and is never sent to the model or stored in conversation history. A plugin can only send a notice in a reply, so a failure that happens after it replied is reported on its next hook reply.

### Tool execution

When the LLM calls a plugin tool, scaffold sends:

```json
{"jsonrpc":"2.0","method":"tool/execute","params":{"name":"my_tool","arguments":{"query":"test"}},"id":3}
```

Plugin responds:

```json
{"jsonrpc":"2.0","id":3,"result":{"success":true,"result":"tool output here"}}
```

On error:

```json
{"jsonrpc":"2.0","id":3,"result":{"success":false,"result":"error message"}}
```

### Command execution

When the user runs a plugin command, scaffold sends the raw string after the command name as `args`; the plugin parses it:

```json
{"jsonrpc":"2.0","method":"command/execute","params":{"name":"deploy","args":"staging --fast"},"id":5}
```

Plugin responds with output:

```json
{"jsonrpc":"2.0","id":5,"result":{"output":"deployed"}}
```

or an error:

```json
{"jsonrpc":"2.0","id":5,"result":{"error":"deploy failed"}}
```

- `output` is printed and the command succeeds. A non-empty `error` wins: it is printed to stderr as `Error: /<command>: plugin '<name>': <error>`, the command fails, and `output`/`submit` are ignored. `error` is the plugin's only failure signal; a top-level JSON-RPC `error` object is handled defensively, not required. A response with none of `output`, `submit` or `error` fails with `plugin returned no output`.
- A turn command may add `"submit":"text"`. When its turn completes, the REPL sends that text as the next user message (never as a slash command). `submit` from a non-turn command is ignored with a warning.
- Any response may add `"notice":"text"`, shown under the same rules as a hook notice (`<plugin name>: <notice>`, first line, control characters removed, never sent to the model). It is independent of `output`, `submit` and `error`; a command uses it, for example, to report a rejected config.
- Plugins never write to the terminal; all output flows through scaffold.
- A command waits at most its `timeout_ms`; every other request keeps 5000. Responses must echo the request's `id`: scaffold discards a response whose `id` does not match, so an answer sent after the timeout is dropped.
- Turn commands run as an unsaved turn with one output at the end. Ctrl-C abandons the in-flight request and the turn ends as cancelled, like any other turn; scaffold sends the plugin `notifications/cancelled` (see [Cancellation](#cancellation)) and discards its eventual answer. Ctrl-C while lines are queued behind the command only returns them to the prompt: the command keeps running.
- A plugin command typed while a turn is running is queued and runs when that turn ends.
- Scaffold sends a plugin nothing new until it has abandoned the current request, so a line readable on stdin while a request is in progress means that request was abandoned. A plugin doing long work should poll stdin and stop early.

### Cancellation

When scaffold abandons a request without an answer while the plugin's stdout is still open, it writes one notification to the plugin's stdin:

```json
{"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":5,"reason":"cancelled"}}
```

- `requestId` is the `id` of the abandoned request; `reason` is `cancelled` (Ctrl-C), `timeout` (no answer within the request's timeout) or `error` (scaffold could not read an answer, for example after a read error). This is MCP's cancellation notification.
- The plugin should stop the work for `requestId`. An answer it still sends is discarded.
- An answered request never gets one.
- It carries no `id`, so the plugin must not reply to it; a plugin that does not know the method ignores it.
- Scaffold never blocks on the write: when the plugin's stdin pipe is full, the notification is dropped.

### Shutdown

```json
{"jsonrpc":"2.0","method":"shutdown","params":{},"id":4}
```

```json
{"jsonrpc":"2.0","id":4,"result":{"ok":true}}
```

The plugin should exit after responding.

### Plugin-initiated messages

A plugin may write these JSON-RPC notifications (no `id`) on stdout at any time, between requests, while a request is in progress, and while scaffold is idle at the prompt. The interactive REPL reads them as they arrive; other modes read them only while a request to that plugin is in progress. Scaffold handles each plugin's messages in the order it wrote them and never replies to them. A line without an `id` that is none of these is discarded.

`media/*` notifications (`media/open`, `media/frame`, `media/layout`, `media/close`, `media/status`) are routed to scaffold's frame host instead of the parser below, and only from a plugin whose manifest declares `capabilities.media`. They must start with `{"jsonrpc":"2.0","method":"media/` (key order `jsonrpc`, `method`, `params`); a line that does not is treated as an ordinary notification and discarded. See [Capabilities](#capabilities). `params` carries the message's fields:

| Method | `params` fields |
|---|---|
| `media/open` | `view`, `cols`, `rows`, optional `title`, optional `kind` |
| `media/layout` | `view`, `cols`, `rows` |
| `media/frame` | `view`, `frame`, `transport` (`"png"` only; any other value is rejected and acked `shown:false`, `credit:true`), `png` (base64, at most 4 MiB), `width`, `height`, `cols`, `rows` |
| `media/close` | `view`, optional `reason` |
| `media/status` | `status`, optional `hint` |

Scaffold shows media views only in the interactive REPL on a terminal; `--json`, one-shot and non-terminal runs answer `media/open` with `media/close {view, reason:"no terminal graphics"}` and draw nothing. A terminal that reports no graphics support gets `media/ready` with `caps.graphics:"none"`, and a plain (non-terminal) interactive session gets the same with the block shown as text. A `media/frame` line longer than the reader's ceiling is dropped whole: the view it names is closed with `media/close {view, reason:"frame too large"}` and the frame is acknowledged `shown:false`. A `png` payload over the 4 MiB base64 ceiling, or one that is not valid base64, is dropped and acknowledged `shown:false`, `credit:false` with no reason and no `media/close` (the view stays open). PNG passthrough is the only frame transport: core places `png` frames as kitty `a=t,f=100` passthrough and never reads shared memory, there is no raw or shm frame path, and there is no `media_transport` config key.

```json
{"jsonrpc":"2.0","method":"input/submit","params":{"text":"..."}}
```

- The text becomes a user message, exactly as if the user had typed it and pressed Enter, except that it is never parsed as a command: `/help` or `quit` reaches the model as text.
- At an idle prompt it starts a turn and shows in the transcript like a typed line. During a running turn it steers that turn, like a line typed then; without a steering queue it waits for the turn to end.
- Empty or whitespace-only text is ignored.
- Only the interactive REPL accepts it. One-shot, `--json`, piped input, subagents, workers and supervisors drop it, with one debug log line per plugin.

```json
{"jsonrpc":"2.0","method":"status/set","params":{"text":"..."}}
```

- Sets the plugin's segment of the status footer; `""` clears it.
- The text is cut to its first line and 32 display columns, with control characters removed (a tab becomes a space) and invalid UTF-8 replaced.
- Segments appear at the start of the footer in plugin load order, two spaces apart.
- A plugin's segment is cleared when it exits or is shut down.

```json
{"jsonrpc":"2.0","method":"notice","params":{"text":"..."}}
```

- Printed as `<plugin name>: <text>` under the same rules as a hook reply's `notice`.

Scaffold sends one notification of its own, on every Ctrl-C press in the interactive REPL, idle or mid-turn, to every running plugin:

```json
{"jsonrpc":"2.0","method":"notifications/interrupt"}
```

- It is in addition to Ctrl-C's usual effect, including `notifications/cancelled` for an abandoned request.
- It never arrives while a request to that plugin is in progress: a press during one is sent when the request ends.
- Scaffold never blocks on the write: when the plugin's stdin pipe is full, it is dropped with a warning.

Scaffold also sends id-less notifications to a plugin whose manifest declares the `media` capability (`media/ready`, `media/theme`, `media/ack`, `media/credit`, `media/refresh`, `media/activity`, `media/input`, `media/resize`, `media/close`) from its frame host, once the plugin has opened a view (see [Capabilities](#capabilities)). Each is `{"jsonrpc":"2.0","method":"media/…","params":{…}}`, with `params.view` naming the view on every view-scoped message:

| Method | `params` fields |
|---|---|
| `media/theme` | `scheme` (`"dark"` or `"light"`), `background` (`"#rrggbb"` or `null`), `motion` (always `true`); sent once before a plugin's first `media/ready`, again only if it changes |
| `media/ready` | `view`, `cols`, `rows`, `pixels:{cw,ch}` (cell size), `terminal:{cols,rows}`, `focused`, `caps:{graphics:"kitty"|"none", remote, shm, raw, png}` (`shm` and `raw` are always `false`, `png` is true exactly when `graphics` is `"kitty"`); sent once per view once the capability probe has resolved |
| `media/ack` | `view`, `frame`, `shown` (the placement was written to the terminal), `credit` (the producer may send the next frame) |
| `media/resize` | `view`, `cols`, `rows` (the block's cell budget), `pixels:{cw,ch}` (cell pixel size), `terminal:{cols,rows}` (the whole terminal); `pixels` and `terminal` are the terminal geometry, as in `media/ready` |
| `media/activity` | `view`, `activity` (`"focused"`, `"visible"`, `"background"` or `"hidden"`); sent only when it changes. A view opens visible and stays visible while no block shows it yet (the reply has not embedded it), so a producer renders it for a snapshot; once a block has been on screen and scrolls away it is hidden as usual |
| `media/credit` | `view`; sent when a view becomes visible again after its credit was withheld, before any `media/refresh` |
| `media/refresh` | `view` |
| `media/input` | `view`, `kind` and the kind's fields: `pointer` (`action` `"move"`/`"press"`/`"release"`, the only ones scaffold sends — the media plugin also accepts `"leave"`, `x`, `y`, `button?` `"left"`/`"middle"`/`"right"`), `wheel` (`x`, `y`, `dx`, `dy`), `key` (`key`), `text` (`text`), `focus` (`focused`), `navigate` (`url`), `history` (`delta`), `reload`, `stop`, `zoom` (`level`), `dialog` (`accept`, `text?`) or `menu` (`item?`); `pointer`, `wheel` and `key` take optional top-level `shift`, `alt`, `ctrl`, `meta` booleans, never a `modifiers` object (a nested `pointer` object or a bare pointer action as `kind` is accepted, with any missing field read from the top level); `x`/`y`/`dx`/`dy` are view cells: `(cell - visible rect origin) + 0.5`; `meta` mirrors `alt`; wheel `dy` is `-1` per notch up and `+1` per notch down, and `shift` is passed through for the plugin to invert. Sent only for the focused view; every line is delivered, never coalesced |
| `media/close` | `view`, `reason` |

A view's first block appearing on screen (its reply embedding it, or a hidden block scrolling back) grants back withheld credit with `media/credit` and then asks for a republish with `media/refresh`; frames sent while the view has no block are acked `shown:false, credit:false`.

They are queued and written between requests and while a request to that plugin is in flight (the request's wait loop flushes the queue on every pass), never as a stamped request, so a plugin may block on its stdin mid-request waiting for one — the media plugin does, waiting for `media/ready` to open a view before it snapshots it. They are never dropped for a full pipe: the head of the queue stays queued until the plugin reads. Two queued lines for the same view and method coalesce to the newest, so a `media/ack` for frame N is superseded by one for frame N+1; `media/input` is the exception — every one is delivered in order, since each is a distinct user event. A line whose first bytes are already in the pipe is never replaced. A line longer than the pipe buffer is written in parts over several passes and leaves the queue only once its last byte is written. If the write fails for any reason other than a full pipe (the plugin closed its stdin), the queued lines are discarded and no further notifications are sent to it.

## Hooks

Hooks let plugins intercept and transform data at specific points in the agent pipeline.

### post_user_input

Fires after the user types a message, before processing.

Request params: `{"message":"user input"}`

Response fields: `{"action":"...","message":"transformed input"}`

Use cases: input filtering, logging, command interception, text transformation.

### context_enhance

Fires during prompt building. Lets plugins inject dynamic context into the system prompt.

Request params: `{"user_message":"...","dynamic_context":"current context"}`

Response fields: `{"dynamic_context":"current context\n\n# Extra Context\n..."}`

Use cases: injecting git status, project metadata, environment info, custom instructions.

Stop/skip actions are ignored for this hook -- context always accumulates.

### pre_llm_send

Fires after the full prompt is built, before sending to the LLM.

Request params: `{"base_prompt":"system prompt","dynamic_context":"dynamic context"}`

Response fields: `{"action":"...","base_prompt":"...","dynamic_context":"..."}`

Use cases: prompt modification, request logging, analytics.

### post_llm_response

Fires after each LLM round completes, before tool execution. Streamed text is already on screen; `text` is the visible text only, never reasoning. A returned `text` replaces the stored text, and the displayed text when the round was not streamed; it is ignored when the round had no visible text.

A `/recap` reply fires this hook too, once, with the full reply as `text` and an empty `tool_calls`: a recap is not an agent round, so nothing is executed after it and no `turn_end` comes from it beyond the one for the command's own turn. A stream that errors or is interrupted delivers nothing. Unlike a round, a `/recap` is not stored in conversation history, though a plugin that records `post_llm_response` text (such as session-transcript) sees it like any assistant reply.

Request params: `{"text":"response text","tool_calls":[{"name":"...","arguments":"..."}]}`

Response fields: `{"action":"...","text":"transformed text"}`

Use cases: response filtering, analytics, text transformation.

### pre_tool_execute

Fires before a tool call executes.

Request params: `{"tool_name":"write_file","arguments":"{...}"}`

Response fields: `{"action":"continue"}` or `{"action":"stop","result":"{\"error\":\"blocked\"}"}`

Use cases: audit logging, blocking dangerous operations, argument modification.

Returning `stop` prevents the tool from executing and provides the result directly.

### post_tool_execute

Fires after a tool call returns.

Request params: `{"tool_name":"write_file","arguments":"{...}","result":"...","success":true}`

Response fields: `{"action":"...","result":"modified result"}`

Use cases: result transformation, logging, side effects.

### turn_end

Fires once when a REPL turn has fully settled, however it ended: normal completion, Ctrl+C, or an error (including a full context window). Compaction retries and steering lines folded into the running turn belong to the same turn; a queued follow-up that starts afterwards is a new turn with its own `turn_end`. The hook runs before the next turn can start.

Request params: `{"status":"completed"}`, where `status` is `completed`, `interrupted` or `error`. A turn cancelled with Ctrl+C still delivers `turn_end` with `interrupted`; a further Ctrl+C while scaffold waits for the response abandons it and sends `notifications/cancelled`.

Response fields: `{"action":"continue"}`. The response is ignored; stop/skip have no effect.

Use cases: reporting that the agent is idle, desktop notifications, per-turn summaries.

## Priority

When multiple plugins subscribe to the same hook, they execute in priority order. Lower numbers run first. Default is 500.

```
Priority 100: security-audit   (runs first)
Priority 500: git-context      (runs second)
Priority 900: analytics        (runs last)
```

## Tool namespacing

Plugin tools are registered as `plugin_<pluginname>_<toolname>`. For example, a plugin named `git` with a tool named `log` becomes `plugin_git_log`.

Plugin names must not contain underscores, forward slashes, or backslashes, and must be 1-64 characters. This is enforced during the handshake -- plugins with invalid names are rejected. The first `_` after the `plugin_` prefix is used as the delimiter for tool routing.

## Environment and limits

The plugin process's environment holds only the variables listed under "How it works"; every other variable, including credentials, API keys and tokens, is withheld. `SCAFFOLD_HOME` is always set to scaffold's home directory (the `--home` directory when given), so a plugin can find `$SCAFFOLD_HOME/logs/` and other state. `XDG_RUNTIME_DIR` and `PULSE_SERVER` let a plugin reach the user's audio server; `TERM_PROGRAM`, `TERM_PROGRAM_VERSION`, `COLORTERM`, `KITTY_WINDOW_ID`, `LC_TERMINAL`, `SSH_CONNECTION`, `SSH_TTY`, `DISPLAY` and `WAYLAND_DISPLAY` describe the terminal and display session.

Each plugin process starts with these soft resource limits:

- `RLIMIT_AS`: 512 MB of virtual memory
- `RLIMIT_CPU`: 30 seconds of CPU time. This is the plugin process's lifetime budget, not a per-request limit; the kernel kills the process when it is spent.
- `RLIMIT_FSIZE`: 50 MB per file

The hard limits depend on the plugin's executable name (its file name in the plugins directory, which is all scaffold knows before starting it):

- An **ordinary** plugin has the same values as its hard limits (`rlim_cur = rlim_max`), so it cannot raise any of them.
- A **gated** plugin has the same soft limits with **unlimited** hard limits. It raises its own soft limits with `setrlimit` at the top of its `main`, before it answers `initialize` and before it starts any child processes, which inherit the raised limits. Scaffold never raises limits for a plugin. The gate is the built-in name `media` plus the `plugin_unrestricted` array in `$SCAFFOLD_HOME/config.json`:

```json
{
  "plugin_unrestricted": ["my-long-running-plugin"]
}
```

  Entries are plugin executable names (basenames, no `/`); invalid entries are ignored with a warning. The built-in `media` entry cannot be removed. These limits are accident guards, not a security boundary.

There is no process-count limit, so a plugin can spawn child processes. They share the plugin's process group, and shutdown signals the whole group (SIGTERM, then SIGKILL after up to 1 s), so they stop with the plugin. If scaffold dies without shutting down, the plugin sees EOF on stdin; a plugin that starts long-running children should stop them when that happens.

## Limits

- Maximum 16 plugins
- A line over 10 MB from a plugin is dropped whole (its first 512 bytes are kept to identify it) and reading resumes at the next newline; the connection stays usable and the request it was answering, if any, times out
- 5-second timeout per hook response (plugin is skipped on timeout)
- Ctrl+C abandons the hook or tool request in flight: the plugin has already received it, gets `notifications/cancelled`, and its answer is discarded. A plugin tool cut short returns `{"error": "interrupted", "message": "Cancelled by user"}`, and a tool whose `pre_tool_execute` hook was cut short does not run
- Each plugin runs in its own session, so the terminal's Ctrl+C and Ctrl+Z reach scaffold, not the plugin
- Plugins that fail the handshake are killed and skipped

## Error handling

- If a plugin crashes mid-session, its hook calls fail silently and scaffold continues
- If a plugin times out on a hook, it is skipped for that event
- If a plugin fails the initialization handshake, it is killed and excluded
- An empty or missing `~/.local/scaffold/plugins/` directory is fine -- scaffold runs normally

## Writing plugins

Scaffold is a single binary with no runtime dependencies. Plugins must match this philosophy: **write plugins in C and compile with Cosmopolitan**. This produces cross-platform binaries that work everywhere scaffold does — no interpreters, no runtimes, no dependencies for your users to install.

Use cJSON (vendored in `deps/cJSON-*`) for JSON parsing. See `plugins/session-transcript/` for a complete reference implementation.

## Examples

### Session transcript

Records all agent conversations to markdown files. Source is in `plugins/session-transcript/`.

Subscribes to `post_user_input`, `post_llm_response`, and `post_tool_execute` hooks to capture user messages, model responses, and tool calls. Large tool arguments (like `apply_patch`) are automatically summarized to keep transcripts readable.

Configuration via `~/.local/scaffold/transcript.conf`:

```
output_dir=~/my-transcripts
max_arg_length=500
max_result_length=2000
```

Build and install (version is compiled in from git tags via `plugin-session-transcript-v*`):

```bash
make plugins
cp out/plugins/session-transcript ~/.local/scaffold/plugins/
```

Transcripts are written to `~/.local/scaffold/transcripts/` (one markdown file per session).

### Speak

Reads the agent's final answers aloud through an OpenAI-compatible `/v1/audio/speech` endpoint. Source is in `plugins/speak/`.

- `/speak` turns speech on: it plays "Speech on." and prints `Speech on. Answers will be read aloud.`, or prints `speech failed: <reason>` and stays off. `/speak` again turns it off. `/speak stop` silences the current answer and leaves speech on. Speech starts off in every session.
- The model can switch speech itself with the `speak_mode` tool (`{"on": boolean}`; result `{"speak_mode":"on"}` or `{"speak_mode":"off"}`). On does what `/speak` does, but checks the endpoint with a 2 s connect only (the tool call has 5 s), reporting `speech failed: <reason>` when it cannot connect, and plays no "Speech on."; on while on and off while off succeed unchanged; off stops playback. Every `context_enhance` call appends one line to the dynamic context saying whether speak mode is on (with a request to keep answers short and free of tables, code blocks and long lists) or off.
- A final answer is a round with visible text and no tool calls, and a `/recap` reply is spoken the same way; text in rounds that call tools is not spoken. Code blocks are announced as "code block" and bare URLs as "link"; markdown punctuation is dropped. Each paragraph is synthesized and played in turn while the agent carries on.
- A new answer replaces one still playing. A new user message, an interrupted turn, `/speak` off and scaffold exiting stop playback.
- Failures after `/speak` is on are appended to `~/.local/scaffold/logs/speak.log`, one line each starting with a local `YYYY-MM-DD HH:MM:SS` timestamp. A connection failure names the endpoint, for example `Couldn't connect to server (http://127.0.0.1:17801/v1/audio/speech)`; a player failure names the player and the first line of its stderr, for example `paplay failed: exit 1: Connection failure: Connection refused`. Scaffold never prints the `api_key` value, and everything in `endpoint` up to its last `@`, and its query string and fragment, are removed from messages and the log; a server's error body is shown as returned. The most recent failed answer also shows on screen with the next hook reply (the next message or round) as `speak: last answer wasn't spoken: <reason>`, once; a later success shows nothing.

Requirements: on Linux, `pulseaudio-utils` (`paplay`) or `pipewire-bin` (`pw-play`); `/speak` reports which to install when neither is on `PATH`. Nothing extra on macOS (`afplay`).

Configuration via `~/.local/scaffold/speak.conf` (defaults shown; `speed` 0.25–4.0, `max_time` 1–25 seconds per paragraph; an invalid value keeps the current one):

```
endpoint=http://127.0.0.1:17801/v1/audio/speech
model=mlx-community--Kokoro-82M-bf16
voice=af_heart
speed=1.0
api_key=
max_time=25
response_format=
```

Settings `/speak` can't use are reported when it turns speech on, as `speak.conf: speed=9 rejected, keeping 1; unknown key bogus; line 3 not understood`, and appended to `speak.log`. A rejected setting keeps its previous value. The same text is shown again only if it changes; a clean file resets that. A rejected `api_key` names the key only. A line longer than 1023 bytes, or containing a NUL byte, is skipped whole and reported as `line N too long` or `line N has a NUL byte`.

`response_format` is unset by default and then sent in no request; `wav` or `mp3` is sent as `response_format` and names the audio file's extension. Any other value is ignored.

With `api_key` set, requests send `Authorization: Bearer <key>`. Only `http` and `https` endpoints are used; any other scheme fails with `Unsupported protocol (<endpoint>)`.

Setup: speak needs a server that implements `POST /v1/audio/speech` (JSON `model`, `input`, `voice`, optional `speed` and `response_format`) and answers with audio bytes. Fill the keys in from the provider's docs or model listing:

- `endpoint`: the full speech URL, path included. The defaults point at a local server on `127.0.0.1:17801`.
- `model`: a text-to-speech model ID the server lists. `voice`: a voice that model accepts.
- `api_key`: needed when the provider requires an API key; it is sent as a bearer token. A server that needs none can leave it empty.
- `response_format`: `wav` or `mp3`, whichever the server can return. Unset means the server's default, and some servers then return raw PCM, which can't be played.

Check it by running `/speak` and listening for "Speech on."; on failure it prints `speech failed: <reason>` and the reason says what to fix. `Couldn't connect to server (<endpoint>)` means `endpoint`. `HTTP 401` or `HTTP 403` means `api_key`. `HTTP 400` or `HTTP 404` means `model`, `voice` or `response_format`; the server's message follows. `paplay failed: exit 1: ...` or the `pw-play` equivalent means the player can't read the audio, so change `response_format`; on Linux `paplay` reads MP3 only through libsndfile 1.2 or newer (Ubuntu 24.04 and Debian 12 verified, Ubuntu 22.04's 1.0.31 can't). `speak.conf` is re-read each time `/speak` turns speech on, so after editing it run `/speak` off and on.

Build and install (version is compiled in from git tags via `plugin-speak-v*`):

```bash
make plugins
cp out/plugins/speak ~/.local/scaffold/plugins/
```

### herdr state

Reports the agent's state to [herdr](https://herdr.dev), the terminal workspace manager, so the pane running scaffold shows whether the agent is working or idle. Source is in `plugins/herdr-state/`.

Subscribes to `pre_llm_send` (reports `working` before each model request; repeats are not resent) and `turn_end` (reports `idle`). It reports an initial `idle` and the session id when it starts. It does nothing unless the `initialize` mode is `repl` and `HERDR_ENV=1`, `HERDR_SOCKET_PATH` and `HERDR_PANE_ID` are set, which herdr does for processes in its panes.

Hook replies never wait on herdr. Reports are sent from a background thread, one JSON-RPC request per Unix-socket connection (`pane.report_agent_session`, `pane.report_agent` with `source` `herdr:scaffold` and `agent` `scaffold`). A report counts as delivered once herdr sends any reply bytes; a failed send is retried once (500 ms, then 1500 ms timeouts) and then dropped. Only the newest unsent state is kept.

Build and install (version is compiled in from git tags via `plugin-herdr-state-v*`):

```bash
make plugins
cp out/plugins/herdr-state ~/.local/scaffold/plugins/
```

### Voice capture

Hands-free voice conversation through the default input device. Source is in `plugins/voice-capture/`. `/listen` toggles listening, with the notices "Listening: speak, then pause. Say or type /listen to stop." and "Listening off."; the footer shows `🎤 listening` while it is on. The agent can turn it on or off with the `listen_mode` tool (`{"on": boolean}`), and every prompt tells it whether listening is on. While on, the plugin records continuously: each pause sends what you said as your message (`input/submit`), starting a turn when idle and steering a running one, and it keeps listening while the agent answers. Ctrl-C turns listening off. Start every interactive session listening with `listen=on` in `voice.conf`. With `/speak` use headphones, otherwise the microphone hears the speech.

Each clip is recorded in a forked child until the speaker pauses: 16 kHz mono, at least 150 ms of speech, then 600 ms of silence, at most 30 s. A clip in which no speech passed the gate within `no_speech_ms` (30 s by default) sends nothing and recording continues. When the first 2 s are all exact zeros the plugin stops listening with the notice "The microphone is sending no audio. Allow your terminal app under System Settings → Privacy & Security → Microphone, then restart it." on macOS, "The microphone is sending no audio. Check that a microphone is connected and not muted." on Linux (the OS feeds the process nothing; real silence always carries some noise). The clip is POSTed as multipart (`model`, and `file` named `audio.wav`) to an OpenAI-compatible `/v1/audio/transcriptions` endpoint and the trimmed text is sent; a blank transcript sends nothing. A capture, HTTP or connection failure stops listening with the notice `transcription failed: <reason>`. Turning listening off or Ctrl-C abandons the clip in flight: the recorder is killed and nothing is uploaded. Recording and upload of one clip end within 55 s; the upload gets what remains (at least 2 s). Only `http` and `https` endpoints are used.

Requirements: on macOS arm64 nothing extra (it records through AudioQueue; the terminal app asks for microphone access). On the first run, while the system permission dialog is still unanswered, the input delivers nothing or only zeros, and listening stops with "Allow microphone access in the macOS prompt, then try again." instead. With that access turned off, listening stops with "Microphone access is off for your terminal: System Settings › Privacy & Security › Microphone". On Linux, `parecord` (`pulseaudio-utils`) or `pw-record` (`pipewire-bin`); without either, `/listen` says which to install. Other platforms return "voice capture isn't supported on this platform".

Setup: voice needs a server that implements OpenAI-style `POST /v1/audio/transcriptions`: it accepts a multipart upload of `model` plus a WAV `file` and returns JSON with `text`. Take the values from the provider's own docs or model listing, and edit `voice.conf`, which is read each time listening starts.

- `endpoint`: the full transcription URL, path included (not just the host or `/v1`).
- `model`: the ID of a speech-to-text model the server offers; a chat or embedding model ID won't do.
- `api_key`: sent as `Authorization: Bearer <key>`. Set it when the provider's docs say requests need a key; leave it empty for a server that needs none.

Check it: run `/listen`, say a sentence and see it submitted as your message. Failures come back as `transcription failed: <reason>`: a connection error (for example "Couldn't connect to server") means fix `endpoint` or start the server; `HTTP 401` or `HTTP 403` means `api_key`; `HTTP 400` or `HTTP 404` means `model` (or an `endpoint` missing its path). "Nothing heard. Check the input device in your system sound settings." means the room was quiet or the wrong input device is selected, not the config.

Configuration via `~/.local/scaffold/voice.conf` (read from `$HOME` even when scaffold runs with `--home` or `SCAFFOLD_HOME`):

```
endpoint=http://127.0.0.1:17801/v1/audio/transcriptions
model=CohereLabs--cohere-transcribe-2.0-nano-8bit
api_key=
max_duration_ms=30000
speech_gate_ms=150
silence_ms=600
rms_threshold=0.01
no_speech_ms=30000
```

An invalid value, or a `speech_gate_ms` that is not below `no_speech_ms`, is ignored in favour of the default (a conflicting gate resets only `speech_gate_ms`); the key, the rejected value and the value used are appended to `~/.local/scaffold/logs/voice-capture.log`. An unknown key (`unknown key <k>`) and a non-blank, non-comment line without `=` (`line N not understood`) are noted the same way. `voice.conf` is read each time listening starts; the notes are sent as one `notice` line (`voice.conf: <key>=<value> rejected, using <value>; …`) whenever they differ from the last ones reported, and the log gets them at the same moments. A clean config resets that, so the same mistake reintroduced is reported again. Notes never go in `output` or `submit`. With `api_key` set, requests carry `Authorization: Bearer <key>`. The clip is written to `$TMPDIR/scaffold-voice-<pid>.wav` (`/tmp` when unset) and deleted after each clip.

Build and install (version is compiled in from git tags via `plugin-voice-capture-v*`):

```bash
make plugins
cp out/plugins/voice-capture ~/.local/scaffold/plugins/
```

### Media

Renders web pages, charts and image files as media views through tgk's `tg serve`. Source is in `plugins/media/`. The plugin declares **no slash commands**; the model opens, snapshots and closes views with four tools, which core registers under its `plugin_<name>_<tool>` rule as `plugin_media_media_chart`, `plugin_media_media_web`, `plugin_media_media_image` and `plugin_media_media_close`. A view is shown in the transcript only where the model's final answer embeds it, written as a line of its own: `![<title>](media:<view-id>)` with the id from the open reply (see **Showing a view in a reply** below).

| Tool | Parameters | Reply `result` text |
|------|------------|---------------------|
| `plugin_media_media_chart` | `spec` (object, required): an ECharts option, a JSON object or a JSON string holding one; `title` (string, optional); `snapshot` (boolean, optional); `width`/`height` (integer, optional, 64 to 4096, needs `snapshot: true`): the view's pixel box, clamped to the terminal | `{"view":"chart-1","status":"open"}` |
| `plugin_media_media_web` | `url` (string, required); `title`; `snapshot`; `width`/`height` as for a chart | `{"view":"web-2","status":"open"}` |
| `plugin_media_media_image` | `path` (string, required): a file path, relative to the working directory or absolute, resolved and checked for readability first; `title`; `snapshot`; `width`/`height` as for a chart (the image is fitted into that box at its own aspect) | `{"view":"image-3","status":"open"}` |
| `plugin_media_media_close` | `view` (string, required): the id from the open reply | `{"view":"chart-1","closed":true}` |

The tool reply is `{"success": bool, "result": "<text>"}`; `result` is the JSON text above on success, or a one-line message otherwise (`unknown tool`, the bad argument, the install hint when `tg` is missing, or `no such view: <id>` for `media_close`). View ids are `<kind>-<n>` from one counter (`chart-1`, `web-2`, `image-3`, …), so every open gets a distinct id; `title` overrides the default title (`chart`, the URL, or the file's basename; at most 120 bytes). A call without `snapshot` sends `media/open` and replies at once; the view opens asynchronously in core, which sends `media/ready` as soon as the view exists and the terminal capability probe has resolved. The view is not drawn until the reply embeds it.

For example, a snapshot call:

```json
{"jsonrpc":"2.0","method":"tool/execute","params":{"name":"media_chart","arguments":{
  "spec":{"xAxis":{"type":"category","data":["a","b","c"]},"yAxis":{"type":"value"},
          "series":[{"type":"bar","data":[4,8,15]}]},
  "title":"Totals","snapshot":true}},"id":1}
```

is answered with the rendered chart as an attachment (`image.path` points into
`$SCAFFOLD_HOME/cache/media-snapshots/`); `layout` reports the CSS viewport the
chart laid out at and `warning` (when present) names fixed geometry that cannot
fit it or a width the terminal clamped:

```json
{"jsonrpc":"2.0","id":1,"result":{"success":true,
  "result":"{\"view\":\"chart-1\",\"image\":{\"path\":\"/home/you/.local/scaffold/cache/media-snapshots/chart-1-1.png\"},\"width\":1176,\"height\":680,\"layout\":{\"cols\":84,\"rows\":20,\"ratio\":2,\"css_width\":588,\"css_height\":340}}"}}
```

The same call without `snapshot` returns `{"view":"chart-1","status":"open"}`. The view stays
open in core, and appears in the transcript only where the reply embeds it.

**Showing a view in a reply.** The model's final answer shows a view with a markdown line of its own,
`![<title>](media:<view-id>)` (the alt text is the block's title; the view id is the one from the open
reply). The line never prints as text: the transcript draws the live block there, with the view's
frames, focus and input, wherever the model puts it in its reply. A view embedded in the thinking
trace is not shown by it. The same view id may be embedded more than once (in one reply or across
turns): each block is placed separately, one image stream feeds them all, and a view still open from
an earlier reply can be embedded again by a later one. A view opened during a turn that the turn's
reply never embeds is closed at the end of that turn: core sends the plugin `media/close {view, reason:""}`
(an empty reason, so the plugin drops the view without printing a notice) and forgets the view (the plugin
forgets it and closes it in tg).
A view opened outside any turn (a plugin command) is never dropped this way. A `media/close` from
the plugin (the model's `media_close`, `/clear`, a frame too large) removes every block that
embedded the view.

**Snapshots.** With `snapshot: true` the handler sends tg `{"op":"snapshot","view":<id>,"request":<n>,"width":1024}` and waits in a nested poll over tg's stdout and the plugin's stdin (so `media/ready`, `media/close` and `interrupt` are still processed) up to a **4 s deadline**, inside core's 5 s plugin tool cap. On the matching `snapshot` event it base64-decodes `png`, writes `$SCAFFOLD_HOME/cache/media-snapshots/<view>-<request>.png` (the directory is created on demand as 0700, the file as 0600) and replies `{"view":"chart-1","image":{"path":"…/chart-1-1.png"},"width":W,"height":H,"layout":{…}}`, where `W`/`H` are the PNG's own pixels (its IHDR) and `layout` is `{cols, rows, ratio, css_width, css_height}`: the view's cell box, tg's scale ratio and the CSS viewport a chart or page lays out at (see **Charts and the CSS viewport**); a `warning` line is added when the requested width was clamped to the terminal or lays out smaller in CSS px, or when fixed geometry in a chart option cannot fit that viewport. That is the shape `image_attachment_from_tool_result()` accepts, so the model receives the rendered view as an image attachment on every request that carries the result, read from disk at request time. tg answers a snapshot at settle or at its own 5 s `SNAPSHOT_WAIT`; when the 4 s deadline expires the plugin falls back to the newest tg `frame` PNG it holds for that view (same picture at the view's cell size), and with no frame at all it replies `success:false` naming the still-open view, so the model may call again. The plugin's tg line reader holds 8 MiB, because a snapshot PNG is not bounded by tg's 2 MiB frame limit; an over-long line fails that snapshot with a message and the reader resyncs at the next newline, however long the rest of that line is (the buffer is emptied and refilled until the newline arrives, so `tg serve` is never mistaken for having exited). A `png` field that does not decode to a PNG — its first 8 bytes must be the PNG signature — is refused before any file is written, so a non-PNG payload never becomes an `image.path` the model is sent as `image/png`; that snapshot answers `success:false`, `snapshot of view <id>: the png field is not a PNG`. tg's `poster` events are never used for the image (tg deletes posters when a view closes); they are only noted in `tg-serve.log`. Snapshot files are pruned by mtime at plugin start: anything older than 14 days is removed. Closing a view does **not** delete its snapshot files; a pruned or deleted file makes the attachment fail and the result text is sent alone, the same as any deleted image.

**Charts and the CSS viewport.** An ECharts option is laid out in **CSS px** at the view's CSS viewport, which the snapshot reply reports as `layout.css_width` x `layout.css_height`: the view's cell box in device pixels divided by tg's scale ratio `ratio` `hello`/`cell` report that ratio (tg's `--scale` when given, otherwise 2 for a cell at least 23 px tall and 1 below it) and the plugin uses it as-is; only when tg has reported none does the plugin fall back to that same cell-height threshold. A `width`/`height` request sizes the view's pixel box; the block can never be wider than the terminal, so a wider request is clamped, and the CSS viewport is smaller than the request by the ratio either way. `width`/`height` in the reply stay the PNG's own pixels. The snapshot reply carries a one-line `warning` when the two disagree (`the requested 900 px width lays out at 588 CSS px wide (tg renders 2 device px per CSS px)`, or `…was clamped to the terminal (84 cols)…`), and `chart_fit.c` adds a second one naming fixed-geometry parts of the option that cannot fit that viewport: a `calendar` with a numeric `cellSize` and a `range` needs `weeks x cellSize` CSS px plus a numeric `left` (53 weeks for a year), and a `grid` whose numeric `left`+`right` (or `top`+`bottom`) already fill the viewport is clipped. A calendar left to `cellSize: "auto"`, a percentage layout, or a `grid` with percentage margins is never warned about. The warnings are hints in the reply; a snapshot is never refused. Two ECharts facts the option must respect: a `formatter` cannot be a JavaScript function string (it is not evaluated - use per-item `label` objects on the data), and `backgroundColor` is best left out so the terminal theme (forwarded as a tg `theme` op) shows through. Size the option from the `layout` a first `snapshot: true` call returns, and check the snapshot before embedding it.

**Closing and the 4-view cap.** `media_close {view}` sends core `media/close {view, reason:"closed by the model"}` and tg `close`, forgets the view and replies `{"view":"…","closed":true}`; every block that embedded the view leaves the transcript. A second close or an unknown id replies `success:false`, `no such view: <id>`. Core allows 4 live views, and the plugin keeps a few extra transient slots so a contested open still reaches core: a fifth `media/open` draws core's `media/close {view, reason:"too many views"}`, which the plugin reports as a `notice` (`media: view <id> closed: too many views`) and forgets, so a later `media_close` on that view answers `success:false`. A `media/close` with any reason (too many views, no terminal graphics, a frame too large) is reported as a notice and forgets the view.

**Modes.** In the interactive REPL the tools open, snapshot and close views; a view appears in the transcript where the reply embeds it, and a terminal without graphics shows that block's text fallback (a `snapshot: true` call still spawns tg to render the PNG, with tg's activity `hidden` and no frame or ack reaching core, while a call without `snapshot` spawns nothing). In `--json`, one-shot, subagent, worker and supervisor runs there is no transcript block: a call without `snapshot` replies `success:false`, `views need the interactive REPL; pass snapshot: true to render a PNG`, and spawns nothing; a call with `snapshot: true` runs **headless** — no `media/open` is sent at all, tg is spawned on a pty with a fixed 100×40 cells × 12×23 px geometry (cell 12×23, ratio 2.0), the view opens at 100×30, frames and credits are ignored (tg publishes the first frame and then waits for an ack; none is sent), the snapshot is taken as above and tg's `close` is sent afterwards.

Requirements: `tg` (from [tgk](https://github.com/tgittos/tgk)) on `PATH`, speaking `tg serve` protocol `1.3`. The pinned release is **tgk v0.2.0** (v0.2.1 is a newer tag whose serve and protocol code is identical and which has no release). The plugin checks `tg --version` and refuses anything older than 0.2.0. Each tool call probes `tg` again, so a `tg` installed mid-session is picked up by the next call. Without `tg` the plugin reports the `media` capability as `missing` (with a one-line install hint printed once at startup, and returned as the `result` of every tool call); with an outdated `tg` it reports `partial`.

Install hints, by platform:

| Platform | Hint |
|----------|------|
| macOS arm64 | `install tgk with brew install --cask tgk, then restart scaffold; tg doctor checks the install` |
| Debian/Ubuntu (x86-64 or arm64) | `install the tgk .deb for Debian/Ubuntu, then restart scaffold; tg doctor checks the install` |
| Linux x86-64 | `unpack the tgk Linux x86-64 tarball and put tg on PATH, then restart scaffold; tg doctor checks the install` |
| Linux arm64 | `tgk has no Linux arm64 build: media views need macOS arm64, Debian/Ubuntu or Linux x86-64` |
| macOS x86-64 | `tgk has no macOS x86-64 build: media views need macOS arm64, Debian/Ubuntu or Linux x86-64` |
| anywhere else | `tgk has no build for this platform: media views need macOS arm64, Debian/Ubuntu or Linux x86-64` |

`tg doctor` checks an installation and prints what is wrong with it.

How `tg serve` is driven:

- The plugin reports its capability through `media/status` whenever the state changes, even before any view is opened: a `media/status` needs no view, so installing `tg` mid-session and then calling a tool reaches core's capability state as `ready`.
- One `tg serve --cache=$SCAFFOLD_HOME/cache/tgk-posters` child is started when the first view gets graphics (in a headless run: by the first `snapshot: true` call), and reused for every view. Its stderr, and the plugin's own notes (an ignored `tg` event, an unparseable or over-long line), are appended to `$SCAFFOLD_HOME/logs/tg-serve.log` (`$HOME/.local/scaffold/logs/tg-serve.log` without `SCAFFOLD_HOME`).
- `tg serve` reads its cell size from its **controlling terminal** (`/dev/tty`), never from stdin or stdout. The plugin therefore gives it a pty whose window size carries the terminal's real geometry: `ws_col`/`ws_row` from the terminal's cell count and `ws_xpixel`/`ws_ypixel` from its cell pixel size (cell width × cols, cell height × rows). The block's own cell budget travels separately, in tg's `open {cols, rows}` and `resize {cols, rows}`, so a narrower block never changes tg's cell size. A headless run has no terminal geometry and uses the fixed 100×40 cells × 12×23 px pty.
- tg's cell size is `floor(ws_xpixel / ws_col) × floor(ws_ypixel / ws_row)`. Its scale factor `ratio` is a **threshold**, not a division: `--scale` when given, otherwise `2.0` if the cell is at least 23 px tall and `1.0` below that. A 100×40 pty whose pixels are 1000×800 (10×20 px cells) reports `cell 10×20` and **ratio 1**; a 1200×920 pty (12×23 px cells) reports ratio 2. With no controlling terminal or zero pixel fields tg reports `cell 16×34`. The plugin never passes `--scale`; a terminal that needs another ratio needs it passed explicitly.
- Frames travel one way only: **PNG**, on every terminal that has graphics — local or SSH. The plugin sends `{"op":"frames","as":"png","limit":2097152}` once, before the first `open`, and forwards each frame's `png` base64 string to scaffold as `media/frame {view, frame, transport:"png", png, width, height, cols, rows}`. There is no `media_transport` setting and no raw or shared-memory transport: Cosmopolitan's `shm_open` is its own emulation and cannot open a native `tg serve`'s shared-memory frames, so a PNG passthrough is the only transport scaffold and the plugin both support. Where graphics are available — local or over SSH — PNG is the only transport; `caps.remote` in `media/ready` (true over SSH or under tmux) is informational. Under tmux (`TMUX` set) core skips the kitty probe, so `media/ready` reports `graphics:"none"` and the block stays a text fallback with no `tg serve` spawn; over SSH the probe runs as usual. The 2 MiB limit is tg's own; tg downscales and compresses a frame to fit.
- Scaffold's theme is forwarded as a tg `theme` op before the first `open` and again if the theme changes, with the scheme, background and motion sent explicitly every time. A non-null background makes tg infer the scheme from that background's luminance, so the scheme field can be overridden there.
- A `media/resize` whose `terminal` or `pixels` geometry changed sets the pty's window size first (`TIOCSWINSZ` on the pty slave) and then sends tg a `resize`, which is the only moment tg re-reads its cell size. A `media/resize` that changes only the block budget (`cols`/`rows`) sends tg `resize` alone and leaves the pty untouched; an unreported pixel size (0) keeps the last known cell size rather than zeroing it. tg answers a resize with a `cell` event when its cell size changed (noted in `tg-serve.log`; core owns the pixel geometry) and a `layout` event, which is forwarded to scaffold as `media/layout {view, cols, rows}`.
- A `tg serve` that speaks another protocol than 1.3 fails every view: the plugin closes them with reason `tg protocol mismatch`, stops the child, and reports the capability `partial` with a hint naming the protocol it saw; a pending snapshot call answers with that message, and the next tool call probes `tg` again, so an updated `tg` is picked up.
- Scaffold's acks (`media/ack {view, frame, shown, credit}`) are echoed to tg as `ack {view, frame, shown, credit}`, which is what lets tg send the next frame; an ack that arrives without a `frame` field echoes the view's last forwarded frame number verbatim. `media/activity` becomes tg's `activity {view, activity}` (`focused`, `visible`, `background` or `hidden`; any other value is dropped); an activity that arrives before the view's `open` has gone out (core sends `media/ready` then `media/activity` in one pump, while tg is still starting) is kept on the view and sent as the `open`'s `activity` instead of being lost. `media/credit` becomes tg's `credit {view}` (restores publishing without acknowledging a frame), `media/refresh` becomes tg's `refresh {view}` and `media/resize` becomes tg's `resize {view, cols, rows}`. `media/close` becomes tg's `close`. A view that is hidden (headless, or a plain-sink snapshot) receives no acks.
- Core's `media/input {view, kind, …}` notifications are forwarded to tg's matching input ops with tg's exact field names: `pointer {kind, button?, x, y, shift?, alt?, ctrl?, meta?}` (the pointer action is the notification's `action` field — `move`/`press`/`release`/`leave`; a nested `pointer` object or a bare action as `kind` is accepted too, and `x`/`y` are fractional view cells), `wheel {x, y, dx, dy, shift?, alt?, ctrl?, meta?}`, `key {key, shift?, alt?, ctrl?, meta?}`, `text {text}`, `focus {focused}`, `navigate {url}`, `history {delta}`, `reload`, `stop`, `zoom {level}` and `dialog {accept, text?}` / `menu {item?}`. Modifiers are top-level booleans on the notification (`shift`, `alt`, `ctrl`, `meta`), never a `modifiers` object. A wheel's `dx`/`dy` are cell deltas where one notch is ±1 and **positive `dy` scrolls down**. tg serve passes `shift` through without inverting it, so the plugin flips the sign of `dy` when `shift` is set and still sends the `shift` flag with it. `zoom.level` is clamped to tg's 0.3–5.0 range before it is sent, and a `dialog` cancel never carries `text`. Input is only sent to an opened graphics view: input for a view tg has not opened yet, a plain-sink block or an unknown id is dropped, and a malformed input (unknown `kind`, missing or wrong-typed field, invalid pointer action/button, negative menu item) is ignored rather than sent, since tg refuses the whole line on a bad op. The plugin tracks the focused view from `media/ready.focused` and `media/input {kind:"focus"}`, forwards tg's `focus` op and notes the focus state on dialog/menu log lines.

**Live views.** A view keeps animating while it is on screen at tg's frame rates: 30 fps while visible, 60 fps while focused, and 4 fps once it is hidden or in the background (4 fps is also tg's rate for a view whose window is hidden). Scaffold reports the block's on-screen visibility as activity: scrolling a view out of view sends `media/activity {activity:"hidden"}` and stops acking it, and scrolling it back sends `media/activity {activity:"visible"}` and redraws the view from the frame scaffold held for it; `media/refresh` follows only when that frame is gone (it was evicted), and tg answers it by resetting its `shown` watermark and republishing the same frame number, which the plugin forwards again rather than dropping a reused frame number. A terminal resize or a changed block budget sends `media/resize` as above, so the view re-lays out. A suspend/resume differs: scaffold writes `a=d,q=2,d=A` before leaving the alternate screen and again on resume, sends `media/resize` then `media/refresh` for every visible view so tg resets its `shown` watermark (a view hidden at the resume is skipped and asks again when it scrolls back), and the next plan retransmits and re-places each held frame from core's buffer (a view whose held frame was evicted has only the refresh); no second `media/ready` is sent. Over SSH the behaviour is the same: PNG is the only transport, with no raw or shm path. Under tmux there is no graphics path at all (see above): the block stays a text fallback.

**Interaction.** In the interactive fullscreen REPL a click inside a media block focuses it (core paints a focus border, sends `media/input {kind:"focus", focused:true}` and reports activity `focused`); while it is focused, typed keys and pasted text go to the view as `media/input {kind:"key"|"text"}` and the mouse wheel becomes `media/input {kind:"wheel"}` — one notch = ±1 cell, positive `dy` down; Shift+wheel has its `dy` inverted by the plugin, which still sends the `shift` flag with it. A click outside the block or Esc unfocuses it (`focus:false`, activity `visible`) and the keyboard returns to the prompt; Esc unfocuses first and only reaches the prompt on a second press. Reserved scaffold keys always stay with scaffold and are never forwarded: Ctrl+C cancels/interrupts the turn, Ctrl+Z suspends, Ctrl+\ and the other global keymap bindings act locally. Over an unfocused block the wheel scrolls the transcript in core, not the page. Core's keymap can also send `navigate`, `history`, `reload`, `stop` and `zoom` input to the focused view. A page `dialog` or select `menu` is never shown (scaffold has no dialog UI): the plugin answers every one with Cancel (`dialog {accept:false}`) or dismiss (`menu` with no `item`) so a page can never block, and writes the question and its focus state to `tg-serve.log`.

What you see:

- A frame that arrives is drawn by the terminal as an inline image over the block. A page that fails to render is not an event stream: tg's fatal error closes the block with the server's message as its reason, and the message also prints once as a `media:` notice (a non-fatal error only prints the notice and keeps the view). A view closed by tg (`closed`) closes its block.
- tg's own `theme`, `title`, `url`, `page`, `loading`, `hover`, `selection`, `clipboard`, `console`, `notice`, `dialog`, `menu`, `poster`, `loaded` and `settled` events never become a `media/event` (there is none): they are only noted in `tg-serve.log`. A `page` event logs its `title`, `url`, `loading` or back/forward field; `hover` its `link`/`tooltip`; `console` its level and text; `notice`, `selection` and `clipboard` their text. A `dialog` and a select `menu` are answered automatically — Cancel (`dialog {accept:false}`) and dismiss (`menu` with no `item`), whether the view is focused or not — so a page cannot block, and logged with their kind/message (or item count) and focus state. An `error` event is noted in the log and printed once as a one-line `media:` notice: a non-fatal error keeps the view open, and tg's `fatal:true` also closes the block with the message as its reason (`media/close {view, reason}`). A `cell` event is noted with the new cell size and ratio (the plugin keeps both: the ratio is what turns a view's cell box into the CSS viewport a chart or page lays out at), and `layout` becomes `media/layout`. `ladybird {ok:false}` (no browser engine) reports the `media` capability as `partial` with tg's message, and `media_image` and `media_chart` keep working.
- `--json`, one-shot runs and non-terminal sessions draw nothing: the plugin sends no `media/open` there, and core's media route answers any `media/open` that does arrive in such a session with `media/close {view, reason:"no terminal graphics"}`. A terminal without graphics (including under tmux, where the kitty probe is skipped) gets `media/ready` with `caps.graphics:"none"`, in which case a live view starts no `tg serve` and the block stays a text fallback.

On shutdown, EOF on its stdin or SIGTERM the plugin closes its views and kills and reaps `tg serve`, signalling its process group so children `tg serve` spawned die too. Its `tg serve` child inherits the limits the plugin raised for itself (`media` is in the `plugin_unrestricted` gate's built-in names, so its hard limits are unlimited and it raises its own soft ones before starting tg).

Build and install (version is compiled in from git tags via `plugin-media-v*`):

```bash
make plugins
cp out/plugins/media ~/.local/scaffold/plugins/
```

### Plugin template

Minimal boilerplate for a Cosmopolitan C plugin:

```c
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cJSON.h>

static void send_json(cJSON *root) {
    char *str = cJSON_PrintUnformatted(root);
    if (str) { fprintf(stdout, "%s\n", str); fflush(stdout); free(str); }
    cJSON_Delete(root);
}

static cJSON *make_response(int id) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(root, "id", id);
    return root;
}

int main(void) {
    char line[1024 * 1024];
    while (fgets(line, sizeof(line), stdin)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r'))
            line[--len] = '\0';
        if (len == 0) continue;

        cJSON *req = cJSON_Parse(line);
        if (!req) continue;

        const char *method = "";
        cJSON *m = cJSON_GetObjectItem(req, "method");
        if (m && cJSON_IsString(m)) method = m->valuestring;

        cJSON *id_j = cJSON_GetObjectItem(req, "id");
        if (!id_j) { cJSON_Delete(req); continue; } /* notifications get no reply */
        int id = 0;
        if (cJSON_IsNumber(id_j)) id = id_j->valueint;

        if (strcmp(method, "initialize") == 0) {
            cJSON *root = make_response(id);
            cJSON *result = cJSON_CreateObject();
            cJSON_AddStringToObject(result, "name", "my-plugin");
            cJSON_AddStringToObject(result, "version", "1.0.0");
            cJSON_AddStringToObject(result, "description", "What this plugin does");
            cJSON *hooks = cJSON_CreateArray();
            /* Add hooks: "post_user_input", "post_llm_response", etc. */
            cJSON_AddItemToObject(result, "hooks", hooks);
            cJSON *tools = cJSON_CreateArray();
            cJSON_AddItemToObject(result, "tools", tools);
            cJSON_AddNumberToObject(result, "priority", 500);
            cJSON_AddItemToObject(root, "result", result);
            send_json(root);
        } else if (strcmp(method, "shutdown") == 0) {
            cJSON *root = make_response(id);
            cJSON *result = cJSON_CreateObject();
            cJSON_AddBoolToObject(result, "ok", 1);
            cJSON_AddItemToObject(root, "result", result);
            send_json(root);
            cJSON_Delete(req);
            break;
        } else {
            /* Handle hooks/tools here */
            cJSON *root = make_response(id);
            cJSON *result = cJSON_CreateObject();
            cJSON_AddStringToObject(result, "action", "continue");
            cJSON_AddItemToObject(root, "result", result);
            send_json(root);
        }

        cJSON_Delete(req);
    }
    return 0;
}
```

Build with:

```bash
cosmocc -O2 -std=c11 -I deps/cJSON-1.7.18 -o my-plugin main.c deps/cJSON-1.7.18/cJSON.c
cp my-plugin ~/.local/scaffold/plugins/
```
