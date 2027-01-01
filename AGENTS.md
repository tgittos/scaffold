# scaffold Project

Portable C codebase compiled with Cosmopolitan. Source in `src/`, tests in `test/` (using vendored `unity`).
See `@COSMOPOLITAN.md` for the Cosmopolitan tooling; ARCHITECTURE.md and CODE_OVERVIEW.md document the design (read them on demand — they are deliberately not inlined into the prompt).

Always update docs (AGENTS.md, ARCHITECTURE.md and CODE_OVERVIEW.md) before you commit.

## Build & Run

Run every command in this section through the Docker devcontainer. The Cosmopolitan toolchain exists only inside the container — never search for, download, or install `cosmocc` on the host machine. If it isn't on PATH, that is the expected state; go straight to the docker recipe instead of trying to fix the host. The one exception: if you are already running *inside* the devcontainer (checkout mounted at `/workspaces/scaffold`), run the commands directly.

```bash
docker build -t scaffold-dev .devcontainer/   # once; skip if the image already exists
scripts/docker-build.sh                       # runs ./scripts/build.sh
scripts/docker-build.sh sh -c "./scripts/build.sh && ./scripts/run_tests.sh -q"
```

The wrapper names the container `scaffold-build-<checkout dir>` and mounts the `scaffold-deps` volume at `/cache`, where `./scripts/build.sh` keeps third-party dependencies keyed by `scripts/deps-hash.sh` and shared across worktrees. Stop only your own container, by that name. Fallback without the wrapper (dependencies build in-tree):

```bash
docker run --rm --privileged \
    -v <checkout-path>:/workspaces/scaffold \
    -w /workspaces/scaffold \
    scaffold-dev \
    ./scripts/build.sh
```

Full details in `docs/building-from-source.md`.

| Command | Description |
|---------|-------------|
| `./scripts/build.sh` | Build (compact output) |
| `./scripts/build.sh -v` | Build with full output |
| `./scripts/build.sh clean` | Remove build artifacts (keeps dependencies) |
| `./scripts/build.sh distclean` | Remove everything (nuclear) |
| `make check-valgrind` | Memory safety check |
| `make update-cacert` | Refresh CA certificates (then `./scripts/build.sh clean && ./scripts/build.sh`) |

### Output binaries

Build produces binaries in `out/`:
- **`out/scaffold`** - Main cross-platform fat binary. Use this to run the app.
- `out/scaffold.aarch64.elf` - ARM64 debug binary (for valgrind/gdb on ARM)
- `out/scaffold.com.dbg` - x86_64 debug binary (for valgrind/gdb on x86)

`build/` contains intermediate artifacts (object files, `scaffold.base` pre-embedding binary). Do not run from `build/`.

### Running

```bash
# Interactive mode
set -a && source .env && set +a && out/scaffold

# One-shot mode (process single message and exit)
set -a && source .env && set +a && out/scaffold "your message here"

# Pipe input (entire stdin is read as one message; combined with arg if given)
set -a && source .env && set +a && cat SPEC.md | out/scaffold
set -a && source .env && set +a && echo "extra context" | out/scaffold "summarize this"

# With specific model
set -a && source .env && set +a && out/scaffold --model gpt-4o "your message"

# With debug HTTP traffic
set -a && source .env && set +a && out/scaffold --debug "your message"
```

### CLI flags

| Flag | Description |
|------|-------------|
| `--version`, `-v` | Print version and exit |
| `--help`, `-h` | Print help and exit |
| `--debug` | Enable all debug logging (backward compat: LOG_DEBUG + all modules) |
| `--log <level>` | Set log level: error, warn, info, debug |
| `--log-module <mods>` | Filter log modules (comma-separated): agent, tool, llm, http, context, goap, mcp, db, ipc, plugin |
| `--log-http-body` | Enable raw HTTP body logging (CURLOPT_VERBOSE) |
| `--no-stream` | Disable response streaming |
| `--json` | Enable JSON output mode (structured JSONL on stdout) |
| `--model <name>` | Select model (e.g. `gpt-4o`) |
| `--mode <name>` | Start in a mode: `default`, `plan`, `explore`, `debug`, `review` |
| `--context-window <n>` | Override context window size (tokens) |
| `-p`, `--prompt <text>` | Use custom system prompt (skips default, skills, AGENTS.md) |
| `--home <path>` | Override home directory (default: `~/.local/scaffold`) |
| `--check-update` | Check for a newer version |
| `--update` | Self-update the binary |
| `--check-plugin-updates` | Check for newer plugin versions via GitHub Releases |
| `--update-plugins` | Download and install latest plugin versions from GitHub Releases |
| `--system-prompt-file <path>` | Load system prompt from file (scaffold reads and deletes it) |

Internal flags used by the orchestrator/subagent system (not for direct user invocation): `--subagent`, `--task`, `--context`, `--worker`, `--queue`, `--supervisor`, `--goal`, `--no-auto-messages`, `--message-poll-interval`. `--phase <plan|execute>` is still accepted for compatibility with older orchestrators/scripts but is ignored (logged at debug level): the supervisor no longer has a separate plan phase.

## Development Environment

