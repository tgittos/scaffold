# Test definitions and rules for scaffold
# Uses explicit templates to reduce repetition while maintaining clarity

UNITY := $(TESTDIR)/unity/unity.c

# =============================================================================
# TEST DEFINITION TEMPLATES
# =============================================================================

# Template for test variable generation
# $(1) = test name (lowercase, no prefix)
# $(2) = test file path (relative to TESTDIR, no .c)
# $(3) = additional source files
define def_test
TEST_$(1)_SOURCES := $$(TESTDIR)/$(2).c $(3) $$(UNITY)
TEST_$(1)_OBJECTS := $$(TEST_$(1)_SOURCES:.c=.o)
TEST_$(1)_TARGET := $$(TESTDIR)/test_$(1)
ALL_TEST_TARGETS += $$(TEST_$(1)_TARGET)
endef

# Template for libagent-linked test (test .c + optional extras, linked against libagent.a)
# $(1) = test name (lowercase, no prefix)
# $(2) = test file path (relative to TESTDIR, no .c)
# $(3) = additional source files (mocks, stubs — listed BEFORE libagent.a to win symbol resolution)
define def_test_lib
TEST_$(1)_SOURCES := $$(TESTDIR)/$(2).c $(3) $$(UNITY)
TEST_$(1)_OBJECTS := $$(TEST_$(1)_SOURCES:.c=.o)
TEST_$(1)_TARGET := $$(TESTDIR)/test_$(1)
ALL_TEST_TARGETS += $$(TEST_$(1)_TARGET)
endef

# Template for a C++ test linked with cosmoc++ (no libagent)
# $(1) = test name
# $(2) = test file path (relative to TESTDIR, no .cpp)
# $(3) = extra objects (tui modules under test)
define def_test_cxx
TEST_$(1)_OBJECTS := $$(TESTDIR)/$(2).o $(3) $$(UNITY:.c=.o)
TEST_$(1)_TARGET := $$(TESTDIR)/test_$(1)
ALL_TEST_TARGETS += $$(TEST_$(1)_TARGET)
$$(TEST_$(1)_TARGET): $$(TEST_$(1)_OBJECTS)
	$$(CXX) -o $$@ $$(TEST_$(1)_OBJECTS) -lpthread
endef

# =============================================================================
# TUI FRAMEWORK TESTS (C++20)
# =============================================================================

TUI_TEXT_OBJECTS := $(LIBDIR)/ui/tui/text/utf8.o $(LIBDIR)/ui/tui/text/width.o $(LIBDIR)/ui/tui/text/cluster.o $(LIBDIR)/ui/tui/text/text.o $(LIBDIR)/ui/tui/text/text_c.o $(LIBDIR)/ui/tui/text/ansi.o
TUI_STYLE_OBJECTS := $(LIBDIR)/ui/tui/style/style.o $(LIBDIR)/ui/tui/style/theme.o
TUI_RENDER_OBJECTS := $(LIBDIR)/ui/tui/term/tty_backend.o $(LIBDIR)/ui/tui/render/cell_buffer.o $(LIBDIR)/ui/tui/render/writer.o $(LIBDIR)/ui/tui/render/differ.o $(LIBDIR)/ui/tui/render/inline_renderer.o $(LIBDIR)/ui/tui/render/fullscreen_renderer.o
TUI_MEDIA_OBJECTS := $(LIBDIR)/ui/tui/media/kitty_graphics.o $(LIBDIR)/ui/tui/media/frame_host.o
TUI_CORE_OBJECTS := $(LIBDIR)/ui/tui/core/element.o $(LIBDIR)/ui/tui/core/scheduler.o $(LIBDIR)/ui/tui/core/reconciler.o $(LIBDIR)/ui/tui/layout/flex.o $(LIBDIR)/ui/tui/core/root.o $(LIBDIR)/ui/tui/render/painter.o $(LIBDIR)/ui/tui/testing.o \
    $(LIBDIR)/ui/tui/input/decoder.o $(LIBDIR)/ui/tui/input/focus.o $(LIBDIR)/ui/tui/input/keymap.o $(TUI_MEDIA_OBJECTS)
TUI_COMPONENT_OBJECTS := $(LIBDIR)/ui/tui/components/basic.o $(LIBDIR)/ui/tui/components/media_block.o $(LIBDIR)/ui/tui/components/history.o $(LIBDIR)/ui/tui/components/line_editor.o $(LIBDIR)/ui/tui/components/text_input.o $(LIBDIR)/ui/tui/components/scroll_view.o $(LIBDIR)/ui/tui/components/select_list.o $(LIBDIR)/ui/tui/components/confirm.o $(LIBDIR)/ui/tui/components/table.o $(LIBDIR)/ui/tui/components/highlight.o $(LIBDIR)/ui/tui/components/code_block.o $(LIBDIR)/ui/tui/components/markdown_parse.o $(LIBDIR)/ui/tui/components/markdown.o $(HISTORY_LIB)
TUI_APP_OBJECTS := $(LIBDIR)/ui/tui/app/reducer.o $(LIBDIR)/ui/tui/app/sinks.o $(LIBDIR)/ui/tui/app/view.o
VT_SCREEN := $(TESTDIR)/ui/tui/vt_screen.o

