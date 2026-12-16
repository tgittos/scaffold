# Memory System

Scaffold has a persistent long-term memory backed by SQLite full-text search and a vector database. It can store, search, and retrieve information across sessions by keywords and semantic similarity.

## How it works

When scaffold remembers something, it:

1. Stores the content and metadata in `~/.local/scaffold/scaffold.db`, where an FTS5 index makes it keyword-searchable
2. When embeddings are configured, generates a vector embedding of the content (via OpenAI's embedding API or a local embedding service) and adds it to an HNSWLIB vector index

When scaffold needs to recall information, it runs a hybrid search: a keyword search ranked by BM25 and, when embeddings are configured, a semantic search over the embeddings. The two rankings are merged with reciprocal rank fusion, so a memory that matches both ways ranks first. Exact tokens such as identifiers and error codes (`vector_db_get_vector`, `EAGAIN`) match through the keyword search. Without embeddings, memory still works: `remember` stores the text without a vector and recall uses the keyword search alone. The semantic leg drops hits whose cosine distance (1 - cosine similarity) exceeds 0.5, so an unrelated query's semantic leg returns nothing rather than the nearest neighbour. In hybrid mode the keyword leg is unaffected: an exact token match is always kept.

## Scopes

Memories and conversation history are scoped to the project scaffold was started in. The project is the nearest directory at or above the working directory that contains a `.git` entry (a repository or a git worktree), or the working directory itself when there is none. Subdirectories of a repository share its scope; each worktree has its own.

| Scope | Index | Holds |
|-------|-------|-------|
| `project` | `memory_<dir>_<hash>` | Facts about the current project |
| `user` | `memory_user` | Preferences that apply in every project |
| history | `conversations_<dir>_<hash>` | Recent conversation turns, recapped at startup |

`<dir>` is the project directory's name and `<hash>` is a hash of its absolute path.

## Memory tools

The LLM has three memory tools available:

### `remember`

Stores information in long-term memory. The result includes the `memory_id` and `"vector": true|false`, which says whether an embedding was stored.

```
"Remember that this project uses PostgreSQL 15 and all queries should use parameterized statements."
```

Parameters:
- `content` (required) -- The information to store
- `type` (optional) -- Category: `user_preference`, `fact`, `instruction`, `correction`
- `source` (optional) -- Origin: `conversation`, `web`, `file`
- `importance` (optional) -- Level: `low`, `normal`, `high`, `critical`
- `scope` (optional, default `project`) -- `project` or `user`
- `source_message_ids` (optional) -- Ids of earlier messages in this project's conversation index that the memory comes from. An id that is not in the index fails the call and nothing is stored.

Every memory records where it came from. Its metadata gets the `session_id` and `derived_from`, a list of `{"index": <conversation index>, "id": <message id>}`: the user message that opened the current turn, the latest assistant reply in that turn, then any `source_message_ids`.

### `recall_memories`

Searches for relevant memories by keywords and semantic similarity.

```
"What database does this project use?"
```

Parameters:
- `query` (required) -- What to search for
- `k` (optional, default 5) -- Number of results to return

Searches the project and user scopes together and returns memories ranked by fused score (higher is better), each with its `scope` and metadata.

A memory whose source messages were deleted carries `"source_missing": true`. A memory stored before sources were recorded carries `"provenance": "none"` and cannot be checked. To check a memory, fetch its sources with `vector_db` `get_documents` (`index_name` and `ids` from `derived_from`), which returns `{"documents": [...], "missing": [ids]}` with documents in the order the ids were given. Memories never expire on their own: if the source no longer supports a memory, delete it with `forget_memory`.

### `forget_memory`

Deletes a specific memory by ID. IDs are per scope, so pass the `scope` that `recall_memories` reported (default `project`).

## Interactive memory management

Use the `/memory` slash command for direct memory management:

```bash
# List memories in the current project's index
/memory list

# Search for memories about databases
/memory search database configuration

# View full details of a memory
/memory show 42

# Edit a memory's metadata
/memory edit 42 importance critical

# Edit a memory's content (auto re-embeds)
/memory edit 42 content "Project uses PostgreSQL 16 (upgraded from 15)"

# View every index: kind, document and vector counts, date range
/memory indices

# View statistics for an index
/memory stats memory_user

# List this project's conversation sessions with sizes
/memory sessions

# Preview, then delete, sessions last active more than 30 days ago
/memory sessions prune 30
/memory sessions prune 30 --confirm

# Delete one session (--confirm is needed for the current one)
/memory sessions delete 4fb5eef2-6dff-4755-b7a3-1e117d047c0d
```

## Sessions

Each conversation message is stored with the id of the session that wrote it. The `vector_db` tool can list an index's sessions with `list_sessions` (newest first, 20 by default), each with its date range, message count, size in bytes, how many messages have a vector, whether it is the current session, and the first 200 characters of its first user message. `delete_index` removes an index's messages and its files; it refuses this project's conversation index. `delete_session` deletes one session's messages from this project's conversations; deleting the current session needs `confirm: true`. `prune_sessions` with `older_than_days` lists the sessions last active before that, skipping the current session and `legacy` (unless `include_legacy`), and deletes them only with `confirm: true`. Messages stored before session ids existed are grouped as one `legacy` session. `search_by_time` (newest first, all time by default) and `search_text` take a `session_id`, so a whole session can be read back; these operations and `get_documents` default to this project's conversation index; `legacy` selects the messages without one.

## Context enhancement

Scaffold automatically enhances each prompt with relevant memories. Before sending your message to the LLM, it:

1. Embeds your message
2. Searches the project and user memory scopes for relevant entries
3. Includes the most relevant memories as context

This means scaffold remembers things across sessions without you needing to repeat yourself.

## Storage locations

| Data | Path | Format |
|------|------|--------|
| Vector indices | `~/.local/scaffold/*.index` | HNSWLIB binary |
| Index metadata | `~/.local/scaffold/*.meta` | JSON |
| Documents | `~/.local/scaffold/scaffold.db` (`documents`, `document_indexes`, `documents_fts`) | SQLite + FTS5 |

Documents written by earlier versions as `documents/{index}/doc_{id}.json` files are imported into `scaffold.db` on startup, keeping their ids and timestamps. The JSON files are deleted once their index has imported completely; if any file cannot be read, that index's files are all kept and the import is retried on the next start.

Documents are stored even when no embedding can be computed (embeddings disabled, a failed embedding call, or a dimension that no longer matches the index). Such rows are kept without a vector and remain visible to keyword search and to time-ordered reads such as the conversation history.

## Embedding providers

Scaffold supports two embedding providers:

### OpenAI (default)

Uses `text-embedding-3-small` (1536 dimensions) by default. The actual dimension is resolved by probing the configured model on first use, so any model dimension works; if the probe fails, embedding-based search is disabled for the session. Configure with:

```json
{
  "embedding_api_url": "https://api.openai.com/v1/embeddings",
  "embedding_model": "text-embedding-3-small"
}
```

### Local embeddings

Point at a local embedding server (LM Studio, Ollama, omlx). No API key is needed:

```json
{
  "embedding_api_url": "http://localhost:1234/v1/embeddings",
  "embedding_model": "all-MiniLM-L6-v2"
}
```

Supported local models include Qwen3-Embedding, all-MiniLM, all-mpnet, and others. The vector dimension is resolved from the model via a probe on first use (no per-model configuration needed).
