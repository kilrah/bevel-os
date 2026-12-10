// Live system figures for the Tasks window (sysstats.h).
//
// Load per core: FreeRTOS keeps the run time of every task (CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS,
// clocked by esp_timer in microseconds), so what a core's idle task did not get in the last second is
// how busy that core was. Memory comes from the heap. The P4's cache controller has hit and miss
// counters for each bus into its L1 instruction and data caches and into the shared L2 cache; they
// are switched on here and read as differences, so a counter that wraps between two samples costs
// nothing. The S3 has no such counters.
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "freertos/freertos_debug.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_ipc.h"
#include "sysstats.h"
#include "wm.h"
#if CONFIG_IDF_TARGET_ESP32P4
#include "soc/cache_struct.h"
#endif

static sysstats_t s_st;
static bool s_started;
static uint64_t s_last_us, s_last_idle[SYSSTATS_CORES];

uint64_t sysstats_now_us(void) { return (uint64_t)esp_timer_get_time(); }

uint64_t sysstats_task_runtime(void *task_handle)
{
    if (!task_handle) return 0;
    TaskStatus_t st;
    vTaskGetInfo(task_handle, &st, pdFALSE, eRunning);   // eRunning: do not work out the state
    return st.ulRunTimeCounter;
}

const sysstats_t *sysstats(void) { return &s_st; }

#if CONFIG_IDF_TARGET_ESP32P4
typedef struct { uint32_t l1i_hit, l1i_miss, l1d_hit, l1d_miss, l2_hit, l2_miss; } cache_cnt_t;
static cache_cnt_t s_last_cache;

static void cache_read(cache_cnt_t *c)
{
    c->l1i_hit = CACHE.l1_ibus0_acs_hit_cnt.val + CACHE.l1_ibus1_acs_hit_cnt.val
               + CACHE.l1_ibus2_acs_hit_cnt.val + CACHE.l1_ibus3_acs_hit_cnt.val;
    c->l1i_miss = CACHE.l1_ibus0_acs_miss_cnt.val + CACHE.l1_ibus1_acs_miss_cnt.val
                + CACHE.l1_ibus2_acs_miss_cnt.val + CACHE.l1_ibus3_acs_miss_cnt.val;
    c->l1d_hit = CACHE.l1_dbus0_acs_hit_cnt.val + CACHE.l1_dbus1_acs_hit_cnt.val
               + CACHE.l1_dbus2_acs_hit_cnt.val + CACHE.l1_dbus3_acs_hit_cnt.val;
    c->l1d_miss = CACHE.l1_dbus0_acs_miss_cnt.val + CACHE.l1_dbus1_acs_miss_cnt.val
                + CACHE.l1_dbus2_acs_miss_cnt.val + CACHE.l1_dbus3_acs_miss_cnt.val;
    c->l2_hit = CACHE.l2_ibus0_acs_hit_cnt.val + CACHE.l2_ibus1_acs_hit_cnt.val
              + CACHE.l2_ibus2_acs_hit_cnt.val + CACHE.l2_ibus3_acs_hit_cnt.val
              + CACHE.l2_dbus0_acs_hit_cnt.val + CACHE.l2_dbus1_acs_hit_cnt.val
              + CACHE.l2_dbus2_acs_hit_cnt.val + CACHE.l2_dbus3_acs_hit_cnt.val;
    c->l2_miss = CACHE.l2_ibus0_acs_miss_cnt.val + CACHE.l2_ibus1_acs_miss_cnt.val
               + CACHE.l2_ibus2_acs_miss_cnt.val + CACHE.l2_ibus3_acs_miss_cnt.val
               + CACHE.l2_dbus0_acs_miss_cnt.val + CACHE.l2_dbus1_acs_miss_cnt.val
               + CACHE.l2_dbus2_acs_miss_cnt.val + CACHE.l2_dbus3_acs_miss_cnt.val;
}

static int per_mille(uint32_t hit, uint32_t miss, uint32_t *acc)
{
    *acc = hit + miss;
    return *acc ? (int)((uint64_t)hit * 1000 / *acc) : -1;
}
#endif

