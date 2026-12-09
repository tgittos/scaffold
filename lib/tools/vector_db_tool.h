#ifndef VECTOR_DB_TOOL_H
#define VECTOR_DB_TOOL_H

#include <stdbool.h>
#include "tools_system.h"
#include "db/vector_db.h"

int register_vector_db_tool(ToolRegistry *registry);

/** Returns the singleton vector database, creating it on first call. */
vector_db_t* get_global_vector_db(void);

/** True for this project's conversation index and project memory index. */
bool vector_db_is_current_project_index(const char *name);

int execute_vector_db_dispatch(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_create_index_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_delete_index_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_list_indices_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_add_vector_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_update_vector_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_delete_vector_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_get_vector_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_search_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_add_text_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_add_chunked_text_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_add_pdf_document_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_search_text_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_search_by_time_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_list_sessions_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_delete_session_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_prune_sessions_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_vector_db_get_documents_tool_call(const ToolCall *tool_call, ToolResult *result);

#endif