- Docker devcontainer with Cosmopolitan toolchain pre-configured (build and test always run through it — see Build & Run)
- `.env` has API credentials - **never read it**, only source it. Its lines have no `export`, so source it under `set -a` or child processes won't see the values
- Use `apt` to install tooling only, not libraries (breaks portability)
- **Python**: ALWAYS use `uv` to run Python. Use `uv run python`, `uv run <script>`, or `uv run <entrypoint>`. **Never use `python3` or `python` directly** — the embedded Python (`PYTHONHOME=/zip`) breaks system Python in subprocesses. Install uv if not present: `curl -LsSf https://astral.sh/uv/install.sh | sh`

## Code Style

**Memory safety first**: Initialize pointers, free memory, validate parameters before use.

**Functional C**: Prefer immutability, isolate mutable code, functions as first-class, operate on collections.

**Clean code**: SOLID, DRY, composition over inheritance. Small functions, testable chunks.

**No incomplete code**: No TODOs, no placeholders. If you can't implement something fully, redesign the solution.

**Delete aggressively**: Prefer editing over adding. Remove dead code during refactors. Code not written can't have bugs.

**Makefile changes**: Maintain structure and organization for AI readability.

**Fast tests**: Use mocks for external APIs in tests where possible.

**Terminal output**: C code in `lib/` and `src/` writes to the terminal through `ui_printf`/`ui_notice` (`lib/ui/tui/app/ui.h`). `lib/ui/no_stdio.h` is force-included into those C files and poisons `printf`, `puts`, `putchar`, `stdout` and `stderr`; `fprintf` to a caller's `FILE*` still compiles. Format attributes use `format(__printf__, …)`. Only `lib/ui/json_output.c` and the `src/tools` Python translation units are exempt (`NO_STDIO` in `mk/lib.mk`). `make check` runs `scripts/check_no_stdio.sh` and `scripts/check_embedded_docs.sh` (the built `out/scaffold` must embed every `docs/*.md` and `skills/scaffold-docs/SKILL.md`, and that skill must name every doc; `docs/plugins.md` needs a `### ` section per `plugins/<name>/`). Under the terminal sink fd 1 and fd 2 are pipes, so a raw `write(1, …)` or a child process's output still lands as a transcript line.

**TUI render caching**: a fullscreen frame is O(visible rows + changed rows), not O(transcript). `lib/ui/tui/core/reconciler.cpp` bumps a generation (`next_layout_gen()` / `Tree::invalidate()`) on an instance and its ancestors whenever its element, style, measure or children change — every mutation must go through `Tree::update()`/`mount()`/`unmount()` so that happens. `lib/ui/tui/layout/flex.cpp` memoises `natural_size()` per node and generation, skips `layout()` for a subtree whose generation and box are unchanged, and computes `layout_paint_bounds()` on demand (cached per generation); `render/painter.cpp` skips any `Box`/`Text` whose bounds miss the clip. `Tree` renders only queued dirty components, and its `watched_`/`cursors_`/`hooked_`/`dirty_`/`statics_` lists replace full-tree walks. `App` (`app/view.cpp`) extends its unit list incrementally and keeps committed rows in one cached element of 64-row chunk boxes. Measure results are cached per `Text` instance (element + width, invalidated when the element changes). Don't reintroduce whole-tree walks or per-frame re-measure/re-wrap in these paths.

**Segfaults are critical**: Fix segfaults immediately using all debugging tools at your disposal.

## Testing

**TDD workflow**: Write a failing test first, then implement to make it pass.

**Test by hand, not only tests**: Passing tests are not proof the change works. Before you call a change done — and before pushing — build `out/scaffold`, run the real program, and look at what it actually prints or renders. For REPL/TUI/interactive changes drive it in a real terminal (or a pty) and inspect the rendered screen, not just the test harness's report. Exercise the new behaviour and the obvious edge cases by hand, and say in your report what you ran and what you saw. If something can't be exercised by hand, say so rather than implying it was.

**Build first**: Always build before running tests. Tests require compiled binaries. As with Build & Run, all of these commands run through the Docker devcontainer.

**Fix flaky tests**: Flaky tests are as bad as segfaults; they completely break the CI/CD system and must be fixed immediately.

**No shelling out to `rm`**: Code and tests never run `rm` through `system()`, `popen()` or a spawned shell; Cosmopolitan's `system()` builtin `rm` rejects `-r`. Remove a temp tree with `nftw(path, cb, 8, FTW_DEPTH | FTW_PHYS)` calling `remove()`.

```bash
# Build, then run full suite (preferred)
./scripts/build.sh && ./scripts/run_tests.sh

# Individual test (name from def_test in mk/tests.mk, not file path)
./scripts/build.sh test/test_<name> && ./test/test_<name>

# Test script options
./scripts/run_tests.sh        # Compact output with segfault detection
./scripts/run_tests.sh -q     # Summary only
./scripts/run_tests.sh foo    # Pattern match
```

## Debugging

Standard C debug tools work. Use platform-specific binaries: `.aarch64.elf` (ARM64) or `.com.dbg` (x86_64).
Use these binaries **only** for debugging. Use the cross platform fat binary at all other times.

**Tracing**: `--ftrace` (function calls), `--strace` (syscalls). Use `-mdbg` for complete ftrace output.