static void sample(void *arg)
{
    uint64_t now = sysstats_now_us();
    uint64_t span = now - s_last_us;
    for (int c = 0; c < SYSSTATS_CORES; c++) {
        uint64_t idle = ulTaskGetIdleRunTimeCounterForCore(c);
        int busy = span ? 100 - (int)((idle - s_last_idle[c]) * 100 / span) : 0;
        busy = busy < 0 ? 0 : busy > 100 ? 100 : busy;
        s_last_idle[c] = idle;
        s_st.load[c] = busy;
        memmove(s_st.hist[c], s_st.hist[c] + 1, SYSSTATS_HISTORY - 1);
        s_st.hist[c][SYSSTATS_HISTORY - 1] = busy;
    }
    s_last_us = now;
    if (s_st.samples < SYSSTATS_HISTORY) s_st.samples++;
    s_st.tasks = (int)uxTaskGetNumberOfTasks();

    s_st.int_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
    s_st.int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s_st.int_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    s_st.int_block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    s_st.ext_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    s_st.ext_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    s_st.ext_min = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    s_st.ext_block = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);

#if CONFIG_IDF_TARGET_ESP32P4
    cache_cnt_t c;
    cache_read(&c);
    s_st.l1i_hit = per_mille(c.l1i_hit - s_last_cache.l1i_hit, c.l1i_miss - s_last_cache.l1i_miss, &s_st.l1i_acc);
    s_st.l1d_hit = per_mille(c.l1d_hit - s_last_cache.l1d_hit, c.l1d_miss - s_last_cache.l1d_miss, &s_st.l1d_acc);
    s_st.l2_hit = per_mille(c.l2_hit - s_last_cache.l2_hit, c.l2_miss - s_last_cache.l2_miss, &s_st.l2_acc);
    s_last_cache = c;
    s_st.have_cache = true;
#endif
}

// Every task's name, core, priority and CPU time. Not uxTaskGetSystemState: on two cores it holds
// interrupts off while it measures every task's unused stack byte by byte, milliseconds with a big
// stack in PSRAM (a program's script stack), long enough to upset the S3's VGA scan-out and the P4's
// panel. The snapshot and vTaskGetInfo without the stack take microseconds.
//
// That alone is not enough: the other core can still free a task's control block meanwhile (its idle
// task cleaning up a task that deleted itself, or a task there deleting another), and reading the
// freed block crashed the Tasks window once. So the other core is held for that short while, by a
// spin in its IPC task (the highest priority there): no other task runs on it then, and a task switch
// never happens inside the kernel's critical sections, so its task lists are whole. Both cores also
// keep their interrupts off meanwhile: the tick interrupt moves woken tasks from list to list, and the
// walk, which takes no lock, once followed a moved task onto another list's end marker and read a
// task pointer out of it (a crash with the Tasks window open while programs started).
typedef struct { TaskHandle_t t; char name[configMAX_TASK_NAME_LEN]; uint64_t rt; unsigned prio; int core; } task_row_t;
#define TASK_ROWS_MAX 64

#if configNUMBER_OF_CORES > 1
static volatile int s_hold;     // 1: asked, 2: the other core spins, 0: let it go
static portMUX_TYPE s_hold_mux = portMUX_INITIALIZER_UNLOCKED;
static void hold_core(void *arg)
{
    portENTER_CRITICAL(&s_hold_mux);                // interrupts off on this core
    int64_t until = esp_timer_get_time() + 5000;    // never more than 5 ms, whatever happens here
    s_hold = 2;
    while (s_hold == 2 && esp_timer_get_time() < until) { }
    s_hold = 0;
    portEXIT_CRITICAL(&s_hold_mux);
}
#endif
static portMUX_TYPE s_rows_mux = portMUX_INITIALIZER_UNLOCKED;

