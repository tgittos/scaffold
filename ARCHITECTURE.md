# Scaffold Architecture

Scaffold is a portable C-based AI assistant that provides a consistent interface across multiple LLM providers with an extensible tools system, persistent memory capabilities, and semantic document processing.

## System Architecture

```mermaid
graph TB
    %% User Interface Layer
    CLI[Command Line Interface<br/>main.c] --> Core[Agent Core<br/>agent.c/h]
    CLI --> MemoryCommands[Memory Commands<br/>lib/ui/memory_commands.c/h]

    %% Core Application Layer
    Core --> Session[Session Manager<br/>session_manager.c/h]
    Core --> ConfigSystem[Config System<br/>config.c/h]
    Core --> MCPClient[MCP Client<br/>mcp_client.c/h]
    Core --> ContextEnhancement[Context Enhancement<br/>context_enhancement.c/h]
    Core --> RecapModule[Recap Generator<br/>recap.c/h]
    Core --> StreamingHandler[Streaming Handler<br/>streaming_handler.c/h]
    Core --> ToolExecutor[Tool Executor<br/>tool_executor.c/h]

    %% MCP Integration
    MCPClient --> MCPServers[MCP Server Connections<br/>STDIO/HTTP/SSE]
    MCPClient --> ToolRegistry

    %% LLM Integration Layer
    Core --> LLMProvider[LLM Provider Abstraction<br/>llm_provider.c/h]
    LLMProvider --> ProviderRegistry[Provider Registry]

    ProviderRegistry --> Anthropic[Anthropic Provider<br/>anthropic_provider.c]
    ProviderRegistry --> OpenAI[OpenAI Provider<br/>openai_provider.c]
    ProviderRegistry --> LocalAI[Local AI Provider<br/>local_ai_provider.c]

    %% Model Capabilities
    LLMProvider --> ModelCaps[Model Capabilities<br/>model_capabilities.c/h]
    ModelCaps --> ModelRegistry[Model Registry<br/>model_registry.c]
    ModelCaps --> GPTModel[GPT Format<br/>gpt_model.c]
    ModelCaps --> ClaudeModel[Claude Format<br/>claude_model.c]

    %% Tools System
    Core --> ToolsSystem[Tools System<br/>tools_system.c/h]
    ToolsSystem --> ToolRegistry[Tool Registry]

    ToolRegistry --> PythonTool[Python Tool<br/>python_tool.c/h]
    ToolRegistry --> PythonFileTools[Python File Tools<br/>python_tool_files.c/h]
    ToolRegistry --> TodoTool[Todo Tool<br/>todo_tool.c/h]
    ToolRegistry --> MemoryTool[Memory Tool<br/>memory_tool.c/h]
    ToolRegistry --> PDFTool[PDF Tool<br/>pdf_tool.c/h]
    ToolRegistry --> VectorDBTool[Vector DB Tool<br/>vector_db_tool.c/h]
    ToolRegistry --> SubagentTool[Subagent Tool<br/>subagent_tool.c/h]
    ToolRegistry --> MessagingTool[Messaging Tool<br/>messaging_tool.c/h]
    ToolRegistry --> GOAPTools[GOAP Tools<br/>goap_tools.c/h]
    ToolRegistry --> OrchestratorTool[Orchestrator Tools<br/>orchestrator_tool.c/h]

    PythonFileTools --> PythonDefaults[Python Defaults<br/>python_defaults/]
    TodoTool --> TodoManager[Todo Manager<br/>todo_manager.c/h]
    TodoTool --> TodoDisplay[Todo Display<br/>todo_display.c/h]

    %% Vector Database System
    VectorDBTool --> VectorDBService[Vector DB Service<br/>vector_db_service.c/h]
    MemoryTool --> VectorDBService
    PDFTool --> VectorDBService
    MemoryCommands --> VectorDBService

    VectorDBService --> DocumentStore[Document Store<br/>document_store.c/h]
    VectorDBService --> VectorDB[Vector Database<br/>vector_db.c/h]
    VectorDB --> HNSWLib[HNSWLIB Library<br/>hnswlib_wrapper.h]

    %% Embeddings System
    VectorDBTool --> EmbeddingsService[Embeddings Service<br/>embeddings_service.c/h]
    MemoryTool --> EmbeddingsService
    PDFTool --> EmbeddingsService
    MemoryCommands --> EmbeddingsService

    EmbeddingsService --> EmbeddingProvider[Embedding Provider<br/>embedding_provider.c/h]
    EmbeddingProvider --> EmbedProviderRegistry[Embedding Provider Registry]
    EmbedProviderRegistry --> OpenAIEmbed[OpenAI Embeddings<br/>openai_embedding_provider.c]
    EmbedProviderRegistry --> LocalEmbed[Local Embeddings<br/>local_embedding_provider.c]
    EmbeddingProvider --> HTTPClient

    %% Document Processing
    PDFTool --> PDFExtractor[PDF Extractor<br/>pdf_extractor.c/h]
    PDFTool --> DocumentChunker[Document Chunker<br/>document_chunker.c/h]
    PDFExtractor --> PDFio[PDFio Library]

    %% Context Retrieval
    Core --> ContextRetriever[Context Retriever<br/>context_retriever.c/h]
    ContextRetriever --> VectorDBService
    ContextRetriever --> EmbeddingsService

    %% Utilities
    VectorDBTool --> ToolResultBuilder[Tool Result Builder<br/>tool_result_builder.c/h]
    MemoryTool --> ToolResultBuilder
    PDFTool --> ToolResultBuilder

    ToolsSystem --> CommonUtils[Common Utils<br/>common_utils.c/h]

    %% Session Management Layer
    Session --> ConversationTracker[Conversation Tracker<br/>conversation_tracker.c/h]
    Session --> TokenManager[Token Manager<br/>token_manager.c/h]
    Session --> ConversationCompactor[Conversation Compactor<br/>conversation_compactor.c/h]
    ConversationTracker --> DocumentStore

    %% Auth Module (MCP OAuth only)
    OAuthProvider[OpenAI OAuth Provider<br/>openai_oauth_provider.c/h] --> CallbackServer[OAuth Callback Server<br/>oauth_callback_server.c/h]
    OAuthProvider --> JWTDecode[JWT Decode<br/>jwt_decode.c/h]
    OAuthProvider --> OAuth2Store[OAuth2 Store<br/>oauth2_store.c/h]
    OAuthProvider --> FormPost[HTTP Form POST<br/>http_form_post.c/h]

    %% Network Layer
    Anthropic --> HTTPClient
    OpenAI --> HTTPClient
    LocalAI --> HTTPClient
    MCPClient --> HTTPClient
    FormPost --> HTTPClient

    HTTPClient --> APICommon[API Common<br/>api_common.c/h]

    %% Utilities Layer
    Core --> OutputFormatter[Output Formatter<br/>output_formatter.c/h]
    Core --> PromptLoader[Prompt Loader<br/>prompt_loader.c/h]
    ToolsSystem --> JSONEscape[JSON Escape<br/>json_escape.c/h]
    APICommon --> JSONEscape
    ConversationTracker --> cJSON[cJSON Library]

    Core --> LogSystem[Structured Logging<br/>log.c/h]
    LogSystem --> DebugOutput[Debug Helpers<br/>debug_output.c/h]

    %% External Dependencies
    HTTPClient --> cURL[cURL Library]
    HTTPClient --> mbedTLS[mbedTLS Library]
    VectorDB --> pthread[pthreads]
    VectorDBService --> pthread
    HNSWLib --> CPP[C++ Runtime]

    %% File System
    ConversationTracker --> FileSystem[File System<br/>CONVERSATION.md]
    PromptLoader --> PromptFile[PROMPT.md]
    ConfigSystem --> ConfigFile[Config File<br/>scaffold.config.json]
    VectorDBService --> VectorStorage[Vector Storage<br/>~/.local/scaffold/]
    DocumentStore --> DocStorage[Documents table<br/>~/.local/scaffold/scaffold.db]

    %% Styling
    classDef coreLayer fill:#e1f5fe
    classDef llmLayer fill:#f3e5f5
    classDef toolsLayer fill:#e8f5e8
    classDef sessionLayer fill:#fff3e0
    classDef networkLayer fill:#fce4ec
    classDef utilsLayer fill:#f1f8e9
    classDef vectorLayer fill:#e3f2fd
    classDef externalLayer fill:#efebe9
    classDef mcpLayer fill:#fff9c4
    classDef authLayer fill:#e8eaf6

    class CLI,Core,Session,ConfigSystem,MemoryCommands,ContextEnhancement,RecapModule,StreamingHandler,ToolExecutor coreLayer
    class LLMProvider,ProviderRegistry,Anthropic,OpenAI,LocalAI,ModelCaps,ClaudeModel,GPTModel,ModelRegistry llmLayer
    class OAuthProvider,CallbackServer,JWTDecode,OAuth2Store,FormPost authLayer
    class ToolsSystem,ToolRegistry,PythonTool,PythonFileTools,PythonDefaults,TodoTool,MemoryTool,PDFTool,VectorDBTool,SubagentTool,MessagingTool,GOAPTools,OrchestratorTool,TodoManager,TodoDisplay toolsLayer
    class ConversationTracker,TokenManager,ConversationCompactor sessionLayer
    class HTTPClient,APICommon networkLayer
    class OutputFormatter,PromptLoader,JSONEscape,DebugOutput,ToolResultBuilder,CommonUtils,ContextRetriever utilsLayer
    class VectorDBService,VectorDB,EmbeddingsService,EmbeddingProvider,EmbedProviderRegistry,OpenAIEmbed,LocalEmbed,PDFExtractor,DocumentChunker,DocumentStore vectorLayer
    class cURL,mbedTLS,FileSystem,PromptFile,ConfigFile,VectorStorage,DocStorage,HNSWLib,PDFio,pthread,CPP,cJSON externalLayer
    class MCPClient,MCPServers mcpLayer
```

## Component Data Flow

```mermaid
sequenceDiagram
    participant User
    participant CLI as main.c
    participant Core as agent.c
    participant Session as Session Manager
    participant Provider as LLM Provider
    participant Tools as Tools System
    participant VectorDB as Vector DB Service
    participant Embeddings as Embeddings Service
    participant Network as HTTP Client
    participant LLM as External LLM API
    
    User->>CLI: scaffold "remember project uses Redis"
    CLI->>Core: Initialize session
    Core->>Session: Load conversation history
    Core->>VectorDB: Initialize vector services
    Core->>Provider: Detect provider from config
    Core->>Core: Build JSON payload
    Core->>Network: Send HTTP request
    Network->>LLM: API call
    LLM->>Network: Response with tool calls
    Network->>Provider: Parse response
    Provider->>Tools: Execute tool calls (memory_tool)
    Tools->>Embeddings: Generate embeddings
    Embeddings->>Network: Embedding API call
    Network->>Embeddings: Return embeddings
    Tools->>VectorDB: Store in long-term memory
    VectorDB->>Tools: Confirm storage
    Tools->>Provider: Return tool results
    Provider->>Core: Format final response
    Core->>Session: Save conversation
    Core->>CLI: Display formatted output
    CLI->>User: Show response
```

## Key Architectural Patterns

### 1. Plugin Architecture
- **LLM Providers**: Each provider implements the `LLMProvider` interface
- **Tools**: Each tool registers with the `ToolRegistry` for dynamic execution
- **Models**: Model-specific capabilities are registered in the `ModelRegistry`
- **Vector Storage**: Pluggable vector database backends with HNSWLIB integration

### 2. Registry Pattern
```mermaid
graph LR
    Registry[Registry Pattern] --> PR[Provider Registry<br/>Dynamic provider detection]
    Registry --> TR[Tool Registry<br/>Dynamic tool execution]
    Registry --> MR[Model Registry<br/>Model capability management]
    Registry --> ER[Embedding Provider Registry<br/>Dynamic embedding providers]

    PR --> Detection[URL-based detection]
    TR --> Execution[JSON-based tool calls]
    MR --> Capabilities[Context windows, features]
    ER --> EmbedDetection[URL-based embedding detection]
```

### 3. Session-Based Design
```mermaid
graph TB
    AgentSession[Agent Session<br/>Central Context] --> SessionData[Session Data<br/>Core State]
    AgentSession --> ConvHistory[Conversation History]
    AgentSession --> ToolReg[Tool Registry]
    AgentSession --> ProvReg[Provider Registry]
    AgentSession --> TokenMgmt[Token Management]
    AgentSession --> VectorServices[Vector Services<br/>Singleton Access]
    AgentSession --> MCPClient[MCP Client<br/>External Tools]

    SessionData --> Config[Configuration]
    SessionData --> CurrentProvider[Current Provider]
    SessionData --> ModelInfo[Model Information]

    VectorServices --> VectorDBService[Vector DB Service]
    VectorServices --> EmbeddingsService[Embeddings Service]

    MCPClient --> MCPTools[Discovered Tools<br/>mcp_servername_toolname]
    MCPClient --> MCPServers[Server Connections]
```

### 4. Service Layer Pattern
```mermaid
graph TB
    Services[Service Layer<br/>Singleton Management] --> VectorDBSvc[Vector DB Service<br/>Thread-safe singleton]
    Services --> EmbeddingsSvc[Embeddings Service<br/>API abstraction]
    Services --> TaskStoreSvc[Task Store<br/>SQLite-backed]
    Services --> GoalActionSvc[Goal/Action Stores<br/>Shared SQLite DAL]
    Services --> MessageStoreSvc[Message Store<br/>Inter-agent IPC]

    VectorDBSvc --> IndexMgmt[Index Management<br/>Multiple indices]
    VectorDBSvc --> VectorOps[Vector Operations<br/>CRUD operations]
    VectorDBSvc --> Search[Similarity Search<br/>K-NN queries]
    VectorDBSvc --> DocStore[Document Store<br/>SQLite persistence]
    VectorDBSvc --> MetaStore[Metadata Store<br/>Chunk metadata]

    EmbeddingsSvc --> EmbedRegistry[Embedding Provider Registry]
    EmbedRegistry --> OpenAIEmbed[OpenAI Provider<br/>text-embedding-3-small]
    EmbedRegistry --> LocalEmbed[Local Provider<br/>LMStudio/Ollama]
```

## Module Dependencies

```mermaid
graph TB
    Core[Core Layer<br/>agent.c/h] --> LLM[LLM Layer]
    Core --> Tools[Tools Layer]
    Core --> Session[Session Layer]
    Core --> Utils[Utils Layer]
    Core --> Vector[Vector Layer]
    Core --> MCP[MCP Layer]
    Core --> Plugin[Plugin Layer<br/>JSON-RPC 2.0]
    Core --> IPC[IPC Layer<br/>Inter-Agent Messaging]

    CLI[CLI Layer<br/>main.c] --> Core
    CLI --> Auth[Auth Layer<br/>OAuth2/PKCE]

    MCP --> Network[Network Layer]
    MCP --> Tools

    LLM --> Network
    LLM --> Utils

    Auth --> Network
    Auth --> DB

    Plugin --> IPC
    Plugin --> Tools

    Tools --> Utils
    Tools --> Vector

    Session --> Utils
    Session --> Vector

    Core --> Orchestrator[Orchestrator Layer<br/>Supervisor/Worker]
    Core --> Workflow[Workflow Layer<br/>Task Queue]
    Orchestrator --> DB
    Workflow --> DB

    Vector --> Network
    Vector --> Utils
    Vector --> DB[Database Layer<br/>SQLite/HNSWLIB]
    Vector --> Document[Document Processing<br/>PDFio]
    Vector --> Persistence[Persistence Layer<br/>Document/Metadata Store]

    Network --> External[External Libraries<br/>cURL, mbedTLS]
    DB --> CPPRuntime[C++ Runtime]

    Utils -.-> FileSystem[File System]
    Persistence -.-> JSONStorage[JSON Storage<br/>~/.local/scaffold/]
    Vector -.-> VectorStorage[Vector Storage<br/>~/.local/scaffold/]

    classDef layer fill:#f9f9f9,stroke:#333,stroke-width:2px
    classDef vectorLayer fill:#e3f2fd,stroke:#1976d2,stroke-width:2px
    classDef external fill:#ffebee,stroke:#d32f2f,stroke-width:2px
    classDef mcpLayer fill:#fff9c4,stroke:#f9a825,stroke-width:2px
    classDef cliLayer fill:#e1f5fe,stroke:#0288d1,stroke-width:2px
    classDef pluginLayer fill:#e8f5e9,stroke:#388e3c,stroke-width:2px
    classDef authLayer fill:#f3e5f5,stroke:#7b1fa2,stroke-width:2px
    classDef orchLayer fill:#fff3e0,stroke:#e65100,stroke-width:2px

    class Core,LLM,Tools,Session,Utils,Network layer
    class Vector,Persistence vectorLayer
    class External,FileSystem,Database,Document,CPPRuntime,VectorStorage,JSONStorage external
    class MCP mcpLayer
    class CLI cliLayer
    class Plugin pluginLayer
    class Auth authLayer
    class IPC pluginLayer
    class DB external
    class Orchestrator,Workflow orchLayer
```

## Tool System Architecture

```mermaid
graph TB
    ToolCall[Tool Call Request<br/>JSON] --> ToolSystem[Tools System<br/>tools_system.c]
    ToolSystem --> ToolRegistry[Tool Registry<br/>Dynamic Lookup]

    ToolRegistry --> PythonTool[Python Tool<br/>python_tool.c]
    ToolRegistry --> MemoryTools[Memory Tools<br/>memory_tool.c]
    ToolRegistry --> PDFTools[PDF Tool<br/>pdf_tool.c]
    ToolRegistry --> VectorDBTools[Vector DB Tools<br/>vector_db_tool.c]
    ToolRegistry --> SubagentTool[Subagent Tool<br/>subagent_tool.c]
    ToolRegistry --> PythonFileTools[Python File Tools<br/>python_tool_files.c]
    ToolRegistry --> TodoTools[Todo Tools<br/>todo_tool.c]

    PythonTool --> PythonInterpreter[Embedded Python<br/>Interpreter]

    PythonFileTools --> DefaultTools[Default Tools<br/>python_defaults/]
    DefaultTools --> FileOps[File Operations<br/>read/write/apply_patch]
    DefaultTools --> ShellOp[Shell Execution<br/>shell.py]
    DefaultTools --> WebFetch[Web Fetch<br/>web_fetch.py]
    DefaultTools --> DirOps[Directory Operations<br/>list_dir.py]
    DefaultTools --> SearchOp[Search Files<br/>search_files.py]
    DefaultTools --> PipTools[Package Management<br/>pip.py]
    DefaultTools --> SearchHistory[Git History<br/>search_history.py]
    DefaultTools --> ShowStructure[Code Structure<br/>show_structure.py]

    SubagentTool --> ChildProcess[Child Scaffold Process<br/>fork/exec]

    TodoTools --> TodoMgr[Todo Manager<br/>In-memory state]

    MemoryTools --> VectorDBSvc[Vector DB Service<br/>Long-term memory index]
    MemoryTools --> EmbeddingsSvc[Embeddings Service<br/>Text to vectors]

    PDFTools --> PDFExtractor[PDF Extractor<br/>PDFio library]
    PDFTools --> DocumentChunker[Document Chunker<br/>Intelligent segmentation]
    PDFTools --> VectorDBSvc
    PDFTools --> EmbeddingsSvc

    VectorDBTools --> VectorDBSvc
    VectorDBTools --> EmbeddingsSvc
    VectorDBTools --> IndexMgmt[Index Management<br/>Create/delete/list]
    VectorDBTools --> VectorOps[Vector Operations<br/>CRUD + search]

    ToolSystem --> ToolResultBuilder[Tool Result Builder<br/>Standardized responses]
    ToolResultBuilder --> ToolResult[Tool Result<br/>JSON Response]

    classDef toolCore fill:#e8f5e8
    classDef toolImpl fill:#c8e6c9
    classDef vectorTools fill:#e3f2fd
    classDef pythonTools fill:#fff3e0
    classDef external fill:#ffcdd2

    class ToolCall,ToolSystem,ToolRegistry,ToolResult,ToolResultBuilder toolCore
    class TodoTools,TodoMgr toolImpl
    class MemoryTools,PDFTools,VectorDBTools,VectorDBSvc,EmbeddingsSvc,PDFExtractor,DocumentChunker,IndexMgmt,VectorOps vectorTools
    class PythonTool,PythonFileTools,DefaultTools,FileOps,ShellOp,WebFetch,DirOps,SearchOp,PythonInterpreter pythonTools
    class SubagentTool,ChildProcess external
```

