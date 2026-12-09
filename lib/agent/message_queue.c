#include "message_queue.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

typedef struct message_node {
    char* message;
    struct message_node* next;
} message_node_t;

struct message_queue {
    pthread_mutex_t lock;
    message_node_t* head;
    message_node_t* tail;
    size_t count;
    message_queue_observer observer;
    void* observer_ctx;
};

#define OBSERVED_MAX 16

/* Caller holds queue->lock. */
static void notify(const message_queue_t* queue) {
    if (queue->observer == NULL) return;
    const char* messages[OBSERVED_MAX];
    size_t n = 0;
    for (const message_node_t* node = queue->head; node != NULL && n < OBSERVED_MAX; node = node->next) {
        messages[n++] = node->message;
    }
    queue->observer(messages, n, queue->observer_ctx);
}

message_queue_t* message_queue_create(void) {
    message_queue_t* queue = calloc(1, sizeof(message_queue_t));
    if (queue == NULL) return NULL;
    if (pthread_mutex_init(&queue->lock, NULL) != 0) {
        free(queue);
        return NULL;
    }
    return queue;
}

void message_queue_destroy(message_queue_t* queue) {
    if (queue == NULL) {
        return;
    }
    message_node_t* node = queue->head;
    while (node != NULL) {
        message_node_t* next = node->next;
        free(node->message);
        free(node);
        node = next;
    }
    pthread_mutex_destroy(&queue->lock);
    free(queue);
}

int message_queue_push(message_queue_t* queue, const char* message) {
    if (queue == NULL || message == NULL) {
        return -1;
    }

    message_node_t* node = calloc(1, sizeof(message_node_t));
    if (node == NULL) {
        return -1;
    }

    node->message = strdup(message);
    if (node->message == NULL) {
        free(node);
        return -1;
    }

    pthread_mutex_lock(&queue->lock);
    if (queue->tail == NULL) {
        queue->head = node;
    } else {
        queue->tail->next = node;
    }
    queue->tail = node;
    queue->count++;
    notify(queue);
    pthread_mutex_unlock(&queue->lock);
    return 0;
}

char* message_queue_pop(message_queue_t* queue) {
    if (queue == NULL) {
        return NULL;
    }

    pthread_mutex_lock(&queue->lock);
    message_node_t* node = queue->head;
    if (node != NULL) {
        queue->head = node->next;
        if (queue->head == NULL) {
            queue->tail = NULL;
        }
        queue->count--;
        notify(queue);
    }
    pthread_mutex_unlock(&queue->lock);

    if (node == NULL) return NULL;
    char* message = node->message;
    free(node);
    return message;
}

char* message_queue_take_all(message_queue_t* queue, const char* sep) {
    if (queue == NULL || sep == NULL) {
        return NULL;
    }

    pthread_mutex_lock(&queue->lock);
    const size_t sep_len = strlen(sep);
    size_t len = 0;
    for (const message_node_t* node = queue->head; node != NULL; node = node->next) {
        len += strlen(node->message) + (node == queue->head ? 0 : sep_len);
    }
    char* joined = queue->head != NULL ? malloc(len + 1) : NULL;
    if (joined == NULL) {
        pthread_mutex_unlock(&queue->lock);
        return NULL;
    }

    char* out = joined;
    message_node_t* node = queue->head;
    for (int first = 1; node != NULL; first = 0) {
        if (!first) {
            memcpy(out, sep, sep_len);
            out += sep_len;
        }
        const size_t n = strlen(node->message);
        memcpy(out, node->message, n);
        out += n;
        message_node_t* next = node->next;
        free(node->message);
        free(node);
        node = next;
    }
    *out = '\0';
    queue->head = NULL;
    queue->tail = NULL;
    queue->count = 0;
    notify(queue);
    pthread_mutex_unlock(&queue->lock);
    return joined;
}

size_t message_queue_count(message_queue_t* queue) {
    if (queue == NULL) {
        return 0;
    }
    pthread_mutex_lock(&queue->lock);
    const size_t count = queue->count;
    pthread_mutex_unlock(&queue->lock);
    return count;
}

void message_queue_observe(message_queue_t* queue, message_queue_observer observer, void* ctx) {
    if (queue == NULL) return;
    pthread_mutex_lock(&queue->lock);
    queue->observer = observer;
    queue->observer_ctx = ctx;
    pthread_mutex_unlock(&queue->lock);
}
