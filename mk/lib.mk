# Library build configuration for libagent

# Library output
LIBAGENT := $(OUTDIR)/libagent.a

# =============================================================================
# LIBRARY SOURCES
# =============================================================================

# IPC module
LIB_IPC_SOURCES := \
    $(LIBDIR)/ipc/pipe_notifier.c \
    $(LIBDIR)/ipc/agent_identity.c \
    $(LIBDIR)/ipc/message_store.c \
    $(LIBDIR)/ipc/message_poller.c \
    $(LIBDIR)/ipc/notification_formatter.c

# UI module
LIB_UI_SOURCES := \
    $(LIBDIR)/ui/terminal.c \
    $(LIBDIR)/ui/terminal_width.c \
    $(LIBDIR)/ui/spinner.c \
    $(LIBDIR)/ui/output_formatter.c \
    $(LIBDIR)/ui/json_output.c \
    $(LIBDIR)/ui/memory_commands.c \
    $(LIBDIR)/ui/mode_commands.c \
    $(LIBDIR)/ui/model_commands.c \
    $(LIBDIR)/ui/slash_commands.c \
    $(LIBDIR)/ui/recap_command.c \
    $(LIBDIR)/ui/task_commands.c \
    $(LIBDIR)/ui/agent_commands.c \
    $(LIBDIR)/ui/mcp_commands.c \
    $(LIBDIR)/ui/goal_commands.c \
    $(LIBDIR)/ui/status_line.c

# Tools module
LIB_TOOLS_SOURCES := \
    $(LIBDIR)/tools/tools_system.c \
    $(LIBDIR)/tools/tool_format_openai.c \
    $(LIBDIR)/tools/tool_format_anthropic.c \
    $(LIBDIR)/tools/tool_param_dsl.c \
    $(LIBDIR)/tools/tool_result_builder.c \
    $(LIBDIR)/tools/tool_extension.c \
    $(LIBDIR)/tools/builtin_tools.c \
    $(LIBDIR)/tools/memory_tool.c \
    $(LIBDIR)/tools/mode_tool.c \
    $(LIBDIR)/tools/problem_tool.c \
    $(LIBDIR)/tools/messaging_tool.c \
    $(LIBDIR)/tools/pdf_tool.c \
    $(LIBDIR)/tools/todo_manager.c \
    $(LIBDIR)/tools/todo_tool.c \
    $(LIBDIR)/tools/todo_display.c \
    $(LIBDIR)/tools/vector_db_tool.c \
    $(LIBDIR)/tools/subagent_tool.c \
    $(LIBDIR)/tools/subagent_process.c \
    $(LIBDIR)/tools/background_task.c \
    $(LIBDIR)/tools/tool_cache.c \
    $(LIBDIR)/tools/goap_tools.c \
    $(LIBDIR)/tools/orchestrator_tool.c

# Agent module
LIB_AGENT_SOURCES := \
    $(LIBDIR)/agent/agent.c \
    $(LIBDIR)/agent/change_report.c \
    $(LIBDIR)/agent/oneshot_wait.c \
    $(LIBDIR)/agent/session.c \
    $(LIBDIR)/agent/session_configurator.c \
    $(LIBDIR)/agent/message_dispatcher.c \
    $(LIBDIR)/agent/message_processor.c \
    $(LIBDIR)/agent/async_executor.c \
    $(LIBDIR)/agent/message_queue.c \
    $(LIBDIR)/agent/tool_executor.c \
    $(LIBDIR)/agent/tool_batch_executor.c \
    $(LIBDIR)/agent/api_round_trip.c \
    $(LIBDIR)/agent/conversation_state.c \
    $(LIBDIR)/agent/iterative_loop.c \
    $(LIBDIR)/agent/tool_orchestration.c \
    $(LIBDIR)/agent/streaming_handler.c \
    $(LIBDIR)/agent/context_enhancement.c \
    $(LIBDIR)/agent/prompt_mode.c \
    $(LIBDIR)/agent/recap.c \
    $(LIBDIR)/agent/repl.c

