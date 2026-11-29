// Live system figures for the Tasks window: load per core (with a minute of history), memory, and on
// the P4 the hit rates of its caches. Sampled once a second from the first sysstats_start() on.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SYSSTATS_CORES   2
#define SYSSTATS_HISTORY 60     // samples, one a second, oldest first

typedef struct {
    int load[SYSSTATS_CORES];                       // percent busy over the last second
    uint8_t hist[SYSSTATS_CORES][SYSSTATS_HISTORY]; // the same, for the last minute
    int samples;                                    // valid entries in hist (up to SYSSTATS_HISTORY)
    int tasks;                                      // FreeRTOS tasks
    uint32_t int_total, int_free, int_min, int_block;   // internal RAM, bytes: min = least ever free
    uint32_t ext_total, ext_free, ext_min, ext_block;   // PSRAM
    bool have_cache;                                // hit rates below are measured (P4 only)
    int l1i_hit, l1d_hit, l2_hit;                   // per mille over the last second, -1 if no accesses
    uint32_t l1i_acc, l1d_acc, l2_acc;              // accesses in the last second
} sysstats_t;

void sysstats_start(void);                          // GUI task; repeated calls do nothing
const sysstats_t *sysstats(void);
uint64_t sysstats_task_runtime(void *task_handle);  // CPU time of a task so far, in microseconds
uint64_t sysstats_now_us(void);
int64_t sysstats_runtime_of(const char *const *prefixes);           // tasks named so: CPU time, -1 if none
void sysstats_task_report(void (*print)(const char *fmt, ...));   // serial console: every task's CPU time
