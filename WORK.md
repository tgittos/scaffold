# Work

Track of work on scaffold: bugs observed while running it, gaps against
other tools, and planned changes. One section per item: what it is,
where it shows up, and what is expected or wanted. Newest entries first;
entry numbers are discovery order, not priority — each entry carries its
own **Priority** line instead.

## 14. Long `!` commands block the REPL

**Priority: high** — a long command makes the whole interactive session
look frozen.

**Symptom:** a `!` or `!!` command ran synchronously on the REPL thread,
so while something
like `brew install` runs the transcript shows nothing at all, the footer
shows no running command and the prompt does not respond: the REPL looks
hung until the command exits or hits `shell_max_timeout`.

**Expected:** the command runs as a REPL-owned non-blocking job driven by
the existing `select()` loop: output streams line by line as it is
produced, the agents/tasks footer shows the running command with its
elapsed time, typed input waits until the command finishes, Ctrl+C
cancels only the command and keeps the typed text, and `quit`, EOF and
SIGTERM kill the command's process group.

**Where:** `lib/agent/repl.c` (job state, drain, signals), the footer via
`status_line_update_agents()`, `lib/util/process_spawn.c` (non-blocking
`process_shell_start()`/`process_shell_poll()` job API).

## 13. Detect skills and surface them as slash commands

**Priority: medium** — convenience and discoverability; skills today are
only reachable by the model reading a `SKILL.md` with `read_file`, never
directly by the user.

**Symptom:** Agent Skills found on disk (the `# Skills` list in the system
prompt, from `lib/util/skills.c`) are passive: the user cannot invoke one
by name. A skill such as those shipped by a `superpowers` plugin has no
`/superpowers` command, and its sub-skills have no sub-commands — the user
has to describe the task and hope the model picks the skill.

**Expected:** Skills are detected dynamically and exposed as slash
commands, similar to Claude Code. Each discovered skill (or skill group,
e.g. a `superpowers` plugin) becomes a `/` command in the slash-command
table, with its sub-skills as sub-commands as defined by the skill itself
(per its `SKILL.md` definition/frontmatter, e.g. `/<skill> <sub-command>` or
`/superpowers:<subcommand>` — decide the command shape and completion
behaviour). Invoking a command runs that skill: its instructions are put
into the turn so the model follows the skill, and any argument text is
passed as the user's input for it. Commands appear in slash-command
completion and in the system prompt's REPL command list, and plugin- or
project-provided skills are picked up without a restart where possible.
Name clashes with built-in commands and plugin-declared commands follow the
existing precedence rules.

**Where:** `lib/util/skills.c` (skill discovery, `SKILL.md` frontmatter and
roots), `lib/ui/slash_commands.c` (flat slash-command table), plugin
manifests (`lib/plugin/`) and Python tool translation if needed,
`data/prompts/scaffold_system.txt` (`# Skills` section),
`lib/agent/repl.c` (turn submission for a skill command).

## 12. Show running subagents and background tasks while a turn runs

**Priority: low** — visibility only; nothing is lost, but during a long turn
the user cannot see what was spawned or how long it has been running.

**Symptom:** The agents line (`2 agents, 1 task: <task> (1m 12s), ...`) is
drawn only at the idle prompt. `agents_row()` in `lib/ui/tui/app/view.cpp`
returns nothing while `s.busy` is set, so subagents and background tasks
spawned during a turn stay hidden until the turn ends.

**Expected:** The agents line shows whenever any subagent or background
task is running, busy or idle, alongside the `● Working...` activity row
and running tool rows, with elapsed times ticking live.

**Where:** `lib/ui/tui/app/view.cpp` (`agents_row`, `footer_agents`, the
activity/agents layout in the transcript view).

**Fixed:** `agents_row()` in `lib/ui/tui/app/view.cpp` no longer returns
null while `s.busy` is set: the agents/tasks line renders whenever any
subagent or background task is running, busy or idle, sitting a blank row
below the `● Working...` activity row or the running-tool rows that stand
in for it, and resting directly on the prompt when the turn is idle.
Elapsed times tick live because the REPL loop passes the running subagents
and background tasks to `status_line_update_agents()` on every pass, busy
or idle. Covered by `test_agents_row_while_busy` in
`test/ui/tui/test_app_view.cpp` and `test_agents_row_while_turn_busy` in
`test/ui/test_repl_tty.cpp`.

## 11. Ctrl-C cancellation is inconsistent across turns, subagents and background tasks