# LLM module
LIB_LLM_SOURCES := \
    $(LIBDIR)/llm/llm_provider.c \
    $(LIBDIR)/llm/llm_client.c \
    $(LIBDIR)/llm/model_capabilities.c \
    $(LIBDIR)/llm/embeddings.c \
    $(LIBDIR)/llm/embedding_provider.c \
    $(LIBDIR)/llm/embeddings_service.c \
    $(LIBDIR)/llm/providers/openai_provider.c \
    $(LIBDIR)/llm/providers/anthropic_provider.c \
    $(LIBDIR)/llm/providers/local_ai_provider.c \
    $(LIBDIR)/llm/providers/openai_embedding_provider.c \
    $(LIBDIR)/llm/providers/local_embedding_provider.c \
    $(LIBDIR)/llm/models/response_processing.c \
    $(LIBDIR)/llm/models/claude_model.c \
    $(LIBDIR)/llm/models/gpt_model.c \
    $(LIBDIR)/llm/models/model_registry.c

# Services module
LIB_SERVICES_SOURCES := $(LIBDIR)/services/services.c

# Session module
LIB_SESSION_SOURCES := \
    $(LIBDIR)/session/token_manager.c \
    $(LIBDIR)/session/conversation_tracker.c \
    $(LIBDIR)/session/conversation_compactor.c \
    $(LIBDIR)/session/rolling_summary.c \
    $(LIBDIR)/session/session_manager.c

# Util module (generic utilities)
LIB_UTIL_SOURCES := \
    $(LIBDIR)/util/uuid_utils.c \
    $(LIBDIR)/util/common_utils.c \
    $(LIBDIR)/util/json_escape.c \
    $(LIBDIR)/util/log.c \
    $(LIBDIR)/util/debug_output.c \
    $(LIBDIR)/util/document_chunker.c \
    $(LIBDIR)/util/interrupt.c \
    $(LIBDIR)/util/config.c \
    $(LIBDIR)/util/env_expand.c \
    $(LIBDIR)/util/prompt_loader.c \
    $(LIBDIR)/util/skills.c \
    $(LIBDIR)/util/app_home.c \
    $(LIBDIR)/util/project_scope.c \
    $(LIBDIR)/util/context_retriever.c \
    $(LIBDIR)/util/executable_path.c \
    $(LIBDIR)/util/process_spawn.c \
    $(LIBDIR)/util/stdin_reader.c

# PDF module
LIB_PDF_SOURCES := $(LIBDIR)/pdf/pdf_extractor.c

# Database module
LIB_DB_SOURCES := \
    $(LIBDIR)/db/sqlite_dal.c \
    $(LIBDIR)/db/vector_db.c \
    $(LIBDIR)/db/vector_db_service.c \
    $(LIBDIR)/db/document_store.c \
    $(LIBDIR)/db/task_store.c \
    $(LIBDIR)/db/goal_store.c \
    $(LIBDIR)/db/action_store.c \
    $(LIBDIR)/db/oauth2_store.c

# Database C++ sources
LIB_DB_CPP_SOURCES := $(LIBDIR)/db/hnswlib_wrapper.cpp

# Workflow module
LIB_WORKFLOW_SOURCES := $(LIBDIR)/workflow/workflow.c

# Network module
LIB_NETWORK_SOURCES := \
    $(LIBDIR)/network/http_client.c \
    $(LIBDIR)/network/http_form_post.c \
    $(LIBDIR)/network/api_common.c \
    $(LIBDIR)/network/api_error.c \
    $(LIBDIR)/network/streaming.c \
    $(LIBDIR)/network/embedded_cacert.c \
    $(LIBDIR)/network/image_attachment.c

# MCP module (Model Context Protocol)
LIB_MCP_SOURCES := \
    $(LIBDIR)/mcp/mcp_client.c \
    $(LIBDIR)/mcp/mcp_config_discovery.c \
    $(LIBDIR)/mcp/mcp_discover.c \
    $(LIBDIR)/mcp/mcp_oauth.c \
    $(LIBDIR)/mcp/mcp_signin.c \
    $(LIBDIR)/mcp/mcp_sse_parser.c \
    $(LIBDIR)/mcp/mcp_transport.c \
    $(LIBDIR)/mcp/mcp_transport_stdio.c \
    $(LIBDIR)/mcp/mcp_transport_http.c

# Plugin module (subprocess-based plugin system)
LIB_PLUGIN_SOURCES := \
    $(LIBDIR)/plugin/plugin_protocol.c \
    $(LIBDIR)/plugin/plugin_manager.c \
    $(LIBDIR)/plugin/hook_dispatcher.c

# Updater module
LIB_UPDATER_SOURCES := $(LIBDIR)/updater/updater.c