$(eval $(call def_test_cxx,utf8,ui/tui/test_utf8,$(LIBDIR)/ui/tui/text/utf8.o))
$(eval $(call def_test_cxx,width,ui/tui/test_width,$(LIBDIR)/ui/tui/text/width.o))
$(eval $(call def_test_cxx,cluster,ui/tui/test_cluster,$(LIBDIR)/ui/tui/text/utf8.o $(LIBDIR)/ui/tui/text/width.o $(LIBDIR)/ui/tui/text/cluster.o))
$(eval $(call def_test_cxx,text,ui/tui/test_text,$(TUI_TEXT_OBJECTS)))
$(eval $(call def_test_cxx,style,ui/tui/test_style,$(LIBDIR)/ui/tui/style/style.o))
$(eval $(call def_test_cxx,theme,ui/tui/test_theme,$(LIBDIR)/ui/tui/style/style.o $(LIBDIR)/ui/tui/style/theme.o))
$(eval $(call def_test_cxx,theme_load,ui/tui/test_theme_load,$(LIBDIR)/ui/tui/app/config_bridge.o $(TUI_STYLE_OBJECTS) $(LIBDIR)/ui/tui/input/keymap.o $(LIBDIR)/ui/tui/input/decoder.o $(TUI_TEXT_OBJECTS) $(CJSON_LIB)))
$(eval $(call def_test_cxx,ansi,ui/tui/test_ansi,$(TUI_TEXT_OBJECTS)))
$(eval $(call def_test_cxx,vt_screen,ui/tui/test_vt_screen,$(VT_SCREEN) $(TUI_TEXT_OBJECTS)))
$(eval $(call def_test_cxx,raw_mode,ui/tui/test_raw_mode,$(LIBDIR)/ui/tui/term/raw_mode.o))
$(eval $(call def_test_cxx,cell_buffer,ui/tui/test_cell_buffer,$(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,differ,ui/tui/test_differ,$(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,renderers,ui/tui/test_renderers,$(VT_SCREEN) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS) $(TUI_MEDIA_OBJECTS)))
$(eval $(call def_test_cxx,flex,ui/tui/test_flex,$(LIBDIR)/ui/tui/layout/flex.o))
$(eval $(call def_test_cxx,element,ui/tui/test_element,$(LIBDIR)/ui/tui/core/element.o))
$(eval $(call def_test_cxx,reconciler,ui/tui/test_reconciler,$(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,paint,ui/tui/test_paint,$(VT_SCREEN) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,decoder,ui/tui/test_decoder,$(LIBDIR)/ui/tui/input/decoder.o $(LIBDIR)/ui/tui/text/utf8.o))
$(eval $(call def_test_cxx,tty_metrics,ui/tui/test_tty_metrics,$(VT_SCREEN) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,focus,ui/tui/test_focus,$(VT_SCREEN) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,basic_components,ui/tui/test_basic_components,$(VT_SCREEN) $(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,history,ui/tui/test_history,$(LIBDIR)/ui/tui/components/history.o $(HISTORY_LIB)))
$(eval $(call def_test_cxx,line_editor,ui/tui/test_line_editor,$(LIBDIR)/ui/tui/components/line_editor.o $(LIBDIR)/ui/tui/components/history.o $(LIBDIR)/ui/tui/input/keymap.o $(TUI_TEXT_OBJECTS) $(HISTORY_LIB)))
$(eval $(call def_test_cxx,text_input,ui/tui/test_text_input,$(VT_SCREEN) $(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,scroll_view,ui/tui/test_scroll_view,$(VT_SCREEN) $(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,select_list,ui/tui/test_select_list,$(VT_SCREEN) $(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,confirm,ui/tui/test_confirm,$(VT_SCREEN) $(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,table,ui/tui/test_table,$(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,code_block,ui/tui/test_code_block,$(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,markdown_parse,ui/tui/test_markdown_parse,$(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,markdown_render,ui/tui/test_markdown_render,$(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,app_reducer,ui/tui/test_app_reducer,$(TUI_APP_OBJECTS) $(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,app_view,ui/tui/test_app_view,$(VT_SCREEN) $(TUI_APP_OBJECTS) $(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,kitty_graphics,ui/tui/test_kitty_graphics,$(LIBDIR)/ui/tui/media/kitty_graphics.o))
$(eval $(call def_test_cxx,frame_host,ui/tui/test_frame_host,$(TUI_MEDIA_OBJECTS) $(LIBDIR)/ui/tui/render/writer.o $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,media_block,ui/tui/test_media_block,$(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))
$(eval $(call def_test_cxx,frame_host_input,ui/tui/test_frame_host_input,$(VT_SCREEN) $(TUI_APP_OBJECTS) $(TUI_COMPONENT_OBJECTS) $(TUI_CORE_OBJECTS) $(TUI_RENDER_OBJECTS) $(TUI_TEXT_OBJECTS) $(TUI_STYLE_OBJECTS)))

# C callers of the text module (C test, C++ objects, so linked with cosmoc++)
$(eval $(call def_test,text_c,ui/tui/test_text_c,$(TUI_TEXT_OBJECTS)))
$(TEST_text_c_TARGET): $(TEST_text_c_OBJECTS)
	$(CXX) -o $@ $(TEST_text_c_OBJECTS)

# =============================================================================
# MINIMAL TESTS (no external libraries)
# =============================================================================

$(eval $(call def_test,cli_flags,scaffold/test_cli_flags,))
$(eval $(call def_test,interrupt,scaffold/test_interrupt,$(LIBDIR)/util/interrupt.c))
$(eval $(call def_test,process_spawn_check,utils/test_process_spawn_check,$(LIBDIR)/util/process_spawn.c $(LIBDIR)/util/interrupt.c))
$(eval $(call def_test,process_spawn_shell_job,utils/test_process_spawn_shell_job,$(LIBDIR)/util/process_spawn.c $(LIBDIR)/util/interrupt.c))
$(eval $(call def_test,async_executor,scaffold/test_async_executor,$(LIBDIR)/agent/async_executor.c $(LIBDIR)/util/interrupt.c $(LIBDIR)/util/debug_output.c $(LIBDIR)/util/log.c $(LIBDIR)/ipc/pipe_notifier.c $(TESTDIR)/stubs/scaffold_stub.c $(TESTDIR)/stubs/ui_stub.c))
$(eval $(call def_test,message_queue,scaffold/test_message_queue,$(LIBDIR)/agent/message_queue.c))
$(eval $(call def_test,pipe_notifier,utils/test_pipe_notifier,$(LIBDIR)/ipc/pipe_notifier.c))
$(eval $(call def_test,stdin_reader,utils/test_stdin_reader,$(LIBDIR)/util/stdin_reader.c))
$(eval $(call def_test,agent_identity,scaffold/test_agent_identity,$(LIBDIR)/ipc/agent_identity.c))
$(eval $(call def_test,prompt,utils/test_prompt_loader,$(LIBDIR)/util/prompt_loader.c $(LIBDIR)/util/skills.c $(LIBDIR)/util/project_scope.c $(LIBDIR)/util/app_home.c $(LIBDIR)/util/config.c $(LIBDIR)/util/env_expand.c $(LIBDIR)/util/debug_output.c $(LIBDIR)/util/log.c $(TESTDIR)/stubs/ui_stub.c))
$(eval $(call def_test,app_home,utils/test_app_home,$(LIBDIR)/util/app_home.c))
$(eval $(call def_test,project_scope,utils/test_project_scope,$(LIBDIR)/util/project_scope.c))
$(eval $(call def_test,skills,utils/test_skills,$(LIBDIR)/util/skills.c $(LIBDIR)/util/log.c $(LIBDIR)/util/debug_output.c $(TESTDIR)/stubs/ui_stub.c))
$(eval $(call def_test,executable_path,utils/test_executable_path,$(LIBDIR)/util/executable_path.c))
$(eval $(call def_test,todo_manager,tools/test_todo_manager,$(LIBDIR)/tools/todo_manager.c))
$(eval $(call def_test,document_chunker,test_document_chunker,$(LIBDIR)/util/document_chunker.c $(LIBDIR)/util/common_utils.c))
$(eval $(call def_test,streaming,network/test_streaming,$(LIBDIR)/network/streaming.c))
$(eval $(call def_test,darray,test_darray,))
$(eval $(call def_test,ptrarray,test_ptrarray,))
$(eval $(call def_test,tool_cache,tools/test_tool_cache,$(LIBDIR)/tools/tool_cache.c))
$(eval $(call def_test,prompt_mode,agent/test_prompt_mode,$(LIBDIR)/agent/prompt_mode.c))
$(eval $(call def_test,change_report,agent/test_change_report,$(LIBDIR)/agent/change_report.c $(LIBDIR)/util/process_spawn.c $(LIBDIR)/util/interrupt.c))
$(eval $(call def_test,oauth_callback_server,auth/test_oauth_callback_server,$(LIBDIR)/auth/oauth_callback_server.c $(TESTDIR)/stubs/ui_stub.c))


$(TEST_cli_flags_TARGET): $(TEST_cli_flags_OBJECTS) $(BUILDDIR)/.scaffold-linked
	$(CC) -o $@ $(TEST_cli_flags_OBJECTS)

$(TEST_process_spawn_check_TARGET): $(TEST_process_spawn_check_OBJECTS)
	$(CC) -o $@ $(TEST_process_spawn_check_OBJECTS)

$(TEST_process_spawn_shell_job_TARGET): $(TEST_process_spawn_shell_job_OBJECTS)
	$(CC) -o $@ $(TEST_process_spawn_shell_job_OBJECTS)

$(TEST_interrupt_TARGET): $(TEST_interrupt_OBJECTS)
	$(CC) -o $@ $(TEST_interrupt_OBJECTS)

$(TEST_message_queue_TARGET): $(TEST_message_queue_OBJECTS)
	$(CC) -o $@ $(TEST_message_queue_OBJECTS) -lpthread

$(TEST_async_executor_TARGET): $(TEST_async_executor_OBJECTS) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_async_executor_OBJECTS) $(CJSON_LIB) -lpthread

$(TEST_pipe_notifier_TARGET): $(TEST_pipe_notifier_OBJECTS)
	$(CC) -o $@ $(TEST_pipe_notifier_OBJECTS)

$(TEST_stdin_reader_TARGET): $(TEST_stdin_reader_OBJECTS)
	$(CC) -o $@ $(TEST_stdin_reader_OBJECTS)

$(TEST_agent_identity_TARGET): $(TEST_agent_identity_OBJECTS)
	$(CC) -o $@ $(TEST_agent_identity_OBJECTS) -lpthread

$(TEST_prompt_TARGET): $(TEST_prompt_OBJECTS) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_prompt_OBJECTS) $(CJSON_LIB) -lpthread

$(TEST_app_home_TARGET): $(TEST_app_home_OBJECTS)
	$(CC) -o $@ $(TEST_app_home_OBJECTS)

$(TEST_project_scope_TARGET): $(TEST_project_scope_OBJECTS)
	$(CC) -o $@ $(TEST_project_scope_OBJECTS)

$(TEST_skills_TARGET): $(TEST_skills_OBJECTS) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_skills_OBJECTS) $(CJSON_LIB) -lpthread

$(TEST_executable_path_TARGET): $(TEST_executable_path_OBJECTS)
	$(CC) -o $@ $(TEST_executable_path_OBJECTS)

$(TEST_todo_manager_TARGET): $(TEST_todo_manager_OBJECTS)
	$(CC) -o $@ $(TEST_todo_manager_OBJECTS)

$(TEST_document_chunker_TARGET): $(TEST_document_chunker_OBJECTS)
	$(CC) -o $@ $(TEST_document_chunker_OBJECTS)

$(TEST_streaming_TARGET): $(TEST_streaming_OBJECTS) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_streaming_OBJECTS) $(CJSON_LIB)

$(TEST_darray_TARGET): $(TEST_darray_OBJECTS)
	$(CC) -o $@ $(TEST_darray_OBJECTS)

$(TEST_ptrarray_TARGET): $(TEST_ptrarray_OBJECTS)
	$(CC) -o $@ $(TEST_ptrarray_OBJECTS)

$(TEST_tool_cache_TARGET): $(TEST_tool_cache_OBJECTS) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_tool_cache_OBJECTS) $(CJSON_LIB) -lpthread

$(TEST_prompt_mode_TARGET): $(TEST_prompt_mode_OBJECTS)
	$(CC) -o $@ $(TEST_prompt_mode_OBJECTS)

$(TEST_change_report_TARGET): $(TEST_change_report_OBJECTS)
	$(CC) -o $@ $(TEST_change_report_OBJECTS)

$(TEST_oauth_callback_server_TARGET): $(TEST_oauth_callback_server_OBJECTS)
	$(CC) -o $@ $(TEST_oauth_callback_server_OBJECTS) -lpthread

# =============================================================================
# UPDATER TEST
# =============================================================================

$(eval $(call def_test,updater,updater/test_updater,\
    $(TESTDIR)/updater/mock_http.c $(LIBDIR)/updater/updater.c \
    $(LIBDIR)/util/executable_path.c $(LIBDIR)/util/app_home.c))

$(TEST_updater_TARGET): $(TEST_updater_OBJECTS) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_updater_OBJECTS) $(CJSON_LIB)

$(eval $(call def_test,plugin_updater,updater/test_plugin_updater,\
    $(TESTDIR)/updater/mock_http.c $(LIBDIR)/updater/updater.c \
    $(LIBDIR)/util/executable_path.c $(LIBDIR)/util/app_home.c))

$(TEST_plugin_updater_TARGET): $(TEST_plugin_updater_OBJECTS) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_plugin_updater_OBJECTS) $(CJSON_LIB)

# =============================================================================
# CJSON TESTS
# =============================================================================

$(eval $(call def_test,config,utils/test_config,$(LIBDIR)/util/config.c $(LIBDIR)/util/env_expand.c $(LIBDIR)/util/app_home.c $(LIBDIR)/util/debug_output.c $(LIBDIR)/util/log.c $(TESTDIR)/stubs/ui_stub.c))
$(eval $(call def_test,debug_output,utils/test_debug_output,$(LIBDIR)/util/debug_output.c))
$(eval $(call def_test,log,utils/test_log,$(LIBDIR)/util/log.c $(LIBDIR)/util/debug_output.c $(TESTDIR)/stubs/ui_stub.c))
$(eval $(call def_test,terminal,utils/test_terminal,$(LIBDIR)/ui/terminal.c $(LIBDIR)/util/common_utils.c $(TESTDIR)/stubs/output_formatter_stub.c))
$(eval $(call def_test_lib,slash_commands,ui/test_slash_commands,))
$(eval $(call def_test_lib,plugin_command,ui/test_plugin_command,))
# Drives the built out/plugins/speak binary, so the plugins target runs first.
$(eval $(call def_test_lib,speak_cancel,ui/test_speak_cancel,))
$(TEST_speak_cancel_TARGET): | plugins

$(TEST_config_TARGET): $(TEST_config_OBJECTS) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_config_OBJECTS) $(CJSON_LIB) -lpthread

$(TEST_debug_output_TARGET): $(TEST_debug_output_OBJECTS) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_debug_output_OBJECTS) $(CJSON_LIB)

$(TEST_log_TARGET): $(TEST_log_OBJECTS) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_log_OBJECTS) $(CJSON_LIB) -lpthread


$(TEST_terminal_TARGET): $(TEST_terminal_OBJECTS)
	$(CC) -o $@ $(TEST_terminal_OBJECTS)

# =============================================================================
# PDF TEST
# =============================================================================

$(eval $(call def_test,pdf_extractor,pdf/test_pdf_extractor,$(LIBDIR)/pdf/pdf_extractor.c))

$(TEST_pdf_extractor_TARGET): $(TEST_pdf_extractor_OBJECTS) $(PDFIO_LIB) $(ZLIB_LIB)
	$(CC) -o $@ $(TEST_pdf_extractor_OBJECTS) $(PDFIO_LIB) $(ZLIB_LIB) -lm

# =============================================================================
# HTTP RETRY TEST
# =============================================================================

$(eval $(call def_test,http_retry,network/test_http_retry,$(LIBDIR)/network/api_error.c $(LIBDIR)/util/config.c $(LIBDIR)/util/env_expand.c $(LIBDIR)/util/app_home.c $(LIBDIR)/util/debug_output.c $(LIBDIR)/util/log.c $(TESTDIR)/stubs/ui_stub.c))

$(TEST_http_retry_TARGET): $(TEST_http_retry_OBJECTS) $(CJSON_LIB) $(LIBS_MBEDTLS)
	$(CC) -o $@ $(TEST_http_retry_OBJECTS) $(CJSON_LIB) $(LIBS_MBEDTLS) -lm -lpthread

# =============================================================================
# HTTP FORM POST TEST
# =============================================================================

$(eval $(call def_test_lib,http_form_post,network/test_http_form_post,$(TESTDIR)/mock_api_server.c))

$(TEST_http_form_post_TARGET): $(TEST_http_form_post_OBJECTS) $(LIBAGENT) $(ALL_LIBS)
	$(CXX) $(LDFLAGS) -o $@ $(TEST_http_form_post_OBJECTS) $(LIBAGENT) $(LIBS) -lpthread

# =============================================================================
# HTTP STREAMING ERROR TEST
# =============================================================================

$(eval $(call def_test_lib,http_streaming_error,network/test_http_streaming_error,$(TESTDIR)/mock_api_server.c))

$(TEST_http_streaming_error_TARGET): $(TEST_http_streaming_error_OBJECTS) $(LIBAGENT) $(ALL_LIBS)
	$(CXX) $(LDFLAGS) -o $@ $(TEST_http_streaming_error_OBJECTS) $(LIBAGENT) $(LIBS) -lpthread

# =============================================================================
# SQLITE TESTS
# =============================================================================

$(eval $(call def_test,sqlite_dal,db/test_sqlite_dal,$(LIBDIR)/db/sqlite_dal.c $(LIBDIR)/util/app_home.c))
$(eval $(call def_test,task_store,db/test_task_store,$(LIBDIR)/db/task_store.c $(LIBDIR)/db/sqlite_dal.c $(LIBDIR)/util/uuid_utils.c $(LIBDIR)/util/app_home.c))
$(eval $(call def_test,message_store,db/test_message_store,$(LIBDIR)/ipc/message_store.c $(LIBDIR)/db/sqlite_dal.c $(LIBDIR)/util/uuid_utils.c $(LIBDIR)/util/app_home.c))

$(TEST_sqlite_dal_TARGET): $(TEST_sqlite_dal_OBJECTS) $(SQLITE_LIB)
	$(CC) -o $@ $(TEST_sqlite_dal_OBJECTS) $(SQLITE_LIB) -lpthread -lm

$(TEST_task_store_TARGET): $(TEST_task_store_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB)
	$(CC) -o $@ $(TEST_task_store_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) -lpthread -lm

$(TEST_message_store_TARGET): $(TEST_message_store_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB)
	$(CC) -o $@ $(TEST_message_store_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) -lpthread -lm

$(eval $(call def_test,goal_store,db/test_goal_store,$(LIBDIR)/db/goal_store.c $(LIBDIR)/db/sqlite_dal.c $(LIBDIR)/util/uuid_utils.c $(LIBDIR)/util/app_home.c $(LIBDIR)/util/project_scope.c))
$(eval $(call def_test,action_store,db/test_action_store,$(LIBDIR)/db/action_store.c $(LIBDIR)/db/sqlite_dal.c $(LIBDIR)/orchestrator/goap_state.c $(LIBDIR)/util/uuid_utils.c $(LIBDIR)/util/app_home.c))

$(TEST_goal_store_TARGET): $(TEST_goal_store_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_goal_store_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) $(CJSON_LIB) -lpthread -lm

$(TEST_action_store_TARGET): $(TEST_action_store_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_action_store_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) $(CJSON_LIB) -lpthread -lm

$(eval $(call def_test,oauth2_store,db/test_oauth2_store,\
    $(LIBDIR)/db/oauth2_store.c $(LIBDIR)/db/sqlite_dal.c $(LIBDIR)/util/app_home.c $(TESTDIR)/stubs/ui_stub.c))

$(TEST_oauth2_store_TARGET): $(TEST_oauth2_store_OBJECTS) $(SQLITE_LIB) $(LIBS_MBEDTLS)
	$(CC) -o $@ $(TEST_oauth2_store_OBJECTS) $(SQLITE_LIB) $(LIBS_MBEDTLS) -lpthread -lm

$(eval $(call def_test,oauth2_refresh_rotate,db/test_oauth2_refresh_rotate,\
    $(LIBDIR)/db/oauth2_store.c $(LIBDIR)/db/sqlite_dal.c $(LIBDIR)/util/app_home.c $(TESTDIR)/stubs/ui_stub.c))

$(TEST_oauth2_refresh_rotate_TARGET): $(TEST_oauth2_refresh_rotate_OBJECTS) $(SQLITE_LIB) $(LIBS_MBEDTLS)
	$(CC) -o $@ $(TEST_oauth2_refresh_rotate_OBJECTS) $(SQLITE_LIB) $(LIBS_MBEDTLS) -lpthread -lm

$(eval $(call def_test_lib,openai_oauth_provider,auth/test_openai_oauth_provider,\
    $(TESTDIR)/mock_api_server.c))

$(TEST_openai_oauth_provider_TARGET): $(TEST_openai_oauth_provider_OBJECTS) $(LIBAGENT) $(ALL_LIBS)
	$(CXX) $(LDFLAGS) -o $@ $(TEST_openai_oauth_provider_OBJECTS) $(LIBAGENT) $(LIBS) -lpthread

$(eval $(call def_test,jwt_decode,auth/test_jwt_decode,$(LIBDIR)/auth/jwt_decode.c))

$(TEST_jwt_decode_TARGET): $(TEST_jwt_decode_OBJECTS) $(CJSON_LIB) $(LIBS_MBEDTLS)
	$(CC) -o $@ $(TEST_jwt_decode_OBJECTS) $(CJSON_LIB) $(LIBS_MBEDTLS) -lm

$(eval $(call def_test,orchestrator,orchestrator/test_orchestrator,$(LIBDIR)/orchestrator/orchestrator.c $(LIBDIR)/db/goal_store.c $(LIBDIR)/db/sqlite_dal.c $(LIBDIR)/util/uuid_utils.c $(LIBDIR)/util/app_home.c $(LIBDIR)/util/executable_path.c $(LIBDIR)/util/process_spawn.c $(LIBDIR)/util/interrupt.c $(LIBDIR)/util/project_scope.c $(LIBDIR)/util/debug_output.c $(LIBDIR)/util/log.c $(TESTDIR)/stubs/ui_stub.c))

$(TEST_orchestrator_TARGET): $(TEST_orchestrator_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_orchestrator_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) $(CJSON_LIB) -lpthread -lm

$(eval $(call def_test,role_prompts,orchestrator/test_role_prompts,$(LIBDIR)/orchestrator/role_prompts.c $(LIBDIR)/util/app_home.c))

$(TEST_role_prompts_TARGET): $(TEST_role_prompts_OBJECTS)
	$(CC) -o $@ $(TEST_role_prompts_OBJECTS)

# Messaging deps (use stubs that conflict with libagent.a symbols)
MESSAGING_DEPS := \
    $(LIBDIR)/ipc/message_poller.c \
    $(LIBDIR)/ipc/notification_formatter.c \
    $(LIBDIR)/ipc/message_store.c \
    $(LIBDIR)/db/sqlite_dal.c \
    $(LIBDIR)/util/uuid_utils.c \
    $(LIBDIR)/util/app_home.c \
    $(LIBDIR)/util/common_utils.c \
    $(LIBDIR)/ipc/pipe_notifier.c \
    $(TESTDIR)/stubs/services_stub.c \
    $(TESTDIR)/stubs/output_formatter_stub.c

$(eval $(call def_test,message_poller,messaging/test_message_poller,$(MESSAGING_DEPS)))
$(eval $(call def_test,notification_formatter,messaging/test_notification_formatter,$(MESSAGING_DEPS)))

$(TEST_message_poller_TARGET): $(TEST_message_poller_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_message_poller_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) $(CJSON_LIB) -lpthread -lm

$(TEST_notification_formatter_TARGET): $(TEST_notification_formatter_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_notification_formatter_OBJECTS) $(SQLITE_LIB) $(OSSP_UUID_LIB) $(CJSON_LIB) -lpthread -lm

# =============================================================================
# VECTOR DB TEST (minimal, just hnswlib)
# =============================================================================

TEST_vector_db_SOURCES := $(TESTDIR)/db/test_vector_db.c $(LIBDIR)/db/vector_db.c $(LIBDIR)/util/app_home.c $(LIB_DB_CPP_SOURCES) $(UNITY)
TEST_vector_db_OBJECTS := $(TESTDIR)/db/test_vector_db.o $(LIBDIR)/db/vector_db.o $(LIBDIR)/util/app_home.o $(LIBDIR)/db/hnswlib_wrapper.o $(TESTDIR)/unity/unity.o
TEST_vector_db_TARGET := $(TESTDIR)/test_vector_db
ALL_TEST_TARGETS += $(TEST_vector_db_TARGET)

$(TEST_vector_db_TARGET): $(TEST_vector_db_OBJECTS) $(HNSWLIB_DIR)/hnswlib/hnswlib.h
	$(CXX) -o $@ $(TEST_vector_db_OBJECTS) -lpthread -lm

# =============================================================================
# LIBAGENT-LINKED TESTS
# =============================================================================

# Mock embeddings sources for tests that need mocked embedding API
MOCK_EMBEDDINGS_SOURCES := $(TESTDIR)/mock_api_server.c $(TESTDIR)/mock_embeddings.c $(TESTDIR)/mock_embeddings_server.c

$(eval $(call def_test_lib,tool_param_dsl,tools/test_tool_param_dsl,))
$(eval $(call def_test_lib,json_output,utils/test_json_output,))
$(eval $(call def_test_lib,output,utils/test_output_formatter,))
$(eval $(call def_test_lib,tools_system,tools/test_tools_system,))
$(eval $(call def_test_lib,todo_tool_scope,tools/test_todo_tool_scope,))
$(eval $(call def_test_lib,vector_db_tool,tools/test_vector_db_tool,$(MOCK_EMBEDDINGS_SOURCES)))
$(eval $(call def_test_lib,memory_tool,tools/test_memory_tool,$(MOCK_EMBEDDINGS_SOURCES)))
$(eval $(call def_test_lib,memory_mgmt,test_memory_management,))
$(eval $(call def_test_lib,token_manager,session/test_token_manager,))
$(eval $(call def_test_lib,conversation_compactor,session/test_conversation_compactor,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,rolling_summary,session/test_rolling_summary,))
$(eval $(call def_test_lib,embeddings_service,llm/test_embeddings_service,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,embeddings_service_reinit,llm/test_embeddings_service_reinit,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,model_tools,llm/test_model_tools,))
$(eval $(call def_test_lib,openai_streaming,llm/test_openai_streaming,))
$(eval $(call def_test_lib,anthropic_streaming,llm/test_anthropic_streaming,))
$(eval $(call def_test_lib,messages_array_bug,network/test_messages_array_bug,))
$(eval $(call def_test_lib,openai_message_format,network/test_openai_message_format,))
$(eval $(call def_test_lib,effort_config,network/test_effort_config,))
$(eval $(call def_test_lib,mcp_client,mcp/test_mcp_client,))
$(eval $(call def_test_lib,mcp_config_discovery,mcp/test_mcp_config_discovery,))
$(eval $(call def_test_lib,mcp_sse_parser,mcp/test_mcp_sse_parser,))
$(eval $(call def_test_lib,mcp_negotiation,mcp/test_mcp_negotiation,$(TESTDIR)/mcp/mock_mcp_http_server.c))
$(eval $(call def_test_lib,mcp_startup,mcp/test_mcp_startup,$(TESTDIR)/mcp/mock_mcp_http_server.c))
$(eval $(call def_test_lib,mcp_oauth,mcp/test_mcp_oauth,$(TESTDIR)/mcp/mock_mcp_http_server.c))
$(eval $(call def_test_lib,mcp_signin,mcp/test_mcp_signin,$(TESTDIR)/mcp/mock_mcp_http_server.c))
$(eval $(call def_test_lib,mcp_oauth_connect,mcp/test_mcp_oauth_connect,$(TESTDIR)/mcp/mock_mcp_http_server.c))
$(eval $(call def_test_lib,subagent_tool,tools/test_subagent_tool,))
$(eval $(call def_test_lib,background_task,tools/test_background_task,))
$(eval $(call def_test_lib,incomplete_task_bug,scaffold/test_incomplete_task_bug,))
$(eval $(call def_test_lib,conversation,session/test_conversation_tracker,))
$(eval $(call def_test_lib,conversation_vdb,session/test_conversation_vector_db,$(TESTDIR)/mock_embeddings.c $(TESTDIR)/mock_embeddings_service.c))
$(eval $(call def_test_lib,tool_calls_not_stored,session/test_tool_calls_not_stored,$(TESTDIR)/mock_api_server.c $(TESTDIR)/mock_embeddings.c $(TESTDIR)/mock_embeddings_server.c))
$(eval $(call def_test_lib,document_store,db/test_document_store,))
$(eval $(call def_test_lib,http,network/test_http_client,))
$(eval $(call def_test_lib,scaffold,scaffold/test_scaffold,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,iterative_loop_empty,scaffold/test_iterative_loop_empty,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,iterative_loop_cancel,scaffold/test_iterative_loop_cancel,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,context_overflow,scaffold/test_context_overflow,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,iterative_loop_steering,scaffold/test_iterative_loop_steering,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,iterative_loop_status,scaffold/test_iterative_loop_status,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,iterative_loop_hooks,scaffold/test_iterative_loop_hooks,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,message_dispatcher,scaffold/test_message_dispatcher,))
$(eval $(call def_test_lib,message_processor,scaffold/test_message_processor,))
$(eval $(call def_test_lib,recap,scaffold/test_recap,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,parallel_batch,agent/test_parallel_batch,))
$(eval $(call def_test_lib,tool_wire_format,agent/test_tool_wire_format,$(TESTDIR)/mock_api_server.c))
$(eval $(call def_test_lib,model_commands,ui/test_model_commands,))
$(eval $(call def_test_lib,task_commands,ui/test_task_commands,))
$(eval $(call def_test_lib,agent_commands,ui/test_agent_commands,))
$(eval $(call def_test_lib,mcp_commands,ui/test_mcp_commands,))
$(eval $(call def_test_lib,goal_commands,ui/test_goal_commands,))
$(eval $(call def_test_lib,mode_tool,tools/test_mode_tool,))
$(eval $(call def_test_lib,problem_tool,tools/test_problem_tool,))
$(eval $(call def_test_lib,mode_commands,ui/test_mode_commands,))
$(eval $(call def_test_lib,status_line,ui/test_status_line,))
$(eval $(call def_test_lib,context_mode_injection,agent/test_context_mode_injection,))
$(eval $(call def_test_lib,repo_context,agent/test_repo_context,))
$(eval $(call def_test_lib,context_session_times,agent/test_context_session_times,))
$(eval $(call def_test_lib,oauth_local,auth/test_oauth_local,))
$(eval $(call def_test_lib,python_tool,tools/test_python_tool,$(TOOL_SOURCES)))
$(eval $(call def_test_lib,python_integration,tools/test_python_integration,$(TOOL_SOURCES)))
$(eval $(call def_test_lib,http_python,network/test_http_python,$(SRCDIR)/tools/http_python.c))
$(eval $(call def_test_lib,sys_python,tools/test_sys_python,$(SRCDIR)/tools/sys_python.c))
$(eval $(call def_test_lib,image_attachment,network/test_image_attachment,))
$(eval $(call def_test_lib,goap_tools,tools/test_goap_tools,))
$(eval $(call def_test_lib,orchestrator_tool,tools/test_orchestrator_tool,))
$(eval $(call def_test_lib,supervisor_message,orchestrator/test_supervisor_message,))
$(eval $(call def_test_lib,goap_lifecycle,orchestrator/test_goap_lifecycle,))
$(eval $(call def_test_lib,goap_state,orchestrator/test_goap_state,))
$(eval $(call def_test_lib,check_runner,orchestrator/test_check_runner,))
$(eval $(call def_test_lib,goal_progress,agent/test_goal_progress,))
$(eval $(call def_test_lib,oneshot_wait,agent/test_oneshot_wait,))
$(eval $(call def_test_lib,self_section,agent/test_self_section,))
$(eval $(call def_test_lib,session_configurator,agent/test_session_configurator,))
$(eval $(call def_test_lib,plugin_protocol,plugin/test_plugin_protocol,))
$(eval $(call def_test_lib,plugin_manager,plugin/test_plugin_manager,))
$(eval $(call def_test_lib,hook_dispatcher,plugin/test_hook_dispatcher,))
$(eval $(call def_test_lib,plugin_integration,plugin/test_plugin_integration,))
$(eval $(call def_test_lib,turn_end,plugin/test_turn_end,))
$(eval $(call def_test_lib,ui_sinks,ui/test_ui_sinks,))
$(eval $(call def_test_lib,ui_capture,ui/test_ui_capture,))

# Drives the built out/plugins/herdr-state binary, so the plugins target runs first.
$(eval $(call def_test,herdr_state,plugin/test_herdr_state,))
$(TEST_herdr_state_TARGET): $(TEST_herdr_state_OBJECTS) $(CJSON_LIB) | plugins
	$(CC) -o $@ $(TEST_herdr_state_OBJECTS) $(CJSON_LIB) -lpthread

# voice-capture core compiles the plugin sources directly (no plugin binary needed).
$(eval $(call def_test,voice_capture,plugin/test_voice_capture,plugins/voice-capture/voice.c plugins/voice-capture/transcribe.c \
    plugins/voice-capture/capture.c plugins/voice-capture/capture_macos.c plugins/voice-capture/capture_linux.c \
    $(TESTDIR)/mock_api_server.c $(CACERT_SOURCE)))
$(TEST_voice_capture_TARGET): $(TEST_voice_capture_OBJECTS) $(CJSON_LIB) $(LIBS_MBEDTLS) $(ZLIB_LIB)
	$(CC) -o $@ $(TEST_voice_capture_OBJECTS) $(CJSON_LIB) $(LIBS_MBEDTLS) $(ZLIB_LIB) -lm -lpthread

# Drives the built out/plugins/voice-capture binary, so the plugins target runs first.
$(eval $(call def_test,voice_capture_plugin,plugin/test_voice_capture_plugin,$(TESTDIR)/mock_api_server.c))
$(TEST_voice_capture_plugin_TARGET): $(TEST_voice_capture_plugin_OBJECTS) $(CJSON_LIB) $(LIBS_MBEDTLS) $(ZLIB_LIB) | plugins
	$(CC) -o $@ $(TEST_voice_capture_plugin_OBJECTS) $(CJSON_LIB) $(LIBS_MBEDTLS) $(ZLIB_LIB) -lm -lpthread

# Drives the built out/plugins/speak binary, so the plugins target runs first.
$(eval $(call def_test,speak_plugin,plugin/test_speak_plugin,$(TESTDIR)/mock_api_server.c))
$(TEST_speak_plugin_TARGET): $(TEST_speak_plugin_OBJECTS) $(CJSON_LIB) | plugins
	$(CC) -o $@ $(TEST_speak_plugin_OBJECTS) $(CJSON_LIB) -lpthread

$(eval $(call def_test,speak,plugin/test_speak,plugins/speak/speak.c))
$(TEST_speak_TARGET): $(TEST_speak_OBJECTS) $(CJSON_LIB)
	$(CC) -o $@ $(TEST_speak_OBJECTS) $(CJSON_LIB)

$(eval $(call def_test,speaker,plugin/test_speaker,plugins/speak/speaker.c plugins/speak/speak.c $(TESTDIR)/mock_api_server.c $(CACERT_SOURCE)))
$(TEST_speaker_TARGET): $(TEST_speaker_OBJECTS) $(CJSON_LIB) $(LIBS_MBEDTLS) $(ZLIB_LIB)
	$(CC) -o $@ $(TEST_speaker_OBJECTS) $(CJSON_LIB) $(LIBS_MBEDTLS) $(ZLIB_LIB) -lpthread

# fake_tg stands in for tgk's `tg serve` (protocol 1.3, PNG frames); the media
# plugin test copies it onto a temp PATH as `tg`. fake_png.h is the 1200x12
# frame it serves, shared with the test that checks the frame arrives whole.
# CFLAGS carries -MMD, which would leave a stray a-fake_tg.d in the repo root;
# the rule lists its own prerequisites, so the dep file goes to /dev/null.
FAKE_TG_FIXTURE := $(TESTDIR)/plugin/fixtures/media/fake_tg
$(FAKE_TG_FIXTURE): $(TESTDIR)/plugin/fixtures/media/fake_tg.c $(TESTDIR)/plugin/fixtures/media/fake_png.h | $(CJSON_LIB)
	$(CC) $(CFLAGS) $(TEST_INCLUDES) -MF /dev/null -o $@ $< $(CJSON_LIB)

# Drives the built out/plugins/media binary against fake_tg, so the plugins
# target runs first. tg_probe.c is compiled in so the per-platform hint table
# is testable directly.
$(eval $(call def_test,media_plugin,plugin/test_media_plugin,))
TEST_media_plugin_OBJECTS += $(TESTDIR)/plugin/media_tg_probe.o
$(TESTDIR)/plugin/media_tg_probe.o: plugins/media/tg_probe.c plugins/media/tg_probe.h | $(CJSON_LIB)
	$(CC) $(CFLAGS) $(TEST_INCLUDES) -c $< -o $@
$(TEST_media_plugin_TARGET): $(TEST_media_plugin_OBJECTS) $(CJSON_LIB) $(FAKE_TG_FIXTURE) | plugins
	$(CC) -o $@ $(TEST_media_plugin_OBJECTS) $(CJSON_LIB) -lpthread

# Batch link rule for libagent-linked tests
LIBAGENT_TESTS := tool_param_dsl json_output output tools_system todo_tool_scope vector_db_tool memory_tool \
    memory_mgmt token_manager conversation_compactor rolling_summary model_tools embeddings_service embeddings_service_reinit \
    openai_streaming anthropic_streaming messages_array_bug openai_message_format mcp_client mcp_config_discovery mcp_sse_parser mcp_negotiation mcp_startup mcp_oauth mcp_signin mcp_oauth_connect mcp_commands subagent_tool background_task \
    incomplete_task_bug conversation conversation_vdb tool_calls_not_stored document_store \
    message_dispatcher message_processor parallel_batch tool_wire_format model_commands effort_config \
    iterative_loop_empty iterative_loop_cancel context_overflow iterative_loop_steering iterative_loop_status iterative_loop_hooks \
    slash_commands plugin_command speak_cancel task_commands agent_commands goal_commands mode_tool problem_tool mode_commands status_line \
    context_mode_injection context_session_times repo_context oauth_local image_attachment goap_tools orchestrator_tool supervisor_message goap_lifecycle \
    goap_state check_runner plugin_protocol plugin_manager hook_dispatcher plugin_integration turn_end goal_progress oneshot_wait self_section ui_sinks ui_capture recap \
    session_configurator

$(foreach t,$(LIBAGENT_TESTS),$(eval \
$$(TEST_$(t)_TARGET): $$(TEST_$(t)_OBJECTS) $$(LIBAGENT) $$(ALL_LIBS) ; \
	$$(CXX) -o $$@ $$(TEST_$(t)_OBJECTS) $$(LIBAGENT) $$(LIBS_STANDARD)))

# http test needs LDFLAGS for library search paths
$(TEST_http_TARGET): $(TEST_http_OBJECTS) $(LIBAGENT) $(ALL_LIBS)
	$(CXX) $(LDFLAGS) -o $@ $(TEST_http_OBJECTS) $(LIBAGENT) $(LIBS) -lpthread

# scaffold test needs LDFLAGS and mock_api_server
$(TEST_scaffold_TARGET): $(TEST_scaffold_OBJECTS) $(LIBAGENT) $(ALL_LIBS)
	$(CXX) $(LDFLAGS) -o $@ $(TEST_scaffold_OBJECTS) $(LIBAGENT) $(LIBS) -lpthread

# =============================================================================
# PYTHON TESTS (need stdlib embedding)
# =============================================================================

PYTHON_DEFAULTS_FILES := $(wildcard $(PYTHON_DEFAULTS_DIR)/*.py)

define PYTHON_TEST_EMBED
	@set -e; \
	if [ ! -d "$(PYTHON_STDLIB_DIR)/lib" ]; then \
		echo "Error: Python stdlib directory '$(PYTHON_STDLIB_DIR)/lib' not found."; \
		exit 1; \
	fi; \
	echo "Embedding Python stdlib into test binary..."; \
	EMBED_ZIP=$(CURDIR)/$(BUILDDIR)/python-embed-$$(basename $@).zip; \
	rm -f $$EMBED_ZIP; \
	cd $(PYTHON_STDLIB_DIR) && zip -qr $$EMBED_ZIP lib/; \
	cd $(CURDIR)/$(SRCDIR)/tools && zip -qr $$EMBED_ZIP python_defaults/; \
	zipcopy $$EMBED_ZIP $(CURDIR)/$@; \
	rm -f $$EMBED_ZIP
endef

$(TEST_python_tool_TARGET): $(TEST_python_tool_OBJECTS) $(LIBAGENT) $(ALL_LIBS) $(PYTHON_DEFAULTS_FILES)
	$(CXX) -o $@ $(TEST_python_tool_OBJECTS) $(LIBAGENT) $(LIBS_STANDARD)
	$(PYTHON_TEST_EMBED)

$(TEST_python_integration_TARGET): $(TEST_python_integration_OBJECTS) $(LIBAGENT) $(ALL_LIBS) $(PYTHON_DEFAULTS_FILES)
	$(CXX) -o $@ $(TEST_python_integration_OBJECTS) $(LIBAGENT) $(LIBS_STANDARD)
	$(PYTHON_TEST_EMBED)

$(TEST_http_python_TARGET): $(TEST_http_python_OBJECTS) $(LIBAGENT) $(ALL_LIBS) $(PYTHON_DEFAULTS_FILES)
	$(CXX) -o $@ $(TEST_http_python_OBJECTS) $(LIBAGENT) $(LIBS_STANDARD)
	$(PYTHON_TEST_EMBED)

$(TEST_sys_python_TARGET): $(TEST_sys_python_OBJECTS) $(LIBAGENT) $(ALL_LIBS) $(PYTHON_DEFAULTS_FILES)
	$(CXX) -o $@ $(TEST_sys_python_OBJECTS) $(LIBAGENT) $(LIBS_STANDARD)
	$(PYTHON_TEST_EMBED)

# =============================================================================
# FLAT HEADER + STATIC LIBRARY LINKAGE TEST
# =============================================================================

# Compiles against the generated out/libagent.h (not individual lib/ headers)
# to verify the flat header is self-contained and the library links cleanly.
TEST_libagent_header_SOURCES := $(TESTDIR)/test_libagent_header.c $(UNITY)
TEST_libagent_header_OBJECTS := $(TESTDIR)/test_libagent_header.o $(TESTDIR)/unity/unity.o
TEST_libagent_header_TARGET := $(TESTDIR)/test_libagent_header
ALL_TEST_TARGETS += $(TEST_libagent_header_TARGET)

$(TESTDIR)/test_libagent_header.o: $(TESTDIR)/test_libagent_header.c $(LIBAGENT_HEADER)
	$(CC) $(CFLAGS) -I$(OUTDIR) -I$(TESTDIR)/unity -c $< -o $@

$(TEST_libagent_header_TARGET): $(TEST_libagent_header_OBJECTS) $(LIBAGENT) $(ALL_LIBS)
	$(CXX) -o $@ $(TEST_libagent_header_OBJECTS) $(LIBAGENT) $(LIBS_STANDARD)

# =============================================================================
# TEST EXECUTION
# =============================================================================

test: all
	@echo "Running all tests..."
	@for t in $(ALL_TEST_TARGETS); do \
		./$$t || exit 1; \
	done
	@echo "All tests completed"

# Build tests without running them (for when you need to rebuild tests only)
build-tests: $(ALL_TEST_TARGETS)

check: test check-no-stdio check-embedded-docs check-goal-checks-owner

check-no-stdio:
	@CC="$(CC)" ./scripts/check_no_stdio.sh $(CFLAGS) $(NO_STDIO)

check-embedded-docs: $(TARGET)
	@./scripts/check_embedded_docs.sh $(TARGET)

check-goal-checks-owner:
	@./scripts/check_goal_checks_owner.sh

# =============================================================================
# VALGRIND
# =============================================================================

# Excluded: HTTP (network), Python (embedded stdlib/init), subagent and background_task (fork/exec),
# threads (message_poller, async_executor), tools_system/scaffold (python_interpreter_init),
# recap (uses timeout + SIGPIPE), speak_cancel (forks the plugin, runs a listening socket thread),
# media_plugin (starts the plugin, which spawns fake_tg on a pty), media_tty and repl_tty (pty child processes)
VALGRIND_EXCLUDED := $(TEST_http_TARGET) $(TEST_http_form_post_TARGET) \
    $(TEST_python_tool_TARGET) $(TEST_python_integration_TARGET) \
    $(TEST_http_python_TARGET) $(TEST_sys_python_TARGET) \
    $(TEST_tools_system_TARGET) $(TEST_scaffold_TARGET) $(TEST_recap_TARGET) \
    $(TEST_subagent_tool_TARGET) $(TEST_background_task_TARGET) $(TEST_message_poller_TARGET) $(TEST_async_executor_TARGET) \
    $(TEST_parallel_batch_TARGET) $(TEST_orchestrator_TARGET) $(TEST_plugin_integration_TARGET) $(TEST_plugin_command_TARGET) $(TEST_speak_cancel_TARGET) $(TEST_turn_end_TARGET) \
    $(TEST_oauth_callback_server_TARGET) $(TEST_openai_oauth_provider_TARGET) $(TESTDIR)/test_media_tty \
    $(TEST_media_plugin_TARGET) $(TESTDIR)/test_repl_tty

VALGRIND_TESTS := $(filter-out $(VALGRIND_EXCLUDED),$(ALL_TEST_TARGETS))

check-valgrind: $(ALL_TEST_TARGETS)
	@echo "Running valgrind tests (excluding HTTP, Python, subagent, and thread tests)..."
	@for t in $(VALGRIND_TESTS); do \
		valgrind $(VALGRIND_FLAGS) ./$$t.aarch64.elf || exit 1; \
	done
	@echo "Valgrind tests completed"

.PHONY: test check check-embedded-docs check-goal-checks-owner check-valgrind build-tests

# Interactive REPL driven over a pty (C++: reads the screen through VtScreen);
# Python tools need the embedded stdlib
TEST_repl_tty_OBJECTS := $(TESTDIR)/ui/test_repl_tty.o $(TESTDIR)/ui/repl_tty_child.o $(VT_SCREEN) $(TESTDIR)/mock_api_server.o \
    $(TOOL_SOURCES:.c=.o) $(UNITY:.c=.o)
TEST_repl_tty_TARGET := $(TESTDIR)/test_repl_tty
ALL_TEST_TARGETS += $(TEST_repl_tty_TARGET)
# The voice-capture test starts the built out/plugins/voice-capture, so the plugins target runs first.
$(TEST_repl_tty_TARGET): $(TEST_repl_tty_OBJECTS) $(LIBAGENT) $(ALL_LIBS) $(PYTHON_DEFAULTS_FILES) | plugins
	$(CXX) $(LDFLAGS) -o $@ $(TEST_repl_tty_OBJECTS) $(LIBAGENT) $(LIBS) -lpthread
	$(PYTHON_TEST_EMBED)

# Media views on a real pty (C++: reads the screen and the APC graphics
# commands through VtScreen); a bash-script harness plugin, no binary plugins.
TEST_media_tty_OBJECTS := $(TESTDIR)/ui/test_media_tty.o $(TESTDIR)/ui/media_tty_child.o $(VT_SCREEN) $(TESTDIR)/mock_api_server.o $(UNITY:.c=.o)
TEST_media_tty_TARGET := $(TESTDIR)/test_media_tty
ALL_TEST_TARGETS += $(TEST_media_tty_TARGET)
$(TEST_media_tty_TARGET): $(TEST_media_tty_OBJECTS) $(LIBAGENT) $(ALL_LIBS) $(PYTHON_DEFAULTS_FILES)
	$(CXX) $(LDFLAGS) -o $@ $(TEST_media_tty_OBJECTS) $(LIBAGENT) $(LIBS) -lpthread
	$(PYTHON_TEST_EMBED)
