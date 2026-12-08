#ifndef JPT_FILE_READAHEAD_H
#define JPT_FILE_READAHEAD_H

/* Reads the data files the game opens into the operating system's file cache on a thread of its own, so the game's later
 * synchronous reads do not wait for the drive. Nothing the guest sees changes. */

#include <stdint.h>

#define READAHEAD_BUDGET (768ull << 20)

typedef struct {
    unsigned queued, done, failed, over_budget, under_pressure;
    uint64_t bytes;
} readahead_stats_t;

typedef void (*readahead_log_fn)(const char* line);

void readahead_set_log(readahead_log_fn log);
/* Called on the reader thread: nonzero while memory is short, which skips or ends the file being read. */
void readahead_set_pressure(int (*pressed)(void));
int readahead_wanted(const char* path);
/* Queues a file once per run. Guest threads call it with the machine held, never concurrently. */
void readahead_note(const char* host_path);
/* 1 when everything queued is done within timeout_ms. */
int readahead_drain(uint32_t timeout_ms);
void readahead_stats(readahead_stats_t* out);
/* Cancels, joins the thread and forgets the queue. */
void readahead_stop(void);

#endif
