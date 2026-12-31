# Scaffold Code Overview

This document provides a comprehensive overview of Scaffold's codebase structure and where to find major functionality. For visual architecture diagrams, see [ARCHITECTURE.md](ARCHITECTURE.md).

## Directory Structure

### `src/` - Application Layer

Application-specific code that uses the library layer. This is a thin wrapper around lib/.

#### `src/scaffold/` - Scaffold CLI
- **`main.c`** - Application entry point with CLI argument parsing, GOAP orchestration, Python tools, update management, memory, sub-agents, and orchestrator-specific modes (--supervisor --goal, --worker --queue). `--phase plan|execute` is accepted and ignored (logged at debug level) for compatibility with older orchestrators/scripts; the supervisor no longer has a separate plan phase. Uses system prompt from `data/prompts/scaffold_system.txt`.

#### `src/tools/` - Python Tool Integration
- **`python_tool.c/h`** - Embedded Python interpreter execution; the interpreter includes `sqlite3`, linked against the vendored SQLite; the GIL is released after init and taken per call; `python_tool_run_begin()`/`python_tool_run_end()` register threads running Python tool code so a watcher thread raises `KeyboardInterrupt` in them when the interrupt is raised
- **`python_tool_files.c/h`** - Python file-based tool loading system (supports freeform tool invocation for tools with Match: directive; "Thread-safe: true" docstring directive marks tools that run concurrently within a batch; default tools are extracted to `~/.local/scaffold/tools/` and refreshed from the embedded versions when their SHA-256 still matches the `.scaffold-manifest.json` entry or they have no entry, so only proven user edits are preserved; a corrupt or unreadable manifest fails closed)
- **`python_extension.c/h`** - Tool extension interface for Python tools integration with lib/
- **`http_python.c/h`** - Python extension for C HTTP client (`_scaffold_http` module: get, post, download)
- **`sys_python.c/h`** - Python extension for system info (`_scaffold_sys` module: get_executable_path, get_app_home, get_config_int, progress — forwards a tool's live output line to the spinner's detail, cancelled — 1 while a Ctrl-C interrupt is latched, background_start — starts a background task for `shell`'s `run_in_background`)
- **`tools_python.c/h`** - Python extension letting `python` tool scripts call other tools (`_scaffold_tools` module: call, list; `tools`/`ToolError` glue in `__main__`); dispatches via `tool_batch_dispatch()` with the GIL released, uncapped results, refuses `python`, raises `KeyboardInterrupt` on Ctrl-C/timeout between calls

##### Python Default Tools (in `python_defaults/`)
- **`read_file.py`** - Read file contents with line numbers, returns dict with content/total_lines/range
- **`write_file.py`** - Write or append content to file (mode parameter: "write" or "append")
- **`list_dir.py`** - List directory contents with filtering and ISO timestamps
- **`search_files.py`** - Search files by content/pattern with optional context lines, matched_files, total_matches_found
- **`apply_patch.py`** - Apply text patches using Codex-compatible block find-and-replace format; appends "run the relevant tests" hint to success details
- **`shell.py`** - Shell command execution with timeout; streams output via `Popen` (one daemon reader thread per pipe to avoid deadlock; on POSIX each waits on its pipe fd with `selectors.DefaultSelector` and a 0.1s timeout, checks its own stop event each iteration, decodes UTF-8 incrementally and splits on `\r\n`, `\n` or `\r` like universal newlines, while non-POSIX keeps a blocking `readline` reader that checks its stop event after each line), reporting each line to `_scaffold_sys.progress()` as it arrives, and decodes bytes that are not UTF-8 as U+FFFD; runs the command in its own session with no controlling terminal (prompts that open `/dev/tty` fail with `ENXIO` instead of hanging) and polls `_scaffold_sys.cancelled()` every 0.1s, SIGKILLing the whole process group on timeout or Ctrl-C (falling back to `proc.kill()` on any `OSError` from `killpg`), including when the cancel arrives as `KeyboardInterrupt` (`timed_out` / `cancelled` result keys); on the normal, cancel and error paths readers are joined, and after a 2s join timeout that reader's stop event makes a reader still blocked on a pipe held open by a process that left the group exit, dropping its later output so it never reaches a later tool's progress sink A foreground command that invokes `sleep` is rejected before it runs (`_command_sleeps()`, heredocs ignored, redirections and wrappers skipped) when background tasks are available, with an error pointing at `run_in_background: true`.
- **`web_fetch.py`** - Fetch and process web content
- **`pip.py`** - Package management: install pure-Python packages or list installed packages (action parameter: "install" or "list")
- **`search_history.py`** - Search git history with structured output (operations: log, pickaxe, blame, diff)
- **`show_structure.py`** - Analyze code structure without reading full files (operations: outline, imports, hierarchy, exports). Supports 10+ languages

---

### `lib/` - Reusable Library Layer

Generic, CLI-independent components that can be reused. The scaffold CLI is a thin wrapper around this library.

#### `lib/agent/` - Agent Abstraction and Session Management
- **`agent.c/h`** - Agent lifecycle management, mode selection (interactive/background/worker), configuration; `agent_oneshot_turn()` runs the one-shot turn with Ctrl+C cancelling it (returns 130).
- **`session.c/h`** - Thin coordinator delegating to extracted modules below, `SESSION_CONTEXT_FULL` (-3) return code for context pressure propagation
- **`session_configurator.c/h`** - Configuration loading: API settings, type detection, `model_configs`/`--model` application before the `api_key` copy, system prompt (with `session_configurator_self_section()`: built-in slash commands in interactive mode and one line per loaded plugin), context window
- **`message_dispatcher.c/h`** - Dispatch path selection (streaming vs buffered) based on provider capabilities
- **`message_processor.c/h`** - Buffered (non-streaming) response handling and tool call extraction
- **`api_round_trip.c/h`** - Single LLM request-response cycle (payload build, HTTP, parse); a context overflow (`api_is_context_overflow()`) compacts via `session_compact_for_overflow()` and resends once; an optional `status_line` argument is appended to the outgoing request's newest message only (`api_common_append_status()`), never stored
- **`conversation_state.c/h`** - Conversation history append helpers (assistant messages, tool results); an assistant tool-call message on the OpenAI wire keeps its reasoning as `reasoning_content`; on the Anthropic wire it is the content array of signed thinking / redacted_thinking blocks, text and `tool_use` blocks (`claude_format_assistant_tool_message()`)
- **`tool_batch_executor.c/h`** - Batch tool execution; `tool_batch_dispatch()` is the single per-call entry point (pre/post hooks, then MCP, plugin or registry dispatch; also used by `python` tool scripts) and `tool_batch_current_session()` returns the session of the call running on this thread; explicitly dispatches MCP and plugin tools (schema-only registry entries); caps each result at `tool_result_max_bytes` (default 32768) keeping head and tail around a `[... N bytes omitted; full output: <path> ...]` marker, the full text written to `$TMPDIR/scaffold-tool-output/<pid>/<call id>.txt` (`tool_result_spill_dir()` creates and returns the directory, `tool_result_spill_cleanup()` removes it at `session_cleanup()`, `tool_result_spill_sweep_stale()` removes dead processes' directories at `session_init()`; on write failure the marker has no path); in a serial batch, a tool queued after a Ctrl-C, and any tool whose `pre_tool_execute` hook a Ctrl-C cut short, gets an `interrupted` result instead of running; each tool gets its own running row and its result line shows as soon as it finishes, while `--json` result events are emitted in call order after the batch
- **`tool_orchestration.c/h`** - Tool call deduplication and per-batch tracking
- **`repl.c/h`** - Read-Eval-Print-Loop for interactive mode on the terminal UI, with async processing and periodic supervisor recovery. Owns one `async_executor_t` for the session's lifetime: a submitted line opens a turn with `ui_turn_start()` and goes through `async_executor_start()`/`async_executor_continue()` instead of blocking the `select()` loop; turn commands (`/recap`) run through `async_executor_run(slash_command_run_turn)`; a line typed while a turn is running steers it (Enter: `g_steer_queue`, exposed to the worker as `session->steering_queue`) or follows it (turn commands, and every line without the terminal sink: `g_pending_queue`); when the turn's `ASYNC_EVENT_*` fires, which also ends the turn with `ui_turn_end()`, `repl_drain_queued()` runs any queued `!` lines first and then, carrying the turn's event and whether a shared `!` appended a message, a plugin turn command's `submit` (`slash_command_take_submit()`) starts as a user turn, else leftover steering starts as one turn, else queued follow-ups (a non-turn slash command dispatched, not sent to the model), else a continue turn for a shared `!` (which guards against starting while a job runs), else `process_pending_notifications()`; and Ctrl+C with lines queued, or a cancellation, puts them back into the prompt with `ui_input_restore()`. The loop selects on the UI's input and wake fds and calls `ui_pump()` each iteration; Ctrl+C reaches it through `repl_on_ctrl_c()` (installed with `interrupt_set_press_handler()`): during a turn the handler only records the press, and the loop puts queued lines back into the prompt without raising the interrupt, or else calls `async_executor_cancel()`; with a `!` job running it records the press too and the loop calls `bang_job_cancel()`, which keeps typed text (`process_shell_cancel()` reports a real exit code when the child had already exited); at an idle prompt it raises the interrupt and the loop calls `ui_input_clear()`, and `ui_history_load()`/`ui_history_save()` persist to `app_home_path("history")` (terminal sink only; otherwise stdin is read line by line). Lines starting with `/` are dispatched to slash commands and never forwarded to the LLM regardless of dispatch result; handlers print through `ui_printf`, so their output joins the transcript (stderr in `--json` mode). Lines starting with `!` run `/bin/sh -c` as one REPL-owned non-blocking job (`g_bang_job`, `process_shell_start()`/`process_shell_poll()`): the loop selects on its output and exec-handshake fds with `wait_ms` clamped to 100 ms, `bang_job_poll()` streams output line by line (`\r`/`\r\n` normalised) up to `tool_result_max_bytes` (then prints the truncation note once and stops streaming, still draining the pipe) and finishes the job with `bang_job_finish()`, which prints the exit/timeout/interrupt markers, records a shared `Ran \`command\`` message via `append_conversation_message()` and calls `repl_drain_queued()`; a `shell` entry in the footer shows the running command. `!command` shares the output with the model as a user message and starts a continue turn, `!!command` displays it only; lines typed while a job runs queue (`g_pending_queue`, `!` lines on `g_shell_queue`) and replay when it finishes; during a turn `!` lines wait on `g_shell_queue` and start as a job when the turn ends; `quit`/EOF kill the job group in teardown and `repl_on_sigterm()` kills it on SIGTERM. A turn command or plugin command typed during a running turn is queued like a message; a queued non-turn plugin command runs when it reaches the head of the queue. Subscribes to the current project's goal progress channel (`goals:<project>`, see `orchestrator/goal_progress.c`) at startup and shows new events as notices (or `goal_progress` JSON system events in `--json` mode); on `quit`/`exit`/EOF, warns if any of the project's goals still have a live supervisor. The loop also selects on running plugins' stdout and the plugin manager's wake fd, calls `plugin_manager_pump()` each pass, and hands each `input/submit` text to `submit_message()`, the path a typed line takes after command parsing; every Ctrl+C press writes one byte to `g_ctrl_c_wake`, and each byte sends `plugin_manager_send_interrupt()`. Input from plugins is enabled with the terminal sink only. A Ctrl+C while a turn runs cancels it (`async_executor_cancel()`), returns queued steering to the prompt and stops the turn's subagents and background tasks (`repl_cancel_workers()`, which prints how many were cancelled); at an idle prompt it clears the input and stops any still-running ones.
- **`async_executor.c/h`** - Non-blocking message processing using background thread with pipe notification; `async_executor_run(fn, arg, free_arg)` runs any turn on the thread, and `async_executor_start`/`async_executor_continue` wrap it for `session_process_message`/`session_continue`; running flag and condition broadcast occur inside mutex to prevent signal loss. Wired into the interactive path by `repl.c` (one executor per REPL session).
- **`message_queue.c/h`** - Mutex-protected FIFO of `strdup`'d strings shared by the REPL thread and the executor worker; `message_queue_take_all()` empties it into one joined string; `message_queue_observe()` installs a callback run under the lock after every change, which the REPL uses for the queued-input display.
- **`context_enhancement.c/h`** - Split prompt builder: returns `EnhancedPromptParts` with session-stable base prompt and per-request dynamic context (repo snapshot on first turn, todo state, mode, memories, context retrieval). `build_repo_snapshot()` gathers git metadata and directory tree; `build_directory_tree()` produces a depth-limited directory listing
- **`recap.c/h`** - Conversation recap (one-shot LLM call with no tools and a short plain-text system prompt in place of the session prompt, no history persistence; its response budget comes from `session_response_token_budget()`, the same as a turn); its token usage goes to `ui_round_end` of the unsaved turn and never into the context-window figures; `session_generate_recap` is called by `/recap` command; a user interrupt returns `-2` (the turn reports the cancel) and errors are shown as notices. Startup no longer calls LLM — `repl_show_greeting` prints a static banner for new sessions, or a resume line for existing ones.
- **`change_report.c/h`** - Post-run change report comparing HEAD to a captured pre-run ref. `change_report_collect` runs `git log` and `git diff --shortstat` via `process_spawn_capture` (no shell, no interpolation) and returns a `change_report_t`; `change_report_format` renders it as human-readable text; `change_report_build` is the string facade (collect+format+free, returns NULL if nothing changed). JSON mode calls `json_output_change_report` with the struct directly.
- **`oneshot_wait.c/h`** - Makes a one-shot turn (`AGENT_MODE_SINGLE_SHOT`) block until the goal(s) it created finish, instead of returning while a supervisor is still working in the background. `oneshot_wait_for_goals(session, project, started_after, poll_ms)` tracks only goals created at/after `started_after` (never a pre-existing one), polls to a terminal status, respawns a dead supervisor via `orchestrator_respawn_dead()`, and renders `goals:<project>` progress the same way the REPL does. Returns 0 (all completed), 1 (any failed — prints `Goal <name> failed: <reason>` and the supervisor log path), or 130 (interrupted — prints `goal_progress_quit_warning()`'s resume hint). `main.c` propagates 130 through to the process exit code instead of collapsing it to `EXIT_FAILURE`.
- **`streaming_handler.c/h`** - Application-layer streaming orchestration and provider registry management; `-2` (user interrupt) prints a distinct cancellation notice (`json_output_system("cancelled", ...)` in `--json` mode, a plain stderr line otherwise) without touching the api_error path; `streaming_send_request()` compacts and resends once on a context overflow, the same as the buffered path; `streaming_round_trip_execute()` takes an optional `status_line` argument, applied the same way as the buffered path
- **`tool_executor.c/h`** - Thin entry point for tool execution workflow (init, initial batch, hand-off)
- **`iterative_loop.c/h`** - Iterative tool-calling loop for follow-up LLM rounds; bounded retry of empty rounds (no text, reasoning or tool calls) with a visible warning; a round failed by Ctrl+C returns `-2` without retry; fires `post_llm_response` for every successful round with visible text only (a rewrite replaces the stored text); `iterative_loop_format_status()` builds the `[harness notice] iteration N/max · context used/window tokens` line sent with a round's request in the last tenth of the iteration cap or at 80%+ of the context window, NULL otherwise (context segment omitted when the window is unknown)
- **`prompt_mode.c/h`** - Behavioral prompt mode definitions and parsing (plan, explore, debug, review)

#### `lib/session/` - Session Data Management
- **`session_manager.c/h`** - Session data structures (SessionData with config, conversation, model info)
- **`conversation_tracker.c/h`** - Conversation history tracking with vector DB persistence, in a per-project index, each message tagged with the session id; loads only answered turns; `conversation_tracker_set_persistent(0)` turns off loading and storing (subagents); `conversation_tracker_current_turn_refs()` returns the stored ids of the current turn's user and latest assistant message
- **`conversation_compactor.c/h`** - Conversation trimming: `background_compact_conversation()` summarizes the dropped messages into the rolling summary first (dropping them anyway when the summary fails); `compact_conversation_to_recent()` summarizes first and drops nothing when the summary fails; `compact_conversation()` summarizes only with `CompactionConfig.summarize` set (the overflow retry), and only the oldest trimmed messages that fit in its target
- **`rolling_summary.c/h`** - Rolling conversation summary generation (`generate_rolling_summary()`: one streamed request through the session's provider with a turn's response budget; a reply with no text fails) with compaction thresholds, `CONTEXT_FULL_THRESHOLD` (0.92) for context pressure detection; `rolling_summary_track_files()` accumulates the paths of trimmed `read_file`/`search_files` (read) and `write_file`/`apply_patch` (modified) calls, and `rolling_summary_render()` renders summary plus file lists for the prompt
- **`token_manager.c/h`** - Token counting, allocation, and context window management

#### `lib/db/` - Database Layer
- **`vector_db.c/h`** - Core vector database with HNSWLIB backend
- **`vector_db_service.c/h`** - Thread-safe vector database singleton service
- **`document_store.c/h`** - Document storage in `scaffold.db` (`documents` table, FTS5 index kept in sync by triggers, monotonic per-index ids); the HNSW index is derived from it. Full-text search (`bm25()`) and hybrid search (reciprocal rank fusion of the FTS and vector legs), all searches filterable by session; the vector leg drops hits with a cosine distance above `DOCUMENT_STORE_MAX_DISTANCE` (0.5) for cosine indexes only, and surviving hits are re-ranked by surviving-subset index after the floor. Index listing with per-index aggregates and kind, and per-session listing. Imports legacy `documents/<index>/doc_N.json` files on create and removes empty legacy `metadata/` directories
- **`task_store.c/h`** - SQLite-based persistent task storage with hierarchies and dependencies
- **`goal_store.c/h`** - GOAP goal persistence: goal state, world state, plan_document (TEXT column), per-project scoping (`project` column stamped on insert from `goal_project_key()`, which uses the same `project_scope_index_name` helper as the todo store; `goal_store_list_by_project()`; pre-scoping rows keep a NULL project and are never listed or respawned), supervisor PID and heartbeat tracking (`supervisor_heartbeat_at`, written by `goal_store_heartbeat()`), lock/unlock API for atomic read-modify-write sequences, `goal_store_update_plan_document()`, the append-only `goal_checks` ledger of check runs (`goal_store_record_check()`, `goal_store_latest_checks()`; the only code that names the table, enforced by `scripts/check_goal_checks_owner.sh` in `make check`), schema migration for existing DBs
- **`action_store.c/h`** - GOAP action persistence: hierarchy (compound/primitive), preconditions/effects, readiness queries, work_item_id correlation for dispatch tracking.
- **`oauth2_store.c/h`** - OAuth2 token management with PKCE, AES-256-GCM encryption, vtable-based provider pattern (unified `refresh_token` callback with optional rotation, nullable `revoke_token` hook), auto-refresh with 60s margin (`oauth2_store_refresh_access_token()` forces one), `oauth2_store_put_token()` for rows written without an exchange, heap-allocated refresh context, value-copied provider ops, `oauth2_error_string()` utility
- **`sqlite_dal.c/h`** - SQLite data access layer with recursive mutex protection (supports nested locking for atomic read-modify-write), ref-counted shared connections, schema initialization, and common query patterns
- **`hnswlib_wrapper.cpp/h`** - C++ wrapper for HNSW vector indexing

#### `lib/llm/` - LLM Core Framework
- **`llm_provider.c/h`** - LLM provider abstraction layer with registry pattern for API providers
- **`model_capabilities.c/h`** - Model capability detection and management (context windows, features)
- **`embeddings.c/h`** - Low-level text embedding functionality
- **`embedding_provider.c/h`** - Embedding provider interface and registry
- **`embeddings_service.c/h`** - Thread-safe embedding service singleton; probes the model on first use to resolve the vector dimension (feature is disabled if the probe fails)
- **`llm_client.c/h`** - LLM HTTP client wrapping http_client for API calls; accepts pre-built `const char** headers` from providers

##### `lib/llm/models/` - Model Capability Implementations
- **`model_registry.c`** - Data-driven model registration (all models in one static table)
- **`claude_model.c`** - Claude assistant tool message formatting
- **`gpt_model.c`** - GPT assistant tool message formatting
- **`response_processing.c/h`** - Thinking tag processing for reasoning models

##### `lib/llm/providers/` - API Provider Implementations
- **`anthropic_provider.c`** - Anthropic API client (Messages format)
- **`openai_provider.c`** - OpenAI API client (Chat completions); streams `delta.reasoning_content` as thinking
- **`local_ai_provider.c`** - Local AI server integration (LM Studio, Ollama); streams `delta.reasoning_content` as thinking
- **`openai_embedding_provider.c`** - OpenAI embedding API provider
- **`local_embedding_provider.c`** - Local embedding service provider

#### `lib/network/` - Network Communication
- **`http_client.c/h`** - HTTP client implementation using libcurl (buffered and streaming)
- **`http_form_post.c/h`** - Form-urlencoded POST for OAuth token endpoints (URL-encodes via `curl_easy_escape`, sets Content-Type)
- **`api_common.c/h`** - JSON payload building with prompt caching support (`SystemPromptParts` split, Anthropic `cache_control` markers, model-aware payload construction), canonical OpenAI tool message formatting (`role:tool` + `tool_call_id`, assistant `tool_calls` verbatim), `streaming_add_params()` shared utility for adding stream/store params; adds Anthropic `output_config.effort`/OpenAI `reasoning_effort` from the `effort` config key when set; `api_common_append_status()` adds a notice after the newest entry of an already-built request's `messages`/`input` array (Anthropic content-array text block, appended to a user message's string content, otherwise a separate user message)
- **`streaming.c/h`** - SSE streaming infrastructure for real-time response handling; `<tool_call>` blocks a model writes as plain text stay in `text_content` but never reach `on_text_chunk`
- **`api_error.c/h`** - Enhanced API error handling with retry logic; `APIError.provider_body[1024]` captures the first 1 KiB of a non-2xx response body; `api_error_user_message()` includes HTTP status and the provider's `error.message` when the body is JSON; 3xx responses with no body produce a redirect hint with the status code; function-local statics are single-threaded display-path only; `api_is_context_overflow()` recognises a context-window overflow from an error body/message (`context_length_exceeded`, `maximum context length`, `prompt is too long`, `exceed_context_size_error`) or a `length`/`max_tokens`/`model_context_window_exceeded` stop with no output
- **`embedded_cacert.c/h`** - Embedded Mozilla CA certificate bundle for portable SSL/TLS
- **`image_attachment.c/h`** - Image attachment parsing (`@path` references to base64-encoded images) and loading the image a tool result names (`image.path`)

#### `lib/tools/` - Tool System
- **`tools_system.c/h`** - Core tool registry and execution framework
- **`tools.h`** - Public tools API header
- **`tool_result_builder.c/h`** - Standardized tool result construction (builder pattern) with shared error helper
- **`tool_param_dsl.c/h`** - Declarative table-driven tool parameter registration
- **`tool_format.h`** - Provider-specific tool format strategy interface
- **`tool_format_anthropic.c`** - Anthropic Messages API tool format
- **`tool_format_openai.c`** - OpenAI Chat Completions tool format
- **`tool_extension.c/h`** - Extension interface for external tool systems (e.g., Python)
- **`builtin_tools.c/h`** - Registration of built-in tools
- **`memory_tool.c/h`** - Persistent semantic memory (remember, recall_memories, forget_memory) in a per-project index plus a shared user index; memories record `session_id` and `derived_from` conversation message refs, and recall flags `source_missing` or `provenance: none`
- **`pdf_tool.c/h`** - PDF processing and vector indexing
- **`vector_db_tool.c/h`** - Vector database dispatch tool (single `vector_db` tool with `operation` enum: create_index, delete_index, list_indices, add_vector, update_vector, delete_vector, get_vector, search, add_text, add_chunked_text, add_pdf_document, search_text, search_by_time, list_sessions, delete_session, prune_sessions, get_documents); `search_text` `mode` is `hybrid`, `fts` or `vector`; `search_text` and `search_by_time` filter by `session_id`; `search_text`, `search_by_time`, `get_documents` and `list_sessions` default to the project's conversation index; `list_indices` reports kind, current project, row and vector counts and timestamp range per index; `get_documents` returns rows in the order the ids were given and lists unknown ids under `missing`
- **`subagent_tool.c/h`** - Subagent process spawning and management; `subagent_spawn()` passes the optional model and mode to the child; each `Subagent` carries its own `timeout_seconds` (0 = no timeout), set from the `timeout` tool argument (non-negative integer validated on the JSON double; null or absent inherits, negative/fractional/non-numeric is rejected before spawning), the `subagent_timeout` config default (3600, 0 = none), or inherited by `subagent_spawn()`/`subagent_spawn_with_args()`; `subagent_status`'s `wait` parameter description warns that waiting on an untimed subagent has no deadline; the single manager is serialised by a static mutex (`subagent_manager_lock()`/`unlock()`); `subagent_cancel_all()` returns the count, kills every running subagent and marks it failed (`Interrupted by user`) without a completion notice, and a waiting `subagent_status(wait: true)` stops on the interrupt without notifying the parent either
- **`subagent_process.c/h`** - Subagent process I/O and lifecycle management
- **`background_task.c/h`** - background tasks for `shell`'s `run_in_background` (`background_task_start()`, enabled once the REPL registers `task_stop`): a command runs detached through `process_spawn_logged()` (`sh -c`, own session, output in `<spill dir>/task-N.log`); `background_tasks_poll()` (REPL loop) reaps it and sends the parent a `task_completion` message with exit code or signal, elapsed time, output path and last 20 lines; `task_stop` kills the process group without a message; `background_tasks_cancel_all()` returns the count and kills and forgets every running task without a message, leaving background tasks enabled (Ctrl+C); `background_tasks_enabled()` backs `_scaffold_sys.background_available()`; `background_task_start()` refuses once `interrupt_requested()` is set; `background_tasks_cleanup()` kills what is left when the REPL exits
- **`messaging_tool.c/h`** - Inter-agent messaging dispatch tool (single `messaging` tool with `operation` enum: send_message, check_messages, subscribe_channel, publish_channel, check_channel_messages, get_agent_info)
- **`todo_manager.c/h`** - Todo data structures and operations
- **`todo_tool.c/h`** - Todo tool call handler
- **`todo_display.c/h`** - Todo console visualization
- **`goap_tools.c/h`** - GOAP dispatch tool for supervisors (single `goap` tool with `operation` enum: get_goal, list_actions, create_goal, create_actions, update_action, dispatch_action, update_world_state, check_complete, get_action_results, save_plan_document). `create_goal` validates `goal_state` (values are `true` or `{"check": "<command>"}`, no duplicate keys); `update_world_state` rejects a call naming a checked key; `check_complete` on a goal with checks runs them all through `check_runner_run_goal()` and sets COMPLETED when they pass and every unchecked key is true, shortening failing output tails so the response stays valid JSON under `tool_result_max_bytes`. Includes plan_document persistence and plan_guidance injection via `build_work_context()`. `create_actions` performs per-action duplicate detection (checks existing descriptions for each action in the batch, inserts non-duplicates, reports all duplicates by name + count in a `warning` field).
- **`orchestrator_tool.c/h`** - Orchestrator dispatch tool (single `orchestrator` tool with `operation` enum: list_goals, goal_status, start_goal, pause_goal, cancel_goal). `start_goal` always promotes PLANNING/PAUSED → ACTIVE before spawning the supervisor — there's no plan phase for it to skip.
- **`mode_tool.c/h`** - LLM-callable switch_mode tool for changing behavioral modes
- **`problem_tool.c/h`** - LLM-callable report_problem tool; appends JSON lines to `<app home>/problems.jsonl` for the user to review
- **`tool_cache.c/h`** - Thread-safe tool result caching with file mtime invalidation

#### `lib/ipc/` - Inter-Process Communication
- **`ipc.h`** - Public IPC API header
- **`pipe_notifier.c/h`** - Thread-safe pipe-based notification for async event handling
- **`agent_identity.c/h`** - Thread-safe agent identity management (ID, parent ID, subagent status)
- **`message_store.c/h`** - SQLite-backed inter-agent messaging storage (direct messages, pub/sub channels, peek-then-consume API). `message_cleanup_channel_messages()` is UNSCOPED (trims every non-persistent channel in the store); `message_cleanup_channel_messages_by_prefix(store, name_prefix, max_age_seconds)` scopes the same delete to channels whose id starts with `name_prefix`, for callers (like `orchestrator/goal_progress.c`) that own one channel namespace in a store shared across projects/agents. `channel_set_persistent()` flips a channel's `is_persistent` flag post-creation.
- **`message_poller.c/h`** - Background thread for polling new messages with PipeNotifier integration
- **`notification_formatter.c/h`** - Formats messages for LLM context injection as one `[harness notice]` text, which the REPL and supervisor add to the conversation as a user message

#### `lib/ui/` - User Interface Components
- **`ui.h`** - Public UI API header
- **`output.h`** - Output formatting header
- **`terminal.c/h`** - Terminal abstraction with colors, ANSI escapes, and layout helpers
- **`terminal_width.c/h`** - Terminal width detection (`terminal_columns()`, 80 for non-TTY) and `tool_summary_budget()` for width-aware argument display; `terminal_set_columns_fd()` points the query at the terminal sink's copy of the terminal while stdout is captured; test hooks `terminal_set_columns_for_test()` and injectable clock support
- **`spinner.c/h`** - Running-tool rows keyed by tool call id: `spinner_start()` (with `extract_arg_summary()`), `spinner_set_detail()` and `spinner_stop()` forward to `ui_tool_start`/`ui_tool_progress`/`ui_tool_stop`; a progress line goes to the row of the tool running on the calling thread
- **`output_formatter.c/h`** - Response formatting and display for LLM responses; uses `tool_summary_budget()` for width-aware argument truncation (`vector_db` rows show the operation, index and query, text, ids or session; `forget_memory` rows show `#<memory_id>`; `python` the code, `apply_patch` the files it touches, `pip`/`goap`/`messaging`/`orchestrator` the action or operation and its target, `subagent_status` the subagent id; whitespace runs, newlines included, collapse to one space so a row stays one line); `print_formatted_response_improved()` (the `--no-stream` path) emits the same thinking/text/round-end events as a streamed response
- **`no_stdio.h`** - Force-included into every C file in `lib/` and `src/` (except `json_output.c` and the `src/tools` Python files); poisons `printf`, `puts`, `putchar`, `stdout` and `stderr` so terminal output goes through `ui_printf`. `scripts/check_no_stdio.sh` (run by `make check`) confirms a direct `printf` fails to compile; `make check` also runs `scripts/check_embedded_docs.sh` on `out/scaffold`
- **`json_output.c/h`** - JSON output mode for programmatic integration (--json flag)

#### `lib/ui/tui/` - Terminal UI framework (C++20, namespace `tui`)
Built with `CXXFLAGS_TUI` (`-std=c++20`); headers are `.hpp` so the flat `libagent.h` generator skips them.
- **`text/utf8.cpp/hpp`** - `decode_utf8()`: one code point per call; invalid or truncated sequences decode to U+FFFD with length 1
- **`text/width.cpp/hpp`** - `codepoint_width()` (0, 1 or 2 cells) and `is_extended_pictographic()`, binary search over `width_table.inc`
- **`text/width_table.inc`** - Generated by `scripts/gen_width_table.py` from Unicode 18.0.0 (`uv run scripts/gen_width_table.py`; UCD cached in `out/ucd-<version>/`); do not edit
- **`text/cluster.cpp/hpp`** - `next_cluster()`: the unit that never splits on screen. Combining marks, VS15/VS16, emoji modifiers, ZWJ sequences and regional-indicator pairs join their base; a whole escape sequence (CSI, OSC, `ESC x`) or a control character is one zero-width cluster
- **`text/text.cpp/hpp`** - `cell_width()`, `truncate()` (end, middle or start; at the end, dropped escape sequences collapse to one trailing reset) `wrap()` (word or hard) and `expand_tabs()` (8-cell stops); all operate on whole clusters
- **`text/text_c.cpp`, `text/text_c.h`** - C API for `lib/ui`: `ui_text_width()` (cells; escapes are zero-width) and `ui_text_truncate()` (cuts to a cell budget on character boundaries, writes invalid bytes as U+FFFD, also fits the destination buffer). Every user-visible truncation in `lib/ui/*.c` goes through it
- **`geometry.hpp`** - `Size`, `Point`, `Rect` (integer cells)
- **`style/style.cpp/hpp`** - `Color`, `Style`, `StylePatch` (optional fields applied over a base), `parse_color()`, `detect_style_caps()` (isatty, `NO_COLOR`, `TERM=dumb`, `COLORTERM`, `256color`, and a `color` override), `degrade()` (truecolor → 256 → 16 → none, xterm palette) and `append_sgr()` (minimal SGR transition between two styles; at 16 colours a truecolor or 256-palette background is dropped)
- **`style/theme.cpp/hpp`** - `Theme` (token name → `StylePatch`; unknown tokens are empty; `scheme` `"dark"`/`"light"` and `background` `"#rrggbb"` or empty for JSON null, forwarded to media views), `extended()` for overrides, built-in `theme_default()` (colours of `ansi_codes.h`) and `theme_mono()` (attributes only)
- **`text/ansi.cpp/hpp`** - `ingest_ansi()`: SGR sequences become styled `Span`s (state carried across calls); every other escape and control is dropped except `\n` and `\t` (expanded to 8-cell stops), so untrusted text cannot move the cursor
- **`term/backend.hpp`, `term/tty_backend.cpp`** - `Backend` (one `write()` per frame, `size()`, `metrics()`, `caps()`); `CellMetrics` (`cols`, `rows`, `px_w`, `px_h`, pixels 0 when unreported); `TtyBackend` writes to a `dup()` of the terminal fd (EINTR and short writes handled; size and pixels from `TIOCGWINSZ`, size then `COLUMNS`/`LINES`, then 80x24 with 0 pixels); `MemoryBackend` records bytes for tests, its metrics defaulting to its size with 0 pixels and settable with `set_metrics()`
- **`render/cell_buffer.cpp/hpp`** - `CellBuffer` of `Cell`s (cluster, style, wide-continuation flag); `put_text()` writes clusters inside a clip rect, never leaving half a wide cell
- **`render/writer.cpp/hpp`** - `Writer`: the closed set of escape sequences renderers may emit, with minimal style transitions
- **`render/differ.cpp/hpp`** - `diff_rows()`: per-row first/last changed cell, widened so runs never split a wide cell; `clear_tail` when a row shrank
- **`render/inline_renderer.cpp/hpp`** - `InlineRenderer`: committed rows are written once above a live region that is diffed and redrawn below the scrollback; the live region is clipped to its bottom `rows - 1` rows; `on_resize()` moves up past rows the terminal may have rewrapped and repaints; one `write()` per frame inside synchronized-output markers
- **`render/fullscreen_renderer.cpp/hpp`** - `FullscreenRenderer`: alternate screen with SGR button-event mouse reporting (`?1002;1006`) and the kitty keyboard protocol disambiguate flag (`CSI >1u`, pushed after entering and popped before leaving, since terminals keep a mode stack per screen), absolute addressing, row diffs; `clear()` repaints after a resize without re-entering; `kFullscreenOff` and `kInputModesOff` are what `leave()` writes, for signal handlers, and `enter()` re-requests the kitty, modifyOtherKeys and bracketed-paste modes. `FrameOverlay` hooks let media placements ride inside the frame's `?2026h/l` sync block after the row diff (`emit()`), delete all images on `enter()`/`clear()`/`leave()` (`delete_all()`), and report view rects: `frame()` returns the row-diff cell rects that intersect a view rect, and calls `cells_written()` before `emit()` so the overlay can re-place in the same frame
- **`layout/layout.hpp`, `layout/flex.cpp`** - In-house flexbox over integer cells: direction (incl. reverse), wrap, grow/shrink/basis with the CSS §9.7 freeze loop for min/max, justify, align items/self/content, gaps, padding/margin/border, percent sizes (floored), absolute positioning against the padding box, `display_none`; leftover cells from a division go one each to items in order so children sum exactly to the container. Leaves size through a `MeasureFn`
- **`core/element.cpp/hpp`** - Immutable element tree: `Box` (`BoxProps`, flattened layout props with side/axis/all shorthands; `to_layout()`), `Text` (`TextProps`: theme token, attribute overrides, wrap or truncate mode; nested `Text` spans), `Fragment`, `Static` (items rendered once and committed above the live region), and `create()` for function components with equality-comparable props; `Callback<Sig>` props always compare equal
- **`core/scheduler.cpp/hpp`** - UI-thread work queue (`post()` from any thread wakes the owner), timers on an injected clock
- **`core/hooks.hpp`, `core/reconciler.cpp`** - `Tree` (instance tree; children matched by type and key, else by position; dirty components re-render top-down; effects flush child-first after commit), `Hooks` (`use_state`, `use_state_fn`, `use_reducer`, `use_ref`, `use_memo`, `use_effect`, `use_interval`, `use_context` with `Provider<T>`, `use_store`, `use_theme`, `use_terminal_size`, `now()` (scheduler clock), `use_layout_rect` (the rect from layout; `Tree::layout()` re-renders a component whose rect the layout changed before the frame paints), `use_content_height` (a reader of the children's laid-out height, evaluated when called), `use_cursor`), `Deps`, and `Store<S>` (shared state; `dispatch()` from any thread). Setters post to the scheduler, so any thread may call them. A changed hook order aborts
- **`render/painter.cpp/hpp`** - Paints laid-out instances into a `CellBuffer`: backgrounds, borders (single, double, round, bold, ascii; per side), text wrapped or truncated per `TextWrap` with span styles carried as SGR through the wrap, `Overflow::Hidden` clipping and `scroll_y` (clamped to the content height in hidden boxes). When given a `MediaGeometrySet*`, a Box carrying `media_tag` appends `{tag, absolute rect, active clip}` for that same painted frame
- **`core/root.cpp/hpp`** - `Root`: per pump drains work and timers, re-renders, lays out, paints, commits new `Static` items, writes one frame through the inline or fullscreen renderer, then runs effects; places the terminal cursor from the last `use_cursor` request; in fullscreen, a left-button drag selects screen cells (drawn inverted) and the release copies their text via OSC 52; `redraw()` repaints every cell (fullscreen re-enters the alternate screen first); Ctrl+C, Ctrl+Z and Ctrl+\\ decoded from CSI u or modifyOtherKeys raise SIGINT, SIGTSTP and SIGQUIT instead of being dispatched; `metrics()` reports the backend's `CellMetrics` on demand, and `set_reply_sink()` takes a handler for decoded `ApcEvent`/`Da1Event` terminal replies, which are forwarded there and never dispatched to the tree (dropped without a sink)
- **`testing.cpp/hpp`** - `render_to_cells()` / `render_to_string()`: headless rendering with static items first
- **`input/events.hpp`** - `KeyEvent` (code, code point, modifiers, inserted text), `PasteEvent`, `MouseEvent`, `FocusEvent`, `ResizeEvent`, `ApcEvent` (an APC string payload), `Da1Event` (a primary device attributes reply)
- **`input/decoder.cpp/hpp`** - `Decoder`: bytes → events across arbitrary splits; C0 controls, Alt via ESC prefix, CSI/SS3 keys with xterm modifiers (including modifyOtherKeys printable keys as `CSI <code>;<mods>~` and `CSI 27;<mods>;<code>~`, shift-adjusted into `text`), CSI u, bracketed paste as one event, SGR mouse, focus reports, APC strings (`ESC _ … ST`, BEL accepted) reported as `ApcEvent` and DA1 replies (`CSI ? … c` or bare `CSI c`) as `Da1Event`, DCS strings (`ESC P … ST`) consumed and dropped, any other `?`-prefixed CSI still dropped; string sequences wait for more input when split and are dropped whole at the flush timeout, never delivered as Alt+key; a lone ESC becomes Escape after the timeout (500 ms default); unknown sequences dropped whole
- **`term/raw_mode.cpp/hpp`** - `RawMode`: RAII termios raw input plus `kInputModesOn`/`kInputModesOff` (bracketed paste and xterm modifyOtherKeys level 2, `CSI >4;2m`), so Shift+Enter arrives as `CSI 13;2~` (`CSI 13;2u` under the kitty mode `FullscreenRenderer` pushes); `resume()` re-applies the raw termios after a suspend; ISIG kept so a legacy Ctrl-C still raises SIGINT
- **`input/focus.cpp/hpp`** - `FocusManager`: focus order is tree order; Tab/Shift-Tab cycle within the innermost scope; popping a scope restores the focus it saved; removing the focused entry moves to the next
- **`input/keymap.cpp/hpp`** - `Keymap`: chords (`ctrl+j`, `shift+tab`, `f5`, `space`, one character) bound to named actions per context; defaults `tab` → `focus.next`, `shift+tab` → `focus.prev` in `global`
- **`components/basic.cpp/hpp`** - `Spacer()`, `Newline(n)`, `Spinner` (frames on `use_interval`; odd ticks dim, matching the old 300 ms pulsing dot) and `ProgressBar` (eighth-cell blocks, or `#`/`-` with `ascii`; fills its row when no width is set)
- **`components/line_editor.cpp/hpp`** - `LineEditor`: emacs-style editing over UTF-8 by cluster (motions, kill ring of 10 with consecutive kills appended, yank/yank-pop, undo coalescing inserts, history browsing that keeps the in-progress line and steps over `skip_history()` entries, ctrl+r search); `register_text_input_bindings()` binds readline's emacs defaults in the `input` context, plus `tab` (`input.complete`) and `escape` (`input.dismiss`)
- **`components/history.cpp/hpp`** - `History`: singleton over libhistory; entries escape `\\` and newline so multi-line input round-trips through the readline-format history file
- **`components/text_input.cpp/hpp`** - `TextInput`: prompt (`prompt` token) plus a `LineEditor` value hard-wrapped by cluster at the available width, continuation rows indented by the prompt width; dim placeholder, optional mask, paste inserted with CR line breaks as newlines and tabs shown to 8-column stops, Enter submits (adding to `History`), Shift+Enter, Alt+Enter and Ctrl+J insert a newline, ctrl+d on empty calls `on_eof`, ctrl+r shows a reverse-i-search prompt; `completions` (`SelectItem`s) are listed below the prompt, filtered by the label substring, while the draft is `/` plus one token with the cursor at the end and no search open: the exact label match is highlighted, Up/Down move the highlight, Tab completes to `/<label>` and hides the list, Escape hides it until the token changes, and a history recall hides it; at most half the terminal height of rows is shown, scrolled around the highlight
- **`components/scroll_view.cpp/hpp`** - `ScrollView`: fixed-height (or, with `height <= 0`, parent-filling) `Overflow::Hidden` window over its children; an optional `ScrollMetrics` receives the window rect and a content-height reader so an owner can drive `scroll_top`; `scroll_target()` maps a `scroll.*` action to a clamped offset; `scroll_top` pins the offset, otherwise `scroll` keymap actions move it while focused (`register_scroll_bindings`), and `follow_bottom` keeps it on the last row while it was there
- **`components/select_list.cpp/hpp`** - `SelectModel` (case-insensitive label filter, highlight, multi-select checks; a value defaults to its label) and `SelectList` (`❯` pointer, `◉`/`◯` marks, dim hints, `/ query` filter line, `no matches` when empty, windowed to `max_visible`; `select` keymap context via `register_select_bindings`; opens a focus scope)
- **`components/confirm.cpp/hpp`** - `Confirm`: `message (Y/n)` answered by y/n, Enter (the default) or Escape (no); opens a focus scope
- **`components/table.cpp/hpp`** - `Table`: column widths from a flex row (`table_column_widths`: basis = set width or widest cell, shrink to the available width less borders/padding or 2-cell gaps, min 1), cells (tabs expanded, ANSI styles carried across wrapped lines) wrapped or truncated per column and aligned, a column narrowing no further than its longest word or an equal share, single/round/double/bold/ascii borders in `table.border`, bold header with a separator
- **`components/highlight.cpp/hpp`** - Highlighter registry (`register_highlighter`, `highlighter_for` falling back to `generic_highlighter`: quoted strings with escapes and multi-line continuation via `HighlightState`, numbers outside identifiers, `//`/`#` comments), producing `HlSpan`s of `syntax.*` tokens
- **`components/code_block.cpp/hpp`** - `CodeBlock`: round border in `code.border`, dim language header, optional dim right-aligned line numbers, hard-wrapped lines; `CodeLine()` renders one highlighted line
- **`components/media_block.cpp/hpp`** - `MediaBlock`: a fixed `cols × rows` transcript box for one media view, `shrink = 0`, whose border and title use the `accent` token when focused and `dim` otherwise; shows the title plus, while graphics are unavailable or no frame exists, `[media: <title>]` and either `graphics not supported in this terminal` or `loading…`; its root Box carries the view's `media_tag` so the painter records the block's geometry. `media_block_at()` hit-tests the `MediaGeometrySet`'s visible rects (`abs_rect ∩ clip`)
- **`components/markdown_parse.cpp/hpp`** - `MarkdownStream`: line-based streaming parser; `take_stable()` hands out blocks (paragraph, ATX heading, list item with depth, code fence open/body/close, pipe table with alignments, quote, rule) once later input cannot change them, `tail()` parses the rest optimistically; `parse_inlines()` (bold, italic, code, strike, link, backslash escapes; unclosed openers literal unless optimistic) and `markdown_gap()`
- **`components/markdown.cpp/hpp`** - `render_block()` (paragraph spans, `heading` token with level 1 underlined, list items with markers and hanging indent, code fences with `╭─`/`│`/`╰─` gutters highlighted per fence, `Table` with cell inlines rendered as SGR styles, dim italic quotes, full-width rules) and `Markdown` (a whole document, blocks separated by `markdown_gap()` rows)
- **`media/kitty_graphics.cpp/hpp`** - The only place kitty graphics escape sequences are built: `probe_query()` (dummy-image query + DA1, byte-exact), `classify_probe(ApcEvent)`/`(Da1Event)` (i=31 reply → `Kitty`, DA1 without one → `None`, anything else ignored), RFC 4648 `encode_base64()`, `chunk_base64()` at 4096 characters, `rows_per_chunk()` (max(1, 3072 / (width·bpp))), `transmit_png()` (f=100), row-aligned `transmit_raw()` (f=24/32; the first chunk carries the image header, continuations carry only `m`), `delete_image()` (`d=I`), `delete_all()` (`d=A`) and `place()` (always carries `p`; the source pixel rect is appended as lowercase `x/y/w/h` only when clipped)
- **`media/shm_frame.cpp/hpp`** - `ImageBuffer` (raw rgb/rgba pixels or validated PNG base64 with width/height/format, `held_bytes()`) and shared-memory frame ingest: `shm_valid_name()` (`[0-9a-z]{17,29}` suffix only; core prepends `/`), `shm_open_and_copy()` (O_RDONLY, `fstat` size ≥ expected and ≤ 32 MiB so macOS page padding is accepted, read-only `mmap` because macOS `read()` fails with ENXIO, exact copy of `width*height*bpp` bytes, never unlinks), `shm_available_probe()`
- **`media/frame_host.cpp/hpp`** - tg-agnostic media view registry and per-frame planner (`FrameHost`, `MediaView`, `MediaGeometrySet` entries `{tag, abs_rect, clip}`, `MediaTransport`, `MediaCaps`, `MediaTheme`): at most 4 views with image id `1000 + slot` and placement id 1; the kitty capability probe state machine (started only when a view exists, 200 ms deadline, cached result); `pump()` resolves the probe and emits `media/theme` (built from the active `Theme`'s `scheme`/`background`, `motion` always true) before the gated `media/ready`, then `media/resize` and `media/activity` through the transport callback; `plan(Writer&, geometry, theme)` writes the probe query, deletes, transmissions and placements in the kitty lifecycle order and queues acks; `take_acks()`/`flush_acks()` return or send them after the backend write; two-stage ingest (`ingest_image`, `ingest_shm_frame`, `ingest_png_frame`) validates shm names, base64 and frame dimensions against `cols·cw × rows·ch` (±1 px) and holds at most 64 MiB, evicting the oldest placed buffer. `FrameHostOverlay` adapts a host to `FrameOverlay` for one frame: `emit()` runs `plan()` with that frame's geometry and theme, `view_rects()` reports each block's visible rect, and `cells_written()` marks those views repainted. Compiles without `lib/plugin` or `lib/agent`; the app wiring (`Root::frame()` calling pump/plan, hit-testing, the `ui_media_*` C API and the transport registration) is still absent, so no `FrameHost` is constructed yet
- **`app/state.hpp`, `app/reducer.cpp`** - Scaffold's UI state (`AppState`: transcript items, streaming answer/thinking `MarkdownStream`s, running tools, queued follow-up and steering input, `Status`) and `reduce()` over the `ev::*` events (`ev::Steered` adds a user message inside the running turn): stable markdown moves into the turn's Answer/Thinking item, tool ends collect into a `✓`/`✗` ToolGroup, a cancelled turn adds one Warn notice, Unsaved turns leave token counts alone
- **`app/ui.h`, `app/ui.cpp`** - The C API scaffold calls (`ui_init`, `ui_set_interactive`, `ui_turn_start`/`ui_turn_end`, `ui_text_delta`, `ui_tool_*`, `ui_notice`, `ui_status_*`, `ui_queued`/`ui_queued_steering`, `ui_steered`, `ui_input_restore` (pastes text at the start of the prompt), `ui_flush`, `ui_terminal_metrics` (the terminal sink's `cols`, `rows`, `px_w` and `px_h`; zeros under the plain sink, any pointer may be NULL), and `ui_printf`/`ui_vprintf`/`ui_print_flush` with a per-thread line buffer per stream so concurrent lines never interleave); thread-safe, never throws (degrades to writing the text to stderr). `UI_SINK_AUTO` resolves to the plain sink until the terminal sink lands; JSON mode writes it to stderr. With a terminal (`UI_SINK_AUTO` and stdout a tty, TERM not dumb, not JSON or a child process) the terminal sink runs: a `Root` renders `App` over raw-mode stdin/stdout, other threads post events to `Store<AppState>` and signal a wake pipe, and the REPL drives it with `ui_input_fd`/`ui_wake_fd`/`ui_timeout_ms`/`ui_pump` (one-shot runs use `ui_start_thread`); `ui_tool_stop`/`ui_tool_line` carry the spinner row and pre-formatted tool result lines; `ui_table` commits a `Table` transcript item (bordered, columns shrink and cells wrap), rendered natively by the view and as text by the plain sink; the `App` gets the live command registry (`slash_commands_get_infos()`, built-ins and plugin commands, copied into its own strings when the sink opens) as its prompt `completions`. `ui_set_interactive(0)` before `ui_init()` makes the sink non-interactive (one-shot mode): the prompt, choice list and cursor are never rendered and `ui_choose()`/`ui_choose_ex()` refuse it — the sink is never read, so the terminal stays cooked; consumed and reset by `ui_init()`. An interactive sink (the REPL) runs the `Root` in `Mode::Fullscreen`: the transcript lives on the alternate screen, not in the terminal's scrollback, and a non-interactive one stays inline. While fullscreen, SIGTSTP writes `kFullscreenOff` and `kInputModesOff` before stopping, and the next pump calls `RawMode::resume()` and `Root::redraw()` (which re-requests the input modes); `restore_screen_on_crash()` makes a fatal signal leave the alternate screen first and turn the input modes off too.
; `ui_choose` shows a `SelectList` of options in place of the prompt, opened on an initial value (terminal sink only), and calls back with the picked value on the UI thread; Esc, or Ctrl-C through `ui_input_clear`, closes it without a call- **`app/config_bridge.cpp/hpp`** - `load_theme(name, home)`: a built-in theme or `home/themes/<name>.json` (`extends`, `tokens`, optional `scheme` `"dark"`/`"light"` and `background` `"#rrggbb"` or null, inherited through `extends` and cleared by `background: null`), falling back to the default with a warning; `apply_keybindings(keymap, json)`: rebinds or unbinds chords per context, skipping (with a warning) actions no context binds. The terminal sink applies the `theme`, `color` and `keybindings` config when it opens
- **`app/capture.cpp/hpp`** - `FdCapture`: replaces fd 1 and fd 2 with pipes; a reader thread polls both and hands complete lines (a partial line after 100 ms of quiet) to a callback; destruction restores the fds and drains without waiting for inherited writers. While it runs, a fatal signal (SIGABRT, SIGSEGV, SIGBUS, SIGFPE, SIGILL) restores the fds, replays the last 4 KB of captured stderr and what is still in the pipes to the real terminal, then re-raises under the previous disposition. `ui_capture_start`/`ui_capture_stop` turn it into `Print` items (stderr's marked `err`), and while it runs the plain sink and footer write to copies of the original fds. The terminal sink starts it in `ui_init` after its backend has taken its own copy of fd 1; `ui_shutdown` stops it
- **`app/sinks.cpp/hpp`** - `PlainSink`: writes transcript items as they commit, rendering blocks with `render_block` + `render_to_string` at `COLUMNS` (default 80), SGR in text is dropped and no escapes are written; user messages are not echoed, warning and error notices and `UI_ERR` output go to stderr. `footer_text()`: the post-turn stderr summary (`└ N tokens   P%/window  model`)
- **`app/view.cpp/hpp`** - `App`, the interactive screen over `Store<AppState>` (subscribed via `AppState::revision`): committed transcript through `Static`, one entry per markdown block or text line so streaming items commit progressively; with `AppProps.fullscreen` (the REPL) the same entries, each rendered once, scroll instead in a parent-filling `ScrollView` above the queued input, prompt and footer, holding the stream tail, tool rows, activity row and agents row too: it follows the bottom until PgUp/PgDn (`register_transcript_bindings`, context `transcript`) or the mouse wheel (3 rows) move it, holds its top row while output arrives, and shows a centred inverse `↓ Jump to latest message · Ctrl+End` row below the window, which Ctrl+End, a click on it or paging back to the bottom clear; thinking blocks take the `thinking` theme token; each user-message line is a full-width `Box` on the `user_message_bg` token, so wrapped rows and blank lines carry the band; the stream tail; one `Spinner` row per running tool with elapsed seconds (only the args and progress shrink on a narrow row); the activity row (`footer_left`: `● Working...` while busy, else the last response and session token counts), hidden while busy with a tool running since each tool row has its own spinner; the agents row (`footer_agents`: running subagents and background tasks with elapsed time as `Ns` or `MmSSs`), shown whenever any are running, busy or idle, a blank row below whatever is above it and resting directly on the prompt; queued input, directly above the prompt; the `TextInput` prompt, whose history browsing skips the queued lines and which lists `AppProps.completions` (slash commands); the status row under it (`footer_right`: plugin status segments, then context use and model; right-aligned, truncated from the start). `gap()` is the one spacing rule between items (0 between tool groups), and the first live row (tail or tool) takes it from the last committed item; the busy activity row sits one row below whatever is above it, and the idle activity row hangs directly off the row above; queued input sits one row below any row above it; a blank row separates the prompt or `Choice` from any row above it except that agents line; an open `Choice` (title + `SelectList`) replaces the prompt until `on_choose` or `on_choose_cancel`
- Input hooks (`core/hooks.hpp`): `use_input`, `use_focus`, `use_focus_manager`, `use_action`, `use_focus_scope`; `Root::feed_input()` decodes bytes and dispatches to the focused component, its ancestors, then the global keymap
- **`slash_commands.c/h`** - Slash command registry and dispatch. Commands registered with `slash_command_register_turn` (`/recap`, `/clear`, `/new`, `/compact`) run on the executor as unsaved turns through `slash_command_run_turn`, which brackets the dispatch with `ui_turn_start(UI_TURN_UNSAVED)`/`ui_turn_end`; `slash_command_is_turn()` tells the REPL which ones, and `slash_command_is_plugin()` which commands a plugin declared. `slash_commands_init()` also registers each initialized plugin's declared commands; registration refuses a duplicate name with a warning (built-ins first, then first plugin wins) and the table holds 256. `handle_plugin_command()` sends a plugin entry's `command/execute`, prints `output`, and prints every failure as `Error: /<command>: plugin '<name>': <reason>`, except a request cut short by Ctrl-C, which returns -2 so the turn ends as cancelled; a turn command's `submit` is held for `slash_command_take_submit()`, which the REPL calls on each executor event and which returns it only for `ASYNC_EVENT_COMPLETE`. `slash_commands_get_infos()` copies the live registry. `/clear` and its alias `/new` start a new session: a fresh tracker session id, empty history and rolling summary, first-turn context re-armed, status line context invalidated. `/compact` runs `compact_conversation_to_recent()` and prints estimated tokens before and after, or that the summary failed. Returns `SLASH_NOT_FOUND` (-2) for unknown commands (prints error; never forwarded to LLM). Exposes `repl_should_forward_to_llm` helper used by the REPL.
- **`memory_commands.c/h`** - Interactive `/memory` slash commands for direct memory management; `sessions` lists, deletes and prunes conversation sessions by running the `vector_db` session operations, so it applies their gates; `indices` shows each index's kind, document and vector counts and date range; `list` and `search` show one table row per chunk through `ui_table`: the ID, a Details cell (type and importance, timestamp, source on separate lines) and the content
- **`task_commands.c/h`** - `/tasks` command for viewing task store entries; `/tasks` (ID, Status, Priority, Content, grouped by status) and `/tasks ready` (ID, Priority, Content) are tables through `ui_table`, coloured by status
- **`mcp_commands.c/h`** - `/mcp` command: a `ui_choose_ex()` panel (server list, then per-server Sign in / Sign out / Reconnect, then a pending-sign-in panel showing the URL with Cancel) over `mcp_client_snapshot()`, `mcp_signin_start()`, `mcp_client_reconnect_server()` and `mcp_client_sign_out()`; plain per-server blocks (status, reason, source, log path) without the terminal UI
- **`agent_commands.c/h`** - `/agents` command for subagent and supervisor status; supervisors (ID, PID, Elapsed, Goal) and subagents (ID, Status, Elapsed, Task, under a running/done/failed summary) are tables through `ui_table`
- **`goal_commands.c/h`** - `/goals` command for GOAP goal listing (current project only: action/state counts, `stalled` status, supervisor log path) and action tree display
- **`model_commands.c/h`** - `/model` command: no args opens the configured `model_configs` as a picker (`ui_choose`; current model/URL plus the list without the terminal sink or with no configs), `list` shows the entries marking the active one, `<name>` applies an entry or a raw model ID
- **`recap_command.c/h`** - `/recap` command; calls `session_generate_recap` to stream a conversation summary; passes `-2` through so a cancelled recap ends its turn as cancelled
- **`mode_commands.c/h`** - `/mode` command for switching behavioral prompt modes; no args opens every mode as a list to pick from (`ui_choose`; the current mode without the terminal sink)
- **`status_line.c/h`** - Status state (busy label, agents, tokens, context %/window, model, mode); each setter also forwards to the matching `ui_status_*` call (`status_line_update_agents()` only when the set or elapsed second changes, since the REPL calls it every loop pass, which is what ticks the agents row's elapsed times while a turn runs), which the terminal UI's footer and agents row and the plain sink's post-turn summary render. `status_line_format_context()` formats the context segment for other callers

#### `lib/util/` - Generic Utilities
- **`darray.h`** - Type-safe dynamic array macros (header-only)
- **`ptrarray.h`** - Type-safe dynamic pointer array with ownership semantics (header-only)
- **`uuid_utils.c/h`** - UUID v4 generation and validation
- **`interrupt.c/h`** - Cooperative Ctrl+C cancellation with signal handling; `interrupt_set_winch_handler()` installs the terminal UI's SIGWINCH hook; `interrupt_set_press_handler()` lets the REPL take SIGINT itself; `interrupt_wake_fd()` is a pipe that receives a byte on each raise `interrupt_requested()` stays 1 once raised until `interrupt_clear()` (survives `interrupt_acknowledge()`, which only silences `interrupt_pending()`); cancel checks in the loop, HTTP/SSE, the plugin wait and Python tools use it.
- **`common_utils.c/h`** - General utility functions (string ops, JSON extraction)
- **`json_escape.c/h`** - JSON string escaping utilities
- **`log.c/h`** - Leveled, module-tagged structured logging (LOG_ERROR/WARN/INFO/DEBUG with per-module filtering); lines go to the terminal through `ui_vprintf(UI_ERR, …)`
- **`debug_output.c/h`** - JSON summarization helpers (legacy; used by log.c)
- **`document_chunker.c/h`** - Intelligent text chunking for embeddings
- **`env_expand.c/h`** - `${VAR}` / `${VAR:-default}` expansion, used by MCP server config and the config API keys
- **`config.c/h`** - Configuration management with cascading priority (local -> user -> env -> defaults); `theme`/`color` via `config_get_string`, and the `keybindings` object as unformatted JSON via `config_get_json`; `effort` (`low`/`medium`/`high`/`xhigh`/`max`) is validated on load/set, an invalid value is rejected with a warning and left unset; `plugin_unrestricted` is an array of plugin executable basenames (invalid entries and a non-array value are ignored with a warning); `config_init_existing()` loads the config like `config_init()` but never writes a default file when there is none
- **`prompt_loader.c/h`** - System prompt loading (core + caller's live section + platform + model configs table + skills + discovered AGENTS.md files: user defaults plus ancestor walk to the git root; at most 32 files, keeping the nearest when the cap binds)
- **`skills.c/h`** - Agent Skills discovery and SKILL.md frontmatter parsing for the system prompt skill list; the last root, `/zip/skills`, holds the built-in skills embedded in the binary
- **`context_retriever.c/h`** - Vector database context retrieval for prompts
- **`ansi_codes.h`** - Terminal color codes, box-drawing characters, and status symbols
- **`app_home.c/h`** - Centralized application home directory management (~/.local/<app_name>/)
- **`project_scope.c/h`** - Per-project index names and git root lookup from the nearest `.git` root of the working directory
- **`process_spawn.c/h`** - Fork/exec helpers: `process_spawn_devnull` (stdout/stderr to /dev/null, non-blocking); `process_spawn_capture` (stdout captured into caller-supplied buffer, stderr discarded, waits for exit — used by `change_report.c` to run git without a shell); `process_spawn_logged` (setsid, stdin from /dev/null, stdout+stderr appended to a log file); `process_spawn_check` (`/bin/sh -c` in a new process group with stdin from /dev/null and no `PYTHONHOME`/`PYTHONDONTWRITEBYTECODE`, keeps the output tail, kills the group on exit, timeout or interrupt); `process_shell_start`/`process_shell_poll`/`process_shell_cancel`/`process_shell_destroy`/`process_shell_out_fd`/`process_shell_status_fd`/`process_shell_pid`/`process_shell_out_eof` (non-blocking shell job for the REPL's `!` / `!!`: the caller reads the merged output pipe and polls the job, which resolves the exec handshake non-blocking, reaps the shell, kills the process group on exit, timeout or cancel, and enforces the deadline; shares `spawn_shell()` with `process_spawn_check`)
- **`executable_path.c/h`** - Executable path resolution for APE binaries
- **`stdin_reader.c/h`** - Read all of a FILE stream into a heap-allocated string with an 8 MiB cap; returns NULL with `*truncated=1` when the limit is exceeded

#### `lib/pdf/` - PDF Processing
- **`pdf_extractor.c/h`** - PDF text extraction using PDFio library

#### `lib/plugin/` - Plugin System
- **`plugin_manager.c/h`** - Plugin discovery (scan `~/.local/scaffold/plugins/`, rejects symlinks via `lstat`), process spawning via fork/pipe with O_CLOEXEC, name validation (rejects duplicates after handshake), crash detection via lazy `waitpid`, a 10 MB line ceiling whose reader clamps growth to it and resyncs after dropping an overlong line (keeping its first 512 bytes in `line_prefix`), schema-only tool registration as `plugin_<name>_<tool>` (execution dispatched by `tool_batch_executor.c`), IPC (`plugin_send_stamped_request(plugin, template, timeout_ms, interruptible, &response)` stamps the id, waits up to `timeout_ms` for the response line carrying that id, and with `interruptible` set aborts on Ctrl-C; a request that ends without an answer while the plugin's stdout is open is followed by a nonblocking `notifications/cancelled` naming its id and reason (`cancelled`, `timeout`, `error`); hook, tool and `command/execute` requests set it, handshake and shutdown do not; each plugin runs in its own session), graceful shutdown, and `plugin_manager_set_context()` (session mode and id sent in `initialize`). `plugin_manager_shutdown_one()` for single-plugin shutdown (used during plugin updates). At spawn the child's rlimits are soft = hard 30 s / 512 MB / 50 MB, except for a plugin whose executable basename is `media` or in the config key `plugin_unrestricted` (read through `config_init_existing()`, which never writes a config file, and dropped again when `plugin_manager_start_all()` was what loaded it), which gets the same soft limits with unlimited hard limits; the child environment is the variable allowlist plus `SCAFFOLD_HOME`. Each plugin's stdout is read into a persistent buffer (`rbuf`, under `ipc_lock`) that keeps a partial line until its newline; lines starting `{"jsonrpc":"2.0","method":"media/` skip the JSON parse and go to the media route hook (`plugin_manager_set_media_route()`) when the plugin declares `capabilities.media`, and a dropped overlong line's prefix record goes the same way; id-less lines read there, mid-request or by `plugin_manager_pump()`, are the plugin-initiated messages: `status/set` sets the plugin's footer segment (sanitized, 32 columns; `ui_status_plugins()` gets the segments joined in load order, `plugin_manager_format_status()`), cleared when the plugin exits or is shut down; `notice` prints through `plugin_protocol_show_notice_text()`; `input/submit` text joins the manager's inbox and writes its wake pipe once `plugin_manager_enable_input()` was called (interactive REPL only), else it is dropped with one debug line per plugin. `plugin_manager_fds()`, `plugin_manager_wake_fd()`, `plugin_manager_pump()` (skips a plugin whose lock is held: that request reads its lines) and `plugin_manager_take_input()` serve the REPL loop. `plugin_manager_send_interrupt()` writes `notifications/interrupt` nonblocking to each running plugin, or marks it owed when a request holds `ipc_lock`, sent as that request ends or by the next `plugin_manager_pump()`. `plugin_manager_notify(mgr, plugin_name, json_line)` queues an id-less notification for a plugin from any thread without blocking or taking `ipc_lock`; the lookup and the enqueue hold `events_lock`, which `shutdown_plugin()` and `plugin_manager_shutdown_all()` also take to free the manifest and destroy the outbox locks, so a notify racing a shutdown returns -1 rather than touching freed state. The per-plugin outbox (its own mutex) coalesces lines by `(params.view, method)` keeping position (not over a line already partly in the pipe), keeps the head on a full pipe with a `written` offset so a line longer than the pipe buffer is completed by later flushes, removes a line only after its whole write, flushes from `plugin_manager_pump()` and at the end of each request, and marks the channel dead (clearing the queue) on any other write error; `plugin_manager_media_capable()` reports a plugin whose `media` capability is ready or partial. `plugin_manager_fds()` leaves out a plugin whose lock is held, and a request that ends writes the wake pipe so the REPL rebuilds its select set. `plugin_manager_shutdown_all()` also disables input and destroys `events_lock`
- **`plugin_protocol.c/h`** - JSON-RPC 2.0 message builders (initialize with mode and session id, hook events, tool execute, shutdown) and response parsers (manifest including `commands[]` and `capabilities[]`: `PluginCapability {name, status, hint}` entries capped at 8, status `ready|partial|missing|disabled` defaulting to `missing`, hint sanitized to one line of at most 200 bytes, exposed by `plugin_manifest_capability()`, `plugin_capability_is_ready()` and `plugin_manifest_unready_hint()`; hook response, tool result, `plugin_protocol_parse_error()` for an error reply's message); `PLUGIN_PROTOCOL_VERSION` (3), `PLUGIN_RELEASE_PROTOCOL_MARKER`, `PLUGIN_MEDIA_NOTIFY_PREFIX` and the `PluginMediaRouteFn` hook type; `plugin_protocol_parse_notification()` classifies an id-less line (`input/submit`, `status/set`, `notice`) and returns its `params.text`; `plugin_protocol_sanitize_text()` (first line, cut to N cells, controls removed) backs `plugin_protocol_show_notice_text()` and `plugin_protocol_show_notice()`, which print `<plugin>: <text>`; also owns `plugin_validate_name()`
- **`hook_dispatcher.c/h`** - Generic callback-driven hook dispatch: each hook provides a context struct, `build_params()`, and `apply_result()` callback; a single `hook_dispatch_generic()` loop handles subscriber ordering, event send/receive, and STOP/SKIP/CONTINUE chain semantics; `hook_rewrite_post_llm_text()` fires `post_llm_response` for a round and replaces the caller-owned visible text with the hook's (ignored when the round had no visible text); `turn_end` is dispatched by `async_executor.c` when a turn settles

#### `plugins/` - First-Party Plugins (Cosmopolitan C)

Built to `out/plugins/`. Not embedded in the scaffold binary — users install by copying to `~/.local/scaffold/plugins/`.

- **`plugins/herdr-state/`** - herdr state plugin. Reports `working` / `idle` to herdr's Unix-socket API from a background sender thread; active only in `repl` mode with `HERDR_ENV`, `HERDR_SOCKET_PATH` and `HERDR_PANE_ID` set
- **`plugins/media/`** - media plugin: `/web`, `/chart` and `/image` open live transcript blocks through tgk's `tg serve`. `main.c` is the single-threaded JSON-RPC loop (one `poll()` over stdin and `tg serve`'s stdout, no threads), the `media` capability (`ready`/`partial`/`missing` plus the install hint) and the core-facing `media/open`, `media/frame` (PNG), `media/layout`, `media/close` and `media/status` notifications; `tg_probe.c` searches `PATH` for `tg` (`access(X_OK)`, no shell), runs `tg --version`, and holds the per-platform install hints as a pure table over an injected platform id; `pty.c` allocates the pty `tg serve` reads its cell geometry from (`TIOCSWINSZ` on the slave, `setsid()`+`TIOCSCTTY` only in the child, resize by `TIOCSWINSZ`); `tg_client.c` spawns `tg serve --cache=…` on that pty, reads its JSONL events with a line buffer sized for a 2 MiB PNG frame, forwards `media/theme` as a tg `theme` op, sends `frames {as:"png"}` once before the first `open`, and kills and reaps the child on shutdown; `media_views.c` is the 4-slot view registry and the command → `open` spec mapping. The plugin raises its own soft rlimits to the hard limits core grants it under the `media` name in the `plugin_unrestricted` gate
- **`plugins/voice-capture/`** - voice-capture plugin: `main.c` (JSON-RPC loop, `/listen` and `listen_mode` toggle, capture thread, recording child, startup sweep), `capture.c` (backend choice, sample buffer), `capture_macos.c` (microphone authorization and AudioQueue via `cosmo_dlopen`), `capture_linux.c` (`parecord`/`pw-record` subprocess), `voice.c` (config, pause detection, WAV writing, transcription parsing, abandon-aware child wait) and `transcribe.c` (libcurl multipart POST to the STT endpoint). The top-level `plugins` target builds every object except `main.c` with the `plugins/voice-capture/%.o` rule, which waits only for cJSON, curl/mbedtls and zlib, and passes them to `plugins/voice-capture/Makefile`, which compiles `main.c` and the CA bundle source and links
- **`plugins/session-transcript/`** - Session transcript plugin. Records user messages, model responses, and tool calls to per-session markdown files. Summarizes large tool arguments (e.g., `apply_patch`). Configurable via `~/.local/scaffold/transcript.conf`
- **`plugins/speak/`** - Speak plugin. `main.c` is the protocol loop (`/speak` command, `speak_mode` tool, `post_llm_response` / `post_user_input` / `turn_end` / `context_enhance` hooks); `speak.c` holds config parsing, markdown-to-speech cleanup, paragraph chunking and the request body; `speaker.c` runs the speaker child (libcurl synthesis, player spawn, process-group stop, death pipe, stale temp-directory sweep)

#### `lib/mcp/` - Model Context Protocol
- **`mcp_config_discovery.c/h`** - Layered config discovery (user home, `~/.claude.json`, project `scaffold.config.json`, project `.mcp.json`) and the per-git-root project trust store
- **`mcp_client.c/h`** - MCP client implementation and server management (`mcp_client_reconnect_server()`, `mcp_client_sign_out()`, `mcp_client_start_action()` for live reconnects); `mcp_send_request()` adds the `_meta` envelope (protocol version, client info, capabilities) to every request outside the legacy era and sends single-line JSON
- **`mcp_discover.c/h`** - Protocol era negotiation: `server/discover` probe, then legacy `initialize` / `notifications/initialized`, then (HTTP only) HTTP+SSE
- **`mcp_transport.c/h`** - Transport abstraction layer using strategy pattern; request parsing and synthesized JSON-RPC error helpers
- **`mcp_transport_stdio.c`** - STDIO transport for local MCP processes (`execvp` in its own session so terminal Ctrl-C/Ctrl-Z miss it, and disconnect signals its whole group; newline-framed, response matched by request id, notifications dropped; server stderr appended to `logs/mcp-<server>.log`)
- **`mcp_transport_http.c`** - HTTP transport: Streamable HTTP POST with `Accept`, `MCP-Protocol-Version`, `Mcp-Method`, `Mcp-Name`, `Mcp-Session-Id` and (from `MCPTransport.auth_token`) `Authorization: Bearer` headers, JSON or SSE replies, one refresh-and-retry after a 401 to a sent token, 401/403 reported as a "needs authorization" JSON-RPC error, and the deprecated HTTP+SSE mode (background GET stream thread)
- **`mcp_oauth.c/h`** - OAuth for HTTP servers: WWW-Authenticate parsing, RFC 9728 / RFC 8414 / OIDC discovery, dynamic client registration, authorization URL (PKCE, state, `resource`), token exchange and refresh through an `oauth2_store` provider (the endpoints travel in a thread-local, since the vtable has no instance state), per-server binding and token rows in `oauth2.db`, `mcp_oauth_access_token()` for the transport, and the callback page renderer
- **`mcp_signin.c/h`** - One interactive sign-in on its own thread: probe, discover, choose client, loopback listener, browser, redirect validation (state, `iss`), code exchange, binding save; cancellable, 5-minute default timeout
- **`mcp_sse_parser.c/h`** - Incremental `text/event-stream` parser and response-by-id lookup

#### `lib/services/` - Service Container
- **`services.c/h`** - Dependency injection container for service management (message store, vector DB, embeddings, task store, goal/action stores with shared SQLite DAL).

#### `lib/updater/` - Self-Update System
- **`updater.c/h`** - Self-update via GitHub releases (check for updates, download, apply). `updater_check_plugins()` performs batched plugin update checking against GitHub Releases for all installed plugins, passing over a release whose `Plugin protocol: <n>` line names a protocol newer than `PLUGIN_PROTOCOL_VERSION`

#### `lib/auth/` - OAuth2 Authentication
- **`openai_oauth_provider.c/h`** - OpenAI OAuth2 provider ops vtable: auth URL construction (PKCE + `codex_cli_simplified_flow`), code exchange, unified refresh token callback with rotation
- **`oauth_callback_server.c/h`** - Single-request localhost HTTP server for receiving OAuth redirect on port 1455 with `select()` timeout; also a listener API (`oauth_callback_listen()` on any port, `oauth_callback_next()` skipping non-`/callback` requests and honouring a cancel flag, `oauth_callback_respond()`) for flows that answer after acting on the redirect
- **`oauth_local.c/h`** - Shared by MCP sign-in: the per-user encrypted store (`oauth_local_store_open()`), headless detection and browser launch
- **`jwt_decode.c/h`** - JWT payload decoding: base64url decode via mbedTLS, nested claim extraction (`https://api.openai.com/auth` -> `chatgpt_account_id`)

#### `lib/orchestrator/` - Scaffold Orchestration
- **`supervisor.c/h`** - Single-agent supervisor event loop (10s idle timeout; heartbeats the goal on every wake; re-prompts with the current world state after two consecutive wakes with no running actions): `supervisor_run(session, goal_id)` promotes a PLANNING goal to ACTIVE at startup, builds one message via `build_supervisor_message()` (goal, plan document, progress summary, acceptance criteria, world state, action counts), and loops until `supervisor_goal_is_complete()`, which for a goal with checked assertions is true only once `check_complete` has set COMPLETED. Context pressure exit (`SUPERVISOR_EXIT_CONTEXT`), message-poller-based wake-on-worker-completion, orphaned action recovery on startup (ASSIGNED work items of dead workers go back to the queue, or FAIL once attempts run out).
- **`orchestrator.c/h`** - Supervisor spawning (via `process_spawn_logged`, with `--log info` into `logs/supervisor-<goal_id>.log`), heartbeat-based liveness (`orchestrator_supervisor_alive(const Goal*, time_t)`: live pid, not a zombie, heartbeat < 30s), zombie reaping, stale PID cleanup (dead processes only), respawn for PLANNING and ACTIVE goals of one project whose supervisor process is gone (`orchestrator_respawn_dead(store, project)`), `orchestrator_supervisor_log_path()`
- **`goap_state.c/h`** - Shared GOAP state evaluation, all key lookups case-sensitive: precondition checking (`goap_preconditions_met`), progress tracking (`goap_check_progress`, reading checked keys from ledger results and unchecked keys from world state), `goap_key_check()`, `goap_goal_has_checks()` and `goap_validate_goal_state()`
- **`check_runner.c/h`** - Runs a goal's checked assertions: `check_runner_run_goal()` runs each check with `process_spawn_check()` in the project directory (`check_runner_project_dir()`: nearest git root, else the working directory), recording commit and dirty-tree state; `check_runner_progress()` and `check_runner_latest_results()` back progress and per-check display in the supervisor message, `goap get_goal`, `orchestrator goal_status` and `/goals`
- **`role_prompts.c/h`** - Role-based system prompts for workers: loads from `<app_home>/prompts/<role>.md` with built-in defaults for 6 standard roles (implementation, code_review, architecture_review, design_review, pm_review, testing)
- **`goal_progress.c/h`** - Live goal progress events on top of `message_store`'s channel primitives: per-project channel `goals:<project>` (`goal_progress_channel_name`), `goal_progress_publish`/`goal_progress_subscribe` (lazily create the channel, non-persistent, self-healing legacy persistent rows via `channel_set_persistent`), `goal_progress_format` (renders one event into a display line, e.g. `◆ todo-web-app: ✓ Write tests/conftest.py (3/7)`), `goal_progress_quit_warning` (REPL quit message listing goals still running), `goal_progress_cleanup` (bounds channel growth via `message_cleanup_channel_messages_by_prefix("goals:")` — never the unscoped cleanup, since the message store is shared with unrelated agent/subagent channels)

#### `lib/workflow/` - Task Queue
- **`workflow.c/h`** - SQLite-backed work queue for asynchronous task processing and work item lifecycle (enqueue, claim, complete, fail, remove). Workers are spawned via the subagent system (`subagent_spawn_with_args`), not directly from workflow.

#### Top-Level Library Headers
- **`lib/libagent.h`** - Public API for the agent library (includes all major subsystems)
- **`lib/types.h`** - Shared types (ToolCall, ToolResult, StreamingToolUse)

---

### `test/` - Test Suite

The test directory mirrors the source structure:

#### `test/ui/tui/` - TUI Framework Tests (C++20, `def_test_cxx`)
- **`test_utf8.cpp`** - UTF-8 decoding, including every invalid-sequence class
- **`test_width.cpp`** - Cell width classes: combining, ZWJ, VS16, CJK, emoji, controls, soft hyphen, Hangul jamo
- **`test_cluster.cpp`** - Cluster boundaries and widths for emoji sequences, flags, combining marks, escapes and invalid bytes
- **`test_text.cpp`** - Cell width, truncation modes and budgets, word and hard wrapping
- **`test_text_c.c`** - C API: widths, cell and buffer budgets, invalid UTF-8, NULL source
- **`test_style.cpp`** - Colour parsing, degradation, capability detection, SGR transitions
- **`test_theme_load.cpp`** - Theme files (`extends`, hex and palette colours, attribute objects, `scheme`/`background` keys with inheritance and null clearing), built-in names, missing or invalid files warning and falling back, keybinding rebind/unbind and unknown actions
- **`test_theme.cpp`** - Token lookup, mono theme, overrides, every documented token defined
- **`test_ansi.cpp`** - SGR parsing (16, 256, truecolor, partial resets), dropped escapes, tabs, invalid UTF-8
- **`vt_screen.cpp/hpp`** - Test-only terminal model (`tui::test::VtScreen`): interprets exactly the escape subset the tui writer may emit (cursor moves, erase, SGR, alt screen, cursor visibility, sync/paste/focus/mouse modes, kitty keyboard push/pop), consumes APC/DCS strings through their terminator (also across feeds) without touching the grid and records each `ESC _ G` graphics command as `ApcGraphics` (`action`, `param()`, `payload_len`, the preceding cursor position) without adding it to `errors()`, with pending-wrap, scrollback and wide cells; anything else is recorded in `errors()`
- **`test_vt_screen.cpp`** - The model itself: moves, erase, scrolling, pending wrap, wide cells, modes
- **`test_cell_buffer.cpp`** - Wide cells, clipping, overwrites, backends
- **`test_differ.cpp`** - Row diffs and the escape writer
- **`test_renderers.cpp`** - Inline and fullscreen renderers checked on `VtScreen`: diffs, commits, shrink, height clipping, resize, cursor, teardown; media overlay sequences checked with a real `FrameHost`: placements inside the sync block after cell writes, always `p=1`, delete-before-retransmit, same-frame re-place on a cell write inside a view rect, no placement for an empty visible rect, delete-all on `enter()`/`clear()`/`leave()`, and no APC bytes without a media block
- **`test_flex.cpp`** - Layout fixtures for each property plus invariants over 200 seeded random trees (no negative sizes, no main-axis overlap, deterministic)
- **`test_element.cpp`** - Prop shorthands, component prop erasure, callbacks, nested spans
- **`test_reconciler.cpp`** - Mounting, state, keyed and positional matching, effect order, memo, intervals, context, store selection, cross-thread setters, callbacks
- **`test_paint.cpp`** - Borders, wrap and truncation, span styles and tokens, clipping and scroll, backgrounds, Static commits through Root, state updates on screen, cursor placement
- **`test_decoder.cpp`** - Every key class, paste across feeds, mouse, focus, APC/DCS strings (split, BEL-terminated, dropped at flush), DA1 replies and the kitty graphics probe pair, dropped sequences, ESC timeout, split sequences
- **`test_tty_metrics.cpp`** - `CellMetrics` through `MemoryBackend`, `Root` and `Replay`; `Root` forwarding APC/DA1 replies to its reply sink and dropping them without one
- **`test_kitty_graphics.cpp`** - Byte-exact probe query, probe reply classification, base64 vectors, chunking, `rows_per_chunk` boundaries, PNG and row-aligned raw transmissions, delete and placement escaping
- **`test_frame_host.cpp`** - View lifecycle, probe gating and deadline, theme before ready, caps decision table, ack timing (placed, hidden, superseded, close), shm name validation and round-trip read (padded size, undersized, missing), 64 MiB budget eviction, 4-view cap, clip-trimmed placement and source rect, frame-dims mismatch drop, `media_theme_from()` mapping `Theme` scheme/background
- **`test_media_block.cpp`** - MediaBlock title/fallback text and focus border, fixed cols×rows size, painter geometry with scroll-applied absolute rect and clip, partially clipped visible rect and hit test, and same-frame move/clip placement through `FrameHostOverlay`
- **`test_focus.cpp`** - Focus manager, keymap, and replayed Tab cycling, modal scopes, handler propagation and unmounting on screen
- **`test_basic_components.cpp`** - Spacer, Newline, spinner pulse on a fake clock, progress bar rounding and clamping
- **`replay.hpp`** - Test-only `tui::test::Replay`: scripted input and a fake clock through `Root`, read back via `VtScreen`

#### `test/scaffold/` - Core Functionality Tests
- **`test_scaffold.c`** - Core Scaffold functionality tests
- **`test_iterative_loop_empty.c`** - Empty-round retry and give-up behavior of the tool loop (mock SSE server)
- **`test_context_overflow.c`** - Compact-and-retry-once on context overflow and empty length stops, streaming and buffered (mock server)
- **`test_iterative_loop_cancel.c`** - A follow-up round cancelled by Ctrl+C returns without retry or backoff (mock SSE server)
- **`test_cli_flags.c`** - CLI flag parsing tests
- **`test_recap.c`** - Recap (including its request omitting the session system prompt), greeting banner, and thinking-callback idle-state tests (mock API server)
- **`test_async_executor.c`** - Async executor background thread tests
- **`test_message_queue.c`** - Message queue FIFO push/pop/ordering, `take_all`, observer and concurrent push/pop tests
- **`test_iterative_loop_steering.c`** - Steering lines enter as one user message before the next request, after the tool batch's results, and stay queued when the final round has no tool calls
- **`test_iterative_loop_status.c`** - `iterative_loop_format_status()` thresholds (NULL far from limits, last tenth of iterations, 80% context, unknown window) and `api_common_append_status()` attachment (user string content, Anthropic content array, separate user message after an OpenAI tool message); mock-server test confirms ordinary rounds carry no notice
- **`test_iterative_loop_hooks.c`** - `post_llm_response` fires on every tool-loop round with that round's tool calls, a hook rewrite is stored, reasoning never reaches the hook, and a hook notice never reaches the next request or history (shell-script plugin, mock server)
- **`test_interrupt.c`** - Cooperative Ctrl+C cancellation tests
- **`test_process_spawn_check.c`** - `process_spawn_check()` tests (exit codes, failed start, output tail, timeout and interrupt killing the process group, stripped Python environment, stdin from /dev/null)
- **`test_agent_identity.c`** - Agent identity thread-safety tests
- **`test_incomplete_task_bug.c`** - Incomplete task handling regression tests
- **`test_message_dispatcher.c`** - Dispatch path selection tests
- **`test_message_processor.c`** - Buffered response processing tests

#### `test/llm/` - LLM System Tests
- **`test_model_tools.c`** - Model and tool integration tests
- **`test_anthropic_streaming.c`** - Anthropic provider streaming tests
- **`test_openai_streaming.c`** - OpenAI provider streaming tests

#### `test/network/` - Network Layer Tests
- **`test_http_client.c`** - HTTP client functionality tests
- **`test_http_form_post.c`** - Form-urlencoded POST tests
- **`test_messages_array_bug.c`** - Message handling regression tests
- **`test_openai_message_format.c`** - Canonical OpenAI tool message shape (`role:tool`, assistant `tool_calls`)
- **`test_effort_config.c`** - `effort` config key mapped to Anthropic `output_config.effort` and OpenAI `reasoning_effort`; unset leaves the payload unchanged; an invalid value (direct `config_set` or from a config file) is rejected and stays unset
- **`test_streaming.c`** - SSE streaming infrastructure tests, including tool-call markup split across chunks
- **`test_http_retry.c`** - HTTP retry logic tests
- **`test_http_streaming_error.c`** - Streaming error propagation tests: 404 body extraction and 302-as-failure via mock API server
- **`test_http_python.c`** - Python HTTP extension tests
- **`test_image_attachment.c`** - Image attachment parsing tests

#### `test/session/` - Session Management Tests
- **`test_conversation_tracker.c`** - Conversation persistence tests
- **`test_conversation_compactor.c`** - History compression tests; the streamed summary call is answered by `mock_api_server`
- **`test_token_manager.c`** - Token management tests
- **`test_rolling_summary.c`** - Rolling summary generation tests
- **`test_conversation_vector_db.c`** - Conversation vector DB integration tests
- **`test_tool_calls_not_stored.c`** - Tool call storage filtering tests

#### `test/tools/` - Tool System Tests
- **`test_tools_system.c`** - Core tool system tests
- **`test_memory_tool.c`** - Memory system tests
- **`test_todo_manager.c`** - Task management tests
- **`test_vector_db_tool.c`** - Vector database tests
- **`test_python_tool.c`** & **`test_python_integration.c`** - Python interpreter tests
- **`test_background_task.c`** - Background shell tasks: completion message fields, working directory, non-UTF-8 output, `task_stop`, cleanup
- **`test_subagent_tool.c`** - Subagent system tests, including a child that streams through the display facade without starting the UI and reaches the parent as the plain text the model wrote
- **`test_tool_param_dsl.c`** - Tool parameter DSL tests
- **`test_goap_tools.c`** - GOAP tool unit tests (40+ tests: goal/action CRUD, persistent goals, readiness, dispatch validation, world state, summary, completion checking, plan document save/retrieve, checked assertions: goal_state validation, checked-key rejection, completion only on a passing run, response cap)
- **`test_orchestrator_tool.c`** - Orchestrator tool unit tests (list_goals, goal_status, start/pause/cancel_goal, check results in goal_status, goal_state unchanged by every operation; execute_plan returns an unknown-operation error since the op was removed)
- **`test_supervisor_message.c`** - `build_supervisor_message()` unit tests: goal name/acceptance criteria/world state present, plan document included only when set, action counts, no PLANNER/EXECUTOR/numbered-step text, checked assertions and failing output tails, `supervisor_goal_is_complete()` for goals with and without checks
- **`test_mode_tool.c`** - Mode tool switch_mode tests
- **`test_problem_tool.c`** - report_problem tool tests (JSONL append, missing parameter, unwritable log)
- **`test_tool_cache.c`** - Tool result caching tests
- **`test_sys_python.c`** - Python system info extension tests

#### `test/pdf/` - PDF Processing Tests
- **`test_pdf_extractor.c`** - PDF extraction functionality tests

#### `test/db/` - Database Tests
- **`test_vector_db.c`** - Vector database core tests
- **`test_document_store.c`** - Document store tests: id monotonicity, rows kept without vectors, FTS sync, FTS and hybrid search, time ordering, legacy JSON import, index listing, session listing and filters
- **`test_task_store.c`** - Task store persistence tests
- **`test_message_store.c`** - Inter-agent messaging storage tests
- **`test_sqlite_dal.c`** - SQLite Data Access Layer tests
- **`test_goal_store.c`** - GOAP goal store persistence tests (35+ tests: CRUD, status transitions, world state, summary, active-goals query, supervisor PID and heartbeat tracking, plan_document persistence and migration, check ledger latest-run selection)
- **`test_action_store.c`** - GOAP action store tests (23 tests: hierarchy, precondition matching, readiness queries, skip_pending, work_item_id correlation)
- **`test_oauth2_store.c`** - OAuth2 store tests (28 tests: lifecycle, provider registry/validation, auth flow, pending overflow, token access, multi-provider, encryption with auto-refresh, NULL safety)
- **`test_oauth2_refresh_rotate.c`** - OAuth2 refresh token tests (rotation stores new RT, non-rotating preserves RT, refresh failure, no refresh capability)

#### `test/auth/` - Authentication Tests
- **`test_jwt_decode.c`** - JWT decode tests (nested claims, missing keys, malformed JWT, null safety)
- **`test_openai_oauth_provider.c`** - OpenAI OAuth provider tests (provider name, auth URL, unified vtable structure)
- **`test_oauth_callback_server.c`** - OAuth callback server tests (success callback, error, missing params, timeout)
- **`test_oauth_local.c`** - Headless detection (SSH, display-less Linux)

#### `test/plugin/` - Plugin System Tests
- **`test_plugin_protocol.c`** - Protocol serialization tests (all JSON-RPC builders and response parsers, error-reply parsing, notification parsing, text sanitizing and its column cap, manifest capability parse/cleanup and hint sanitization, the exact `media/` notification prefix the router matches)
- **`test_plugin_manager.c`** - Plugin manager tests (init, discover, symlink rejection, shutdown, send_request, execute_tool, name validation, alive check; `notifications/interrupt` written whole or dropped on a full pipe without blocking; against a shell-script plugin, messages sent before and after a reply are handled and the reply still returned, `input/submit` dropped unless enabled, an idle `plugin_manager_pump()` read, and a status cleared when the plugin exits)
- **`test_plugin_integration.c`** - Plugin integration tests, including the media route gate (a media-capable plugin's `media/*` lines reach the route, a non-capable plugin's do not)
- **`test_media_plugin.c`** - Drives the built `out/plugins/media` binary over stdio against the compiled `fixtures/media/fake_tg` stand-in for `tg serve`: manifest/initialize (protocol 3 required, `capabilities.media` `missing`/`ready`, the per-platform hint table through `tg_platform_hint`), command error replies within the 5 s cap, `hello.cell`/`ratio` from the terminal geometry rather than the view budget, the single `frames {as:"png",limit:2097152}` before `open`, theme forwarding, PNG `layout`/`frame` forwarding with the frame decoded and checked byte for byte (fake_tg serves a generated 1200x12 RGBA PNG, `fixtures/media/fake_png.h`, whose 76,908-char base64 crosses the plugin's 64 KiB `TG_LINE_START` so the line buffer has to grow; the chunk CRCs, IHDR and stored-deflate IDAT are all verified), a `1200x700` frame whose base64 is over the plugin's 4 MiB `TG_LINE_CAP` being dropped, logged and recovered from, `ack` echoing, block-only vs terminal `media/resize` (`TIOCSWINSZ`), close, rlimits raised to the inherited hard limits before spawning tg (compared against the test's own hard limits, so a capped runner passes), and teardown killing `fake_tg`; `fixtures/media/fake_tg.c` is the fixture
- **`test_herdr_state.c`** - Drives the built `out/plugins/herdr-state` binary against a mock Unix-socket server (message contents, repl-only gating, dead and slow sockets, state coalescing, retry, no reply to a notification)
- **`test_voice_capture_plugin.c`** - Drives the built `out/plugins/voice-capture` binary with fake `parecord`/`pw-record` scripts on `PATH` and a mock STT server (manifest, missing recorder, recorder order and flags, silence, recorder exit, submit, HTTP error, config from `$HOME` under `SCAFFOLD_HOME`, abandon while recording and while transcribing (from the mock server's request callback), recorder `SIGPIPE` disposition, recording child or plugin killed mid-clip, wall-clock deadline with and without speech, `Authorization: Bearer` sent but never shown, connection error, blank transcript, startup sweep)
- **`test_voice_capture.c`** - Voice-capture core: config parsing, pause detection (all-zero stop at 2 s, dead-mic check (all zeros vs low noise vs speech), no-speech stop at the 30 s default, gated, paused, capped, partial frames), WAV header, transcription parsing, `voice_wait_child()` abandonment (stdin line, closed fd, whole process group) and group kill after the child exits or is killed, `voice_transcribe()` against the mock API server (including the 1 MiB body cap) and the macOS microphone authorization mapping
- **`test_speak.c`** - Speak plugin config parsing and rejection notes, endpoint redaction, text cleanup, chunking and request body
- **`test_speaker.c`** - Speak plugin speaker child against the mock HTTP server and fake `paplay`/`pw-play` scripts (chunk order, stop and death-pipe kill the player's group, death pipe aborts an in-flight request, request failures logged without the API key, player failures logged with the player's name and first stderr line, fds 0/1 off the caller's pipes, no inherited fds reach the player, `speaker_say` result, setup and child-exit reasons and abandonment, non-http endpoints refused, endpoint credentials kept out of errors, stale-directory sweep)
- **`test_speak_plugin.c`** - Drives the built `out/plugins/speak` binary with fake players and the mock HTTP server (manifest, `/speak` results and turn-on failure, the `speak_mode` tool and the `context_enhance` state line, final answers only, hook replies before playback, stopping on user input, interrupted turn, `/speak stop`, stdin EOF and SIGTERM, SIGTERM during turn-on, turn-on abandonment, one player after rapid answers, the next answer after a failed one, a failed speaker start logged, parse errors for unparseable lines, endpoint named in connection failures, timestamped log lines)
- **`test_speak_cancel.c`** - Ctrl+C during `/speak` turn-on while synthesis is in flight, through `slash_command_dispatch`, the plugin manager and the real `out/plugins/speak` binary against a socket that never answers (the plugin logs `notifications/cancelled`, the request is aborted, nothing is played, speech stays off, no speaker directory remains, the next request is answered)
- **`test_turn_end.c`** - `initialize` mode/session id and `turn_end` firing once per turn (completed, interrupted, error, context full) through the async executor; after a Ctrl+C the executor waits for the `turn_end` reply, and a Ctrl+C while it hangs cuts it short
- **`test_hook_dispatcher.c`** - Hook dispatch tests (11 tests: no-plugin, no-subscriber, priority ordering, uninitialized skip)

#### `test/mcp/` - MCP Integration Tests
- **`test_mcp_client.c`** - MCP config loading tests
- **`test_mcp_config_discovery.c`** - Source precedence, both `~/.claude.json` shapes, type inference, env expansion, trust persistence
- **`test_mcp_negotiation.c`** - Era negotiation, headers, SSE replies, HTTP+SSE fallback, 401 handling and stdio framing against `mock_mcp_http_server.c` and a shell-script stdio server
- **`test_mcp_sse_parser.c`** - SSE parser tests
- **`test_mcp_startup.c`** - Server stderr capture to the log file, summary counts, background connect and late tool registration
- **`test_mcp_oauth.c`** - Challenge parsing, discovery, dynamic registration, authorization URL, binding storage, callback page escaping
- **`test_mcp_signin.c`** - Sign-in flow against the mock OAuth server: code exchange with `resource`, client caching, state and issuer checks, error parameter, cancel
- **`test_mcp_oauth_connect.c`** - Token use at connect, refresh on 401, expired refresh, insufficient scope, non-interactive reasons, live reconnect, sign-out

#### `test/messaging/` - Messaging Tests
- **`test_message_poller.c`** - Message poller background thread tests
- **`test_notification_formatter.c`** - Notification formatting tests, including subagent and background task completions

#### `test/utils/` - Utility Tests
- **`test_output_formatter.c`** - Output formatting tests
- **`test_prompt_loader.c`** - Prompt loading tests
- **`test_skills.c`** - Skill frontmatter parsing, discovery precedence and rendering tests
- **`test_config.c`** - Configuration system tests
- **`test_json_output.c`** - JSON output mode tests
- **`test_log.c`** - Structured logging system tests (level/module filtering, parsing)
- **`test_debug_output.c`** - Debug output tests
- **`test_app_home.c`** - Application home directory management tests
- **`test_project_scope.c`** - Project root resolution and index naming tests
- **`test_pipe_notifier.c`** - Pipe notifier async notification tests
- **`test_terminal.c`** - Terminal abstraction tests

#### `test/agent/` - Agent Module Tests
- **`test_prompt_mode.c`** - Prompt mode enum and parsing tests
- **`test_self_section.c`** - System prompt self-description against a shell-script plugin: built-in commands, plugin command and tool lines, shadowed plugin commands, non-REPL output, nothing listed without plugins
- **`test_context_mode_injection.c`** - Context mode injection tests
- **`test_parallel_batch.c`** - Parallel batch execution tests
- **`test_goal_progress.c`** - Goal progress channel tests (publish/subscribe project scoping, event-to-display-line formatting, REPL quit warning text)

#### `test/ui/` - UI Component Tests
- **`test_slash_commands.c`** - Slash command registry tests including SLASH_NOT_FOUND return, repl_should_forward_to_llm helper, `/clear`/`/new` session reset and `/compact` output, duplicate refusal and plugin command registration
- **`test_plugin_command.c`** - Plugin slash commands against a shell-script plugin: output and error rendering, a notice beside output or error, timeout, late responses discarded by id, Ctrl-C abort, and `submit` handling
- **`test_ui_capture.c`** - fd capture: a stray stderr line becomes one transcript line, a partial line flushes after quiet, stop restores the fds, an abort while capturing still reaches the real stderr, 1 MB of stderr while 1000 text deltas stream finishes in order within 5 s, and the terminal sink keeps `terminal_columns()` on the terminal, and a theme warning raised while the terminal sink opens reaches stderr
- **`test_ui_sinks.c`** - The C API and plain sink: turn text and footer, notices and tool lines, tables, JSON mode, `ui_printf` buffering and threads; through the real `display_*` entry points, one blank line at thinking→answer, answer→tool→answer, a notice mid-stream and a cancel, and a buffered response renders its markdown
- **`test/stubs/ui_stub.c`** - The UI's C API as plain stdio, for standalone tests that link library code without the UI
- **`test_repl_tty.cpp`, `repl_tty_child.c`** - The interactive REPL in a child process on a pty (`openpty`) against the mock API server, read back through `VtScreen`: typing during a reply survives, the footer after `/recap`, tool then reply, one cancel notice for a cancelled follow-up round, Ctrl-C ending a turn whose Python tool loops forever, Ctrl+C cancelling a turn and its background task with steering kept in the prompt, idle Ctrl-C clearing the input and cancelling a running background task, a bare /mode opens a list on the active mode whose pick switches mode, and Esc or Ctrl-C closes it and returns the prompt, a resize mid-stream keeps rows within the new width on the alternate screen, the REPL holds the alternate screen and mouse reporting until `exit`, Ctrl+Z (CSI u) leaves and re-enters the screen, and PgUp shows the jump pill that Ctrl+End clears; with a FIFO-driven `notifier` plugin, `input/submit` at an idle prompt starts a turn, during the plugin's own tool call steers it into the next request, and as `/help` reaches the model as text; `status/set` shows in the footer and `""` clears it; `notice` prints `notifier: <text>`; Ctrl-C idle and mid-turn each send `notifications/interrupt`
- **`test_mcp_commands.c`** - /mcp output
- **`test_agent_commands.c`** - /agents command tests; the supervisor and subagent tables carry every field
- **`test_goal_commands.c`** - /goals command tests
- **`test_mode_commands.c`** - /mode command tests
- **`test_model_commands.c`** - /model command tests (usage, list, model switching)
- **`test_task_commands.c`** - /tasks command tests; `/tasks` and `/tasks ready` render tables with every field

#### `test/updater/` - Updater Tests
- **`test_updater.c`** - Self-update system tests
- **`test_plugin_updater.c`** - Plugin update checking and installation tests

#### `test/orchestrator/` - Orchestrator Tests
- **`test_orchestrator.c`** - Supervisor process lifecycle tests (22 tests: spawn, heartbeat/zombie-aware liveness, kill, reap, stale PID cleanup, respawn of killed supervisors, logged spawn)
- **`test_role_prompts.c`** - Role-based system prompt tests (17 tests: built-in roles, file overrides, unknown role fallback)
- **`test_goap_lifecycle.c`** - GOAP lifecycle integration test (7 tests: full supervisor workflow simulation, readiness ordering, parallel readiness, world state accumulation, multi-goal isolation, replanning, orphaned-worker recovery)
- **`test_goap_state.c`** - GOAP state evaluation tests (precondition checking, progress tracking, NULL/empty/malformed JSON edge cases, checked keys, case sensitivity, goal_state validation)
- **`test_check_runner.c`** - Check runner tests (one ledger row per run, commit and dirty-tree recording inside and outside git, git-root working directory, ledger-backed progress and latest results)

#### `test/` - Root-Level Tests
- **`test_darray.c`** - Dynamic array implementation tests
- **`test_ptrarray.c`** - Pointer array implementation tests
- **`test_document_chunker.c`** - Document chunking algorithm tests
- **`test_memory_management.c`** - Memory management tests; `/memory list` and `/memory search` render a table with every chunk field
- **`test_libagent_header.c`** - Library public API header compilation test

#### Test Infrastructure
- **`test/unity/`** - Unity testing framework (vendored)
- **`mock_api_server.c/h`** - Mock API server for testing; `mock_api_server_last_headers()` returns the last request's request line and headers
- **`mock_embeddings.c/h`** - Mock embeddings for deterministic vector testing
- **`mock_embeddings_server.c/h`** - Mock embeddings HTTP server
- **`mock_embeddings_service.c`** - Mock embeddings service for DI
- **`test/updater/mock_http.c`** - Mock HTTP for updater tests
- **`test/fixtures/test.jpg`** - Test image fixture for image attachment tests
- **`test/stubs/`** - Test stubs for isolated unit testing (scaffold_stub, services_stub, output_formatter_stub, python_tool_stub)

---

## Key Architectural Components

### 1. Library-First Architecture
The codebase follows a library-first design where all core functionality lives in `lib/`:
- **libagent.h**: Public API header that exposes the entire library
- **src/scaffold/main.c**: CLI wrapper that parses arguments and invokes lib/agent/agent.h
- This enables embedding scaffold functionality in other programs

### 2. Agent Abstraction (lib/agent/)
The agent module provides a clean lifecycle API:
- **Agent**: High-level wrapper with mode-based execution (interactive, single-shot, background, worker)
- **AgentSession**: Aggregates all components (tools, MCP, subagents, message polling, first-turn repo context flag)
- **AgentConfig**: Configuration struct with dependency injection support

### 3. Multi-Provider LLM System (lib/llm/)
Flexible provider system using the registry pattern:
- **Provider Registry**: URL-based detection for Anthropic, OpenAI, and local servers
- **Model Registry**: Pattern-based model capability detection
- **Embedding Provider Registry**: Parallel system for embedding APIs

### 4. Tool System (lib/tools/)
Safe, extensible tool execution framework:
- **Tool Registry**: Dynamic tool registration and JSON-based execution
- **Tool Extensions**: Plugin system for external tools (e.g., Python from src/)
- **Result Builder**: Standardized response formatting
- **Native Tools**: Memory, todos, PDFs, vector DB, subagents, messaging

### 5. Vector Database Integration (lib/db/)
Layered persistence architecture:
- **Vector DB**: HNSWLIB-based similarity search with thread-safe access
- **Document Store**: High-level document management with embedding integration
- **Metadata Store**: Separate JSON persistence for chunk metadata

### 6. Session Management (lib/session/)
Conversation lifecycle handling:
- **Conversation Tracker**: History persistence with vector DB integration
- **Token Manager**: Dynamic token allocation and context trimming
- **Compactor**: Intelligent conversation compression preserving tool sequences

### 7. Service Container (lib/services/)
Dependency injection for testability:
- **Services**: Container holding message store, vector DB, embeddings, task store
- Supports both singleton instances and custom injected services

### 8. MCP Protocol Integration (lib/mcp/)
Model Context Protocol support:
- **Multi-Transport**: STDIO (local processes), HTTP, and SSE connections
- **Era negotiation**: modern (`_meta` per request) or legacy (`initialize`, `Mcp-Session-Id`, HTTP+SSE), resolved per server at connect time
- **Dynamic Discovery**: Tools fetched via JSON-RPC at connection time
- **OAuth**: HTTP servers sign in through `mcp_signin.c` (started from the `/mcp` panel); tokens live in `oauth2.db` and are attached by the HTTP transport, which refreshes once on a 401. Runs without a user (`MCPClient.sign_in_available` = 0) never prompt; they report "needs sign-in (run scaffold and use /mcp)"
- **Background connect**: `mcp_client_start_connect()` runs one thread per server in interactive sessions; status, `mcp_client_snapshot()` and `mcp_format_summary()` expose it (used by the startup summary and `/mcp`)
- **Namespaced Tools**: Registered as `mcp_{servername}_{toolname}`

### 9. Configuration System (lib/util/config.c)
Centralized configuration:
- **Priority**: User config -> Environment -> Defaults (a project `scaffold.config.json` contributes only `mcpServers`)
- **Auto-Generation**: Creates config from environment variables
- **MCP Config**: `mcpServers` merged from the four sources in `mcp_config_discovery.c`

---

## Development Workflow

1. **Core Logic**: Start with `lib/agent/agent.h` for agent lifecycle
2. **CLI Integration**: See `src/scaffold/main.c` for argument parsing
3. **Tool Development**: Add new tools in `lib/tools/` with corresponding tests
4. **LLM Integration**: Extend providers in `lib/llm/providers/` or models in `lib/llm/models/`
5. **Python Tools**: Add to `src/tools/python_defaults/` or user's `~/.local/scaffold/tools/`
6. **Testing**: Every module has corresponding tests in the `test/` directory structure

## Build System

- **Main Build**: `./scripts/build.sh` - Builds the complete application
- **Testing**: `./scripts/run_tests.sh` - Runs the full test suite
- **Memory Check**: `make check-valgrind` - Runs Valgrind memory analysis
- **Clean**: `./scripts/build.sh clean` - Removes build artifacts
- **C++20 tests**: `def_test_cxx` in `mk/tests.mk` builds a `test/**/*.cpp` Unity test with `CXXFLAGS_TUI` and links it with `cosmoc++` against the listed `lib/ui/tui` objects (no libagent)