**Valgrind**: Check `uname -m` first, then:
```bash
valgrind --leak-check=full ./test/test_foo.aarch64.elf  # ARM64
valgrind --leak-check=full ./test/test_foo.com.dbg      # x86_64
```

## Key Architecture Notes

- Tool calls execute with no approval step: no prompts, allowlists, categories or rate limiting, and no policy layer between the tool registry and the filesystem. The Python file tools resolve and open paths with ordinary file I/O.

- MCP servers come from `lib/mcp/mcp_config_discovery.c` (lowest to highest precedence: `$SCAFFOLD_HOME/config.json`, `~/.claude.json` (read-only, `mcpServers` only, top-level then `projects.<root>` then `projects.<cwd>`), project `scaffold.config.json`, project `.mcp.json`; same-named servers are replaced whole). The two project files are used only after a per-git-root trust answer stored in `$SCAFFOLD_HOME/mcp_trust.json`: `session_init()` prompts only when `AgentSession.mcp_trust_prompt_enabled` (interactive, not `--json`); one-shot, subagent, worker and supervisor runs skip untrusted project servers with a warning. `mcp_negotiate_protocol()` resolves each server's protocol era at connect time and `mcp_send_request()` adds `_meta` accordingly; HTTP 401/403 surface as a "needs authorization" error and the server shows as needing sign-in: `/mcp` opens a panel whose Sign in runs the OAuth browser flow (`lib/mcp/mcp_oauth.c`, `mcp_signin.c`; tokens in `oauth2.db`, never logged), the HTTP transport sends the stored token and refreshes once on a 401, and runs without a user never open a browser ("needs sign-in (run scaffold and use /mcp)"). MCP servers connect on background threads in interactive sessions (`session_mcp_start_background()` after the UI is up) and synchronously in session_init() otherwise; a server's tools are registered by `session_sync_mcp_tools()` before each request is built, never from a connect thread. A stdio server's stderr goes to `$SCAFFOLD_HOME/logs/mcp-<server>.log`; startup prints one summary line, and `/mcp` lists per-server status. 
- A tool result that is a JSON object with `image.path` (`read_file` on a .png/.jpg/.jpeg/.gif/.webp file returns one) sends that file to the model on every request that carries the result, read from disk at request time (`image_attachment_from_tool_result()`): Anthropic as an image block inside the `tool_result`; OpenAI chat and local servers as one user message after the tool batch, because their tool messages are text-only (oMLX accepts image parts in a tool message but the model never sees them). A file that is gone or over 20 MB sends the text alone.
- Enter during a running REPL turn steers it: `iterative_loop_run()` appends the line from `session->steering_queue` as a user message at the top of the next round, after the tool batch's results (never mid-stream or between a tool call and its result). Ctrl+C with undelivered lines returns them to the prompt and leaves the turn running, a plugin turn command included: during a turn the REPL's SIGINT handler (`repl_on_ctrl_c()`) only records the press, so the interrupt is never raised. With none, it cancels the turn, and `turn_end` still reaches plugins with `status: interrupted`. `steering_queue` is NULL in one-shot, `--json`, piped input, subagents and supervisors.
- A REPL line starting with `!` (leading whitespace ignored) runs `/bin/sh -c` through the non-blocking `process_shell_start()`/`process_shell_poll()` API in `lib/util/process_spawn.c` as one REPL-owned job (`g_bang_job` in `lib/agent/repl.c`) whose output pipe, exec-handshake pipe and timeout deadline are in the REPL's `select()` loop (`wait_ms` is clamped to 100 ms while a job runs). Output streams line by line (`\r`/`\r\n` normalised to `\n`) up to `tool_result_max_bytes`, then prints the truncation note once and stops streaming while still draining the pipe; `shell_max_timeout` kills the process group on timeout, stdin is `/dev/null`. A `shell` entry shows in the agents/tasks footer while it runs. `!command` appends a `Ran \`command\`` user message with the output and starts a continue turn when idle; `!!command` displays output only. Input typed during a job is queued (`g_pending_queue`, `!` lines on `g_shell_queue`) and replayed when the job finishes, a queued non-turn slash command dispatched rather than sent to the model. Ctrl+C with a job cancels only the job and keeps typed text; `quit`/EOF kill the job group in teardown, SIGTERM kills it from the handler (`repl_on_sigterm()`). During a model turn, `!` lines wait on `g_shell_queue` and run when the turn ends, before the next queued input. Interrupted, timed-out and failed-to-start runs append nothing and start no turn. Only the REPL handles `!`.
- One-shot mode renders no prompt or cursor: `agent_oneshot_turn()` (called by `agent_run()`) calls `ui_set_interactive(0)` before `ui_init()`, so the terminal sink draws the transcript, the streaming answer/thinking tail, running-tool rows, the activity row and the status footer (no prompt, no choice list, no cursor), and `ui_choose()`/`ui_choose_ex()` refuse it like the plain sink. The terminal is never read, so raw mode is never entered and the terminal stays cooked; Ctrl+C reaches it as SIGINT, and `agent_oneshot_turn()` installs `interrupt_init()`'s handler over the embedded Python's (which only Python code would act on), so it cancels the turn and the run exits 130.
- The interactive REPL renders fullscreen on the alternate screen (`Root` `Mode::Fullscreen`, chosen in `open_tty()` when the sink is interactive): the transcript scrolls in an app-owned `ScrollView`, not the terminal's scrollback. It follows the bottom unless PgUp/PgDn or the mouse wheel (SGR button-event reporting `?1002;1006`, on only while fullscreen) moved it, and then shows a `↓ Jump to latest message · Ctrl+End` pill; Ctrl+End or a click on the pill returns. Because reporting stops the terminal selecting text, `Root` does it: a left-button drag inverts the cells and the release copies their text (OSC 52); a key, click or wheel clears it. Selection covers the visible screen only. Exit, SIGTSTP, SIGTERM and fatal signals write `kFullscreenOff` and `kInputModesOff` (bracketed paste and xterm modifyOtherKeys off, terminal-global modes the shell must not inherit; SIGTERM then dies by the signal) so the main screen comes back; after a suspend `RawMode::resume()` re-applies the raw termios (the shell re-cooks the tty while the job is stopped) and the repaint goes through `Root::redraw()`, whose `FullscreenRenderer::enter()` re-requests the kitty, modifyOtherKeys and bracketed-paste modes. One-shot runs stay inline.
- In the REPL, `shell` with `run_in_background: true` (`_scaffold_sys.background_start()` → `background_task_start()` in `lib/tools/background_task.c`) and `task_stop` run background tasks: the command runs detached with output in the spill directory, and `background_tasks_poll()` in the REPL loop sends a `task_completion` message when it exits, which reaches the model like a subagent completion; one that arrives during a turn is delivered when the turn ends. Other modes don't poll or register `task_stop`, and `run_in_background` there returns an error.
- Running subagents and background tasks show on the agents row (`  1 agent, 1 task: <task> (2m14s), <command> (3s)`) while they run, whether a turn is busy or the prompt is idle, with elapsed times ticking as the reported seconds change: the REPL loop passes them (subagents first, then `background_tasks_snapshot()`) to `status_line_update_agents()` on every pass, which forwards to the UI only when the set or elapsed second changes.
- The iterative loop passes `user_message=""` for follow-up rounds — providers must handle empty strings correctly.
- Subagent timeouts: `subagent_timeout` (default 3600, 0 = no timeout, negative falls back to `SUBAGENT_TIMEOUT_DEFAULT`) is the manager default; the config file and `config_set()` accept a non-negative integer up to `INT_MAX`, and a negative, fractional, non-numeric or out-of-range value is ignored so the current value stays. The `subagent` tool's optional `timeout` parameter overrides it per subagent: omitted (or JSON null) inherits the manager default, 0 removes the timeout, any positive value up to `INT_MAX` sets that limit, and a negative, fractional, non-numeric or larger value is rejected before spawning (validated on the JSON double, not the truncated `valueint`). The tool and parameter descriptions state the manager's configured default (`manager->timeout_seconds`) rather than a hard-coded one. `subagent_spawn()` and `subagent_spawn_with_args()` inherit `manager->timeout_seconds`; `subagent_spawn_with_timeout()` takes the override. `subagent_poll_all()` and both branches of `subagent_get_status()` enforce `Subagent.timeout_seconds`, never the manager's, so a subagent with 0 is never killed for running long. That also means `subagent_status(wait: true)` on an untimed subagent has no deadline: it returns only on completion or an interrupt, so the `wait` parameter description tells the model to avoid it there.
- `--json` mode is output-only; does not affect API payloads or conversation structure.
- A `goal_state` value of `{"check": "<command>"}` makes the key checked: its value is the latest run in the append-only `goal_checks` ledger (`lib/db/goal_store.c`, the only file that may name the table; `make check` runs `scripts/check_goal_checks_owner.sh`), never `world_state`, and `update_world_state` rejects it. `goap check_complete` runs every check through `check_runner_run_goal()` / `process_spawn_check()` and sets COMPLETED only when all pass in that call and every unchecked key is true; the supervisor loop never completes a goal with checks. All `goal_state`/`world_state` key lookups are case-sensitive.
- A one-shot run (`scaffold "..."` with no `--phase`) blocks until the goal(s) it created finish: `lib/agent/oneshot_wait.c`'s `oneshot_wait_for_goals()` polls those goals (never a pre-existing one — scoped by creation time), respawning a dead supervisor and rendering `goals:<project>` progress the same way the REPL does. Exit code reflects the outcome: 0 completed, 1 failed (`Goal <name> failed: <reason>` plus the supervisor log path on stderr), 130 interrupted (prints a resume hint and leaves the goal running). `main.c` propagates 130 through instead of collapsing every non-zero result to `EXIT_FAILURE`.
- After a one-shot run in a git repo, scaffold prints a change report to stderr (a `Changed: N files (+A −D)` line plus one `Commits: <hash> <subject>` line per commit made during the run). The diff is taken against the HEAD captured before the run using the working tree, so uncommitted edits to tracked files count; a run with no changes prints nothing. In `--json` mode it is emitted instead as a single-line `change_report` event on stdout with fields `type`, `files`, `insertions`, `deletions`, and `commits` (array of `"<hash> <subject>"` strings). See `lib/agent/change_report.c` and `lib/ui/json_output.c`.
- HEAD is captured before the run and git is invoked via `process_spawn_capture` (non-shell `fork`/`execvp`); no `popen`/`system` with an interpolated path is used anywhere in change reporting.
- A tool result over `tool_result_max_bytes` keeps head and tail around a `[... N bytes omitted; full output: <path> ...]` marker; `<path>` (`$TMPDIR/scaffold-tool-output/<pid>/<tool_call_id>.txt`, TMPDIR defaulting to `/tmp`) holds the full text and is deleted with its directory by `session_cleanup()`; `session_init()` deletes `<pid>` directories whose process is gone (`tool_result_spill_sweep_stale()`). See `tool_result_apply_cap()` in `lib/agent/tool_batch_executor.c`.
- Code run by the `python` tool can call the session's other tools: `tools.<name>(**kwargs)` / `tools.call(name, **kwargs)` / `tools.list()` (`src/tools/tools_python.c`, module `_scaffold_tools`). Calls go through `tool_batch_dispatch()` (hooks, MCP, plugins, registry), the same entry point the batch executor uses, with no `tool_result_max_bytes` cap; failures raise `ToolError`, `python` itself is refused, and Ctrl-C or the script timeout raise `KeyboardInterrupt` at the next call. The GIL is released around each call, so nested Python file tools and script threads work; tools not marked `thread_safe` are serialized by a recursive lock.
- Raising the interrupt (Ctrl+C during a turn, `interrupt_handler_trigger()`) stops running Python tools: each thread running a file tool or a `python` script is registered between `python_tool_run_begin()` and `python_tool_run_end()` (`src/tools/python_tool.c`), and a watcher thread woken through `interrupt_wake_fd()` raises `KeyboardInterrupt` in each with `PyThreadState_SetAsyncExc()` under the GIL on every press, never from the signal handler, so code that swallowed one still stops on the next. It lands at the thread's next bytecode; a blocking C call (`time.sleep`, one long regex match) finishes first. The cut-short tool returns `TOOL_BATCH_INTERRUPTED_RESULT` (a `python` call adds the script's `stdout`), only when the interrupt is raised, so a `KeyboardInterrupt` from a `python` script timeout is never reported as a cancel; and `run_end` drops a still-pending exception so the next call starts clean. `shell.py` catches it, kills its process group and returns `cancelled: true`. Threads a script starts itself are not registered unless they call a file tool.
- `shell.py` strips `PYTHONHOME` and `PYTHONDONTWRITEBYTECODE` from subprocesses to prevent the embedded Python from breaking system Python. Commands run in their own session with no controlling terminal, so prompts that open `/dev/tty` fail with `ENXIO` immediately instead of hanging until the timeout. On timeout or Ctrl-C it SIGKILLs the process group, falling back to `proc.kill()` on any `OSError` from `killpg()`. On POSIX, output reader threads are daemon threads that wait on their pipe fd with `selectors.DefaultSelector` and a 0.1s timeout, check their own stop event each iteration, decode UTF-8 incrementally and treat `\r\n`, `\n` and `\r` as line endings like universal newlines; after a 2s join timeout a reader's stop event makes a reader still blocked on a pipe held open by a process that left the group exit, dropping its later output so it cannot reach a later tool's progress sink (non-POSIX keeps a blocking `readline` reader that checks its stop event after each line). A Ctrl+C during the reader join on the normal path marks the result cancelled.
- `apply_patch.py` uses a custom patch format (`*** Begin Patch` / `*** Update File:` / `*** Add File:` / `*** Delete File:` / `*** End Patch`), not standard unified diff.
- Streaming includes transient error retry with exponential backoff and `response.failed` event detection. A stream fails as a timeout after `stall_timeout_seconds` (30) without a byte, counted only once the body has started: local servers send nothing while processing the prompt, which takes minutes on a long context. OpenAI-compatible local servers (splash/omlx, llama.cpp) can also reject a request *mid-stream*: HTTP 200, then a `{"error": {...}}` SSE event with no choices, then `[DONE]` (e.g. `"messages must include a user message"`). The OpenAI/local-AI stream parsers detect that event and set `STREAM_STATE_ERROR` (a later `[DONE]` must not demote it back to COMPLETE), so the server's message is displayed instead of the round misreading as a phantom empty response.
- A request rejected for exceeding the context window, or stopped on a length limit with no text and no tool calls, is compacted (`compact_conversation()` to 35% of the window) and resent exactly once; the oldest trimmed messages that fit in that 35% are first summarized into the rolling summary, and a failed summary call leaves the bare trim; `api_is_context_overflow()` in `lib/network/api_error.c` is the single detector, and the retry lives in `api_round_trip_execute()` and `streaming_send_request()`. Overflow markers: `context_length_exceeded` and `maximum context length` (OpenAI, oMLX), `prompt is too long` (Anthropic, oMLX), `exceed_context_size_error` (llama.cpp). oMLX answers HTTP 400 `{"error":{"message":"Prompt is too long: N tokens > M maximum context length","type":"invalid_request_error","param":null,"code":"context_length_exceeded"}}` before streaming starts.
- Memories, conversation history, and todo lists are per project: `lib/util/project_scope.c` derives index names from the nearest `.git` root of the working directory. The todo list is scoped via `todo_session_key()` which uses the same project identity; todos from one repository are isolated from others. `remember` with `scope=user` writes the shared `memory_user` index; recall searches both. Pre-existing todos stored under the global `todos_global` key (from before scoping was implemented) are intentionally left untouched and no longer read by the application.
- Agent Skills (`lib/util/skills.c`): `load_system_prompt()` lists every `<root>/<skill>/SKILL.md` as `- name (path): description` under a `# Skills` heading before the AGENTS.md section; the model reads a SKILL.md with `read_file` when it applies, so there is no skill tool. Roots, earliest winning on duplicate names: `<project>/.scaffold/skills`, `<project>/.claude/skills`, `<project>/.agents/skills`, `<scaffold home>/skills`, `~/.claude/skills`, `~/.agents/skills`, `/etc/codex/skills`, `/zip/skills` (project = nearest git root of cwd, else cwd). The scan is one level deep, skips dot-entries, and follows symlinked skill directories. Only `name` and `description` are read from the frontmatter (first 64 KiB); descriptions are cut at 1024 bytes; a SKILL.md that can't be read or lacks either key is skipped with a warning. `-p` and GOAP workers (`--system-prompt-file` role prompts) get no skills, matching AGENTS.md; supervisors and subagents get them.
- AGENTS.md discovery (`lib/util/prompt_loader.c`): `prompt_loader_agents_files(cwd, app_home, user_home, …)` resolves instruction files broadest-first — user-level defaults in order `<scaffold home>/AGENTS.md`, `~/.agents/AGENTS.md`, `~/.claude/CLAUDE.md`, `~/.codex/AGENTS.md`, `~/.pi/agent/AGENTS.md`, then `<dir>/AGENTS.md` for every ancestor of cwd outermost-first, stopping at the nearest git root (inclusive) or the filesystem root when cwd is not in a repository. Missing files are skipped and a resolved path already returned (symlinked dotfiles files) is read once. At most 32 files are returned; when the cap binds, user defaults and the nearest ancestors are kept and the outermost are dropped. Home base directories are canonicalized with `realpath` when they resolve, so default markers match ancestor markers. `load_system_prompt()` combines them under `# User Instructions (from AGENTS.md)`, each preceded by a `## <path>` source marker, with `@file` references expanded per file relative to that file's directory (falling back to cwd; deduplicated only within that file by literal token spelling). `-p` still bypasses all of it.
- Session start replays the last 10 answered turns from the past 7 days (`load_conversation_history()` in `lib/session/conversation_tracker.c`). A turn whose last stored message is not an assistant reply is dropped, so an unanswered request from an earlier session is never replayed as an open one. A subagent neither replays nor stores conversation history (`conversation_tracker_set_persistent(0)` in `agent_init()`). `/compact` summarizes every message older than the 10 most recent into the rolling summary and drops them (`compact_conversation_to_recent()`); when the summary call fails nothing is dropped and `/compact` says so. The summary is one streamed request through the session's provider (`generate_rolling_summary()`), with the same response budget as a turn: `max_tokens` when configured, otherwise what the window leaves after the summary prompt. A reply with no text (a reasoning model that spent its budget thinking) is a failed summary. `/clear` (alias `/new`) starts a new conversation session in the running process: it re-points the tracker session id (`conversation_tracker_set_session_id()`) and empties the in-memory history, rolling summary and first-turn context, leaving `AgentSession.session_id` (the messaging agent id) unchanged; stored turns are kept, so the next process start still replays cleared turns.
- Documents (conversation history, memories, `vector_db` text) live in `scaffold.db` (`documents`, `document_indexes`, `documents_fts`) via `lib/db/document_store.c`; the HNSW index is derived and its labels are document ids. Ids come from `document_indexes.next_id` and are never reused; deleting an index resets them. A write that has no usable embedding (embeddings off, embedding call failed, dimension mismatch) keeps the row with `has_vector = 0`. `document_store_search_by_time()` returns newest first. `document_store_search_fts()` quotes each whitespace token as an FTS5 phrase and ORs them (no input is a syntax error), ranked by `bm25()`. `document_store_search_hybrid()` fuses the FTS and vector legs with reciprocal rank fusion (`1/(60 + rank)`, pool `max(4k, 20)` per leg) and runs only the FTS leg without a query embedding; the vector leg drops hits with a cosine distance above `DOCUMENT_STORE_MAX_DISTANCE` (0.5) for cosine indexes only, and surviving hits are re-ranked by surviving-subset index after the floor. Conversation writes record the session id (`documents.session_id`, set by `session_init()` through `conversation_tracker_set_session_id()`); rows written before that have NULL and form one `"legacy"` session, and `"legacy"` as a filter selects them. The time, FTS, vector and hybrid searches take an optional `session_id` filter; vector hits are filtered after the nearest-neighbour search over `max(4k, 20)` candidates. `vector_db list_indices` reports every index in `document_indexes` plus vector-only indexes, with `kind` (from the name prefix), `current_project`, live-row `count`, `with_vectors` and the timestamp range; `/memory indices` uses the same query. `vector_db` `search_text`, `search_by_time`, `get_documents` and `list_sessions` default `index_name` to the project's conversation index; `search_by_time`'s `start_time` and `end_time` default to no lower bound and now. `vector_db list_sessions` groups an index by session, newest first (default `limit` 20), with a preview of the first 200 characters of the first user message, `content_bytes`, `with_vectors` and `current`. `vector_db delete_index` goes through `document_store_delete_index()` (rows, FTS, `document_indexes`, HNSW and its `.index`/`.index.meta` files) and refuses the project's conversation index. `vector_db delete_session` (`document_store_delete_session()`) and `prune_sessions` act on the project's conversation index only; the current session needs `confirm: true` to delete and is never pruned, `legacy` is pruned only with `include_legacy`, and `prune_sessions` without `confirm: true` only previews. `vector_db_service_search_text()` takes a `search_mode_t` (hybrid, fts, vector); `vector_db search_text` exposes it as `mode` (default `hybrid`; `vector` errors without embeddings). `remember` records `session_id` and `derived_from` (`[{"index", "id"}]` refs into the project's conversation index: the current turn's user message and latest assistant message from `conversation_tracker_current_turn_refs()`, plus optional `source_message_ids`, each of which must exist or the call fails). `recall_memories` adds `"source_missing": true` when a ref no longer resolves and `"provenance": "none"` without refs. `vector_db get_documents` (`index_name`, `ids`) returns `{documents, missing}`, documents in the order given. `remember` and `recall_memories` work with embeddings off: recall is hybrid, and `remember` reports `"vector": false` when no vector was stored. On startup, legacy `documents/<index>/doc_N.json` files are imported and then deleted; an index with any unreadable file is rolled back and its files kept.
- Embedding vector dimension is resolved by probing the configured model on first use, never during startup (see ARCHITECTURE.md). If the probe fails the embedding feature is hard-disabled — index code must use `embeddings_service_get_dimension()`, never a literal dimension. The endpoint comes from `EMBEDDING_API_URL`/`EMBEDDING_MODEL`, then the `embedding_api_url`/`embedding_model` config keys; a key is required only for providers that need auth (OpenAI).
- A round of `iterative_loop_run()` in the last tenth of the iteration cap (180+ of 200) or with the prompt at 80%+ of the context window gets a `[harness notice] iteration N/200 · context used/window tokens` line on that round's outgoing request only (`iterative_loop_format_status()` in `lib/agent/iterative_loop.c`, `api_common_append_status()` in `lib/network/api_common.c`): a text block on an Anthropic content array, appended to a trailing user message, otherwise its own user message, so it never lands inside tool output. It is never stored in conversation history, memory or the system prompt. The context segment is omitted when `context_window <= 0`. `api_round_trip_execute()` and `streaming_round_trip_execute()` take an optional `status_line` parameter; every other caller passes `NULL`.
- The `effort` config key (`low`, `medium`, `high`, `xhigh`, `max`) maps to Anthropic `output_config.effort` (`build_json_payload_common()`), OpenAI chat `reasoning_effort` (same function). Unset (the default) sends nothing; an invalid value is rejected with one warning in `lib/util/config.c` and behaves as unset. There is no per-model override: `model_configs` entries carry only `model`, `api_url` and `context_window`.
- `/recap` (`lib/agent/recap.c` `stream_unsaved_reply()`, shared with `recap_greet()`) streams a one-shot reply that uses no tools and is never saved to conversation history. A stream that finishes without an error event dispatches the collected visible reply text through `hook_rewrite_post_llm_text()` (`post_llm_response`, no tool calls) against `session->plugin_manager`, so plugins see the recap like an assistant reply and the speak plugin reads it aloud when speak mode is on; an errored, failed or interrupted stream dispatches nothing. `recap.c` does not fire `turn_end`: `/recap` runs as a turn command on the executor (`async_executor.c`) which fires it once for the turn.
- Plugins can declare slash commands in their `initialize` manifest. `slash_commands_init()` (REPL only, `--json` included) registers them after the built-ins in one flat table of at most 256; a duplicate name is refused with a warning, so built-ins win and the first plugin to declare a name keeps it. Dispatch sends `command/execute` with the raw argument string and prints the result through `ui_printf`; failures print `Error: /<command>: plugin '<name>': <reason>`. A `turn: true` command runs on the executor like `/recap`, and its `submit` text starts as a normal user turn once that turn completes (`slash_command_take_submit()` in `repl_handle_executor_event()`); a non-turn command's `submit` is ignored with a warning.
- Plugins may write id-less `input/submit`, `status/set` and `notice` lines on stdout at any time (`docs/plugins.md`, "Plugin-initiated messages"). A request reads them while waiting for its reply; the REPL loop selects on plugin stdout and calls `plugin_manager_pump()`, which `pthread_mutex_trylock`s each `ipc_lock` and skips a plugin whose request is in flight. `input/submit` reaches `submit_message()` in `lib/agent/repl.c` on the REPL thread (never parsed as a command, `quit`/`exit` included) and is accepted only after `plugin_manager_enable_input()`, which the REPL calls with the terminal sink; elsewhere it is dropped. Each Ctrl+C press in the REPL sends `notifications/interrupt` to every running plugin, never mid-request: a held `ipc_lock` marks it owed, and the request sends it when it ends, or the REPL's next `plugin_manager_pump()` does. Core code names no particular plugin.

