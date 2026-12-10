#ifndef LIB_AGENT_MESSAGE_QUEUE_H
#define LIB_AGENT_MESSAGE_QUEUE_H

#include <stddef.h>

/**
 * message_queue - FIFO of strings, safe to share between threads.
 *
 * The REPL stages lines typed while a turn runs: follow-ups wait for the
 * turn to end, steering messages are drained by the turn's worker thread
 * between tool rounds.
 */

typedef struct message_queue message_queue_t;

/* Called with the queued messages, oldest first, after every change. It
 * runs with the queue locked: it must not call back into the queue, and the
 * pointers are valid only during the call. */
typedef void (*message_queue_observer)(const char* const* messages, size_t count, void* ctx);

/**
 * Create an empty queue.
 *
 * @return New queue, or NULL on allocation failure.
 */
message_queue_t* message_queue_create(void);

/**
 * Destroy a queue and free any messages still queued.
 *
 * @param queue Queue to destroy, may be NULL.
 */
void message_queue_destroy(message_queue_t* queue);

/**
 * Push a copy of message onto the back of the queue.
 *
 * @param queue Queue to push onto.
 * @param message Null-terminated string to copy and enqueue.
 * @return 0 on success, -1 on invalid arguments or allocation failure.
 */
int message_queue_push(message_queue_t* queue, const char* message);

/**
 * Pop the message at the front of the queue.
 *
 * @param queue Queue to pop from.
 * @return Newly allocated string owned by the caller (must free()), or
 *         NULL if the queue is empty or invalid.
 */
char* message_queue_pop(message_queue_t* queue);

/**
 * Remove every queued message and return them joined by sep, oldest first.
 *
 * @return Newly allocated string owned by the caller, or NULL if the queue
 *         is empty or invalid (the queue is then left unchanged).
 */
char* message_queue_take_all(message_queue_t* queue, const char* sep);

/**
 * Number of messages currently queued.
 *
 * @param queue Queue to inspect, may be NULL (returns 0).
 * @return Count of queued messages.
 */
size_t message_queue_count(message_queue_t* queue);

/* Installs (or, with NULL, removes) the observer. */
void message_queue_observe(message_queue_t* queue, message_queue_observer observer, void* ctx);

#endif /* LIB_AGENT_MESSAGE_QUEUE_H */