**Priority: high** — pressing Ctrl-C does something different depending on
what is running, which terminal protocol is in use, and whether text was
typed.

**Symptom:**

- **Queued text disables turn cancellation.** With a steering or follow-up
  line queued, Ctrl-C only moves it back into the prompt and the turn keeps
  running; a second press is needed to cancel (`cb76510`). With nothing
  queued, Ctrl-C cancels the turn.
- **Subagent cancellation depends on the terminal.** Subagents are forked
  into the same process group, so in a legacy terminal (ISIG) Ctrl-C's
  SIGINT reaches every subagent directly and kills it; in kitty /
  modifyOtherKeys terminals `Root` raises SIGINT only in the parent, so
  subagents keep running. The only explicit cancel is when a turn is blocked
  in `subagent_status(wait=true)` (`lib/tools/subagent_tool.c`), which kills
  that one subagent.
- **Background tasks cannot be cancelled from the keyboard.** They run in
  their own session (`process_spawn_logged`) and are only stopped by the
  `task_stop` tool or on REPL exit (`background_tasks_cleanup`).
- **Idle Ctrl-C only clears the input line**, even when the activity row
  shows running subagents or tasks.
- **The agent continues on its own after a cancel.** Background task and
  subagent completions that arrive after a cancelled turn go through
  `process_pending_notifications()` and start a continue turn without the
  user asking.

**Expected:** One rule: Ctrl-C is a hard stop of foreground work, and after
any cancel the agent waits for the user.

- **Turn running:** Ctrl-C always cancels the turn, queued lines included
  (they go back into the prompt; the turn does not keep running).
- **Subagents:** spawned in their own process group so a terminal SIGINT
  never reaches them directly; scaffold cancels them explicitly, the same
  way in every terminal mode. Cancelling a turn leaves background subagents
  and tasks running.
- **Idle prompt:** Ctrl-C clears the input line if there is one; with an
  empty line and background work running it cancels all running subagents
  and background tasks and says what it cancelled.
- **Any cancel is a hard stop:** all foreground processing stops and the
  agent waits for the user. Background tasks may finish and deliver their
  messages, but no continue turn starts and nothing is acted on until the
  user submits input. Cancelled subagents/tasks do not trigger a continue
  turn either.
- One press does one action; multiple presses are handled in order.

**Where:** `lib/agent/repl.c` (`repl_on_ctrl_c`, `repl_run_session`,
`process_pending_notifications`, `repl_handle_executor_event`),
`lib/tools/subagent_tool.c` / `subagent_process.c`,
`lib/tools/background_task.c`, `lib/ui/tui/core/root.cpp`,
`lib/agent/async_executor.c`.

## 10. AGENTS.md discovery: walk up parent directories and check default locations

**Priority: medium** — instructions only apply from the exact directory
scaffold was started in, and there is no way to give it a user-level
`AGENTS.md` at all.