## System Prompts

- `data/prompts/scaffold_system.txt` — main system prompt (embedded in binary at build time). Its last section, `# About Scaffold`, tells the model that questions about scaffold's own features are about itself and are answered from that section or `/zip/docs`, never by searching the user's files. `session_configurator_self_section()` appends live lines to it when the config loads, after plugins have started: in interactive mode (`--json` included) a `REPL commands:` line with every built-in from `SLASH_COMMAND_TABLE` and its description, then in every mode one line per started plugin (`- <name> <version>: <description>. Commands: /<cmd> (<description>). Tools: plugin_<name>_<tool>.`) under a header pointing at `/zip/docs/plugins.md`. Commands appear only in interactive mode, and a plugin command whose name a built-in or earlier plugin holds is left out, as the registry refuses it. One-shot, subagent and supervisor runs list plugins with their tools only; `-p` and GOAP workers replace the whole prompt and get neither. The list is built once at session start; a plugin that dies later stays listed. Plugin-supplied text (name, version, descriptions, tool names) is cut to one line of valid UTF-8, whitespace and control runs collapsed to a space, at most 200 bytes per field. Which plugin commands are refused is `slash_command_plugin_shadowed()`, shared with `slash_commands_init()`.
- `data/prompts/modes/` — behavioral mode prompts: `debug.txt`, `explore.txt`, `plan.txt`, `review.txt`