## Provider Abstraction

```mermaid
graph TB
    APICall[API Request] --> LLMProvider[LLM Provider Interface]
    
    LLMProvider --> Detection{Provider Detection<br/>URL-based}
    Detection -->|api.anthropic.com| Anthropic[Anthropic Provider]
    Detection -->|api.openai.com| OpenAI[OpenAI Provider]
    Detection -->|localhost:1234| LocalAI[Local AI Provider]

    Anthropic --> AnthropicAPI[Anthropic API<br/>Messages format]
    OpenAI --> OpenAIAPI[OpenAI API<br/>Chat completions]
    LocalAI --> LocalAPI[LM Studio API<br/>Compatible format]
    
    AnthropicAPI --> ModelCaps
    OpenAIAPI --> ModelCaps
    LocalAPI --> ModelCaps
    
    ModelCaps --> Features[Features:<br/>• Context windows<br/>• Tool calling<br/>• Thinking tags<br/>• JSON mode]

    classDef interface fill:#e3f2fd
    classDef provider fill:#f3e5f5
    classDef api fill:#fff3e0
    classDef capabilities fill:#e8f5e8

    class APICall,LLMProvider,Detection interface
    class Anthropic,OpenAI,LocalAI provider
    class AnthropicAPI,OpenAIAPI,LocalAPI api
    class ModelCaps,Features capabilities
```

## MCP Client Architecture

The Model Context Protocol (MCP) client enables Scaffold to connect to external tool servers for extended capabilities.

```mermaid
graph TB
    MCPClient[MCP Client<br/>mcp_client.c/h] --> ConfigLoader[Config Discovery<br/>mcp_config_discovery.c]
    MCPClient --> ServerManager[Server Manager]

    ConfigLoader --> MCPServers[mcpServers Config<br/>Server definitions]

    ServerManager --> STDIOServer[STDIO Server<br/>Local process]
    ServerManager --> HTTPServer[HTTP Server<br/>REST endpoint]
    ServerManager --> SSEServer[SSE Server<br/>Server-Sent Events]

    STDIOServer --> ProcessMgmt[Process Management<br/>fork/exec/pipes]
    HTTPServer --> HTTPClient[HTTP Client]
    SSEServer --> HTTPClient

    MCPClient --> ToolDiscovery[Tool Discovery<br/>tools/list RPC]
    ToolDiscovery --> ToolRegistry[Tool Registry<br/>mcp_servername_toolname]

    MCPClient --> ToolExecution[Tool Execution<br/>tools/call RPC]
    ToolExecution --> JSONRPCProtocol[JSON-RPC 2.0<br/>Request/Response]

    classDef mcpCore fill:#fff9c4
    classDef transport fill:#e3f2fd
    classDef protocol fill:#e8f5e8

    class MCPClient,ConfigLoader,ServerManager,ToolDiscovery,ToolExecution mcpCore
    class STDIOServer,HTTPServer,SSEServer,ProcessMgmt,HTTPClient transport
    class JSONRPCProtocol,ToolRegistry,MCPServers protocol
```

### MCP Features
- **Multi-Transport Support**: STDIO (local processes), HTTP, and SSE server connections
- **Layered Config Discovery**: `mcpServers` from `$SCAFFOLD_HOME/config.json`, `~/.claude.json`, project `scaffold.config.json` and `.mcp.json`; project sources are gated by a stored per-git-root trust answer
- **Protocol Era Negotiation**: `mcp_discover.c` probes each server with `server/discover` and falls back to legacy `initialize`, then to the deprecated HTTP+SSE transport; the era decides whether requests carry `_meta`
- **Authorization Errors**: HTTP 401/403 surface as a "needs authorization" connect or tool error (sign-in itself is not implemented)
- **Dynamic Tool Discovery**: Tools fetched via JSON-RPC `tools/list` at connection time
- **Background Connect**: interactive sessions connect servers on one thread per server after the UI is up (`mcp_client_start_connect()`); each server has a status (connecting, connected, needs authorization, failed, skipped) guarded by `MCPClient.lock`. Connected servers' tools are registered into the tool registry by the turn thread (`session_sync_mcp_tools()`, called from `manage_conversation_tokens()` before every request is built), so the registry is only ever mutated between rounds. One summary notice is printed when all servers settle; stdio servers' stderr goes to `$SCAFFOLD_HOME/logs/mcp-<server>.log`
- **Namespaced Tools**: MCP tools registered as `mcp_{servername}_{toolname}` to avoid conflicts
- **Environment Variable Expansion**: Supports `${VAR}` and `${VAR:-default}` in configuration
- **Graceful Degradation**: MCP is optional; Scaffold functions without MCP servers configured

### MCP Configuration
MCP servers are configured in `scaffold.config.json`:
```json
{
  "mcpServers": {
    "example-server": {
      "command": "/path/to/server",
      "args": ["--flag"],
      "env": { "KEY": "value" }
    }
  }
}
```

## Plugin System

Scaffold supports a subprocess-based plugin system where plugins are standalone executables deployed to `~/.local/scaffold/plugins/`. The host discovers them at startup, spawns them as long-lived child processes, and communicates via JSON-RPC 2.0 over stdin/stdout. Plugins can register hooks into the agent pipeline and provide custom tools.

```mermaid
graph TB
    subgraph Host Process
        PluginMgr[Plugin Manager<br/>plugin_manager.c/h] --> HookDispatch[Hook Dispatcher<br/>hook_dispatcher.c/h]
        PluginMgr --> PluginProto[Plugin Protocol<br/>plugin_protocol.c/h]
        HookDispatch --> PluginProto
    end

    PluginMgr -->|fork/exec| P1[Plugin Process 1]
    PluginMgr -->|fork/exec| P2[Plugin Process 2]
    PluginMgr -->|fork/exec| PN[Plugin Process N]

    PluginProto <-->|JSON-RPC 2.0<br/>over stdin/stdout| P1
    PluginProto <-->|JSON-RPC 2.0| P2
    PluginProto <-->|JSON-RPC 2.0| PN

    subgraph Agent Pipeline
        PostInput[post_user_input] --> CtxEnhance[context_enhance]
        CtxEnhance --> PreLLM[pre_llm_send]
        PreLLM --> PostLLM[post_llm_response]
        PostLLM --> PreTool[pre_tool_execute]
        PreTool --> PostTool[post_tool_execute]
    end

    HookDispatch --> PostInput
    HookDispatch --> CtxEnhance
    HookDispatch --> PreLLM
    HookDispatch --> PostLLM
    HookDispatch --> PreTool
    HookDispatch --> PostTool

    classDef host fill:#e8f5e8
    classDef plugin fill:#fff3e0
    classDef hook fill:#e3f2fd

    class PluginMgr,HookDispatch,PluginProto host
    class P1,P2,PN plugin
    class PostInput,CtxEnhance,PreLLM,PostLLM,PreTool,PostTool hook
```

### Plugin Architecture

Three layers:

1. **Plugin Protocol** (`lib/plugin/plugin_protocol.c/h`) - JSON-RPC 2.0 message serialization for initialize, hook events, tool execution, and shutdown
2. **Plugin Manager** (`lib/plugin/plugin_manager.c/h`) - Directory scanning (rejects symlinks via `lstat`), process spawning via fork/pipe with O_CLOEXEC (child limits `RLIMIT_AS` 512 MB, `RLIMIT_CPU` 30 s lifetime, `RLIMIT_FSIZE` 50 MB, soft = hard; no `RLIMIT_NPROC`, so plugins can fork; environment allowlist of terminal, locale, herdr and audio variables plus `SCAFFOLD_HOME`, which is always set to `app_home_get()`), handshake with name validation, tool registration (thread_safe=0 for serialized execution), crash detection via lazy `waitpid`, 10 MB line ceiling, and graceful shutdown (SIGTERM to the plugin's process group, wait, SIGKILL to the group). The spawn gate: a plugin whose executable basename is `media` (built in) or in the config key `plugin_unrestricted` gets the same soft limits with unlimited hard limits so it can raise them itself before the handshake; every other plugin keeps soft = hard. The stdout reader grows its buffer to the full 10 MiB; a line that fills it with no newline is dropped (first 512 bytes kept as `line_prefix`) and reading resyncs at the next newline, so a long line never desyncs the channel. It also handles the id-less messages a plugin writes unasked (`input/submit`, `status/set`, `notice`, and `media/...` from a plugin whose manifest declares `capabilities.media`; see `docs/plugins.md`): a request reads them while it waits for its reply, and the interactive REPL selects on plugin stdout between requests and calls `plugin_manager_pump()`, which skips any plugin whose `ipc_lock` a request holds. `media/` lines are matched by the prefix `{"jsonrpc":"2.0","method":"media/` before any JSON parse and handed to the media route hook (`plugin_manager_set_media_route()`), a dropped overlong line's prefix record included (that one with `dropped` set, since it is cut short and does not parse). Host-to-plugin notifications (`plugin_manager_notify()`) are queued on a per-plugin outbox under its own mutex, never blocking and never taking `ipc_lock`; its lookup and enqueue hold `events_lock`, which `shutdown_plugin()` and `plugin_manager_shutdown_all()` take to free the manifest and destroy the outbox locks, so a call racing a shutdown is refused instead of reading freed state. Lines coalesce in place by `(params.view, method)` (never over a line already partly in the pipe), are written from `plugin_manager_pump()`, on every pass of a request's wait for its reply (`await_response()`, so a plugin blocked on its stdin mid-request — the media plugin waiting for `media/ready` to open a view for a snapshot — still receives them), and at the end of every request, keep the head with a `written` offset on a full pipe so a line longer than the pipe buffer is completed by later flushes, and are abandoned (channel marked dead) on any other write error. `plugin_manager_start_all()` loads an existing `$SCAFFOLD_HOME/config.json` through `config_init_existing()` (which never writes a default file) for the rlimit gate and calls `config_cleanup()` when it was what loaded it, so `--check-plugin-updates` and `--update-plugins` leave no config file behind. Submitted text goes to an inbox the REPL thread drains through the same path as a typed line, minus command parsing; each Ctrl+C press in the REPL sends `notifications/interrupt`, deferred to the end of a request in flight
3. **Hook Dispatcher** (`lib/plugin/hook_dispatcher.c/h`) - Generic callback-driven dispatch: each hook defines a context struct, `build_params()` callback, and `apply_result()` callback. A single `hook_dispatch_generic()` loop handles subscriber ordering, event send/receive, response parsing, and STOP/SKIP/CONTINUE chain semantics. `hook_rewrite_post_llm_text()` wraps `post_llm_response` for the three round sites and a completed `/recap` reply (`recap.c`): it fires with the visible text ("" when there is none) and replaces the text only when the round had some

### Plugin Lifecycle

1. **Discovery**: Scan `~/.local/scaffold/plugins/` for executable files (skip hidden files and symlinks)
2. **Spawn**: Fork/exec each plugin in its own session (`setsid()`), so the terminal's Ctrl+C and Ctrl+Z reach scaffold and not the plugin, and set up stdin/stdout pipes for bidirectional JSON-RPC
3. **Handshake**: Send `initialize` request (params: `protocol_version`, the session `mode` — `repl`, `oneshot`, `json`, `subagent`, `worker` or `supervisor` — and `session_id`, set from `AgentSession.mode_name` through `plugin_manager_set_context()`), receive manifest (name, version, protocol_version, hooks, tools, commands, capabilities, priority; a command is `name`, `description`, `turn`, `timeout_ms`, clamped to 120000 when `turn` else 5000; entries with an invalid name are dropped with a warning; `capabilities` is an object of `{name: {status?, hint?}}` capped at 8 entries, status defaulting to `missing` and limited to `ready|partial|missing|disabled`, hint sanitized to one line of at most 200 bytes, unknown status or non-object entries dropped; unknown manifest fields are ignored). A plugin needing a newer protocol than `PLUGIN_PROTOCOL_VERSION` (3) answers with a JSON-RPC error instead; `plugin_protocol_parse_error()` reads its message and the plugin is not loaded, with `Warning: plugin <path> not loaded: <message>`. The plugin updater passes over a release whose notes name a newer `Plugin protocol: <n>` (`PLUGIN_RELEASE_PROTOCOL_MARKER`). Plugin names are validated: must not contain underscores, forward slashes, or backslashes, must be 1-64 chars. Duplicate names are rejected (second plugin is killed)
4. **Tool Registration**: Plugin tools registered as `plugin_<pluginname>_<toolname>` in the ToolRegistry as schema-only entries (`execute_func=NULL`). Execution is dispatched explicitly by `tool_batch_executor.c` via `plugin_manager_execute_tool()`, following the same pattern as MCP tools
5. **System prompt**: `session_configurator_load()` runs after `plugin_manager_start_all()`, so `session_configurator_self_section()` lists each started plugin (name, version, description, the first non-ready capability's hint after ` — `, commands in interactive mode, prefixed tool names) after the prompt's `# About Scaffold` section, preceded in interactive mode by the built-in slash commands. It is built once at session start, and plugin-supplied fields are sanitized to one line of valid UTF-8, 200 bytes each. In the interactive branch after the greeting, `repl_announce_plugin_hints()` prints `<plugin>: <hint>` once per plugin with a non-ready capability hint, only when `ui_sink() == UI_SINK_TTY`
6. **Runtime**: Hook dispatcher routes pipeline events to subscribed plugins via IPC. Declared commands become slash commands (see CLI Commands). `turn_end` fires from the one place a REPL turn settles, the async executor thread (`async_executor.c`), with status `completed`, `interrupted` or `error`, before the executor reports the turn finished. Crash detection via lazy `waitpid` before each request
7. **Shutdown**: Send `shutdown` request, SIGTERM the plugin's process group, wait up to 1 s for the plugin, then SIGKILL the group, so processes the plugin started stop with it

### Hook Points

| Hook | Location | Purpose |
|------|----------|---------|
| `post_user_input` | `session.c` | Transform/filter user input |
| `context_enhance` | `streaming_handler.c`, `message_dispatcher.c` | Add dynamic context (git status, project info) |
| `pre_llm_send` | `streaming_handler.c`, `message_dispatcher.c` | Modify system prompt before LLM request (both streaming and buffered paths) |
| `post_llm_response` | `streaming_handler.c`, `message_processor.c`, `iterative_loop.c`, `recap.c` | Fires once per LLM round (first round in the streaming or buffered handler, later rounds in the tool loop) with visible text and the round's tool calls, never reasoning; may rewrite the text. Also fires once for a `/recap` reply that streamed without an error, with the recap text and no tool calls (nothing on a failed, errored or interrupted stream) |
| `pre_tool_execute` | `tool_batch_executor.c` | Intercept/block tool calls |
| `post_tool_execute` | `tool_batch_executor.c` | Transform tool results |

### Hook Dispatch Semantics

- Multiple plugins can subscribe to the same hook
- Plugins execute in priority order (lower priority number = runs earlier, default 500)
- `"action":"continue"` passes to the next plugin in the chain
- `"action":"stop"` halts the chain (pre_tool_execute returns a result, post_user_input discards)
- `"action":"skip"` discards the event (post_user_input only)
- Context enhance hooks always accumulate (stop/skip ignored)
- Per-request timeout via `select()` (default 5 s; `plugin_send_stamped_request()` takes `timeout_ms`, `<= 0` means 5 s). Responses are matched by `id`: complete lines with another id (a late answer to an abandoned request) are discarded. Ctrl-C aborts a pending request sent with `interruptible` set: each 100 ms wake checks `interrupt_pending()` and returns -1 without clearing the flag; the plugin has already received the request, and its late answer is discarded. Hook, tool and `command/execute` requests set it; handshake and shutdown do not. Every request that ends without an answer while the plugin's stdout is open (Ctrl-C, timeout or a read error) is followed by `{"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":<id>,"reason":"cancelled"|"timeout"|"error"}}` on the plugin's stdin (`notify_cancelled()`), with `O_NONBLOCK` set for that one write: the line is under `PIPE_BUF`, so a full pipe drops it whole. Bundled plugins skip any line without an `id`. A plugin tool cut short returns an `interrupted` error result, and `tool_batch_dispatch()` does not start a tool whose `pre_tool_execute` hook was cut short. The async executor clears the interrupt before dispatching `turn_end` and again after it: the Ctrl+C that ended the turn is spent, so `turn_end` is delivered with `status: interrupted`, and only a new Ctrl+C cuts it short
- 10 MB maximum plugin line (OOM protection): a line that fills the buffer with no newline is dropped whole and reading resumes at the next newline, so the channel stays usable
- Plugin tools are serialized (`thread_safe=0`) to prevent data races on shared IPC state

### Plugin Protocol

JSON-RPC 2.0 over stdin/stdout, newline-terminated messages. Same framing as MCP stdio transport.

- `initialize` → manifest (name, version, hooks, tools, commands, capabilities, priority)
- `hook/<hook_name>` → action + transformed data
- `tool/execute` → success + result
- `command/execute` → `output`, `submit` or `error`
- Any `hook/<hook_name>` or `command/execute` result may carry `notice`: `plugin_protocol_show_notice()` prints its first line, cut to 512 bytes on a UTF-8 boundary, with C0/C1 controls removed and invalid UTF-8 replaced (`ui_text_truncate()`), as `<plugin name>: <notice>` through `ui_notice(UI_WARN, …)` (thread-safe, so hooks on the executor thread use it). `hook_dispatch_generic()` and `handle_plugin_command()` call it on every reply before acting on it, so it is independent of `action`, `output`, `submit` and `error`; it never reaches the model or conversation history
- `shutdown` → acknowledgment
- Plugin-initiated notifications (no `id`, any time): `input/submit`, `status/set`, `notice`, and — from a plugin declaring `capabilities.media` — `media/...` lines whose keys are in the order `jsonrpc`, `method`, `params` (the router matches `{"jsonrpc":"2.0","method":"media/` before parsing JSON and hands the line to the media route hook). `plugin_protocol_parse_notification()` classifies the first three and returns `params.text`
- Host-to-plugin notifications (no `id`, queued through `plugin_manager_notify()`): `notifications/interrupt`, `notifications/cancelled`, and `media/...` to a media-capable plugin; queued lines coalesce by `(params.view, method)` and are written between requests, never as stamped requests

Plugins must be standalone executables compiled with Cosmopolitan to match scaffold's zero-dependency, cross-platform philosophy.

### Plugin Distribution

Plugins are distributed via GitHub Releases using namespaced git tags (`plugin-<name>-v*`). Each plugin version gets its own release with cross-platform Cosmopolitan binaries. Scaffold supports auto-update for plugins: it checks for newer versions at startup via the GitHub Releases API, and users can trigger updates with `--check-plugin-updates` or `--update-plugins`.

### First-Party Plugins

Source in `plugins/`, built to `out/plugins/`. Not embedded in the scaffold binary — users install by copying to `~/.local/scaffold/plugins/`.

- **herdr-state** (`plugins/herdr-state/`) — Reports `working` (on `pre_llm_send`) and `idle` (on `turn_end`) to herdr over its Unix-socket JSON-RPC API. Active only in `repl` mode inside a herdr pane. Hook replies are sent before any socket I/O; a background thread delivers reports, keeps only the newest unsent state, retries a failed send once, then drops it.
- **voice-capture** (`plugins/voice-capture/`) — Declares the `/listen` command and the `listen_mode` tool, which toggle a capture thread in `main.c`; while listening, `status/set` shows `🎤 listening` and `context_enhance` appends one line saying whether listening is on. The capture thread forks a recording child per clip, which execs the plugin binary again with `--record-clip <plugin pid>` (macOS audio frameworks abort in a process forked from a multithreaded one) (its own process group, fds 0 and 1 on `/dev/null`, `SIGPIPE` back to default) that runs `capture_record()` (`capture.c`): on macOS arm64 (`capture_macos.c`) it first reads the microphone authorization through `cosmo_dlopen` of libobjc and AVFoundation (denied or restricted exits `CAPTURE_DENIED`, so the plugin process never loads those frameworks), then records through AudioQueue on the child's own run loop; `parecord`, else `pw-record`, read as raw PCM from a pipe on Linux (`capture_linux.c`); it writes `$TMPDIR/scaffold-voice-<pid>.wav`, any reason to the `.err` beside it, and exits with the `CaptureStatus`. Both backends stop at `max_duration_ms + 2000` ms of wall clock (keeping the clip when speech passed the gate), stop as silent once `no_speech_ms` of wall clock passes without speech past the gate (a device that delivers nothing), and stop as soon as `getppid()` no longer names the plugin. On macOS a silent clip in which no nonzero sample was heard while the authorization was undecided (whichever stop ended it) exits `CAPTURE_PROMPT_PENDING`, which the plugin answers as the error "Allow microphone access in the macOS prompt, then try again.", and a silent clip that was all exact zeros for 2000 ms or more exits `CAPTURE_DEAD` (`voice_mic_dead()`), answered as an error naming the microphone settings (macOS) or the connection and mute state (Linux); a clip that is silent otherwise sends nothing and the next clip starts. The capture thread transcribes the WAV and sends the text as `input/submit`; an error goes out as a `notice`, turns listening off and clears the footer; both files are deleted after every clip, and at startup for pids that are gone. The request loop reads stdin with read(2), never stdio, because fork() takes the stdio locks and a blocked fgets() would hold stdin's; it holds `fork_lock` while it handles a request, and `out_lock` keeps replies and notifications whole lines on stdout. Turning listening off, `notifications/interrupt` and a closed stdin write the capture thread's cancel pipe, which abandons the clip in flight. `voice.c` holds the `$HOME/.local/scaffold/voice.conf` parser, the 20 ms-frame RMS pause detector (`vad_feed()`, which also ends silent when no speech passed the gate within `no_speech_ms` of audio or the first 2000 ms are all exact zeros), `voice_config_validate()` (resets a `speech_gate_ms` not below `no_speech_ms`; rejected settings are collected in `VoiceConfig.notes`, which `main.c` reports as a one-line `notice` when listening starts and appends to `~/.local/scaffold/logs/voice-capture.log` whenever the notes differ from the last reported ones, because plugin stderr is discarded; unknown keys and lines without `=` are noted too) and `voice_mic_prompt_pending()` (authorization 0 and no nonzero sample), `wav_write()`, `voice_parse_transcription()` and `voice_wait_child()`, which kills a recording child's process group after reaping the child, and kills the group and reaps the child as soon as the cancel pipe is readable. `transcribe.c` POSTs the WAV as multipart to an OpenAI-style transcription endpoint through libcurl's multi interface, woken by the cancel pipe so an abandoned request aborts at once, fails a response body over 1 MiB, allows only http and https, and is limited to what remains of the clip's `VOICE_BUDGET_MS` (55 s, so a cold AVFoundation load counts), at least 2 s. A line without an `id` gets no reply.
- **session-transcript** (`plugins/session-transcript/`) — Records agent conversations to per-session markdown files. Subscribes to `post_user_input`, `post_llm_response`, `post_tool_execute`. Summarizes large tool arguments (e.g., `apply_patch`). Configurable via `~/.local/scaffold/transcript.conf`.
- **media** (`plugins/media/`) — Declares the `media` capability and four model tools — `media_chart {spec, title?, snapshot?}`, `media_web {url, title?, snapshot?}`, `media_image {path, title?, snapshot?}`, `media_close {view}` — which core registers as `plugin_media_media_*`; no slash commands. `tool/execute` replies `{"success":bool,"result":"<text>"}`: an open without `snapshot` sends `media/open` and replies at once `{"view":"<kind>-<n>","status":"open"}`; `media_close` sends core `media/close {view, reason:"closed by the model"}` and tg `close`, replies `{"view","closed":true}`, and answers `no such view: <id>` after a close or for an unknown id; a missing `tg` answers every tool with the install hint. `snapshot: true` sends tg `{"op":"snapshot","view","request","width":1024}` and waits in a nested poll (tg stdout + own stdin) up to a 4 s deadline inside core's 5 s tool cap; `snapshot.c` base64-decodes the event's `png`, refuses a payload that does not start with the PNG signature (no file is written and the reply is `success:false`, `snapshot of view <id>: the png field is not a PNG`), writes `$SCAFFOLD_HOME/cache/media-snapshots/<view>-<request>.png` (0600, dir on demand), builds the `{"view","image":{"path"},"width","height","layout":{cols,rows,ratio,css_width,css_height},"warning":…}` result text that `image_attachment_tool_result_size()` accepts (so the model gets the PNG as an image attachment), where `width`/`height` are the PNG's own pixels and `layout` is the CSS viewport the content laid out at — the view's cell box / tg’s scale ratio from `hello`/`cell`; a `warning` line names a width the terminal clamped (`box_clamped`), a requested width that lays out smaller in CSS px, and, for a chart, what `chart_fit.c` finds cannot fit that viewport (a numeric `cellSize` calendar’s `weeks x cellSize` plus `left`, a grid whose numeric `left`+`right` or `top`+`bottom` fill it; never a refusal), prunes files older than 14 days at start, and the handler falls back to the newest held tg `frame` PNG on deadline expiry (no frame → `success:false` naming the still-open view; `poster` events are never used). Outside `repl`, open tools without `snapshot` fail with "views need the interactive REPL; pass snapshot: true to render a PNG" and spawn nothing, while `snapshot: true` runs headless: no `media/open`, tg on a fixed 100×40 cells × 12×23 px pty, view opened at 100×30, frames/credits ignored (no acks), tg `close` after the snapshot; on a graphics:none repl sink a snapshot call spawns tg with activity `hidden` and no frames/acks. The tg event line reader holds 8 MiB (an over-long line fails a pending snapshot with a message and resyncs, emptying the buffer while it skips so a skipped remainder larger than the buffer never reads 0 bytes and looks like EOF); a `media/close {reason}` from core becomes a `notice` and forgets the view (the plugin keeps a few transient slots past core's 4-view cap so a contested open still reaches core). One `tg serve --cache=$SCAFFOLD_HOME/cache/tgk-posters` child is started when the first view is granted graphics and driven with a single-threaded `poll()` loop — no threads. `chart_fit.c` is the pure geometry check behind the chart `warning` (days-from-civil calendar week counting over a `range`, `cellSize`, `dayLabel.firstDay`, `left` and numeric grid margins), `tg_probe.c` looks for `tg` on `PATH`, runs `tg --version` (needs tgk ≥ 0.2.0; protocol 1.3) and holds the per-platform install hint table behind a pure function of an injected platform id. `pty.c` gives the child a pty whose window size carries the terminal's real geometry (`TIOCSWINSZ` on the **slave** before `fork`; `setsid()`+`TIOCSCTTY` only in the child; stdio stays on pipes) because `tg serve` reads its cell size from `/dev/tty`, and only on a view `resize` op — the block's cell budget rides in `open`/`resize`, never in the pty. The terminal geometry is the `terminal{cols,rows}` and `pixels{cw,ch}` core sends in `media/ready` and `media/resize`; a resize that changes only the block budget leaves the pty untouched, and an unreported pixel size (0) keeps the last known cell size. Frames are PNG only: `frames {as:"png", limit:2097152}` is sent once before the first `open`, and each `frame` event's `png` base64 is forwarded verbatim as `media/frame {view, frame, transport:"png", png, width, height, cols, rows}`; there is no raw or shared-memory path. Core's `media/theme` becomes a tg `theme` op with `scheme`, `background` and `motion` explicit every time (a non-null `background` makes tg infer the scheme), sent after `hello` and before the first `open`; `media/ack` is echoed as tg's `ack` (the frame core named, else the view's last forwarded frame number), `media/activity`/`media/credit`/`media/refresh`/`media/resize`/`media/close` likewise (tg's `activity`, `credit`, `refresh`, `resize`, `close` ops; an unknown activity value is dropped, and an activity that arrives before the view's `open` has gone out is kept and sent as the `open`'s `activity`). tg's `layout`, `frame`, `closed` and `error` events are the only ones forwarded (`media/layout`, `media/frame`, `media/close` with the reason, plus a one-line `notice`); the rest are noted in `tg-serve.log` (tg's `cell` event with its new cell size and ratio, since core owns the pixels), and `ladybird {ok:false}` reports the capability `partial`. Capability changes are reported through `media/status` whenever the state differs from the last report, view or no view; a `tg serve` whose `hello.protocol` is not 1.3 or newer closes the views, stops the child and reports `partial` with a hint naming the protocol it saw. The child's stderr and the plugin's own notes are appended to `$SCAFFOLD_HOME/logs/tg-serve.log`. Shutdown, EOF and SIGTERM close the views and kill and reap `tg serve` (as a process group, so any children it spawned die too). The plugin raises its own soft rlimits to the hard limits core grants it (the `media` name in the `plugin_unrestricted` gate), so `tg serve` inherits them. `media_views.c` ids are `<kind>-<n>` from one counter and hold each view's newest frame and pending snapshot request; tg `snapshot` events are routed to the pending request by `(view, request)` and late answers are ignored. Core's `media/input {view, kind, …}` becomes tg's matching input op for an opened graphics view (`pointer`, `wheel` with the plugin's Shift inversion of `dy`, `key`, `text`, `focus {focused}`, `navigate {url}`, `history {delta}`, `reload`, `stop`, `zoom {level}` clamped to 0.3–5.0, `dialog`, `menu`); tg's `hover`, `page` (title/url/loading), `console`, `notice`, `selection` and `clipboard` events are only logged (no `media/event`), `dialog`/`menu` are auto-answered Cancel/dismiss so a page cannot block, and `error` becomes a notice with a fatal one also sending tg `close` and closing the view.
- **speak** (`plugins/speak/`) — `/speak` (a turn command) toggles reading final answers aloud; `/speak stop` silences the current one. A final answer is a `post_llm_response` round with visible text and no tool calls. The hook answers first, then a forked speaker child in its own process group synthesizes each paragraph through linked libcurl (`/v1/audio/speech`, configured in `~/.local/scaffold/speak.conf`) and plays it with `afplay`, `paplay` or `pw-play`. `post_user_input`, an interrupted `turn_end`, `/speak` off, shutdown, stdin EOF and SIGTERM stop playback; a death pipe ends the child when the plugin dies. The `speak_mode` plugin tool turns speech on (endpoint checked by a 2 s connect-only `speaker_reachable`, no confirmation played; already on or off is a no-op success) or off, and every `context_enhance` call appends a line telling the model whether it is on. Failures go to `~/.local/scaffold/logs/speak.log`.

## Media Frame Host

The core of the terminal media frame host lives in `lib/ui/tui/media/` and is **pure C++ with no `lib/plugin` or `lib/agent` includes**. The app owns one `FrameHost` per interactive session (in `open_tty()` when the sink is the fullscreen REPL, or a plain-sink host with `terminal_graphics=false` for an interactive session without a terminal) and it is **dormant until a media block opens**: with no view, `FrameHost::pump()` returns before probing, no capability query is sent, no frame bytes are read, and the overlay emits no APC bytes (`FrameHostOverlay::delete_all()` writes `a=d,q=2,d=A` only when a view still believed an image was on the terminal). Core never names tg and never sees a shm name: PNG passthrough is the only frame transport (Cosmopolitan's `shm_open` is its own emulation, non-interoperable with native POSIX shm, so neither core nor the plugin can open a native `tg serve`'s `/tgk…` objects; a native helper binary is out of scope).

- **App wiring** - `Root` holds the `FrameHost*` (`Root::set_media_host()`, which also installs the long-lived host-only `FrameHostOverlay` for `enter()`/`clear()`/`leave()` and a reply sink forwarding `ApcEvent`/`Da1Event` to `on_apc()`/`on_da1()`). `Root::frame()` order: `tree_.layout()` → `paint(..., &geometry)` (fills the frame's `MediaGeometrySet`) → `frame_host->pump(sched_.now(), geometry, theme, metrics())` → `fullscreen_.frame(live, cursor, &overlay)` with a per-frame `FrameHostOverlay(host, geometry, theme)` → `frame_host->flush_acks()` after the backend write. `Root::next_deadline()` includes the probe deadline (`FrameHost::next_deadline_ms()`), and `Root::pump()` renders while the probe is pending so the 200 ms timer fires without input. In fullscreen, `Root::select()` consults the media geometry before text selection: a left-button press on a block (`abs_rect ∩ clip` of this frame's painted geometry) focuses that view and unfocuses the others, a press elsewhere drops focus and starts a selection as before, and Esc unfocuses — but only when the tree did not consume it: `Root::dispatch_events()` offers Escape to `Tree::dispatch()` first (which returns whether a handler or a global binding took the event), so an open choice list, `Confirm` or completion popup dismisses itself while a view is focused. Every view whose focus moved is reported through `set_media_focus_sink()` — the unfocused ones, then the hit — so the app dispatches one `ev::MediaFocus` per view (bumping `AppState::revision`), `MediaItem::focused` stays in step with the host's flag, and the block's border repaints. Input routing and focus are described under Input routing and focus below. When a terminal reply arrives, `Root::dispatch_events()` marks a frame needed so the resolved probe's `media/ready` goes out on that pump.
- **Plugin route and `ui_media_*` C API** - `ui_init()` registers the media route hook (`plugin_manager_set_media_route()`), and `ui_set_plugin_manager()` (called by `agent.c` before `ui_init()`) names the manager the frame host's transport sends through (`plugin_manager_notify()`). The route parses each `media/*` line from its `params` object and calls the fire-and-forget C API, which dispatches one `ev::Media*` event per call (`lib/ui/tui/app/ui.h`): plugin → core `media/open {view, cols, rows, title?, kind?}`, `media/layout {view, cols, rows}`, `media/frame {view, frame, transport:"png", png, width, height, cols, rows}` (PNG passthrough is the only transport; a frame with any other `transport` is acked `shown:false, credit:true`, writes nothing and leaves the view open), `media/close {view, reason?}`, `media/status {status, hint?}`. Core → plugin lines are `{"jsonrpc":"2.0","method":"media/…","params":{…}}` objects as `frame_host.cpp` builds them (`media/theme`, `media/ready`, `media/ack`, `media/credit`, `media/resize`, `media/activity`, `media/refresh`, `media/close`), the same `params.view` shape the outbox coalesces by. The route hook (`PluginMediaRouteFn(plugin_name, line, dropped)`) is told when `line` is only a dropped overlong line's captured prefix; only then does the route scan that unparseable text for `"view"` and `"frame"`: that view is acked `shown:false, credit:true`, closed with reason `frame too large` locally and to the plugin, while any other line that fails to parse is dropped unread. `ui_media_supported()` is nonzero only for an active interactive non-JSON, non-child session; it reads the session's state under the UI lock (as every `ui_media_*` call does), which is safe from the plugin reader while it holds that plugin's `ipc_lock` because no path takes the UI lock and then a plugin lock; `ui_media_open` in `--json`, one-shot or a child process is answered by the route with `media/close {view, reason:"no terminal graphics"}` and creates nothing, so stdout stays JSONL and the transcript is unchanged. An interactive plain sink creates the block, renders its text fallback, and a plain-sink `FrameHost` with `terminal_graphics=false` answers `media/ready` with `graphics:"none"` (probed synchronously after each media event, since the plain sink has no UI loop). `ui_media_frame_rejected` dispatches `ev::MediaFrameRejected`, which the reducer hands to `FrameHost::reject_frame_transport()` (acked `shown:false, credit:true`).
- **App state and view** - `AppState::media_views` holds the open views by id (`MediaItem {view_id, plugin, cols, rows, title, focused, status, referenced, opened_turn}`); the transcript carries no media item. `ev::MediaOpen` opens the host view and registers it (a rejected id, duplicate or fifth view is closed by the host and not registered), `ev::MediaLayout` resizes it (`cols`/`rows` clamped ≥ 1), `ev::MediaFrame` hands the buffer to the host's `pending` slot, `ev::MediaFrameRejected` acks a non-PNG transport frame, `ev::MediaClose` closes the host view, forgets the registry entry and, with a reason, adds a Warn notice, `ev::MediaStatus` updates `media_capabilities` and the plugin's views, `ev::MediaFocus` mirrors the host's focus. A view is drawn only where a reply embeds it: the markdown parser emits `MdMedia {view, title}` for a line of its own `![title](media:<view-id>)` (`media_ref()` in `markdown_parse.cpp`); committing an Answer block marks its views `referenced`; `view.cpp` renders an `MdMedia` block of an Answer as `MediaBlock` from `media_views` and the host (`block_tag(view, index)` where `index` counts earlier Answer blocks embedding the same view, so the same view can be embedded more than once and from a later turn), draws nothing for one in the thinking trace or whose view is closed, and uses `render_block`'s text fallback (`[media: <title>]` + `graphics not supported in this terminal`) when there is no frame host (the plain sink). `ev::TurnEnd` drops every view opened in that turn (`opened_turn == turn_seq`) that no answer embedded: `FrameHost::drop_view(view, "")` sends `media/close` and closes it. Views opened outside a turn are never dropped. Media blocks re-render on every fullscreen render because their props change without their unit moving, and the unit cache is discarded when a unit list changes. `PlainSink` tracks `TranscriptItem::seq` so a removed item cannot misalign its cursor.
- **PNG-only transport** - PNG passthrough (`a=t,f=100`) is the only frame transport: `transmit_png()` writes the validated base64 verbatim in `a=t,f=100,t=d,i=<id>,q=2,m=<1|0>` chunks of at most 4096 characters (continuation chunks carry only `m=`), and ingest rejects base64 that is malformed or over 4 MiB `shown:false, credit:false` before anything is written. There is no raw `f=24`/`f=32` encoder, no shm ingest and no `media_transport` config key. `ImageBuffer` (in `frame_host.hpp`) holds the validated PNG base64 and the image's pixel size (`held_bytes()` is the base64 length). `remote` is set when `SSH_CONNECTION` or `SSH_TTY` is set, `tmux` when `TMUX` is set (which also implies `remote`), `dumb_terminal` is never set for the terminal sink (`TERM=dumb` does not open it).

- **`kitty_graphics`** - The only place the kitty graphics escape constants exist. `probe_query()` emits the dummy-image query followed by DA1 (`ESC _ G i=31,s=1,v=1,a=q,t=d,f=24;AAAA ESC \` then `ESC [ c`, no `q` key so both OK and ENOENT replies reach the decoder). `classify_probe()` maps an `ApcEvent` whose `G`-prefixed control data carries `i=31` to kitty support and a `Da1Event` with no prior reply to no graphics; other APCs are ignored while the probe waits. `transmit_png()` is the only transmit form: it chunks base64 at 4096 characters with `a=t,f=100,t=d,i=<id>,q=2,m=<1|0>` on the first chunk and only `m` on continuation chunks. `delete_image()` emits `a=d,q=2,d=I,i=<id>` (frees the image and all its placements) and `delete_all()` `a=d,q=2,d=A`. `place()` always carries `p` and appends the source pixel rect as lowercase `x/y/w/h` only when clipped.
- **Probe handshake and `media/ready` gate** - The probe is lazy and cached per process: `FrameHost::pump()` starts it only once a view exists and only on a terminal sink with `TERM` not `dumb` and no `TMUX`; plain sinks, `--json`, one-shot and those terminals resolve to `graphics:"none"` with no query sent. A pending probe resolves to kitty on the `i=31` APC reply or immediately to none on DA1, and to none at the 200 ms deadline (`pump()` compares the monotonic `now_ms` it is given). Each plugin receives `media/theme {scheme, background, motion}` immediately before its first `media/ready`, and again only when the payload changes; `media_theme_from()` forwards `Theme::scheme` (empty reports `"dark"`) and `Theme::background` (empty reports JSON null) with `motion:true`. `remote` is true when the terminal is remote or `TMUX` is set. A view's `media/ready` is held until the probe resolves (at most 200 ms after the view opens, immediately when cached) and sent exactly once with the final caps: `graphics:"kitty"|"none"`, `remote`, `shm:false`, `raw:false` (constants, whatever the terminal) and `png` (true when `graphics` is `"kitty"`). With `graphics:"none"` no query, placement or frame output is produced.
- **Two-stage ingest and ack timing** - A frame is validated and posted into the view's single `pending` slot at ingest (`ingest_png_frame` builds the buffer and defers to `ingest_image`, which does the one base64 validation; `reject_frame_transport` acks a non-PNG transport `shown:false, credit:true` and writes nothing). Validation rejects dimensions over 8192 px, PNG base64 over 4 MiB or malformed, and frames whose pixel size is not `cols*cw × rows*ch` within ±1 px (a stale frame is dropped `shown:false, credit:true` and followed by `media/resize` + `media/refresh`; a malformed or over-4 MiB payload is dropped `shown:false, credit:false` with no reason and the view stays open). Ingest emits no ack for the accepted frame; a pending frame superseded by a newer one is acked `shown:false, credit:true`. A frame for a hidden view or a terminal without graphics is dropped `shown:false, credit:false` and its bytes freed. `plan()` decides place-vs-drop on the UI thread: a placed frame queues exactly one `media/ack {shown:true, credit:true}`, a hidden view's pending frame `{shown:false, credit:false}`; `take_acks()`/`flush_acks()` hand those back only after the caller has written the frame to the terminal, so `shown:true` never claims an unwritten placement. Closing a view acks its pending frame `{shown:false, credit:false}` and schedules `d=I` in the next plan.
- **Activity, credit and refresh** - A view's activity is computed in `pump()` from the same frame's painter geometry and its focus flag, and `media/activity {view, activity}` is edge-triggered (sent only when the value changes): `focused` (visible and focused), `visible` (at least half its rows and columns inside `abs_rect ∩ clip`), `background` (a sliver), `hidden` (clipped to nothing, or no geometry entry this frame). A view starts as `visible`, matching tg's `open` default, so nothing is sent until it changes. A focused view whose geometry says it is not visible loses its focus in `update_geometry()` and `FrameHost::take_unfocused()` returns it, which `Root::frame()` forwards to the focus sink (`ev::MediaFocus` with `focused:false`) so `MediaItem::focused` and the border stay in step. The three edge-triggered notifications go out in this order on a resume (hidden → visible): `media/activity`, then `media/credit {view}` when credit had been withheld (any dropped-while-hidden ack carried `credit:false`), then `media/refresh {view}` when the view had ever been acked `shown:true` — tg's `refresh` resets `shown`, so it republishes the same frame number and core accepts it as a new generation. `plan()` then re-places the `placed` buffer it kept (delete first), or emits `media/refresh` once if that buffer was evicted, until a frame arrives. Per-view counts of frames transmitted are logged once a second through `MediaTransport.debug_log` (`ui.cpp` gates them on `log_enabled()` before `LOG_DEBUG` on the `plugin` module, so only `--log debug` shows them).
- **Placement lifecycle** - `plan(Writer&, geometry, theme)` writes in the kitty-required order: first the deletes for closed or newly hidden views (`d=I`), then for each view in slot order that view's own delete-before-retransmit (`a=t,f=100` PNG passthrough) for a changed generation followed by `Writer::to(row, col)` and `a=p` with `p=1`; deletes, transmissions and placements are ordered within each view, not batched across views. Geometry comes from the `MediaGeometrySet` the painter fills from the block's `Box` tag and clip rect (the same frame, no `use_effect` lag). `visible = abs_rect ∩ clip`: empty hides the view (`d=I` in the next plan, `media/activity {activity:"hidden"}`, pending dropped, credit withheld); partially visible places with `c`/`r` trimmed to the visible cells and the source pixel rect trimmed by `(abs - visible)` offsets times `cell_px` with size `visible * cell_px`. Re-place triggers are a changed generation, changed cell rect or clip, and `mark_repaint()` for cells the row diff rewrote inside the block. A hidden view that becomes visible again is retransmitted from core's `placed` buffer (delete first) or, if that buffer was evicted, asks for `media/refresh`; becoming visible also grants back withheld credit (`media/credit`) and, if the view ever showed a frame, asks for `media/refresh` (see the activity bullet). A cell-metric or terminal-size change emits `media/resize {view, cols, rows, pixels:{cw,ch}, terminal:{cols,rows}}` for every ready view, once per frame boundary, in `pump()` after the activity transitions and before the frame's `plan()` writes any placement. The render side adds: `MediaBlock`'s root `Box` carries the view tag (`BoxProps.media_tag`); `paint()` collects `{tag, abs_rect, clip}` into the frame's `MediaGeometrySet`, so the overlay uses the rects painted in the same frame (no `use_layout_rect` or `use_effect` lag). `FrameHostOverlay` bridges host and renderer: `emit()` runs `plan()` after the renderer's row diff and inside the `?2026h/l` sync block, `delete_all()` writes `a=d,q=2,d=A` only when a view still had an image on the terminal and clears every view's `image_present`/`placement` through `FrameHost::forget_images()` (leaving `placed` so the next `plan()` retransmits from it), called on `clear()` and `leave()` (before `kFullscreenOff`); `enter()` (right after `?1049h`, the first frame or a resume after a suspend) calls the overlay's `reenter()`, which forgets the images, writes the delete-all when the terminal held one, and marks a replay that the next `pump()` emits after its resize check (so a terminal resized while suspended gets one resize with the new geometry, never a stale one followed by the corrected one): `media/resize` then `media/refresh` to every ready, visible kitty view's plugin (never a second `media/ready`), so the next `plan()` retransmits each visible view from `placed` without waiting for the plugin and a view whose buffer the held-bytes budget evicted relies on that refresh; a view hidden at the resume is skipped and asks again when it scrolls back. The SIGTSTP/SIGTERM handlers in `ui.cpp` and the fatal-signal handler (`on_fatal()` in `capture.cpp`, reading the flag `restore_screen_on_crash(fd, &g_media_images)` was given) write the same delete-all (`tui::kDeleteAllImages`) before `kFullscreenOff` while the host had an image on the terminal (`FrameHost::has_terminal_images()`, sampled after each pump), so a session without a view writes no APC bytes; a host-only `FrameHostOverlay(host)` is the long-lived overlay for those three hooks, while a per-frame overlay carries that frame's geometry and theme for `frame()`; `view_rects()` reports visible block rects, and `frame()` returns the row-diff cell rects that intersect one while `cells_written()` marks those views repainted before `emit()`, so a repaint re-places in the same frame. Without a media block the overlay emits no APC bytes. `MediaBlock` shows the title and a text fallback (`[media: <title>]` plus `loading…` or `graphics not supported in this terminal`); `media_block_at()` is the hit test over the same geometry. `Theme` carries `scheme` and `background` (`load_theme()` reads the optional keys), which `media_theme_from()` forwards in `media/theme` with `motion:true`.
- **Budgets** - At most 4 open views (an extra `media/open` is answered with `media/close {reason:"too many views"}`; view ids are `[A-Za-z0-9_-]{1,64}`, titles cut to 120 bytes on a UTF-8 boundary). Each view holds at most a `pending` and a `placed` buffer, each at most the 4 MiB PNG base64 ceiling, so four views can hold at most 32 MiB. Total held bytes across views are capped at 16 MiB (`kMaxHeldBytes`, four max-size frames: `FrameHost`'s constructor takes the cap) so the cap is reachable by real frames, and a new frame over it evicts the oldest `placed` buffer, leaving that view to ask for `media/refresh` instead of retransmitting (the pending slot the new frame replaces is not counted against the cap). Titles are cut on a UTF-8 sequence boundary.
- **Input routing and focus** - Focus is exclusive (`FrameHost::focused_view()`, `AppState::focused_view` via `ev::MediaFocus`). `FrameHost::focus_view_by_tag()`/`clear_focus()`/`update_geometry()`/`set_focused()` all go through `set_view_focus()`, which emits `media/input {"view", "kind":"focus", "focused":true|false}` on every change (unfocusing sends `focus:false` before the `media/activity` change that `pump()` sends next). `Root::dispatch_events()` order is: terminal replies (`ApcEvent`/`Da1Event`) to the reply sink; Ctrl+C/Z/\ raised as signals; Escape to `tree_.dispatch()` first, then `select()` (unfocus); then for every other event, if a media view is focused and the key is not bound in the keymap's `global` context, `FrameHost::route_input(event)` — when it returns true the event is consumed (a `media/input` line was sent); then `select()` (a press on a block focuses it, a press elsewhere unfocuses, a drag selects text); then `tree_.dispatch()`. `MediaInput` translation (`media_input_event_line()` in `frame_host.cpp`) is pure: `KeyEvent` -> `key` (`media_key_name()` maps `KeyCode` to tg named keys `return`, `escape`, `tab`, `backspace`, `delete`, `insert`, `up`, `down`, `left`, `right`, `pageup`, `pagedown`, `home`, `end`, `f1`..`f12`, space to `space`, and a `Char` to the single character it inserts) with modifiers (`shift`/`alt`/`ctrl`, `meta` = `alt`); `PasteEvent` -> `text`; `MouseEvent` inside the visible rect -> `wheel` (`WheelUp` -> `dx:0, dy:-1`, `WheelDown` -> `dy:+1`, one notch = one cell; modifiers passed through for the plugin to invert on Shift) or `pointer` (`action` `press`/`release`/`move` because `params.kind` is already `pointer`; `button` `left`/`middle`/`right`); coordinates are `(col - visible.x) + 0.5`, `(row - visible.y) + 0.5` clamped to the visible rect, so a partially clipped block counts from its visible top. Reserved (empty line): Escape, Ctrl+C/Z/\, and mouse events outside the visible rect. `navigate`/`history`/`reload`/`stop`/`zoom` have line builders (`media_navigate_line()`, etc.; zoom clamps to 0.3-5.0) but no key binding in this cut. Wheel unfocused (or outside the focused view's rect) reaches the transcript `ScrollView`; a mouse press on a focused block is a `pointer` event, never a text selection. `close_all_views(reason)` sends `media/close` for every live view and queues their `d=I` deletes; `ui_media_close_all()` (called by `/clear`) closes them and dispatches `ev::MediaClose` per view so the blocks leave the transcript.

## OAuth2 Authentication Architecture

The auth module (`lib/auth/`) backs OAuth2 sign-in for HTTP MCP servers only
(`lib/mcp/mcp_oauth.c`, `mcp_signin.c`): the encrypted token store
(`oauth2_store.c/h`), the localhost callback server, the OpenAI OAuth
provider ops and JWT decoding. LLM providers use API keys; there is no
subscription login.

```mermaid
graph TB
    SignIn[MCP Sign-in<br/>mcp_signin.c] --> OAuthProv[OpenAI OAuth Provider<br/>openai_oauth_provider.c]
    SignIn --> CallbackSrv[Callback Server<br/>oauth_callback_server.c]
    OAuthProv --> OAuthStore[OAuth2 Store<br/>oauth2_store.c]
    OAuthStore --> SQLite[SQLite<br/>oauth2.db]
    OAuthStore --> AES[AES-256-GCM<br/>Token Encryption]
    OAuthProv --> FormPost[HTTP Form POST<br/>http_form_post.c]
    FormPost --> TokenEndpoint[OpenAI Token Endpoint<br/>auth.openai.com]
    CallbackSrv --> Browser[Browser OAuth Flow<br/>localhost loopback]
    OAuthProv --> JWT[JWT Decode<br/>jwt_decode.c]

    classDef authCore fill:#e8eaf6
    classDef security fill:#fce4ec
    classDef external fill:#efebe9

    class SignIn,OAuthProv,CallbackSrv,JWT authCore
    class OAuthStore,AES,SQLite security
    class FormPost,TokenEndpoint,Browser external
```

### MCP server sign-in

HTTP MCP servers reuse the same store and callback listener (`lib/mcp/mcp_oauth.c`, `mcp_signin.c`, `lib/auth/oauth_local.c`). `/mcp` starts `mcp_signin_start()`, which discovers the authorization server (RFC 9728 then RFC 8414/OIDC), uses the configured client or registers one, listens on a random loopback port (`oauth_callback_listen()`), validates `state` and `iss`, exchanges the code with `resource=<server URL>` and stores two encrypted rows in `oauth2.db` (a per-server binding with issuer, token endpoint and client, and the tokens). The HTTP transport asks `mcp_oauth_access_token()` for a bearer before each request and refreshes once after a 401; the client then reconnects the server (`mcp_client_reconnect_server()`), and its tools register before the next request. Connects never prompt or open a browser; a server without a usable token is reported as needing sign-in.

## Prompt Caching Architecture

System prompts are split into two parts to maximize cache hits across API requests within a session:

```mermaid
graph TB
    Session[Session Config<br/>system_prompt] --> Enhancement[Context Enhancement<br/>context_enhancement.c]
    Enhancement --> BasePart[Base Prompt<br/>Session-stable, cacheable]
    Enhancement --> DynPart[Dynamic Context<br/>Repo snapshot, todo state, mode, memories]

    BasePart --> SysParts[SystemPromptParts<br/>api_common.h]
    DynPart --> SysParts

    SysParts --> OpenAIPath{OpenAI Path}
    SysParts --> AnthropicPath{Anthropic Path}

    OpenAIPath --> TwoMsgs[Two System Messages<br/>Stable prefix + dynamic]
    AnthropicPath --> SysArray[System Content Array<br/>cache_control on base block]
    AnthropicPath --> ToolCache[Tool Definitions<br/>cache_control on last tool]

    classDef cache fill:#e8f5e8
    classDef split fill:#e3f2fd
    classDef path fill:#fff3e0

    class BasePart,TwoMsgs,SysArray,ToolCache cache
    class Enhancement,SysParts split
    class OpenAIPath,AnthropicPath path
```

- **OpenAI**: Two system messages in the messages array. The first (base prompt) stays byte-identical across requests, enabling automatic prefix caching. The second carries per-request dynamic context.
- **Anthropic**: System field is a JSON array of content blocks. The base prompt block has `cache_control: {"type": "ephemeral"}` for explicit caching. The last tool definition also gets `cache_control` to cache the full tool schema. The `anthropic-beta: prompt-caching-2024-07-31` header is sent automatically by the Anthropic provider.
- **`SystemPromptParts`** (`api_common.h`): Carries the split through the pipeline. `base_prompt` is the session-stable prefix; `dynamic_context` is nullable per-request additions.
- **`EnhancedPromptParts`** (`context_enhancement.h`): Owned version with allocated strings, returned by `build_enhanced_prompt_parts()`.
- **Repo Context Seeding**: On the first turn only (controlled by `AgentSession.first_turn_context_injected`), `build_dynamic_context()` calls `build_repo_snapshot()` to inject git metadata (branch, recent commits, modified files), key project files, project type detection, and a depth-2 directory tree into the dynamic context. This eliminates the model's cold-start exploration overhead (~2-5 tool calls saved). Capped at 2KB to prevent token bloat in monorepos.
- **Session Times**: `session_init()` captures `AgentSession.harness_start_time` and `previous_session_end` (the newest stored conversation message before this session wrote anything, from `conversation_tracker_last_message_time()`), and `build_dynamic_context()` renders them as a `# Session Times` section: when this process started, when the previous session last stored a message, and the gap between them. The section tells the model to treat these as ground truth when the user mentions restarting the harness. Rendered only for user-facing runs (`mode_name` `repl`/`json`/`oneshot`): a subagent's or worker's "previous session" is its live parent, so the line would be wrong there. `/clear` starts a new conversation but does not change these fields (same process), which is exactly the restart/`/clear` distinction the section exists to settle. `build_session_times_section()` is public (`context_enhancement.h`) and the recap/greeting path (`lib/agent/recap.c` `stream_unsaved_reply()`) sends it as the dynamic context of its deliberately minimal system prompt, so `/recap` and `recap_greet()` also know about restarts.
- **Provider-Specific Prompts**: Behavioral instructions tailored per provider are embedded at build time from `data/prompts/providers/` (`anthropic.txt`, `openai.txt`, `local.txt`). Compiled into `build/generated/provider_prompts.h` via `scripts/gen_data.sh` and injected into the dynamic context by `context_enhancement.c` based on the active provider.

## Streaming Response Architecture

Scaffold supports Server-Sent Events (SSE) streaming for real-time response display.

```mermaid
graph TB
    Provider[LLM Provider] --> StreamReq[Streaming Request<br/>build_streaming_request_json]
    StreamReq --> HTTPStream[HTTP Streaming<br/>http_post_streaming]
    HTTPStream --> StreamCallback[Stream Callback]
    StreamCallback --> StreamCtx[Streaming Context<br/>streaming.c/h]

    StreamCtx --> SSEParser[SSE Line Parser]
    SSEParser --> ProviderParser[Provider Parser<br/>parse_stream_event]

    ProviderParser --> EmitText[Emit Text Chunk]
    ProviderParser --> EmitThinking[Emit Thinking Chunk]
    ProviderParser --> EmitToolStart[Emit Tool Start]
    ProviderParser --> EmitToolDelta[Emit Tool Delta]

    EmitText --> Display[Real-time Display]
    EmitThinking --> Display

    classDef streaming fill:#e8f5e8
    classDef parser fill:#e3f2fd
    classDef emit fill:#fff3e0

    class Provider,StreamReq,HTTPStream,StreamCallback streaming
    class StreamCtx,SSEParser,ProviderParser parser
    class EmitText,EmitThinking,EmitToolStart,EmitToolDelta,Display emit
```

### Streaming Features
- Real-time text streaming to console
- Extended thinking content accumulation (Anthropic `thinking_delta`; OpenAI-compatible `delta.reasoning_content`, e.g. Qwen3 on omlx/vLLM), rendered dimmed and separated from the answer by exactly one blank line. On the OpenAI wire, the reasoning behind a round's tool calls is stored on that assistant message as `reasoning_content` and sent back with every later request; when the provider streams `reasoning_details` (OpenRouter), the chunks are merged by `index` (`text`, `summary` and `data` concatenate, other fields such as `signature` replace) and the merged array is sent back unchanged in place of `reasoning_content`. Reasoning is displayed from `reasoning_content` or `reasoning`, else from the details' `text` or `summary`. On the Anthropic wire, the assistant message for a tool round is stored as its content array: the round's `thinking` blocks (with the signature from `signature_delta`) and `redacted_thinking` blocks, unchanged and first, then the text, then one `tool_use` block per call, so each `tool_result` answers a `tool_use` and the model's thinking is replayed
- Tool call argument accumulation from deltas
- Provider-specific SSE parsing (Anthropic events vs OpenAI data lines)
- Configurable via `--no-stream` flag to disable

### Tool Message Shape (OpenAI-compatible)
`format_openai_message()` sends the canonical Chat Completions shape: assistant messages carrying `tool_calls` (flagged `has_tool_calls`, or content that parses as a JSON object with a `tool_calls` array) are emitted verbatim from the stored canonical JSON; other assistant content is sent as a plain string, and tool results are `{"role":"tool","tool_call_id":...,"content":...}`. Tool results are not rewritten as system messages.

### Empty-Round Handling
`iterative_loop_run()` treats a round with no tool calls, no visible text and no reasoning as a degenerate completion: it retries up to `EMPTY_RETRY_MAX` (3) times with exponential backoff, printing a warning to stderr each time. If the model stays empty, the turn ends with a visible warning and no blank assistant message is stored. A round whose stream carried an in-band `{"error": ...}` event (OpenAI-compatible local servers answer HTTP 200 and then reject, e.g. "messages must include a user message") is a failed request, not an empty model response: `streaming_round_trip_execute()` returns an error and the round goes through the stream-failure retry path, with the server message displayed. A round that fails while an interrupt is pending (Ctrl+C) is not retried: `iterative_loop_run()` returns `-2` at once, so the cancel notice prints once and no backoff delay follows.

## Subagent System

Scaffold can spawn child processes to execute tasks in parallel.

```mermaid
graph TB
    ParentScaffold[Parent Scaffold] --> SubagentTool[Subagent Tool<br/>subagent_tool.c]
    SubagentTool --> SubagentMgr[Subagent Manager]

    SubagentMgr --> Spawn[subagent_spawn]
    Spawn --> Fork[fork + exec]
    Fork --> ChildScaffold[Child Scaffold<br/>--subagent mode]

    ChildScaffold --> TaskExec[Execute Task]
    TaskExec --> Output[Capture Output]
    Output --> Pipe[stdout pipe]
    Pipe --> Poll[subagent_poll_all]
    Poll --> Status[Status Update]

    SubagentMgr --> StatusTool[Subagent Status Tool]
    StatusTool --> GetStatus[subagent_get_status]

    classDef parent fill:#e1f5fe
    classDef subagent fill:#e8f5e8
    classDef child fill:#fff3e0

    class ParentScaffold,SubagentTool,SubagentMgr parent
    class Spawn,Fork,Poll,StatusTool,GetStatus subagent
    class ChildScaffold,TaskExec,Output,Pipe,Status child
```

### Subagent Configuration
- `max_subagents`: Maximum concurrent subagents (default: 5)
- `subagent_timeout`: Timeout in seconds (default 3600, 60 minutes). `0` disables the timeout; positive values are used as given with no upper cap; negative values fall back to `SUBAGENT_TIMEOUT_DEFAULT`. Read from config at session startup via `subagent_timeout_from_config()`, and used as the manager's default for every spawned subagent.

### Subagent Conversation History
A subagent's context is its task. `agent_init()` calls `conversation_tracker_set_persistent(0)` for `--subagent` runs, so `load_conversation_history()` returns an empty history and the subagent's messages stay in memory, out of the project's conversation index.

### Subagent Tool Commands
- `subagent`: Spawn a new subagent with a task; optional `model` and `mode` are passed to the child as `--model` and `--mode`, and an unknown mode is rejected before spawning. Optional `timeout` (seconds) overrides the configured default for that subagent only: omitted or `null` inherits the manager's timeout, `0` removes the timeout, a positive integer sets it (no upper cap); a negative, fractional or non-numeric value is rejected before spawning (checked on the JSON double, not the truncated `valueint`). The per-subagent timeout lives on `Subagent.timeout_seconds` and is what `subagent_poll_all()` and `subagent_get_status()` enforce.
- `subagent_status`: Query subagent status with optional blocking wait. `wait: true` blocks until the subagent finishes, is interrupted, or hits its own `timeout_seconds`, so on an untimed subagent (`timeout: 0`) the wait has no deadline and only an interrupt ends it; the `wait` parameter description tells the model to avoid it there.

### Subagent Activity Display
Each pass of the REPL loop hands the running subagents (task, start time), then the running background tasks (command, start time), to `status_line_update_agents()`, which forwards them to `ui_status_agents()` only when the set or the elapsed second changes. The loop keeps making those passes while a turn runs, so the elapsed times tick live then too. The agents row (`  1 agent, 1 task: <task> (2m14s), <command> (3s)`) lists them whenever any are running: idle, it rests on the prompt below the activity row; during a turn it sits a blank row below the `● Working...` activity row, or below the running-tool rows, which stand in for that row.

## Background Shell Tasks

The `shell` tool's `run_in_background` flag calls `_scaffold_sys.background_start()`, which runs `background_task_start()` (`lib/tools/background_task.c`); it fails until the REPL calls `register_background_task_tools()`, which registers `task_stop`. `background_task_start()` starts `sh -c` through `process_spawn_logged()`, in its own session with stdout and stderr in `$TMPDIR/scaffold-tool-output/<pid>/task-N.log`, and returns `{task_id, output_path}` at once. Each pass of the REPL loop calls `background_tasks_poll()`, which reaps finished tasks with `waitpid(WNOHANG)` and sends the session's agent a `task_completion` direct message (exit code or signal, elapsed seconds, output path, last 20 lines). That message travels the subagent completion path: `process_pending_notifications()` shows a one-line notice, adds it to the conversation as a user message through `notification_format_for_llm()` (headed `[harness notice]`, with the task line reading `Background task <id> finished: ...`), and starts a turn. A mid-conversation system message would be dropped by the Anthropic request builder. While a turn runs the message stays unread in the store; `repl_handle_executor_event()` delivers it when the turn ends and nothing queued starts first. `task_stop` kills the task's process group and returns its last lines without a message. `background_tasks_cleanup()` kills the remaining tasks when the REPL exits. One-shot, subagent, worker and supervisor runs do not poll, so `run_in_background` returns an error there and `task_stop` is absent. `shell.py` rejects a foreground command that invokes `sleep` before running it (`_command_sleeps()`, heredoc bodies excluded and redirections/wrappers skipped) when `_scaffold_sys.background_available()` reports the REPL's background tasks, and the error tells the model to rerun it with `run_in_background: true`; elsewhere the sleep is allowed. `background_task_start()` refuses to start once `interrupt_requested()` is set.

## Inter-Agent Messaging System

Scaffold supports inter-agent communication through a messaging system that enables parent-child and peer-to-peer agent communication.

```mermaid
graph TB
    subgraph Parent Agent
        ParentScaffold[Parent Scaffold] --> MessagePoller[Message Poller<br/>message_poller.c/h]
        ParentScaffold --> MessagingTool[Messaging Tool<br/>messaging_tool.c/h]
        MessagePoller --> NotifyFmt[Notification Formatter<br/>notification_formatter.c/h]
    end

    subgraph Message Store
        MessageStore[Message Store<br/>message_store.c/h<br/>SQLite Singleton]
        MessageStore --> DirectMsgs[Direct Messages]
        MessageStore --> Channels[Pub/Sub Channels]
    end

    subgraph Child Agent
        ChildScaffold[Child Scaffold<br/>--subagent mode]
        SubagentNotify[Subagent Notify<br/>Auto-completion message]
    end

    MessagingTool --> MessageStore
    MessagePoller --> MessageStore
    SubagentNotify --> MessageStore
    MessageStore --> ParentScaffold

    classDef parent fill:#e1f5fe
    classDef store fill:#e3f2fd
    classDef child fill:#fff3e0

    class ParentScaffold,MessagePoller,MessagingTool,NotifyFmt parent
    class MessageStore,DirectMsgs,Channels store
    class ChildScaffold,SubagentNotify child
```

### Messaging Components

- **Message Store** (`message_store.c/h`): SQLite-backed singleton for persistent message storage
  - Direct messages between agents
  - Pub/sub channels for broadcast communication
  - Peek-then-consume API for non-destructive message inspection before processing
  - Automatic message expiry and cleanup
- **Message Poller** (`message_poller.c/h`): Background thread that polls for new messages
  - Uses PipeNotifier for integration with select/poll loops
  - Configurable poll interval
- **Notification Formatter** (`notification_formatter.c/h`): Formats messages for LLM context injection
- **Messaging Tool** (`messaging_tool.c/h`): Tool interface for agent messaging operations

### Messaging Tools
- `get_agent_info`: Get current agent ID and parent agent ID
- `send_message`: Send a direct message to another agent
- `check_messages`: Check for and receive pending messages
- `subscribe_channel`: Subscribe to a pub/sub channel
- `publish_channel`: Publish a message to a channel
- `check_channel_messages`: Receive messages from subscribed channels

### Automatic Subagent Notifications

When a subagent completes (success, failure, or timeout), the parent harness automatically sends a completion message to the parent agent. This eliminates the need for subagents to explicitly send messages back. The notification includes:
- Subagent ID and status
- Result or error message
- Original task description

Subagents do not have access to messaging tools - the parent harness handles all notification automatically.

## Supervisor Architecture

A supervisor runs as a single agent for the lifetime of a goal: no PLANNER/EXECUTOR split, no separate plan phase. It gets the goal, its acceptance criteria and the current world state, and decides for itself whether to research, decompose, dispatch or update state via the `goap` tool.

```mermaid
graph TB
    Orchestrator[Orchestrator<br/>orchestrator.c] --> Spawn[Spawn Supervisor<br/>--goal id]
    Spawn --> Activate{Goal in PLANNING?}
    Activate -->|Yes| GoalActive[Goal → ACTIVE]
    Activate -->|No| Run
    GoalActive --> Run[Supervisor Run]

    Run --> BuildMsg[build_supervisor_message<br/>Goal + plan_document + world state]
    Run --> Tools[GOAP Tools:<br/>create_actions, dispatch_action,\nupdate_world_state, save_plan_document]
    Run --> Complete{Goal complete?}
    Complete -->|Yes| GoalDone[Goal → COMPLETED]
    Complete -->|No| Loop[Continue: idle re-prompt\nor worker notification]

    Run --> ContextCheck{Context > 92%?}
    ContextCheck -->|Yes| ContextExit[SUPERVISOR_EXIT_CONTEXT<br/>Supervisor exits for respawn]

    classDef run fill:#e8f5e8
    classDef detect fill:#fff3e0
    classDef exit fill:#ffcdd2

    class Run,BuildMsg,Tools,Complete,Loop run
    class Orchestrator,Spawn,Activate detect
    class ContextExit,GoalActive,GoalDone exit
```

### Supervisor Lifecycle

1. **Orchestrator spawns the supervisor** (`orchestrator_spawn_supervisor()`) with `--supervisor --goal <id>`. There is no `--phase` flag on the spawn path; an older orchestrator/script that still passes one is accepted and ignored (logged at debug level) by `main.c`.
2. **Activation**: `supervisor_run()` promotes a goal found in PLANNING to ACTIVE as soon as it starts, whether that goal is fresh or was left in PLANNING by an older binary that used a separate plan phase (with or without actions/plan_document already present). `execute_start_goal` in orchestrator_tool.c also activates PLANNING/PAUSED goals immediately, before spawning.
3. **Message**: `build_supervisor_message()` describes the goal, its plan document and progress summary (when present), the acceptance criteria, the current world state and action counts, and explains what the `goap` tool does and when to use `save_plan_document`. For a goal with checked assertions it also names them, gives each one's latest result with the output tail of failing ones, and states that only a passing `check_complete` completes the goal.
4. **Run**: the LLM uses `goap` to create/decompose/dispatch actions, read worker results and update world state, calling it however many times it needs across the idle-reprompt loop described below. Goal completion (`supervisor_goal_is_complete()`, pure C check against `goal_state`/`world_state`) transitions the goal to COMPLETED. A goal with checked assertions is never completed here: only `goap check_complete` completes it (see Checked Assertions).
5. **Respawn**: Orchestrator respawns supervisors for the current project's PLANNING and ACTIVE goals whose supervisor process is gone. A process that still exists but has stopped heartbeating is left alone so a busy supervisor never gets a twin.

### Checked Assertions

A `goal_state` value of `{"check": "<command>"}` makes that key checked; `true` keeps it self-reported through `update_world_state`. `create_goal` rejects any other value, extra members in a check object and duplicate keys; key lookups in `goal_state` and `world_state` are case-sensitive.

- **Running**: `check_runner_run_goal()` runs each check in `goal_state` order with `process_spawn_check()`: `/bin/sh -c <command>` in the project directory (nearest git root of the working directory, else the working directory), in its own process group, stdin from `/dev/null`, `PYTHONHOME` and `PYTHONDONTWRITEBYTECODE` removed. The group is killed with SIGKILL when the shell exits, after `check_timeout` seconds (default `shell_max_timeout`), or on a pending interrupt. Exit 0 passes; anything else, including the timeout, interrupt and failed-to-start markers, fails.
- **Ledger**: every run appends one row to the append-only `goal_checks` table (key, command, exit status, start and finish time, `git rev-parse HEAD` and whether `git status --porcelain` was non-empty, both NULL outside git, and the last `check_output_tail_bytes` of output). A checked key's value is always its latest row; it never appears in `world_state`, and `update_world_state` rejects a call that names one.
- **Completion**: `goap check_complete` on a goal with checks runs every check, rereads `world_state`, and sets COMPLETED only when every run in that call passed and every unchecked key is true. The supervisor loop never runs checks and, for such goals, only reads the stored status. Any agent with the `goap` tool can call `check_complete`.
- **Limits**: these hold against the `goap` and orchestrator tools only. An agent with `shell`, `python` or the file tools can edit what a check runs or write the database directly.

### Supervisor Liveness

- **Heartbeat**: `goals.supervisor_heartbeat_at` (INTEGER column, auto-migrated and backfilled to 0) is written by `goal_store_heartbeat()` on every wake of the supervisor loop. The idle wait uses a 10s `select` timeout, so a running supervisor heartbeats at least that often.
- **Predicate**: `orchestrator_supervisor_alive(const Goal*, time_t now)` is true when the pid exists (`kill(pid, 0)` succeeding, or failing with EPERM for another user's process), is not a zombie (zombie children are reaped by the check), and `now - supervisor_heartbeat_at < SUPERVISOR_HEARTBEAT_TIMEOUT_SEC` (30s). `goal_store_update_supervisor()` stamps the heartbeat when a pid is recorded and clears it when the pid is cleared.
- **Logs**: supervisors are spawned with `process_spawn_logged()` (setsid, stdin from /dev/null, stdout+stderr appended) and `--log info`, writing to `~/.local/scaffold/logs/supervisor-<goal_id>.log`. `orchestrator_supervisor_log_path()` builds the path for `/goals <id>`.
- **Idle re-prompt**: `supervisor_idle_next()` (pure, in `supervisor.c`) tracks idle wakes. Only idle *timeout* wakes count — notification wakes never shorten the window — and after two of them with nothing in flight the supervisor re-prompts the model with the current world state. Re-prompts that produce no work consume the loop's error budget (3), after which the supervisor exits with `SUPERVISOR_EXIT_ERROR` instead of prompting forever. "Work in flight" means at least one action is RUNNING.
- **Orphan recovery**: on supervisor start, running actions whose work item is still ASSIGNED belong to workers of a dead supervisor. The item is handed back to the queue via `work_queue_fail()` (action → PENDING), or marked FAILED once its attempts are exhausted.

### Interactive Input Handling

`repl_run_session()` owns one `async_executor_t` (`lib/agent/async_executor.c/h`) for the session's lifetime, created at the start of the function and destroyed (cancelling any in-flight turn first) when the loop exits. This replaces a synchronous `session_process_message()` call that used to block the entire `select()` loop for a turn's full LLM round-trip plus every tool call.

- **Non-blocking submission**: `repl_line_callback()` (registered with `ui_set_line_handler()`) opens the turn with `ui_turn_start()` and calls `async_executor_start()`/`async_executor_continue()` instead of `session_process_message()`/`session_continue()` directly. Turn commands (`slash_command_is_turn()`, e.g. `/recap`) run through `async_executor_run(slash_command_run_turn)`, which opens and closes its own unsaved turn. If the executor is already running a turn, Enter steers it. A steering line goes on `g_steer_queue`, which the REPL hands the worker as `session->steering_queue`; a follow-up goes on `g_pending_queue`. Both are `lib/agent/message_queue.c/h`, a mutex-protected FIFO whose observer shows its contents (`ui_queued_steering()`, `ui_queued()`) after every change. Turn commands and plugin commands (`slash_command_is_plugin()`) typed during a turn are always follow-ups, so a non-turn plugin command never waits on the REPL thread for a plugin a turn is using; when the turn ends, queued non-turn plugin commands at the head of the queue run before the next follow-up starts. Without the terminal sink there is no steering queue and every line is a follow-up.
- **Recap output reaches plugins**: a `/recap` reply (`lib/agent/recap.c`) is streamed by its own one-shot request rather than the agent loop; when the stream finishes without an error event, the collected visible text fires `post_llm_response` with no tool calls so plugins treat it like an assistant reply (the speak plugin reads it aloud), and an errored or interrupted stream fires nothing. `turn_end` is not fired by the recap: the executor running the `/recap` command turn sends it once.
- **Shell escape hatch**: a line starting with `!` (leading whitespace ignored) runs `/bin/sh -c` off the REPL thread as one REPL-owned job (`g_bang_job` in `lib/agent/repl.c`) through the non-blocking `process_shell_start()`/`process_shell_poll()` API in `lib/util/process_spawn.c`; the job's output pipe and exec-handshake pipe are in the REPL's `select()` set and `process_shell_poll()` resolves the handshake, reaps the shell (killing its process group with SIGKILL, as `run_shell()` does) and enforces the monotonic `shell_max_timeout` deadline while the loop clamps its wait to 100 ms. Output streams line by line as it arrives (`\r`, `\r\n` and `\n` normalised to line breaks) up to `tool_result_max_bytes` (default 32768), then the `[... output truncated at N bytes]` note prints once and streaming stops while the pipe is still drained so the child never blocks; stdin is `/dev/null`. A `shell` entry in the agents/tasks footer (`status_line_update_agents()`) names the running command with its elapsed time. `!command` appends a `Ran \`command\`` user message with the normalised head to conversation history — with the same truncation note when the output was cut, so a partial result never reads as complete — and starts a continue turn when the job finishes; `!!command` displays the output only and never touches history. Lines typed while a job runs are queued (`g_pending_queue`, `!` lines on `g_shell_queue`) and replayed when the job finishes by `repl_drain_queued()`, the same drain a finished turn uses: a queued non-turn slash command is dispatched rather than sent to the model. Ctrl+C with a job cancels only the job (`process_shell_cancel()`, printing `[interrupted]` unless the child had already exited) and keeps typed text; teardown (`quit`, EOF) kills the job group, and SIGTERM kills it from `repl_on_sigterm()`, which chains to the terminal sink's handler so the terminal is restored and the process still dies by SIGTERM. A `!` line typed during a turn waits on `g_shell_queue` and starts as a job when the turn ends; if no queued input starts a turn, a shared result starts one. Interrupted, timed-out and failed-to-start runs are shown in the transcript but append nothing and start no turn. `process_spawn_check()` (goal checks) is the only remaining `run_shell()` wrapper, and it shares `spawn_shell()` with the job API. Only the REPL handles `!`; one-shot, subagent, worker and supervisor runs do not.
- **Steering**: at the top of each round, before the token check and the request, `iterative_loop_run()` takes every steering line (joined with blank lines) and appends it as one user message, shown in the transcript with `ui_steered()`. The conversation then ends with the previous batch's tool results, so a tool call is never separated from its result; nothing is injected mid-stream or after Ctrl+C. A turn whose rounds have no tool calls never reaches the loop, so its steering lines wait for the turn to end. Command handlers print through `ui_printf`, so their output joins the transcript like any other. Raw mode, which also turns on bracketed paste so a multi-line paste submits as one message, is entered only while a line handler is installed, so one-shot runs leave the terminal cooked.
- **Draining the queue**: the `select()` loop adds `async_executor_get_notify_fd()` to its `fd_set`. When readable, `async_executor_process_events()` returns one of `ASYNC_EVENT_COMPLETE`/`ASYNC_EVENT_ERROR`/`ASYNC_EVENT_INTERRUPTED`; `repl_handle_executor_event()` ends the turn it opened with `ui_turn_end()` (with the error text on failure), records the event in `g_drain_event` with `g_drain_shared` cleared, and calls `repl_drain_queued()`. A finished `!` job calls the same `repl_drain_queued()`, with `g_drain_shared` set when it appended a shared result, so those two flags carry a finished turn's event and the shared flag across the queued `!` lines that run ahead of the rest of the drain. The drain's order: queued `!` lines first (`g_shell_queue`), returning as soon as one starts a job (that job's finish drains again) and falling through the lines that start none; then a plugin turn command's `submit` text (`slash_command_take_submit()`, only after `ASYNC_EVENT_COMPLETE`) as a user turn; else on a cancelled turn with a steering queue the undelivered lines go back into the prompt (`restore_queued_input()`), plus the continue turn of a shared `!`; else all leftover steering lines as one user turn; else the follow-ups in order (a turn command through `start_command_turn()`, a non-turn slash command dispatched, not sent to the model, anything else submitted as a user turn) until one starts a turn; else a continue turn for a shared `!` (which refuses to start while a job runs); else a turn for agent messages that arrived during the turn (`process_pending_notifications()`). Lines put back into the prompt land ahead of any text being typed (`ui_input_restore()`). `async_executor_process_events()` takes the executor mutex once after reading the event, so the worker has cleared `running` before a new turn starts.
- **Terminal UI pump**: the loop also selects on `ui_input_fd()` (stdin, when the terminal sink is active) and `ui_wake_fd()` (signalled whenever any thread posts a UI event), waits at most `ui_timeout_ms()`, and calls `ui_pump()` every iteration. The prompt is the UI's `TextInput`, so typing during a turn keeps its text; without the terminal sink (stdin not a tty, `--json`) the loop reads stdin lines itself. `SIGWINCH` wakes the pump, which re-reads the terminal size. While the terminal sink runs, fd 1 and fd 2 are pipes (`ui_capture_start`): a stray write from a tool, a child process or a library shows up as a transcript line instead of corrupting the screen. The REPL draws fullscreen on the alternate screen: the transcript scrolls inside the app (PgUp/PgDn, mouse wheel, Ctrl+End or the jump pill back to the newest line) instead of the terminal's scrollback, and exit, Ctrl+Z and fatal signals hand the main screen back and turn off the terminal-global bracketed-paste and modifyOtherKeys modes the shell must not inherit; after a suspend, `RawMode::resume()` re-applies the raw termios and the repaint re-requests those modes. One-shot runs render inline, leaving their output in scrollback.
- **One-shot mode**: a one-shot run (`agent_oneshot_turn()`) installs `interrupt_init()`'s SIGINT handler, replacing the one `Py_Initialize()` installed, so Ctrl+C in the cooked terminal cancels the turn (exit 130); it calls `ui_set_interactive(0)` before `ui_init()` and starts a pump thread (`ui_start_thread()`) instead of the REPL loop. The terminal is never read, so the sink renders no prompt, no choice list and no cursor — the transcript, the streaming answer/thinking tail, running-tool rows, the activity row and the status footer are all rendered — and `ui_choose()`/`ui_choose_ex()` refuse it the same way they refuse the plain sink. `ui_set_interactive()` is consumed and reset by `ui_init()` (before anything can throw), so a later init starts interactive again. `ui_input_clear()`/`ui_input_restore()` and `ui_set_line_handler()` are never called, so raw mode is never entered and the terminal stays cooked.
- **Theme, colour and keys**: when the terminal sink opens it reads the `color` config into the colour-depth detection, loads the `theme` config (built-in, or `themes/<name>.json` under the scaffold home) into the `Root`, and applies the `keybindings` object over the default bindings (`lib/ui/tui/app/config_bridge.cpp`). It opens before the UI lock is taken, so their warnings print to stderr ahead of the UI.
- **Slash command completion**: `ui.cpp` builds `AppProps.completions` from `SLASH_COMMAND_TABLE`, and the prompt lists the matching commands while the draft is `/` plus one token. Tab completes the highlighted command while the list is shown and otherwise moves focus; Escape dismisses the list.
- **Terminal input and metrics**: the TUI decoder (`lib/ui/tui/input/decoder.cpp`) turns input bytes into `KeyEvent`s, `PasteEvent`, `MouseEvent`, `FocusEvent` and `ResizeEvent`, and consumes the CSI, SS3, APC (`ESC _ … ST`, or BEL) and DCS (`ESC P … ST`) sequence classes across arbitrary splits. An APC payload becomes an `ApcEvent` and a DA1 reply (`CSI ? … c` or a bare `CSI c`) a `Da1Event`; a string dropped as incomplete at the flush timeout swallows a terminator that arrives later (`ESC \`, or BEL after an APC) instead of decoding it as a key; `Root` forwards a `G`-prefixed APC payload and a `Da1Event` to its reply sink (`Root::set_reply_sink`, dropped when none is set) rather than the element tree, so a terminal reply never types into the prompt, while every other `?`-prefixed CSI is still dropped. The backend reports the cell pixel geometry from `TIOCGWINSZ` (`ws_xpixel`/`ws_ypixel`, 0 when unreported) through `Backend::metrics()` and `Root::metrics()`, and `ui_terminal_metrics()` exposes the terminal sink's `cols`, `rows`, `px_w` and `px_h` to C callers (all zeros under the plain sink).
- **Ctrl+C is press-sensitive**: raw mode keeps `ISIG`, so Ctrl+C still raises `SIGINT`; a terminal using the kitty keyboard protocol (which `FullscreenRenderer` requests on the alternate screen) sends it as `CSI 99;5u`, and one using modifyOtherKeys (which `RawMode` requests and `FullscreenRenderer::enter()` re-requests on resume) as `CSI 27;5;99~`, and `Root` raises `SIGINT` for it. The REPL takes `SIGINT` through `interrupt_set_press_handler(repl_on_ctrl_c)` (`lib/util/interrupt.c`; async-signal-safe). At an idle prompt the handler raises the interrupt, so work on the REPL thread (a non-turn plugin command) stops, and the `select()` loop clears the input with `ui_input_clear()`, then stops any subagents or background tasks still running (`subagent_cancel_all()`, `background_tasks_cancel_all()`). During a turn it only records the press and writes a wake pipe the loop selects on, and the loop decides: queued steering lines go back into the prompt, `async_executor_cancel()` raises the interrupt so the turn is cancelled, and `subagent_cancel_all()` / `background_tasks_cancel_all()` kill the subagents and background tasks the turn started (marked failed with `Interrupted by user`, no completion notice, so they cannot wake the agent again). With a `!` job running instead, `bang_job_cancel()` cancels only that job and keeps typed text. A press after the turn has settled, before the loop sees its event, is dropped: `async_executor_cancel()` ignores it, so it never cancels the next turn. Each new press, raised or triggered, makes the interrupt pending again even after `interrupt_acknowledge()`, so it cuts the current blocking wait short; `interrupt_requested()` stays 1 for the whole cancelled turn, so an acknowledgement by one waiting tool does not let the loop start another round or an in-flight request ignore the cancel.
- **History persistence**: `ui_history_load()`/`ui_history_save()` (`tui::History` over libhistory's file format) run against `app_home_path("history")` at REPL start/exit, only with the terminal sink.

### Live Progress (REPL)

Goal work runs out-of-band (supervisor process, possibly across REPL restarts), so progress is surfaced through a pub/sub channel rather than direct calls:

- **Channel**: `lib/orchestrator/goal_progress.c` builds a per-project channel name `goals:<project>` on top of the existing `message_store` channel primitives (`channel_create`/`channel_subscribe`/`channel_publish`/`channel_receive` in `lib/ipc/message_store.c`). The channel is created lazily on first publish or subscribe.
- **Publish**: `supervisor_run()` calls `goal_progress_publish(store, project, event, goal_name, detail)` once when it starts (`phase_started`) and for action status transitions it observes between LLM turns (`action_started`, `action_finished`, `action_failed`, `action_skipped`), plus `goal_completed` when the goal finishes. Action transitions are detected by diffing each poll's `action_store_list_by_goal()` result against a fixed-size, stack-allocated snapshot of previously-seen statuses (`ProgressSnapshotEntry[SUPERVISOR_PROGRESS_SNAPSHOT_MAX]`, declared in `supervisor.h` so tests can drive the diff directly) — no heap allocation needed across the loop's many return paths.
- **Restart-safe**: `supervisor_seed_action_snapshot()` runs once, before the run loop, populating the snapshot with the goal's actions at their CURRENT status without publishing. Without this, every respawn (routine — `orchestrator_respawn_dead` runs on a ~5s timer plus on every supervisor startup) would replay `action_finished`/`action_failed`/`action_started` for every action already terminal from the previous process lifetime.
- **Format**: `goal_progress_format(json_event)` renders one event into a single display line, e.g. `◆ todo-web-app: ✓ Write tests/conftest.py (3/7)` (✓/✗/●/◦ symbols from `ansi_codes.h`, chosen by the event tag).
- **Retention**: the `goals:<project>` channel is created non-persistent for hygiene, but growth is actually bounded by `message_cleanup_channel_messages_by_prefix(store, "goals:", max_age_seconds)` (`lib/ipc/message_store.c`), scoped to the `goals:` channel-id prefix. The message store is a single file shared by every project and by generic agent/subagent coordination channels (`lib/tools/messaging_tool.c`), so the plain `message_cleanup_channel_messages()` (unscoped: trims ALL non-persistent channels) must never be used from this path — `goal_progress_cleanup(store, max_age_seconds)` wraps the prefix-scoped variant. `ensure_channel_exists()` also calls `channel_set_persistent(store, channel_name, 0)` to self-heal channels created by an older build that still has `is_persistent=1` (otherwise `channel_create()`'s no-op on an existing id would leave the flag stuck). Both `supervisor_run()` (every loop tick, so headless/no-REPL goals are still bounded) and the REPL's ~5s recovery tick call `goal_progress_cleanup()` with `GOAL_PROGRESS_RETENTION_SECONDS` (1 hour).
- **Consume**: `repl_run_session()` subscribes to its project's channel at startup (subscriber id `"repl"`) and drains new events once per loop tick and shows each as a `ui_notice()`. In `--json` mode the formatted line goes out as a `goal_progress` JSON system event (`json_output_system`) instead, keeping stdout JSON-only.
- **Quit warning**: on `quit`/`exit`/EOF, the REPL lists this project's goals with a live supervisor (`orchestrator_supervisor_alive()`) and prints `goal_progress_quit_warning()`'s message to stderr, e.g. `2 goals still running in the background (todo-web-app, api). Run scaffold here and /goals to check on them.`
- **Known limitation**: the REPL always subscribes as agent id `"repl"`, so two concurrent interactive sessions in the same project would share one subscription cursor and each could steal the other's unread events. Not fixed in this round (low probability under the one-process-one-directory model).

### One-Shot Goal Wait

A no-phase goal created by a one-shot turn (`scaffold "build a todo app"`) keeps running under a supervisor process after `session_process_message()` returns. `lib/agent/oneshot_wait.c`'s `oneshot_wait_for_goals(session, project, started_after, poll_ms)` makes the one-shot invocation block until that goal finishes, so the process doesn't hand control back mid-build.

- **Scope**: called from `agent_run()`'s `AGENT_MODE_SINGLE_SHOT` case only after a successful turn (`ss_result == 0`); a turn-level error is returned as-is. It lists the project's goals (`goal_store_list_by_project`) and tracks only those with `created_at >= started_after` (the timestamp captured just before the turn), so a pre-existing goal from an earlier invocation is never waited on. No tracked goals means an immediate return.
- **Poll loop**: each tick drains and renders `goals:<project>` progress (subscriber id `"oneshot"`, same `goal_progress_format()` path as the REPL) and re-reads each tracked goal's status. A PLANNING/ACTIVE goal whose supervisor isn't alive (`orchestrator_supervisor_alive()`) triggers `orchestrator_respawn_dead()`. The loop has no independent timeout — it's bounded by the goal's own lifecycle (the supervisor's idle re-prompt/give-up budget), not an arbitrary deadline here.
- **Signature**: `int oneshot_wait_for_goals(AgentSession*, const char *project, time_t started_after, int poll_ms);`
- **Outcome**: returns 0 once every tracked goal is COMPLETED, 1 if any is FAILED (printing `Goal <name> failed: <reason>` — the goal's `summary` if set, else a generic message — plus `orchestrator_supervisor_log_path()` to stderr or as a `goal_failed` JSON system event), 130 if interrupted. `main.c` propagates 130 through to the process exit instead of collapsing every non-zero result to `EXIT_FAILURE`.
- **Interrupt**: the function owns its own `interrupt_init()`/`interrupt_cleanup()` pair (idempotent, so install is a no-op if already installed — tests exploit this to pre-set the pending flag with `interrupt_handler_trigger()` before calling in). On interrupt it reuses `goal_progress_quit_warning()` for the still-running goal names, printing the same "N goals still running in the background... Run scaffold here and /goals to check on them" hint the REPL prints on quit.
- **`--json` mode**: progress and the final summary go out as `json_output_system()` events on stdout (subtypes `goal_progress`, `goal_completed`, `goal_failed`, `interrupted`); otherwise they're plain lines on stderr. stdout never carries non-JSON text in `--json` mode.

### Context Pressure Detection

Context detection prevents supervisors from running out of context window space:

- **Threshold**: `CONTEXT_FULL_THRESHOLD` (0.92 = 92% of context window)
- **Signal**: `SESSION_CONTEXT_FULL` (-3) propagated through the call chain: `manage_conversation_tokens` -> `session_process_message`/`session_continue` -> `iterative_loop_run` -> `tool_executor_run_workflow` -> `process_notifications` -> `supervisor_run`
- **Exit**: Supervisor exits with `SUPERVISOR_EXIT_CONTEXT`, allowing the orchestrator to respawn it with a fresh context
- **Reactive overflow**: token estimates can undercount, so a request can still overflow. When the provider rejects it (`api_is_context_overflow()` matches the error body or in-band stream error) or it stops on `length`/`max_tokens`/`model_context_window_exceeded` with no text and no tool calls, `api_round_trip_execute()` and `streaming_send_request()` call `session_compact_for_overflow()` (`compact_conversation()` to `COMPACTION_TARGET_THRESHOLD` of the window, with `CompactionConfig.summarize` set: the oldest trimmed messages that fit in the target are summarized into the rolling summary first, and the trim goes ahead when the summary call fails) and resend once with a recomputed response budget. Nothing is resent when compaction trims nothing; a second failure is reported as usual. Every request path (first turn, `session_continue`, tool loop; buffered and streaming) goes through one of these two functions.
- **Touched files**: every compaction path record the files read and modified by tool calls in the trimmed messages in `RollingSummary.files_read`/`files_modified` (newline-separated, deduplicated, cumulative); the prompt's summary section lists them even when no summary text was generated.

### Near-Limit Notice and Reasoning Effort

- **Notice**: `iterative_loop_run()` builds `[harness notice] iteration N/200 · context used/window tokens` with `iterative_loop_format_status()` (iteration against `ITERATIVE_LOOP_MAX_ITERATIONS`, `token_usage.total_prompt_tokens` against `config.context_window`) only when the iteration is in the last tenth of the cap or the prompt is at 80%+ of the window; otherwise it returns NULL and the request goes out unchanged. The context segment is omitted when `context_window <= 0`. It is passed as an optional `status_line` argument into `api_round_trip_execute()` (buffered path) and `streaming_round_trip_execute()` (streaming path) — every other caller of those two functions passes `NULL`.
- **Attachment**: `api_common_append_status()` (`lib/network/api_common.c`) parses the already-built request JSON, finds the last entry of its `messages` (Anthropic/OpenAI/local) or `input` array, and adds the notice: as an extra `{"type":"text","text":...}` block when `content` is an array (Anthropic tool-result messages), appended to the `content` of a user message, and otherwise (OpenAI `role:tool` messages) as a separate `{"role":"user","content":...}` entry, so the model never reads it as tool output. It mutates the outgoing JSON only, after the request has been built from `session->session_data.conversation`; the stored conversation, memory and system prompt never see the status text.
- **Reasoning effort**: the `effort` config key (`low`/`medium`/`high`/`xhigh`/`max`, validated in `lib/util/config.c` with a warning on anything else) maps to Anthropic `output_config.effort` and OpenAI chat `reasoning_effort` in `build_json_payload_common()`,  Unset (`NULL`) adds nothing to the request. There is no per-model override: `model_configs` entries carry only `model`, `api_url` and `context_window`.

### Plan Document

Goals have an optional `plan_document` field (TEXT column in SQLite, `char*` in Goal struct) for persisting structured plan guidance across supervisor restarts:

- **Saved via**: `goap_save_plan_document` tool
- **Read via**: `goap_get_goal` (included in response)
- **Injected as**: the "Plan document" section of `build_supervisor_message()`, so a respawned supervisor sees it again on its first message
- **Schema migration**: Existing databases auto-migrate to add the `plan_document` column

## Tool Execution Policy

Tool calls execute as the model issues them. There is no approval gate: no prompts, allowlists, categories, rate limiting or denial tracking, and no `--yolo`/`--auto`/`--allow` flags. An `approval_gates` section left in `scaffold.config.json` is ignored.

The Python file tools resolve and open paths themselves with ordinary file I/O; there is no separate policy layer between the tool registry and the filesystem.

Every tool result (builtin, MCP, plugin) passes through `tool_result_apply_cap()` (`tool_batch_executor.c`). A result over `tool_result_max_bytes` keeps its head and tail around a `[... N bytes omitted; full output: <path> ...]` marker; the full text is written to `<path>` = `$TMPDIR/scaffold-tool-output/<pid>/<sanitized tool_call_id>.txt` (TMPDIR defaults to `/tmp`; directories 0700, files 0600) so the model can read it with `read_file` or `search_files`. If the write fails the marker has no path. `session_cleanup()` deletes the process's `<pid>` directory, so subagent and supervisor processes each remove only their own files. `session_init()` calls `tool_result_spill_sweep_stale()`, which deletes `<pid>` directories owned by the user whose process no longer exists, so a crashed or killed process leaves nothing behind past the next start.

## CLI Commands

Interactive slash commands provide direct access to state inspection without LLM involvement. Commands are registered via `slash_commands.c`. The registry is a flat table of at most 256 commands: `slash_commands_init()` registers the built-ins, then every command each initialized plugin declares (`turn` ones through `slash_command_register_turn()`). A name already registered is refused with a warning, so built-ins win over plugin commands and the first plugin to declare a name keeps it. A plugin entry dispatches `command/execute` to its plugin with the raw argument string and the command's `timeout_ms`, and prints the result's `output`; a failure prints `Error: /<command>: plugin '<name>': <reason>` and returns -1. A turn command's `submit` is stored and, when its turn ends with `ASYNC_EVENT_COMPLETE`, `repl_handle_executor_event()` starts it as a user turn (never slash dispatch); a non-turn command's `submit` is ignored with a warning. Plugin commands exist only where `slash_commands_init()` runs: the REPL, including `--json`. The REPL calls it before `ui_init()`, so the terminal sink's slash picker is built from the full registry and registration warnings print before the screen opens.

```mermaid
graph TB
    CLI[main.c<br/>Interactive Mode] --> CommandParser[Command Parser<br/>Slash commands]

    CommandParser --> MemoryCommands[Memory Commands<br/>lib/ui/memory_commands.c/h]

    MemoryCommands --> MemList[/memory list<br/>List chunks]
    MemoryCommands --> MemSearch[/memory search<br/>Search chunks]
    MemoryCommands --> MemShow[/memory show<br/>Show chunk details]
    MemoryCommands --> MemEdit[/memory edit<br/>Edit metadata]
    MemoryCommands --> MemIndices[/memory indices<br/>List indices]
    MemoryCommands --> MemStats[/memory stats<br/>Index statistics]
    MemoryCommands --> MemSessions[/memory sessions<br/>List, delete, prune sessions]

    MemList --> DocumentStore[Document Store]
    MemSearch --> DocumentStore
    MemShow --> DocumentStore
    MemEdit --> DocumentStore
    MemEdit --> VectorDB[Vector DB Service]
    MemEdit --> EmbeddingsService[Embeddings Service]
    MemIndices --> VectorDB
    MemStats --> VectorDB

    classDef cli fill:#e1f5fe
    classDef commands fill:#c8e6c9
    classDef services fill:#e3f2fd

    class CLI,CommandParser cli
    class MemoryCommands,MemList,MemSearch,MemShow,MemEdit,MemIndices,MemStats commands
    class DocumentStore,VectorDB,EmbeddingsService services
```

### Available Slash Commands
| Command | Arguments | Description |
|---------|-----------|-------------|
| `/help` | - | Show available slash commands |
| `/memory help` | - | Display help message |
| `/memory list` | `[index_name]` | List documents in an index, newest first (default: current project memory index) |
| `/memory search` | `<query>` | Hybrid search of the project's memories |
| `/memory show` | `<id>` | Display a memory, looked up in the project's memories, then the user's |
| `/memory edit` | `<id> <field> <value>` | Replace a memory's `type`, `source`, `importance` or `content`; a content edit is re-embedded and refused when embedding fails |
| `/memory indices` | - | List all available indices with stats |
| `/memory stats` | `[index_name]` | Show statistics for index |
| `/memory sessions` | `[delete <id> [--confirm] \| prune <days> [--include-legacy] [--confirm]]` | List, delete or prune the project's conversation sessions through the `vector_db` session operations |
| `/tasks` | `[subcommand]` | List/show tasks (`list`, `ready`, `show <id>`) |
| `/agents` | `[subcommand]` | List subagents and supervisors (`show <id>`) |
| `/model` | `[model_name]` | Switch AI models |
| `/mode` | `[mode_name]` | Switch behavioral prompt modes |
| `/goals` | `[subcommand]` | List GOAP goals, show details + action tree |
| `/plugins` | - | Show loaded plugins (name, version, PID, hooks, tools) |
| `/clear`, `/new` | - | Start a new session: re-points the conversation tracker session id and resets in-memory history, the rolling summary and first-turn context; `session_id` (the messaging agent id) is unchanged and stored history is kept |
| `/compact` | - | Summarize every in-memory message older than the 10 most recent into the rolling summary and drop them (`compact_conversation_to_recent()`); when the summary fails nothing is dropped; reports estimated tokens (conversation plus summary) before and after |

## Embedding Provider Abstraction

The embedding system uses a parallel registry pattern to the LLM provider system.

```mermaid
graph TB
    EmbeddingsService[Embeddings Service<br/>Singleton<br/>probes model dimension on first use] --> EmbeddingProvider[Embedding Provider<br/>embedding_provider.c/h]

    EmbeddingProvider --> Detection{Provider Detection<br/>URL-based}
    Detection -->|api.openai.com| OpenAIEmbed[OpenAI Provider<br/>openai_embedding_provider.c]
    Detection -->|localhost/other| LocalEmbed[Local Provider<br/>local_embedding_provider.c]

    OpenAIEmbed --> OpenAIAPI[OpenAI API<br/>text-embedding-3-small<br/>dimension from response]
    LocalEmbed --> LocalAPI[Local API<br/>LMStudio/Ollama<br/>dimension from response]

    OpenAIAPI --> HTTPClient[HTTP Client]
    LocalAPI --> HTTPClient

    classDef service fill:#e3f2fd
    classDef provider fill:#f3e5f5
    classDef api fill:#fff3e0

    class EmbeddingsService,EmbeddingProvider,Detection service
    class OpenAIEmbed,LocalEmbed provider
    class OpenAIAPI,LocalAPI,HTTPClient api
```

### Embedding Configuration
- **Separate API URL**: `embedding_api_url` can differ from `openai_api_url`
- **Model Selection**: Configurable via `embedding_model` setting
- **Dimension Probing**: on first use (and first use after reinitialize) the service embeds a short probe text and caches the vector dimension the model actually returns; all index creation uses that value, so models of the same provider (e.g. 384-dim vs 1536-dim OpenAI models) work correctly
- **Hard Disable on Probe Failure**: if the probe request fails, the embedding feature is disabled for the session — no static-dimension fallback. Documents are stored without vectors, hybrid search runs full-text only, and vector-only search is unavailable; no crash
- **Per-Request Failures Are Logged, Not Displayed**: a failed embedding request (e.g. empty text from an empty model reply) is reported through `LOG_ERROR` in the `llm` module, not the terminal, and the text is not stored
- **Local Models**: Supports Qwen3-Embedding, all-MiniLM, all-mpnet, and others

## Data Persistence Layer

Scaffold uses a layered persistence architecture for semantic storage.

```mermaid
graph TB
    subgraph Application Layer
        MemoryTool[Memory Tool]
        PDFTool[PDF Tool]
        ConvTracker[Conversation Tracker]
    end

    subgraph Service Layer
        VectorDBService[Vector DB Service<br/>Singleton]
        DocumentStore[Document Store<br/>document_store.c/h]
    end

    subgraph Storage Layer
        VectorDB[Vector Database<br/>vector_db.c/h]
        HNSWLib[HNSWLIB<br/>hnswlib_wrapper.h]
        DocJSON[Documents table<br/>~/.local/scaffold/scaffold.db]
        IndexFiles[Index Files<br/>~/.local/scaffold/*.index]
    end

    MemoryTool --> VectorDBService
    PDFTool --> VectorDBService
    ConvTracker --> DocumentStore

    VectorDBService --> DocumentStore
    VectorDBService --> VectorDB

    DocumentStore --> DocJSON
    VectorDB --> HNSWLib
    HNSWLib --> IndexFiles

    classDef app fill:#e8f5e8
    classDef service fill:#e3f2fd
    classDef storage fill:#efebe9

    class MemoryTool,PDFTool,ConvTracker app
    class VectorDBService,DocumentStore service
    class VectorDB,HNSWLib,DocJSON,IndexFiles storage
```

### Storage Locations
| Type | Path | Format |
|------|------|--------|
| Vector Indices | `~/.local/scaffold/*.index` | HNSWLIB binary |
| Index Metadata | `~/.local/scaffold/*.meta` | JSON |
| Documents | `~/.local/scaffold/scaffold.db` (`documents`, `document_indexes`, `documents_fts`) | SQLite + FTS5 |

### Document Store
`document_store` (`lib/db/document_store.c`) keeps documents in the shared `scaffold.db` handle that `services_create_default()` opens. `documents` holds one row per document, keyed by `(index_name, id)`, with `content`, `type`, `source`, `timestamp`, `session_id`, `metadata_json` and `has_vector`. `documents_fts` is an external-content FTS5 table (default `unicode61` tokenizer) that insert, delete and content-update triggers keep in sync. The HNSW index is derived: its labels are document ids.

- **Ids**: `document_indexes.next_id` only grows. A new id is the larger of `next_id` and the HNSW element count, so ids are never reused after a delete or after an HNSW index fails to load. `document_store_add()` returns the id. `document_store_delete_index()` removes an index entirely: its rows, its `document_indexes` row, its HNSW index and its `.index`/`.index.meta` files, so a recreated index starts again at 0.
- **Writes without vectors**: the row is committed first, then the vector is added. A NULL embedding, an embedding failure or a dimension mismatch leaves the row with `has_vector = 0`. `vector_db_service_add_text()` passes no embedding when embeddings are unavailable.
- **Full-text search**: `document_store_search_fts()` splits the query on whitespace, quotes each token as an FTS5 phrase (embedded quotes doubled) and ORs the phrases, so any input is a valid query; results are ranked by `bm25()` and scoped to the index.
- **Hybrid search**: `document_store_search_hybrid()` runs the FTS leg and, when given a query embedding, the vector leg, each over `max(4k, 20)` candidates, and fuses them with reciprocal rank fusion: each leg adds `1/(60 + rank)` (rank from 1). A document found by both legs ranks above one found by either alone. `vector_db_service_search_text()` selects hybrid, FTS-only or vector-only with `search_mode_t`; hybrid without embeddings runs the FTS leg only, vector-only returns NULL.
- **Relevance floor**: the vector leg drops hits with a cosine distance above `DOCUMENT_STORE_MAX_DISTANCE` (0.5; distance = 1 - cosine similarity), for cosine indexes only. Tuned on qwen3-embedding-8b: clearly-relevant queries sit at ~0.40-0.46, tangential or unrelated single-word queries at >= 0.59. The floor is a coarse cut-off, not a sharp separator: a tangential query can still fall just inside it. The context retriever applies the same cut-off. After the floor, the hybrid fusion leg re-indexes the surviving vector hits (best surviving hit is rank 0), so a hit's fused score is not comparable to its rank in the unfloored pool.
- **Time search**: `document_store_search_by_time()` is `ORDER BY timestamp DESC, id DESC LIMIT ?` over the `(index_name, timestamp)` index, so the conversation history load reads only its 7-day window.
- **Sessions**: `session_init()` hands the session UUID to `conversation_tracker_set_session_id()`, and every conversation write stores it in `documents.session_id`. Rows written before session ids existed have NULL and are reported as one `"legacy"` session (`DOCUMENT_STORE_LEGACY_SESSION`). Every search takes an optional `session_id` filter in which `"legacy"` selects the NULL rows. FTS and time search filter in SQL; vector hits are filtered after the HNSW search, which then draws `max(4k, 20)` neighbours, so a session holding a small share of a large index can return fewer than `k`. `document_store_list_sessions()` groups an index by session over the `(index_name, session_id, timestamp)` index, most recently active first, with message count, content bytes, rows with a vector, first and last timestamp and `substr(content, 1, 200)` of the first `user` message (SQLite counts characters, so the preview never splits a UTF-8 sequence).
- **Memory provenance**: `conversation_tracker` keeps the ids `vector_db_service_add_text()` returned for the current turn: a stored `user` message starts a turn, and each stored `assistant` message replaces the turn's assistant id. `conversation_tracker_current_turn_refs()` returns both (-1 when absent); `conversation_tracker_set_services()` clears them. `remember` writes `metadata_json.session_id` and `derived_from: [{"index": <conversation index>, "id": <id>}]` (the turn's user and assistant messages, then any `source_message_ids`, deduplicated; omitted when empty) and sets the memory row's `session_id`. Each `source_message_ids` entry must be a non-negative integer present in `conversation_tracker_index_name()`, otherwise `remember` fails and stores nothing. `recall_memories` passes the metadata through and adds `"source_missing": true` when any reference no longer resolves, or `"provenance": "none"` when `derived_from` is absent or empty. Nothing expires a memory automatically; the agent fetches the sources with `vector_db get_documents` and calls `forget_memory`.
- **Index listing**: `document_store_list_indices()` returns every `document_indexes` row with live-row aggregates (`count`, `with_vectors`, first and last timestamp), plus HNSW indexes that have no rows, sorted by name. Indexes written with embeddings off appear even without an HNSW file. `document_index_kind()` maps the name prefix to `memory` (`memory_*`, including `memory_user`), `conversation`, `legacy_memory` (`long_term_memory`), `documents` or `other`.
- **Legacy import**: `document_store_create()` imports every `~/.local/scaffold/documents/<index>/doc_N.json` directory in one `INSERT OR IGNORE` transaction per index, keeping ids and timestamps, setting `has_vector` from the HNSW index and raising `next_id` to `max(max_id + 1, HNSW element count)`. The files and directory are deleted only after the commit and only when every parsed id is present. Any unreadable or invalid file rolls the index back, keeps all its files and logs an error; the import retries on the next start.

### Index Configurations
| Index Type | Max Elements | M | ef_construction | Use Case |
|------------|--------------|---|-----------------|----------|
| Memory | 100,000 | 16 | 200 | Long-term semantic memory |
| Documents | 10,000 | 16 | 200 | PDF and document storage |

### Memory and Todo Scopes
Memory, conversation-history, and todo indices are all per project. `project_scope_index_name()` (`lib/util/project_scope.c`) resolves the nearest ancestor of the working directory containing a `.git` entry, falling back to the working directory, and names the index `<prefix>_<basename>_<fnv1a64(root)>`. The memory tool and conversation tracker resolve their names once, when their services are set. Project memories go to `memory_<…>`; `remember` with `scope=user` writes `memory_user`, which every project shares. `recall_memories` runs a hybrid search on both and merges by fused score; with embeddings off it is full-text only, and `remember` stores the row without a vector (no HNSW index is created) and reports `"vector": false`. History is stored in `conversations_<…>`, so the startup recap only covers the current project.

Todos are scoped via `todo_session_key()` (`lib/tools/todo_tool.c`), which calls `project_scope_index_name("todos", …)` on each store read/write. The session key is computed from the current working directory at the time of each call, so todos from one project are never visible in another. The `/tasks` slash command (`lib/ui/task_commands.c`) uses the same `todo_session_key()` for consistency.

## Key Features

- **Multi-Provider Support**: Seamlessly works with Anthropic, OpenAI, and local LLM servers
- **Extensible Tools**: Plugin architecture for adding new tools and capabilities
- **MCP Integration**: Model Context Protocol support for external tool servers (STDIO/HTTP/SSE)
- **Interactive CLI Commands**: Slash commands for direct memory management (`/memory`)
- **Conversation Persistence**: Automatic conversation tracking with vector database integration
- **Token Management**: Intelligent context window optimization and conversation compaction
- **Vector Database Integration**: Persistent semantic memory with HNSWLIB backend
- **Document Processing**: Automatic PDF extraction, chunking, and indexing
- **Dual Embedding Providers**: Support for OpenAI and local embedding services (LMStudio, Ollama)
- **Layered Persistence**: Document Store + Metadata Store for rich semantic storage
- **Long-term Memory System**: Semantic storage and retrieval of important information
- **Thread-Safe Services**: Concurrent access to vector databases with mutex protection
- **Centralized Configuration**: JSON config file with environment variable support
- **Portable**: Built with Cosmopolitan for universal binary compatibility
- **Memory Safe**: Defensive programming with comprehensive error handling
- **Testable**: Extensive test suite covering all major components including vector operations

## Tool Categories

### Memory Tools (3 tools)
- **`remember`**: Store information in long-term semantic memory, recording the conversation messages it came from (`source_message_ids` adds earlier ones)
- **`recall_memories`**: Search and retrieve relevant memories by keywords and semantic similarity (hybrid search), with each memory's `derived_from` and `source_missing` or `provenance: none`
- **`forget_memory`**: Delete a memory by ID

### PDF Processing Tools
- **`pdf_extract_text`**: Extract text from PDFs with configurable page ranges and output format

### Python Tools (1 tool + file-based tools)
- **`python`**: Execute arbitrary Python code with embedded interpreter

`python_interpreter_init()` releases the GIL before returning; every C→Python entry point in `python_tool.c` and `python_tool_files.c` takes it with `PyGILState_Ensure()`/`PyGILState_Release()`, so Python tools can be called from any thread. `python_interpreter_shutdown()` reacquires it before `Py_Finalize()`.

Scripts call other tools through `tools` in `__main__` (glue installed by `tools_python_install()`, backed by the `_scaffold_tools` C module). `execute_python_tool_call()` captures `tool_batch_current_session()` (a thread-local set by `tool_batch_dispatch()`) for the script's duration, so threads the script starts can call tools too. Each call releases the GIL and runs `tool_batch_dispatch()`; a nested Python file tool retakes the GIL with `PyGILState_Ensure()` on the same thread. Tools not marked `thread_safe` take a recursive lock, so concurrent script threads never run them in parallel. Results are returned uncapped as `(success, text)` and parsed to JSON in Python; `python` is refused, and `interrupt_pending()` or `python_execution_timed_out()` raise `KeyboardInterrupt` before the next call.

Cancelling a turn stops Python tool code that never polls `_scaffold_sys.cancelled()`. `execute_python_file_tool_call()` and `run_python_code()` register the calling thread (`python_tool_run_begin()`/`python_tool_run_end()`, with the GIL held) for the length of the call. `interrupt_handler_trigger()` writes a byte to the pipe from `interrupt_wake_fd()`, which is async-signal-safe; a watcher thread started by the first registration reads it, takes the GIL and calls `PyThreadState_SetAsyncExc(thread, KeyboardInterrupt)` for every registered run, on every raise, so code that swallowed one `KeyboardInterrupt` still stops on the next press. A run registered while the interrupt is already raised gets it at once. The exception lands at the thread's next bytecode, so a pure-Python loop or `os.walk` stops within milliseconds, while a blocking C call (`time.sleep`, a single long `re` match) finishes first. A `KeyboardInterrupt` while `interrupt_requested()` makes the tool return `TOOL_BATCH_INTERRUPTED_RESULT`, with the script's `stdout` added for `python`; one without it (a `python` timeout's `PyErr_SetInterrupt()`, or the tool raising it) stays an ordinary failure. `python_tool_run_end()` clears a pending exception the thread did not consume; when a nested file tool ends inside a `python` script on the same thread, the exception is raised again for the script.

File tools are invoked through `_scaffold_invoke(name, args_json)`, defined in `__main__` once by `python_load_tool_files()`. It decodes the JSON arguments (dropping top-level nulls so defaults apply), calls the tool function, and returns the JSON result envelope as its return value. Each call's state stays in its own Python frame, so concurrent file-tool calls on different threads never see each other's results.

### Python File Tools (10 embedded default tools from `src/tools/python_defaults/`)
The binary's embedded zip (`scripts/embed_python.py`, mounted at `/zip`) holds the Python stdlib (`lib/`), these default tools (`python_defaults/`), the user docs (`docs/`) and the built-in skills from `data/skills/` (`skills/`); the skills scanner reads `/zip/skills` as its lowest-precedence root and `read_file` reads `/zip/...` paths like any other file.

On init, default tools are extracted from the embedded zip into `~/.local/scaffold/tools/` as real files, and a `.scaffold-manifest.json` records the SHA-256 of every file as last installed by us. An installed file whose hash still matches its manifest entry, or which has no manifest entry at all (extracted before manifests existed), is unmodified and is refreshed from the embedded version; only a file whose hash differs from its recorded entry is a proven user edit and is left alone. A corrupt manifest, or one that exists but cannot be opened, fails closed (existing files preserved, missing files installed, manifest not rewritten). Manifest entries for tools no longer shipped are retired only when the file still matches the recorded hash.

- **`read_file`**: Read file contents with line numbers, returns dict with content/total_lines/range
- **`write_file`**: Write or append content to file (mode: "write" or "append")
- **`list_dir`**: List directory contents with ISO timestamps
- **`search_files`**: Search for patterns in files with optional context lines, returns matched_files and total_matches_found
- **`apply_patch`**: Apply text patches using Codex-compatible block find-and-replace format (supports freeform invocation); appends "run the relevant tests" hint to success details
- **`shell`**: Execute shell commands; runs each command in its own session with no controlling terminal, so prompts that open `/dev/tty` fail with `ENXIO` instead of hanging until the timeout
- **`web_fetch`**: Fetch web content
- **`pip`**: Package management (action: "install" or "list") — install pure-Python packages from PyPI or list installed packages
- **`search_history`**: Search git history with structured output (operations: log, pickaxe, blame, diff)
- **`show_structure`**: Analyze code structure without reading full files (operations: outline, imports, hierarchy, exports). Supports Python, JS/TS, Rust, Go, Java, C/C++, Ruby, and more

### Subagent Tools (2 tools)
- **`subagent`**: Spawn a child scaffold process for parallel task execution
- **`subagent_status`**: Query the status of a running subagent

### Messaging Tool (1 dispatch tool)
- **`messaging`**: Inter-agent messaging (operation: send_message, check_messages, subscribe_channel, publish_channel, check_channel_messages, get_agent_info)

### Todo Tools (2 tools)
- **`todo_write`**: Create, update status/priority, delete, or bulk set todos
- **`todo_read`**: List and filter todos by status and priority

### GOAP Tool (1 dispatch tool)
- **`goap`**: Goal/action management for supervisors (operation: get_goal, list_actions, create_goal, create_actions, update_action, dispatch_action, update_world_state, check_complete, get_action_results, save_plan_document). `check_complete` runs a goal's checked assertions and completes the goal when they pass

### Orchestrator Tool (1 dispatch tool)
- **`orchestrator`**: Orchestrator lifecycle management (operation: list_goals, goal_status, start_goal, pause_goal, cancel_goal)

### Mode Tools (1 tool)
- **`switch_mode`**: Switch behavioral prompt mode (plan, explore, debug, review, default); `--mode <name>` sets the mode a session starts in
- **`report_problem`**: Record a problem with the task or environment (`problem`, optional `details`). Appends one JSON line (`timestamp`, `session_id`, `cwd`, `problem`, `details`) to `<app home>/problems.jsonl` and shows a warning notice; a write failure is a tool error

### Vector Database Tool (1 dispatch tool)
- **`vector_db`**: Vector database operations (operation: create_index, delete_index, list_indices, add_vector, update_vector, delete_vector, get_vector, search, add_text, add_chunked_text, add_pdf_document, search_text, search_by_time, list_sessions, delete_session, prune_sessions, get_documents); `search_text` takes `mode`: `hybrid` (default), `fts` or `vector`; `search_text` and `search_by_time` take an optional `session_id`; `search_text`, `search_by_time`, `get_documents` and `list_sessions` default `index_name` to `conversation_tracker_index_name()`, and `search_by_time` defaults `start_time` to 0 and `end_time` to now. `list_indices` returns `{name, kind, current_project, count, with_vectors, first_timestamp, last_timestamp}` per index (timestamps `null` when empty); `current_project` marks `conversation_tracker_index_name()` and `memory_tool_project_index()`. `list_sessions` takes `index_name` and `limit` (default 20) and returns `{session_id, first_timestamp, last_timestamp, message_count, preview}` per session. `get_documents` takes `ids` and returns `{success, index_name, documents, missing}`: `documents` holds the found rows in the order the ids were given, `missing` the ids with no row, in the same order

## Storage and Persistence

- **Default Storage Location**: `~/.local/scaffold/` for all vector database indices
- **Index Configuration**: Separate configurations for memory storage vs document storage
- **Thread Safety**: Mutex-protected singleton services for concurrent access
- **Automatic Initialization**: Services initialize automatically on first use
- **Rich Metadata**: Timestamps, content types, and classification for all stored vectors


## Directory Structure

```
src/
├── scaffold/               # Scaffold CLI (single binary)
│   └── main.c              # Entry point (REPL, one-shot, --supervisor, --worker, --check-update, --update; --phase accepted and ignored for compatibility with older orchestrators); piped stdin → single-shot (8 MiB cap; arg+stdin merged with two newlines; empty stdin exits 2)
├── tools/                  # Python tool integration
│   ├── python_tool.c/h     # Embedded Python interpreter
│   ├── python_tool_files.c/h # Python file-based tools
│   ├── python_extension.c/h  # Tool extension interface for Python
│   ├── http_python.c/h     # Python extension for C HTTP client (_scaffold_http module)
│   ├── sys_python.c/h      # Python extension for system info (_scaffold_sys module)
│   ├── tools_python.c/h    # Python extension for calling tools from scripts (_scaffold_tools module, `tools` object)
│   └── python_defaults/    # Default Python tool files
│       ├── read_file.py
│       ├── write_file.py    # Write or append (mode parameter)
│       ├── list_dir.py
│       ├── search_files.py
│       ├── apply_patch.py
│       ├── shell.py
│       ├── web_fetch.py
│       ├── pip.py           # Package management (action: install/list)
│       ├── search_history.py # Git history search (log, pickaxe, blame, diff)
│       └── show_structure.py # Code structure analysis (outline, imports, hierarchy, exports)
lib/
├── libagent.h              # Public API for the agent library
├── types.h                 # Shared types (ToolCall, ToolResult, StreamingToolUse)
├── agent/                  # Agent abstraction and session management
│   ├── agent.c/h           # Agent lifecycle (init, run, cleanup)
│   ├── session.c/h         # Thin coordinator delegating to extracted modules, SESSION_CONTEXT_FULL (-3) propagation
│   ├── session_configurator.c/h # Configuration loading and API type detection
│   ├── message_dispatcher.c/h  # Dispatch path selection (streaming vs buffered)
│   ├── message_processor.c/h   # Buffered response handling
│   ├── api_round_trip.c/h  # Single LLM request-response cycle
│   ├── conversation_state.c/h  # Conversation history append helpers
│   ├── tool_batch_executor.c/h # Batch tool execution
│   ├── tool_orchestration.c/h  # Tool call deduplication and tracking
│   ├── repl.c/h            # Read-Eval-Print-Loop for interactive mode
│   ├── async_executor.c/h  # Non-blocking message processing thread
│   ├── message_queue.c/h   # Thread-safe FIFO for steering and follow-up lines typed during a turn
│   ├── context_enhancement.c/h  # Split prompt builder (base + dynamic context)
│   ├── recap.c/h           # Conversation recap (via /recap); reply fires post_llm_response; no LLM call at startup
│   ├── streaming_handler.c/h   # Streaming orchestration layer
│   ├── tool_executor.c/h   # Tool execution entry point
│   ├── iterative_loop.c/h  # Iterative tool-calling loop
│   └── prompt_mode.c/h     # Behavioral prompt mode definitions (plan, explore, debug, review)
├── session/                # Session data management
│   ├── session_manager.c/h # Session data structures
│   ├── conversation_tracker.c/h # Conversation persistence
│   ├── token_manager.c/h   # Token counting/allocation
│   ├── conversation_compactor.c/h # Context trimming
│   └── rolling_summary.c/h # Rolling conversation summary generation, CONTEXT_FULL_THRESHOLD (0.92)
├── db/                     # Database layer
│   ├── vector_db.c/h       # Low-level HNSWLIB wrapper
│   ├── vector_db_service.c/h # Thread-safe singleton service
│   ├── document_store.c/h  # High-level document storage
│   ├── task_store.c/h      # SQLite-based persistent task storage
│   ├── goal_store.c/h      # GOAP goal persistence (scaffold orchestration), plan_document column, schema migration
│   ├── action_store.c/h    # GOAP action persistence with hierarchy, readiness queries, and work_item_id correlation
│   ├── oauth2_store.c/h    # OAuth2 token management with PKCE, AES-256-GCM encryption, provider vtable
│   ├── sqlite_dal.c/h      # SQLite data access layer (ref-counted, recursive mutex for nested locking)
│   └── hnswlib_wrapper.cpp/h # C++ bridge
├── auth/                   # OAuth2 authentication
│   ├── openai_oauth_provider.c/h # OpenAI OAuth2 provider vtable
│   ├── oauth_callback_server.c/h # Localhost HTTP callback server
│   └── jwt_decode.c/h      # JWT payload decoding
├── llm/                    # LLM core framework
│   ├── llm_provider.c/h    # Provider abstraction layer
│   ├── model_capabilities.c/h # Model capability detection
│   ├── embeddings.c/h      # Low-level embeddings API
│   ├── embedding_provider.c/h # Embedding provider abstraction
│   ├── embeddings_service.c/h # Embeddings singleton service
│   ├── llm_client.c/h      # LLM HTTP client (accepts provider-built headers)
│   ├── models/             # Model capability implementations
│   │   ├── model_registry.c     # Data-driven model registration
│   │   ├── claude_model.c       # Claude format function
│   │   ├── gpt_model.c          # GPT format function
│   │   └── response_processing.c/h  # Thinking tag processing
│   └── providers/          # API provider implementations
│       ├── anthropic_provider.c  # Anthropic API client
│       ├── openai_provider.c     # OpenAI API client
│       ├── local_ai_provider.c   # Local AI server integration
│       ├── openai_embedding_provider.c  # OpenAI embeddings
│       └── local_embedding_provider.c   # Local embeddings
├── network/                # Network layer
│   ├── http_client.c/h     # HTTP client (cURL wrapper)
│   ├── http_form_post.c/h  # Form-urlencoded POST for OAuth token endpoints
│   ├── api_common.c/h      # API payload building with prompt caching support
│   ├── streaming.c/h       # SSE streaming infrastructure
│   ├── api_error.c/h       # Enhanced error handling with retries
│   ├── embedded_cacert.c/h # Embedded Mozilla CA certificate bundle
│   └── image_attachment.c/h # @path and tool-result images to base64
├── plugin/                 # Plugin system
│   ├── plugin_manager.c/h  # Plugin discovery, spawning, lifecycle, IPC
│   ├── plugin_protocol.c/h # JSON-RPC 2.0 protocol serialization
│   └── hook_dispatcher.c/h # Hook event routing to subscribed plugins
├── mcp/                    # Model Context Protocol
│   ├── mcp_client.c/h      # MCP client implementation
│   ├── mcp_transport.c/h   # Transport abstraction layer
│   ├── mcp_transport_stdio.c   # STDIO transport implementation
│   └── mcp_transport_http.c    # HTTP transport implementation
├── pdf/                    # PDF processing
│   └── pdf_extractor.c/h   # PDFio-based text extraction
├── ipc/                    # Inter-process communication
│   ├── ipc.h               # Public IPC API header
│   ├── pipe_notifier.c/h   # Thread-safe pipe-based notification
│   ├── agent_identity.c/h  # Thread-safe agent identity management
│   ├── message_store.c/h   # SQLite-backed direct and pub/sub messaging
│   ├── message_poller.c/h  # Background message polling
│   └── notification_formatter.c/h # LLM notification formatting
├── ui/                     # User interface components
│   ├── tui/                # Terminal UI framework (C++20)
│   │   ├── text/           # UTF-8 decoding, cell width, truncate, wrap
│   │   ├── style/          # Colours, styles, themes, SGR encoding
│   │   ├── term/           # Terminal backends
│   │   ├── render/         # Cell buffer, escape writer, differ, renderers
│   │   ├── layout/         # Flexbox layout engine
│   │   ├── core/           # Elements, reconciler, hooks, Root
│   │   ├── input/          # Key decoder, focus, keymap
│   │   ├── media/          # Kitty graphics encoder, frame host
│   │   └── components/     # Built-in components
│   ├── ui.h                # Public UI API header
│   ├── output.h            # Output formatting header
│   ├── terminal.c/h        # Terminal abstraction
│   ├── spinner.c/h         # Running-tool rows (forward to the terminal UI)
│   ├── output_formatter.c/h # Response formatting
│   ├── no_stdio.h          # Force-included into C files: poisons direct stdio
│   ├── json_output.c/h     # JSON output mode
│   ├── slash_commands.c/h  # Slash command registry and dispatch
│   ├── memory_commands.c/h # /memory slash commands
│   ├── task_commands.c/h   # /tasks slash commands
│   ├── agent_commands.c/h  # /agents slash commands (subagents + supervisors)
│   ├── goal_commands.c/h   # /goals slash commands (project-scoped list, stalled status, log path)
│   ├── model_commands.c/h  # /model slash commands
│   ├── mode_commands.c/h   # /mode slash commands
│   └── status_line.c/h     # Status state (context %/window, model, agents), forwarded to the terminal UI
├── tools/                  # Tool system
│   ├── tools.h             # Public tools API header
│   ├── tools_system.c/h    # Tool registry and execution
│   ├── tool_result_builder.c/h # Result formatting
│   ├── tool_param_dsl.c/h  # Table-driven parameter DSL
│   ├── tool_format.h       # Tool format strategy pattern
│   ├── tool_format_anthropic.c # Anthropic tool format
│   ├── tool_format_openai.c    # OpenAI tool format
│   ├── tool_extension.c/h  # Extension interface for external tools
│   ├── builtin_tools.c/h   # Built-in tool registration
│   ├── memory_tool.c/h     # Semantic memory (remember, recall_memories, forget_memory)
│   ├── pdf_tool.c/h        # PDF processing tool
│   ├── vector_db_tool.c/h  # Vector DB dispatch tool (1 tool, 13 operations)
│   ├── subagent_tool.c/h   # Subagent process spawning
│   ├── subagent_process.c/h    # Subagent I/O and lifecycle
│   ├── messaging_tool.c/h  # Messaging dispatch tool (1 tool, 6 operations)
│   ├── goap_tools.c/h      # GOAP dispatch tool (1 tool, 10 operations, scaffold only)
│   ├── orchestrator_tool.c/h # Orchestrator dispatch tool (1 tool, 6 operations, scaffold only)
│   ├── mode_tool.c/h       # LLM-callable switch_mode tool
│   ├── problem_tool.c/h    # LLM-callable report_problem tool (problems.jsonl)
│   ├── tool_cache.c/h      # Thread-safe tool result caching with file mtime invalidation
│   ├── todo_manager.c/h    # Todo data structures
│   ├── todo_tool.c/h       # Todo tool call handler
│   └── todo_display.c/h    # Todo visualization
├── services/               # Service container
│   └── services.c/h        # Dependency injection container
├── util/                   # Generic utilities
│   ├── darray.h            # Type-safe dynamic array macros
│   ├── ptrarray.h          # Type-safe dynamic pointer array with ownership
│   ├── uuid_utils.c/h      # UUID v4 generation and validation
│   ├── interrupt.c/h       # Cooperative Ctrl+C cancellation handling
│   ├── common_utils.c/h    # General utilities
│   ├── json_escape.c/h     # JSON escaping
│   ├── log.c/h             # Leveled, module-tagged structured logging
│   ├── debug_output.c/h    # JSON summarization helpers (legacy)
│   ├── document_chunker.c/h # Text chunking
│   ├── config.c/h          # Configuration management
│   ├── prompt_loader.c/h   # System prompt loading (AGENTS.md discovery: user defaults + ancestor walk to git root; cap keeps nearest files)
│   ├── skills.c/h          # Agent Skills discovery for the system prompt (last root: built-in /zip/skills)
│   ├── context_retriever.c/h # Vector context retrieval
│   ├── ansi_codes.h        # Terminal color codes and box-drawing characters
│   ├── app_home.c/h        # Centralized home directory management
│   ├── process_spawn.c/h  # Common fork/exec: to /dev/null, or detached with stdout/stderr appended to a log file
│   └── executable_path.c/h # Executable path resolution for APE binaries
├── updater/               # Self-update system
│   └── updater.c/h        # GitHub releases check, download, and apply
├── orchestrator/          # Scaffold orchestration layer
│   ├── supervisor.c/h     # Single-agent supervisor event loop (no plan/execute split), context pressure exit, orphaned action recovery
│   ├── orchestrator.c/h   # Supervisor spawning (logged, --log info), heartbeat liveness, stale-PID cleanup (dead-only), per-project respawn for PLANNING+ACTIVE goals with no live process
│   ├── goap_state.c/h     # Shared GOAP state evaluation (precondition checking, progress tracking)
│   └── role_prompts.c/h   # Role-based system prompts for workers (file override + built-in defaults)
└── workflow/               # Task queue
    └── workflow.c/h        # SQLite-backed work queue (workers spawned via subagent system)
```