# Orchestrator module
LIB_ORCHESTRATOR_SOURCES := \
    $(LIBDIR)/orchestrator/supervisor.c \
    $(LIBDIR)/orchestrator/orchestrator.c \
    $(LIBDIR)/orchestrator/role_prompts.c \
    $(LIBDIR)/orchestrator/goap_state.c \
    $(LIBDIR)/orchestrator/check_runner.c \
    $(LIBDIR)/orchestrator/goal_progress.c

# Auth module (OAuth2 providers, JWT, callback server)
LIB_AUTH_SOURCES := \
    $(LIBDIR)/auth/jwt_decode.c \
    $(LIBDIR)/auth/openai_oauth_provider.c \
    $(LIBDIR)/auth/oauth_callback_server.c \
    $(LIBDIR)/auth/oauth_local.c

# Combined library sources
LIB_C_SOURCES := $(LIB_IPC_SOURCES) $(LIB_UI_SOURCES) $(LIB_TOOLS_SOURCES) \
    $(LIB_AGENT_SOURCES) $(LIB_SERVICES_SOURCES) $(LIB_LLM_SOURCES) \
    $(LIB_SESSION_SOURCES) $(LIB_DB_SOURCES) \
    $(LIB_WORKFLOW_SOURCES) $(LIB_UTIL_SOURCES) $(LIB_PDF_SOURCES) \
    $(LIB_NETWORK_SOURCES) $(LIB_MCP_SOURCES) $(LIB_PLUGIN_SOURCES) \
    $(LIB_UPDATER_SOURCES) $(LIB_ORCHESTRATOR_SOURCES) $(LIB_AUTH_SOURCES)

LIB_TUI_SOURCES := $(LIBDIR)/ui/tui/text/utf8.cpp $(LIBDIR)/ui/tui/text/width.cpp $(LIBDIR)/ui/tui/text/cluster.cpp $(LIBDIR)/ui/tui/text/text.cpp $(LIBDIR)/ui/tui/text/text_c.cpp $(LIBDIR)/ui/tui/text/ansi.cpp \
    $(LIBDIR)/ui/tui/style/style.cpp $(LIBDIR)/ui/tui/style/theme.cpp \
    $(LIBDIR)/ui/tui/term/tty_backend.cpp \
    $(LIBDIR)/ui/tui/render/cell_buffer.cpp $(LIBDIR)/ui/tui/render/writer.cpp $(LIBDIR)/ui/tui/render/differ.cpp \
    $(LIBDIR)/ui/tui/render/inline_renderer.cpp $(LIBDIR)/ui/tui/render/fullscreen_renderer.cpp \
    $(LIBDIR)/ui/tui/layout/flex.cpp \
    $(LIBDIR)/ui/tui/core/element.cpp $(LIBDIR)/ui/tui/core/scheduler.cpp $(LIBDIR)/ui/tui/core/reconciler.cpp \
    $(LIBDIR)/ui/tui/core/root.cpp $(LIBDIR)/ui/tui/render/painter.cpp $(LIBDIR)/ui/tui/testing.cpp \
    $(LIBDIR)/ui/tui/input/decoder.cpp $(LIBDIR)/ui/tui/term/raw_mode.cpp \
    $(LIBDIR)/ui/tui/input/focus.cpp $(LIBDIR)/ui/tui/input/keymap.cpp \
    $(LIBDIR)/ui/tui/components/basic.cpp \
    $(LIBDIR)/ui/tui/components/media_block.cpp \
    $(LIBDIR)/ui/tui/components/history.cpp $(LIBDIR)/ui/tui/components/line_editor.cpp $(LIBDIR)/ui/tui/components/text_input.cpp $(LIBDIR)/ui/tui/components/scroll_view.cpp $(LIBDIR)/ui/tui/components/select_list.cpp $(LIBDIR)/ui/tui/components/confirm.cpp $(LIBDIR)/ui/tui/components/table.cpp $(LIBDIR)/ui/tui/components/highlight.cpp $(LIBDIR)/ui/tui/components/code_block.cpp $(LIBDIR)/ui/tui/components/markdown_parse.cpp $(LIBDIR)/ui/tui/components/markdown.cpp \
    $(LIBDIR)/ui/tui/app/reducer.cpp $(LIBDIR)/ui/tui/app/ui.cpp $(LIBDIR)/ui/tui/app/sinks.cpp $(LIBDIR)/ui/tui/app/view.cpp \
    $(LIBDIR)/ui/tui/app/capture.cpp $(LIBDIR)/ui/tui/app/config_bridge.cpp \
    $(LIBDIR)/ui/tui/media/kitty_graphics.cpp $(LIBDIR)/ui/tui/media/shm_frame.cpp $(LIBDIR)/ui/tui/media/frame_host.cpp