static int task_rows(task_row_t *rows)
{
    TaskSnapshot_t *snap = malloc(TASK_ROWS_MAX * sizeof(TaskSnapshot_t));
    if (!snap) return 0;
#if configNUMBER_OF_CORES > 1
    // esp_ipc_call returns once hold_core has been started on the other core, maybe before it spins
    s_hold = 1;
    bool held = esp_ipc_call(1 - xPortGetCoreID(), hold_core, NULL) == ESP_OK;
    for (int64_t until = esp_timer_get_time() + 1000; held && s_hold == 1 && esp_timer_get_time() < until; ) { }
    if (!held || s_hold != 2) { s_hold = 0; free(snap); return 0; }    // no safe look this time
#endif
    portENTER_CRITICAL(&s_rows_mux);                // interrupts off here too (and so no task switch)
    int n = (int)uxTaskGetSnapshotAll(snap, TASK_ROWS_MAX, NULL);
    for (int i = 0; i < n; i++) {
        TaskStatus_t st;
        TaskHandle_t t = (TaskHandle_t)snap[i].pxTCB;
        vTaskGetInfo(t, &st, pdFALSE, eRunning);    // pdFALSE: no stack measuring; eRunning: no state
        rows[i].t = t;
        strlcpy(rows[i].name, st.pcTaskName, sizeof(rows[i].name));
        rows[i].rt = st.ulRunTimeCounter;
        rows[i].prio = (unsigned)st.uxCurrentPriority;
        rows[i].core = (int)xTaskGetCoreID(t);
    }
#if configNUMBER_OF_CORES > 1
    if (s_hold != 2) n = 0;     // the other core went back to work before the end: do not trust the look
    s_hold = 0;
#endif
    portEXIT_CRITICAL(&s_rows_mux);
    free(snap);
    return n;
}

// CPU time of every task whose name starts with one of the prefixes (NULL-terminated), from a snapshot
// of all tasks, so a task that ends meanwhile is simply missing; -1 if none exists.
int64_t sysstats_runtime_of(const char *const *prefixes)
{
    task_row_t *rows = malloc(TASK_ROWS_MAX * sizeof(task_row_t));
    if (!rows) return -1;
    int n = task_rows(rows);
    int64_t sum = -1;
    for (int i = 0; i < n; i++)
        for (const char *const *p = prefixes; *p; p++)
            if (!strncmp(rows[i].name, *p, strlen(*p))) { sum = (sum < 0 ? 0 : sum) + (int64_t)rows[i].rt; break; }
    free(rows);
    return sum;
}

// For the serial console ("tasks"): every task, its core, priority and CPU time, and its share of one
// core since the previous report (the first one gives the share since boot).
void sysstats_task_report(void (*print)(const char *fmt, ...))
{
    static struct { TaskHandle_t t; uint64_t rt; } prev[TASK_ROWS_MAX];
    static int nprev;
    static uint64_t prev_at;
    task_row_t *rows = malloc(TASK_ROWS_MAX * sizeof(task_row_t));
    if (!rows) return;
    int n = task_rows(rows);
    uint64_t now = sysstats_now_us(), span = now - prev_at;
    print("%-16s core prio %10s %6s\n", "task", "cpu ms", "%core");
    for (int i = 0; i < n; i++) {
        uint64_t rt = rows[i].rt, before = 0;
        for (int k = 0; k < nprev; k++) if (prev[k].t == rows[i].t) before = prev[k].rt;
        int core = rows[i].core;
        print("%-16s %4s %4u %10u %5u%%\n", rows[i].name, core < 0 || core > 1 ? "any" : core ? "1" : "0",
              rows[i].prio, (unsigned)(rt / 1000), (unsigned)(span ? (rt - before) * 100 / span : 0));
    }
    nprev = n;
    for (int i = 0; i < nprev; i++) { prev[i].t = rows[i].t; prev[i].rt = rows[i].rt; }
    prev_at = now;
    free(rows);
}

void sysstats_start(void)
{
    if (s_started) return;
    s_started = true;
#if CONFIG_IDF_TARGET_ESP32P4
    CACHE.l1_cache_acs_cnt_ctrl.val |= 0xFF;        // l1_ibus0..3, l1_dbus0..3 cnt_ena
    CACHE.l2_cache_acs_cnt_ctrl.val |= 0xFF00;      // l2_ibus0..3, l2_dbus0..3 cnt_ena
    cache_read(&s_last_cache);
#endif
    s_last_us = sysstats_now_us();
    for (int c = 0; c < SYSSTATS_CORES; c++) s_last_idle[c] = ulTaskGetIdleRunTimeCounterForCore(c);
    sample(NULL);
    s_st.samples = 0;           // the first sample spans no time: start the history after it
    s_st.have_cache = false;
    timer_add(1000, true, sample, NULL);
}
