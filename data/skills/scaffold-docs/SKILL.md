---
name: scaffold-docs
description: Scaffold's own user documentation, shipped inside the binary and matching this version. Use when configuring, troubleshooting or explaining scaffold itself (config.json keys, providers and models, reasoning effort, CLI flags, the REPL, MCP servers, memory, plugins, custom tools, autonomous mode), instead of reading scaffold's source code.
---

# Scaffold documentation

These files are embedded in the scaffold binary. Open them with `read_file`, `list_dir` and `search_files`: only scaffold's own tools can see `/zip`, so `shell` commands such as `ls` or `cat` report it missing.

- `/zip/docs/getting-started.md`: installation, first run, basic usage
- `/zip/docs/configuration.md`: config.json keys and precedence, provider detection from `api_url`, local servers, model configs, `effort`, embeddings
- `/zip/docs/cli-reference.md`: every command-line flag
- `/zip/docs/interactive-mode.md`: the REPL: slash commands, image attachments, session controls, status line
- `/zip/docs/autonomous-mode.md`: goals, supervisors, worker roles, GOAP planning, monitoring and failure handling
- `/zip/docs/mcp.md`: MCP server configuration, trust prompt, sign-in
- `/zip/docs/memory.md`: memories, conversation history, search
- `/zip/docs/plugins.md`: the JSON-RPC plugin system
- `/zip/docs/custom-tools.md`: custom Python tools and worker role prompts
- `/zip/docs/secret-tee.md`: the secret-redacting `tee`
- `/zip/docs/building-from-source.md`: building scaffold with Cosmopolitan

The docs link to each other with relative paths: `[MCP](mcp.md)` is `/zip/docs/mcp.md`.
