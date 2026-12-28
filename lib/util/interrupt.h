#ifndef SCAFFOLD_INTERRUPT_H
#define SCAFFOLD_INTERRUPT_H

/**
 * Interrupt handling module for graceful Ctrl+C cancellation.
 *
 * Provides cooperative cancellation: long-running operations periodically
 * check the interrupt flag and clean up gracefully before returning.
 */

/**
 * Install SIGINT handler for cooperative cancellation.
 * Saves the previous handler for restoration on cleanup.
 * Uses sigaction() without SA_RESTART so blocking calls are interruptible.
 *
 * Returns 0 on success, -1 on failure.
 */
int interrupt_init(void);

/**
 * Restore original SIGINT handler.
 * Safe to call multiple times or without prior init.
 */
void interrupt_cleanup(void);

/**
 * Check if Ctrl+C was pressed.
 *
 * Returns 1 if interrupt is pending, 0 otherwise.
 */
int interrupt_pending(void);

/* 1 once SIGINT arrived, even after interrupt_acknowledge(); 0 after interrupt_clear(). */
int interrupt_requested(void);

/**
 * Reset the interrupt flag for the next iteration.
 * Call at the start of each main loop iteration.
 */
void interrupt_clear(void);

/**
 * Mark that cleanup is in progress.
 * Used to signal to nested interrupt checks that cancellation
 * is already being handled. The next interrupt makes it pending again.
 */
void interrupt_acknowledge(void);

/**
 * Programmatically trigger an interrupt.
 * Used by async_executor to cancel execution from main thread.
 * Has the same effect as pressing Ctrl+C.
 */
void interrupt_handler_trigger(void);

/* Read end of a pipe that receives a byte each time the interrupt is raised,
 * created on the first call; raises before then are not written. */
int interrupt_wake_fd(void);

/* While fn is set, SIGINT calls it instead of raising the interrupt; fn must
 * be async-signal-safe and may raise it with interrupt_handler_trigger().
 * NULL restores the default. */
void interrupt_set_press_handler(void (*fn)(void));

/* Install fn as the SIGWINCH handler (it must be async-signal-safe). */
void interrupt_set_winch_handler(void (*fn)(void));

#endif