## Branching

Branch all work from `develop`, never `master`, and target PRs at `develop`. `master` only receives releases and hotfixes.

**Worktrees**: Do all feature and fix work in a separate git worktree, never in the main checkout. Fetch first, then create the worktree on a new branch from `origin/develop`, e.g. `git worktree add -b <branch> ../scaffold-<slug> origin/develop`, and build and test inside it (the `scaffold-deps` cache is shared across worktrees). Hotfixes are the exception: branch from `origin/master` and target `master`. Remove the worktree once its PR merges.

**Review before pushing**: Before pushing a branch or opening a PR, spawn a subagent in `review` mode on the diff (`git diff origin/develop...HEAD`; `origin/master...HEAD` for a hotfix) and address its real findings. Do not enable auto-merge until the review is done and its findings are addressed.

## Versioning & Releases

**Single source of truth**: Git tags (`v*`). The build generates `build/version.h` from `git describe --tags`, providing version string, git hash, and dirty flag. No version numbers in config files.

**Branches**: `develop` is the integration branch; `master` holds released code. Both are protected by rulesets: no deletion, no force-push, changes only through PRs that pass `CI / Build and Test`. CI (`.github/workflows/ci.yml` → `build.yml`) runs on pushes to `develop` and `hotfix/**` and on PRs into `develop`, not on `master`: a PR into `master` gets its check from the push run on its head commit.

