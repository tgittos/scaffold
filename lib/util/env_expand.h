#ifndef ENV_EXPAND_H
#define ENV_EXPAND_H

/* Expands ${VAR} and ${VAR:-default} syntax. Caller must free the result. */
char* env_expand_vars(const char* input);

#endif // ENV_EXPAND_H
