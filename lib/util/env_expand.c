#include "env_expand.h"

#include <stdlib.h>
#include <string.h>

char* env_expand_vars(const char* input) {
    if (!input) {
        return NULL;
    }

    size_t input_len = strlen(input);
    size_t output_size = input_len * 2 + 1;
    char* output = malloc(output_size);
    if (!output) {
        return NULL;
    }

    size_t output_pos = 0;
    size_t i = 0;

    while (i < input_len) {
        if (input[i] == '$' && i + 1 < input_len && input[i + 1] == '{') {
            size_t var_start = i + 2;
            size_t var_end = var_start;
            int brace_count = 1;

            while (var_end < input_len && brace_count > 0) {
                if (input[var_end] == '{') {
                    brace_count++;
                } else if (input[var_end] == '}') {
                    brace_count--;
                }
                var_end++;
            }

            if (brace_count == 0) {
                size_t var_len = var_end - var_start - 1;
                char* var_expr = malloc(var_len + 1);
                if (!var_expr) {
                    free(output);
                    return NULL;
                }
                strncpy(var_expr, input + var_start, var_len);
                var_expr[var_len] = '\0';

                char* default_sep = strstr(var_expr, ":-");
                char* var_name = var_expr;
                char* default_value = NULL;

                if (default_sep) {
                    *default_sep = '\0';
                    default_value = default_sep + 2;
                }

                const char* env_value = getenv(var_name);
                const char* replacement = env_value ? env_value : (default_value ? default_value : "");

                size_t replacement_len = strlen(replacement);

                while (output_pos + replacement_len >= output_size) {
                    output_size *= 2;
                    char* new_output = realloc(output, output_size);
                    if (!new_output) {
                        free(output);
                        free(var_expr);
                        return NULL;
                    }
                    output = new_output;
                }

                strcpy(output + output_pos, replacement);
                output_pos += replacement_len;

                free(var_expr);
                i = var_end;
            } else {
                output[output_pos++] = input[i++];
            }
        } else {
            if (output_pos >= output_size - 1) {
                output_size *= 2;
                char* new_output = realloc(output, output_size);
                if (!new_output) {
                    free(output);
                    return NULL;
                }
                output = new_output;
            }
            output[output_pos++] = input[i++];
        }
    }

    output[output_pos] = '\0';
    return output;
}