**Symptom:** `load_system_prompt()` opens `"AGENTS.md"` relative to the
current working directory and nothing else (`lib/util/prompt_loader.c:321`).
Running scaffold from a subdirectory of a repo misses the repo-root file, and
there is no global/user-level location, so a shared instructions file (e.g.
the dotfiles repo's `AGENTS.md`) has to be copied into every project.

**Expected:** Discovery mirrors the other harnesses:

- Walk up from the current directory reading `AGENTS.md` wherever one exists
  (at least to the git root; decide whether to continue to the filesystem
  root as pi does). Combine parent files broadest-first so the nearest file is
  most specific.
- Read user-level instruction files from the default locations the other
  harnesses use: `~/.local/scaffold/AGENTS.md` (scaffold's own),
  `~/.agents/AGENTS.md`, `~/.claude/CLAUDE.md` (Claude Code),
  `~/.codex/AGENTS.md` (Codex) and `~/.pi/agent/AGENTS.md` (pi), in that
  order (precedence like `skills_default_roots`). A file at a default
  location is the broadest layer, applied before any directory's
  `AGENTS.md`; missing files are skipped silently. Skip a location whose
  resolved path was already read: in the dotfiles setup several of them are
  symlinks to one `~/src/dotfiles/AGENTS.md`.
- `@file` references keep expanding per file, `-p`/`--prompt` still drops all
  of it, and the prompt section stays `# User Instructions (from AGENTS.md)`.

**Where:** `lib/util/prompt_loader.c` (`load_system_prompt`;
`expand_file_references`), `lib/util/skills.c` (`skills_default_roots`, the
existing pattern for project + user default lookup paths).

## 9. Model picker slash command

**Priority: medium** — convenience; switching models today means editing
config or restarting with `--model`.

**Symptom:** There is no interactive way to switch models. The `models`
config section only maps tier names (`simple`/`standard`/`high`) to model
IDs, and `--model <name>` is a startup flag.

**Expected:** A slash command that opens the popup (choice) window and
lets the user pick a model config. The config system is extended to hold
a named model config carrying at least the model ID, its context window
size, and the API server URL (base URL) to use for it, so picking one
applies all three. The picker lists the configured model configs; the
selection applies immediately and is persisted for future runs.

**Where:** `lib/ui/model_commands.c` (existing model command handling),
`lib/util/config.c` (config schema), `lib/ui/tui/app/view.cpp`
(choice/popup rendering).

**Fixed:** Bare `/model` opens a picker over `model_configs` presets
(`model` + optional `api_url` + optional `context_window`) in the user
config; picking one, `/model <name>`, and `--model <name>` apply the
entry and persist the top-level `model`/`api_url`/`context_window`
keys. Named model tiers and the Codex subscription provider and its
OAuth login flow are removed.

## 8. Input UX gaps against Claude Code

**Priority: medium** — none blocks day-to-day use; the P1 items below are
the ones a user feels every day. Each bullet is independently shippable.

**Symptom:** The REPL prompt is missing several input conveniences Claude
Code has. Audited against Claude Code 2.1.358 (docs + binary) and scaffold's
`lib/ui/tui`. Scaffold is at parity or ahead on: multiline entry
(Enter submits; Shift+Enter/Alt+Enter/Ctrl+J newline — Shift+Enter on
terminals without the Kitty protocol was fixed in #178 via
modifyOtherKeys), the emacs-style editor (kill/yank/yank-pop, Ctrl+_
undo, Ctrl+T transpose, Ctrl+R reverse-i-search), persistent history,
slash-command completion, bracketed text paste, and busy-time input
(Enter steers into the next round rather than queueing until a tool
boundary). The gaps:

- **P1 — `@file` autocomplete.** Claude: `@` opens a git-aware,
  `.gitignore`-respecting file picker. Scaffold: no popup; the only `@`
  handling is post-submit image attachment for `.png/.jpg/…` paths typed
  in full (`lib/network/image_attachment.c`).
- **P1 — Clipboard image paste.** Claude: Ctrl+V/Cmd+V pastes an
  `[Image #N]` chip at the cursor. Scaffold: Ctrl+V is unbound and
  `PasteEvent` is text-only (`lib/ui/tui/input/events.hpp`).
- **P1 — Large-paste handling.** Claude collapses pastes over 800 chars
  or 3 lines into a `[Pasted text #N]` placeholder (cached, resent on
  history recall, deleted whole with Ctrl+W/K). Scaffold inserts raw
  text, flooding the prompt and polluting history.
- **P1 — Ctrl+L redraw.** Claude redraws in place, keeping input and
  history. Scaffold has no clear-screen action.
- **P2 — External editor.** Claude: Ctrl+G / Ctrl+X Ctrl+E opens `$EDITOR`,
  optionally preloaded with the last reply as `#`-comments. Scaffold: none.
- **P2 — Ctrl+E alias for the scroll-to-latest marker.** The
  `↓ Jump to latest message · Ctrl+End` pill is reachable only through
  `ctrl+end` bound to `scroll.bottom` (`lib/ui/tui/app/view.cpp:396`), and
  many laptop keyboards have no End key. Accept Ctrl+E as an alias for the
  same action (and show it in the pill). Check it does not clash with the
  editor's end-of-line binding.
- **P2 — Ctrl+S stash/restore** of the draft, including pasted content
  and `!` shell mode. Scaffold: none.
- **P2 — Ctrl+O transcript view** (Claude Code's Ctrl+O): a scrollable view
  of the full transcript with expanded tool calls/results, timestamps and
  model. Scaffold shows the thinking tail live but has no expandable
  transcript view or Meta+T thinking toggle (Ctrl+T is transpose).
- **P2 — Cleared-draft recall.** Claude keeps the last ~10 drafts
  cleared with Ctrl+C and brings one back with Up. Scaffold keeps no
  history of cleared drafts: Ctrl+C clears the draft at an idle prompt
  (and cancels a turn while one is running), but a cleared draft cannot
  be recalled.
- **P2 — Invisible-Unicode stripping** on submit (tag chars, bidi
  controls, zero-width) with a notice. Scaffold passes them through.
- **P2 — Prompt suggestions**: grayed starter examples / post-turn
  next-prompt hints, accepted with Tab. Scaffold has no ghost text.
- **P2 — Multi-key chords and a real keybindings file.** Claude's
  `~/.claude/keybindings.json` supports sequences (`Ctrl+X Ctrl+E`) and
  live reload. Scaffold's `keybindings` config can only rebind/unbind
  existing single-chord actions.
- **P3 — Vim mode** (INSERT/NORMAL/VISUAL). Scaffold is emacs-only.
- **P3 — Emoji shortcodes** (`:name:`), mid-prompt `/` completion
  (scaffold only completes a lone `/token`), double-Ctrl+C-to-exit,
  Ctrl+B to background a task. Shift+Tab permission-mode cycling is not
  a gap: scaffold deliberately has no approval layer. Voice input is
  covered by `/listen` instead of Claude's hold-Space voice.

**Where:** `lib/ui/tui/components/{text_input,line_editor,select_list}.cpp`,
`lib/ui/tui/input/{decoder,keymap}.cpp`, `lib/ui/tui/app/view.cpp`,
`lib/agent/repl.c`.

**Expected:** Parity on the P1 items first (`@file` completion can reuse
the existing `SelectList` popup and git-root scoping), then P2/P3 as
independent changes.

## 4. Shell-tool cancellation edge cases

**Priority: low** — none affects the common Ctrl-C or timeout path.

1. *Narrow kill fallback.* `_kill_tree()` in
   `src/tools/python_defaults/shell.py` catches only `ProcessLookupError` and
   `PermissionError` from `os.killpg()`. Any other `OSError` (a platform where
   `setsid`/`killpg` misbehave under Cosmopolitan) escapes to the outer
   `except`: the process is not killed and captured stdout is replaced with
   `""`. Catch `OSError` and fall back to `proc.kill()`.
2. *Orphaned reader threads.* When `t_out`/`t_err.join(timeout=2)` expires —
   a background process that called `setsid` still holds the pipe — the
   reader thread keeps running, keeps calling `_scaffold_sys.progress()` into
   whatever tool's spinner runs next, and its later output is dropped.
   Close the pipe or signal the reader to stop after a join timeout.
3. *Interrupt flag leaks between tests.* In
   `test/tools/test_python_integration.c`, a failed assertion between
   `interrupt_handler_trigger()` and `interrupt_clear()` longjmps past the
   clear, leaving the flag latched for every later test. Clear it in
   `tearDown()`.
4. *Slow, collision-prone sentinel tests.* The group-kill tests use fixed
    `/tmp/sf_cancel` / `/tmp/sf_timeout` paths and three `sleep(6)` waits
    (~18s of suite time). Use `mkstemp`-style paths and a ~2s fixture sleep.
5. *No controlling terminal.* `start_new_session` detaches the command from
   the terminal, so prompts that open `/dev/tty` (ssh, sudo, git credential
   helpers) now fail immediately with `ENXIO` instead of hanging until the
   timeout. Intended, but undocumented in the `shell` tool description.

**Fixed:** `_shell_kill_tree()` catches any `OSError` from `killpg()` and
falls back to `proc.kill()`; the shell tool's reader threads are daemon
threads that on POSIX wait on their pipe fd with `selectors.DefaultSelector`
and a 0.1s timeout (non-POSIX keeps a blocking `readline` reader that checks
its stop event after each line), decode UTF-8 incrementally, normalise
`\r\n` and `\r` to `\n` like universal newlines, and after the 2s join
timeout each reader's own stop event makes a still-blocked reader exit,
dropping later output so it never reaches a later tool's `progress()` sink,
on the normal, cancel and error paths alike (a Ctrl+C during the join still
returns `cancelled: true`); `test_python_integration.c` clears the interrupt
flag in `tearDown()`, uses unique `mkstemp`-based sentinel paths with 4s
fixture sleeps and 5s post-cancel waits, and covers the kill fallback,
orphaned-reader and CRLF normalisation cases; the `shell` tool description
documents the missing controlling terminal (`/dev/tty` prompts fail with
`ENXIO`).

---

_Add new items above this line. Keep each entry self-contained: a
**Priority** line, what it is, where it shows up, what is expected or
wanted._