- Feature work: branch from `develop`, PR into `develop` (rebase or merge commit).
- Release: label the release PR `release:patch`, `release:minor` or `release:major`, then merge `develop` into `master` (merge commit only, which keeps `develop`'s commits intact). The merge triggers `release.yml`: it calculates the next version from the latest tag, tags the develop commit that was merged (the merge's second parent, so the tag is reachable from `develop` without a back-merge), builds once with the tag in place, and publishes the release. The test suite runs there only for a hotfix merge; a release PR's head already passed CI on `develop`.
- Hotfix: branch `hotfix/<name>` from `master`, PR into `master` (merge commit) and label it `release:<bump>`; its release run tests the tree.
- Back-merge: a hotfix merge into `master` triggers `back-merge.yml`, which opens an auto-merging `master` → `develop` merge-commit PR. A release merge is skipped: its tree is the develop commit it merged and the tag is on that commit. Resolve conflicts on the back-merge PR by hand.
- Never rebase or cherry-pick commits between `master` and `develop`; copied commits leave tags unreachable from `develop`.

**Release**: Label the release PR (or dispatch the Release workflow on `master` from the GitHub Actions UI, picking a bump type, an optional version override and optional release notes). The workflow calculates the next version from the latest tag, creates the tag, builds, tests when the merge was a hotfix or `run_tests` is set (on by default for manual dispatch, skipped for a `develop` release PR whose head passed CI), and publishes to GitHub Releases. A merge without a `release:*` label does not release.

**CI containers**: CI builds the devcontainer image from `.devcontainer/` with `docker/build-push-action` (`load: true`, `cache-from/to: type=gha`) as `scaffold-dev:latest`, the same image `docker build -t scaffold-dev .devcontainer/` produces. CI caches `deps/` keyed by `scripts/deps-hash.sh` (not `build/`). The release workflow's one job does the only build, and its artifacts come from it.

**Dev builds**: On non-tagged commits, `git describe` produces versions like `0.1.0-14-gabcdef`, giving a natural dev version with distance from the last release.

**Build-time version header** (`build/version.h`): Provides `SCAFFOLD_VERSION`, `SCAFFOLD_GIT_HASH`, `SCAFFOLD_GIT_DIRTY`, `SCAFFOLD_BUILD_VERSION`. Uses compare-and-swap to avoid unnecessary recompilation.
