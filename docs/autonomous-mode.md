# Autonomous Mode

Scaffold's autonomous mode is what makes it different from other AI coding tools. Instead of assisting you line by line, it operates like a small software team -- planning, building, testing, and reviewing without intervention.

## Architecture

Three layers of agents coordinate to build your software:

```
Orchestrator (you talk to this)
  |
  +-- Goal Supervisor (one per goal, long-lived)
  |     |
  |     +-- Worker (implementation)
  |     +-- Worker (testing)
  |     +-- Worker (code review)
  |
  +-- Goal Supervisor
        |
        +-- Worker (implementation)
        +-- Worker (architecture review)
```

### The orchestrator

The orchestrator is the top-level agent. When you describe what you want, it:

1. Decomposes your description into a sequence of **goals**
2. Defines explicit **completion criteria** for each goal (boolean assertions like "routes_defined: true")
3. Starts each goal's **supervisor** in sequence
4. Advances to the next goal when the current one is verified complete

The orchestrator never writes code. It plans and manages.

### Goal supervisors

Each goal gets a dedicated supervisor process. Supervisors use [GOAP (Goal-Oriented Action Planning)](https://en.wikipedia.org/wiki/Goal-oriented_action_planning) to reason about progress:

- **Goal state**: A set of boolean assertions that define "done" (e.g., `{"database_schema_exists": true, "migrations_run": true, "tests_passing": true}`)
- **World state**: The current reality -- which assertions are satisfied
- **Actions**: Steps to take, with preconditions and effects

The supervisor dispatches workers until the world state satisfies the goal state. If a worker fails, the supervisor adapts -- it can retry, try a different approach, or escalate.

Supervisors persist their state to SQLite. If a supervisor crashes, it recovers from its last known state and resumes where it left off.

Each supervisor writes a heartbeat to its goal on every loop tick (at most 10s apart). A supervisor counts as alive only while its process exists and its heartbeat is less than 30s old; otherwise `/goals` shows the goal as `stalled` and the next `scaffold` launch in that project respawns it. Supervisor output goes to `~/.local/scaffold/logs/supervisor-<goal_id>.log` at `info` level; `/goals <id>` prints the path.

Goals are scoped to the project they were created in (the nearest `.git` ancestor of the working directory). `/goals` lists only that project's goals, and respawn only restarts that project's supervisors, so two projects with active goals never touch each other's work.

When a supervisor restarts, work items still marked as assigned belong to workers that died without reporting. Recovery returns them to the queue (or fails them once their attempts run out) so they stop holding worker slots. If nothing is running and the goal is still incomplete after two consecutive idle ticks, the supervisor re-prompts the model with the current world state instead of waiting on nothing. Notification ticks don't count toward that, and re-prompts that produce no work are capped -- a model that never creates an action makes the supervisor exit rather than re-prompt forever.

### Live progress

While a supervisor works in the background, an interactive `scaffold` session in the same project shows its progress between prompts -- phase changes, actions starting, finishing, or failing -- without you having to run `/goals` yourself. In `--json` mode these arrive as `goal_progress` system events instead of plain lines, so stdout stays JSON-only.

If you quit (`quit`, `exit`, or Ctrl-D) while goals are still running, scaffold prints a reminder before exiting so background work isn't forgotten:

```
2 goals still running in the background (todo-web-app, api). Run scaffold here and /goals to check on them.
```

### Workers

Workers are fast, focused, and disposable. Each one handles a single task:

- Write a migration
- Implement an endpoint
- Run the tests
- Fix the bug the tests found
- Review the code for security issues

Workers are assigned **roles** with specialized system prompts. When a worker finishes, it reports back to its supervisor and exits.

## Worker roles

Six built-in roles shape how workers approach their tasks:

| Role | Behavior |
|------|----------|
| `implementation` | Build and modify code. Read existing patterns first. Ensure memory safety. Test changes. No TODOs or placeholders. |
| `testing` | Write and run tests. Cover happy path, edge cases, and error conditions. Follow existing test patterns. Run the full suite and report its pass/fail counts. |
| `code_review` | Review for quality, security, and correctness. Read beyond the diff, verify each candidate issue, and report only confirmed defects with the line that proves each. Read-only. |
| `architecture_review` | Evaluate module boundaries, dependencies, coupling. Check for circular dependencies and abstraction leaks. Read-only. |
| `design_review` | Assess UX/UI decisions, API surface design, data model choices. Check for consistency and completeness. Read-only. |
| `pm_review` | Verify implementation matches requirements. Check edge cases, error states, and acceptance criteria. Read-only. |

### Custom role prompts

Override built-in roles or create new ones by placing markdown files in:

```
~/.local/scaffold/prompts/<role>.md
```

For example, `~/.local/scaffold/prompts/implementation.md` would override the built-in implementation role prompt. Role names must be alphanumeric with hyphens and underscores.

## GOAP in detail

### Goals

A goal is a named objective with explicit completion criteria:

```json
{
  "name": "Set up authentication",
  "description": "Implement JWT-based auth with login, signup, and protected routes",
  "goal_state": {
    "auth_middleware_exists": true,
    "login_endpoint_works": true,
    "signup_endpoint_works": true,
    "protected_routes_gated": true,
    "auth_tests_passing": true
  }
}
```

### Checked assertions

An assertion can carry a check: a shell command whose exit status decides it, instead of the supervisor marking it true.

```json
"goal_state": {
  "auth_middleware_exists": true,
  "auth_tests_passing": {"check": "npm test -- auth"}
}
```

The command runs with `/bin/sh -c` in the project directory (the nearest git root). Exit 0 means the assertion holds; any other status, or running longer than `check_timeout` seconds, means it does not. A checked assertion cannot be set through world state. A goal with checks completes only when the supervisor's `check_complete` call runs every check, they all pass, and every other assertion is true. Every run is recorded with its exit status, the commit it ran against and the end of its output, and `/goals <id>` shows each check's latest result.

Checks guard against a model claiming work is done; they do not sandbox anything. A worker can still edit the files a check runs, or write the goal database directly.

### Actions

Actions are the steps to achieve a goal. They can be **compound** (containing sub-actions) or **primitive** (dispatched to a worker):

```
[compound] Implement auth system
  [primitive] Create user model and migration
  [primitive] Implement JWT token generation
  [primitive] Build login endpoint
  [primitive] Build signup endpoint
  [primitive] Add auth middleware
[compound] Verify auth system
  [primitive] Write auth unit tests
  [primitive] Run integration tests
  [primitive] Code review auth module
```

Actions have:
- **Preconditions**: World state assertions that must be true before the action can run
- **Effects**: World state assertions that become true when the action completes
- **Role**: Which worker role executes it (implementation, testing, etc.)

### World state

World state is a set of boolean assertions that track what exists:

```json
{
  "user_model_exists": true,
  "jwt_generation_works": true,
  "login_endpoint_works": true,
  "signup_endpoint_works": false,
  "auth_middleware_exists": false,
  "auth_tests_passing": false
}
```

Supervisors update world state as workers complete actions. When world state satisfies goal state, the goal is complete. Checked assertions are never part of world state; see [Checked assertions](#checked-assertions).

### Persistent goals

Goals can be marked as **persistent**, meaning they stay active across supervisor wake cycles. This is useful for ongoing objectives like "keep tests passing" or "maintain code quality".

### Summary notes

Supervisors can attach summary notes to goals for context recovery. When a supervisor restarts after a crash, it reads the summary to understand what happened before.

## Monitoring autonomous execution

While scaffold is building, use slash commands to watch progress:

```bash
# See all goals and their completion percentage
/goals

# Deep-dive into a specific goal's action tree
/goals <id>

# See what workers are doing right now
/agents

# Check the task queue
/tasks
```

## Concurrency

- Multiple workers can run in parallel within a goal (up to `max_workers_per_goal`, default 3)
- A worker is killed if it runs longer than `subagent_timeout` (default 3600s, 60 minutes; `0` disables the timeout)
- Goals execute sequentially by default (the orchestrator advances one at a time)
- Workers are isolated processes -- they don't share memory with each other
- Inter-agent communication happens through a SQLite-backed message store

## Failure handling

- **Worker failure**: The supervisor is notified and can retry, dispatch a different worker, or adapt its plan
- **Supervisor crash**: Recovers from SQLite-persisted state and resumes
- **Orphaned actions**: On startup, supervisors detect and recover actions that were running when a previous instance crashed
- **Stale PIDs**: The orchestrator detects dead supervisor processes and cleans up

## Problem reports

Any agent, including supervisors and workers running unattended, can call `report_problem` when something in its task or environment is broken: a missing file, a credential that doesn't work, a tool that fails without an error, or contradictory instructions. Each report is appended as one JSON line to `~/.local/scaffold/problems.jsonl` (under `--home` if set) with `timestamp`, `session_id`, `cwd`, `problem` and `details`, and shows as a warning notice in the session that made it. Read the file after an autonomous run to find problems with your setup that the agents worked around.