LIB_CPP_SOURCES := $(LIB_DB_CPP_SOURCES) $(LIB_TUI_SOURCES)

LIB_SOURCES := $(LIB_C_SOURCES) $(LIB_CPP_SOURCES)
LIB_OBJECTS := $(LIB_C_SOURCES:.c=.o) $(LIB_CPP_SOURCES:.cpp=.o)
# =============================================================================
# LIBRARY BUILD RULES
# =============================================================================

# Library include path (for src/ to use lib/)
LIB_INCLUDES := -I$(LIBDIR)

# C sources may not write to the terminal directly (lib/ui/no_stdio.h).
# json_output.c owns the JSONL stream on stdout; the Python headers declare
# format(printf) attributes.
NO_STDIO := -include $(LIBDIR)/ui/no_stdio.h
$(LIBDIR)/ui/json_output.o \
$(SRCDIR)/tools/python_tool.o $(SRCDIR)/tools/python_tool_files.o \
$(SRCDIR)/tools/http_python.o $(SRCDIR)/tools/sys_python.o \
$(SRCDIR)/tools/tools_python.o: NO_STDIO :=

# Compile library C files
$(LIBDIR)/%.o: $(LIBDIR)/%.c | $(COMPILE_DEPS)
	$(CC) $(CFLAGS) $(NO_STDIO) $(INCLUDES) $(LIB_INCLUDES) -c $< -o $@

# Compile library C++ files
$(LIBDIR)/%.o: $(LIBDIR)/%.cpp | $(COMPILE_DEPS)
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(LIB_INCLUDES) -c $< -o $@

# Compile the tui framework (C++20); the shorter stem wins over the rule above
$(LIBDIR)/ui/tui/%.o: $(LIBDIR)/ui/tui/%.cpp | $(COMPILE_DEPS)
	$(CXX) $(CXXFLAGS_TUI) $(INCLUDES) $(LIB_INCLUDES) -c $< -o $@

# Thin archive (lib/ objects only) — intermediate for fat archive
LIBAGENT_THIN := $(BUILDDIR)/libagent-thin.a

$(LIBAGENT_THIN): $(LIB_OBJECTS)
	@mkdir -p $(BUILDDIR)
	$(AR) rcs $@ $(LIB_OBJECTS)

# Fat archive — bundles all deps so consumers link only libagent.a + system libs
LIBAGENT_BUNDLED_LIBS := $(LIBS_MBEDTLS) $(PDFIO_LIB) $(CJSON_LIB) $(SQLITE_LIB) \
    $(OSSP_UUID_LIB) $(PYTHON_LIB) $(ZLIB_LIB)

$(LIBAGENT): $(LIBAGENT_THIN) $(LIBAGENT_BUNDLED_LIBS)
	@mkdir -p $(dir $@)
	uv run scripts/merge_fat_archive.py $@ $(LIBAGENT_THIN) $(LIBAGENT_BUNDLED_LIBS)

# =============================================================================
# LIBRARY TARGETS
# =============================================================================

# Amalgamated public header — single file consumers include with libagent.a
LIBAGENT_HEADER := $(OUTDIR)/libagent.h
LIB_HEADERS := $(shell find $(LIBDIR) -name '*.h' -not -name 'hnswlib_wrapper.h')

$(LIBAGENT_HEADER): $(LIB_HEADERS) $(VERSION_HEADER) scripts/gen_header.py | $(ALL_LIBS)
	@uv run scripts/gen_header.py "$@"

.PHONY: libagent libagent-clean

libagent: $(LIBAGENT) $(LIBAGENT_HEADER)

libagent-clean:
	rm -f $(LIB_OBJECTS) $(LIBAGENT) $(LIBAGENT_THIN) $(LIBAGENT_HEADER)
	find $(LIBDIR) -name "*.o" -delete 2>/dev/null || true
	find $(LIBDIR) -name "*.o.d" -delete 2>/dev/null || true

# =============================================================================
# INTEGRATION WITH MAIN BUILD
# =============================================================================

# Update INCLUDES to include lib/ for all compilation
INCLUDES += $(LIB_INCLUDES)
TEST_INCLUDES += $(LIB_INCLUDES)

# Clean target should also clean library
clean: libagent-clean
