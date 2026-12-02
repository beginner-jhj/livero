/*
    Put / get / query latency benchmark on ESP32-S3 + LittleFS,
    ported from the desktop benchmark (same structure and report format).

    Differences from the desktop version
      - Timer: esp_timer_get_time() (1 us resolution), so values are whole us.
      - Each record count starts on a freshly formatted LittleFS partition.
      - Fewer queries per mode (BENCH_QUERY_COUNT): a query over 1500 records on
        flash takes tens of ms, and 1000 x 2 modes x 3 sizes would take minutes.
      - The loop yields to FreeRTOS between measurements (outside the timed part),
        so the task watchdog doesn't fire during long runs.
      - Build settings that change the numbers are printed with every run.
*/

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_littlefs.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "livero.h"
#include "livero_io_builtin.h"
#include "livero_types.h"

#define LFS_LABEL "storage"
#define LFS_BASE "/littlefs"
// Trailing slash: livero joins this with its file names.
#define BENCH_DIR LFS_BASE "/bench/"

static const int BENCH_RECORD_COUNTS[] = {500, 1000, 1500};
#define BENCH_RECORD_COUNTS_N ((int)(sizeof(BENCH_RECORD_COUNTS) / sizeof(BENCH_RECORD_COUNTS[0])))
#define BENCH_MAX_RECORDS 1500

#define BENCH_DIM 384
#define BENCH_VALUE_LEN 487
#define BENCH_GET_COUNT 1000
#define BENCH_QUERY_COUNT 200
#define BENCH_WARMUP_COUNT 10
#define BENCH_TOP_K 10

// Results depend on these, so they are printed with every run.
#define BENCH_WRITE_BATCH_M 100
#define BENCH_READ_BATCH_M 170

// Yield every N measurements so IDLE can run and feed the task watchdog.
#define BENCH_YIELD_EVERY 50

// The io_ops field is not const, so copy the builtin table into a mutable one.
static LVIOOps IO_OPS;

static LVQueryOption BENCH_QUERY_OPTION = {.date1 = NULL, .date2 = NULL, .use_postfilter = 1};

/* ------------------------------------------------------------------------- */
/* Timing and report (same format as the desktop benchmark)                  */
/* ------------------------------------------------------------------------- */

static inline int64_t now_us(void) { return esp_timer_get_time(); }

static int compare_time(const void *a, const void *b) {
    const int64_t t1 = *(const int64_t *)a;
    const int64_t t2 = *(const int64_t *)b;
    return (t1 > t2) - (t1 < t2);
}

// Nearest-rank percentile on a sorted array: the smallest sample with at least p% of samples at or below it.
static int64_t percentile_us(const int64_t *sorted, const int count, const int p) {
    int idx = (count * p + 99) / 100 - 1;
    if (idx < 0) {
        idx = 0;
    }
    return sorted[idx];
}

// Sorts `times` in place and prints avg, p50, p99 and max.
static void report(const char *label, int64_t *times, const int count) {
    int64_t total = 0;
    for (int i = 0; i < count; ++i) {
        total += times[i];
    }

    int slowest = 0;
    for (int k = 1; k < count; ++k) {
        if (times[k] > times[slowest]) {
            slowest = k;
        }
    }
    qsort(times, (size_t)count, sizeof(int64_t), compare_time);

    printf("--- %-6s avg %10.2f us, p50 %8" PRId64 " us, p99 %8" PRId64 " us, max %8" PRId64 " us (idx: %d)\n", label,
           (double)total / count, percentile_us(times, count, 50), percentile_us(times, count, 99), times[count - 1],
           slowest);
}

static void maybe_yield(const int i) {
    if (i % BENCH_YIELD_EVERY == BENCH_YIELD_EVERY - 1) {
        vTaskDelay(1);
    }
}

/* ------------------------------------------------------------------------- */
/* Data                                                                       */
/* ------------------------------------------------------------------------- */

static int8_t rand_int8(void) { return (int8_t)(rand() & 0xFF); }

static int rand_int(const int min, const int max) { return min + rand() % (max - min + 1); }

static void fill_random_int8(int8_t *vector) {
    for (int i = 0; i < BENCH_DIM; ++i) {
        vector[i] = rand_int8();
    }
}

static void fill_random_chr(uint8_t *out, const int len) {
    static const char pool[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    for (int i = 0; i < len; ++i) {
        out[i] = (uint8_t)pool[rand() % (int)(sizeof(pool) - 1)];
    }
}

/* ------------------------------------------------------------------------- */
/* Filesystem                                                                 */
/* ------------------------------------------------------------------------- */

static int g_mounted = 0;

// Unmount, format and remount, so every record count starts from an empty filesystem.
static int fs_reset(void) {
    if (g_mounted) {
        esp_vfs_littlefs_unregister(LFS_LABEL);
        g_mounted = 0;
    }

    esp_err_t err = esp_littlefs_format(LFS_LABEL);
    if (err != ESP_OK) {
        printf("format failed: %s\n", esp_err_to_name(err));
        return -1;
    }

    const esp_vfs_littlefs_conf_t conf = {
        .base_path = LFS_BASE,
        .partition_label = LFS_LABEL,
        .format_if_mount_failed = false,
        .dont_mount = false,
    };
    err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        printf("mount failed: %s\n", esp_err_to_name(err));
        return -1;
    }
    g_mounted = 1;

    if (mkdir(LFS_BASE "/bench", 0755) != 0) {
        printf("mkdir failed\n");
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Benchmark                                                                  */
/* ------------------------------------------------------------------------- */

// Runs put, get and query for one record count. Returns 0 on success, -1 on any error.
static int bench_one(const int count, int64_t *times) {
    static int8_t vector[BENCH_DIM];
    static uint8_t value[BENCH_VALUE_LEN];
    static uint8_t value_out[BENCH_VALUE_LEN];
    static LVQueryResult query_results[BENCH_TOP_K];
    const LVDate date = {.year = 2026, .month = 1, .day = 1, .hour = 0, .min = 0, .sec = 0};

    const LVConfig config = {
        .max_disk_bytes = 4u << 20,
        .max_value_len = BENCH_VALUE_LEN,
        .vector_dimension = BENCH_DIM,
        .vector_type = LV_VEC_TYPE_INT8,
    };
    const LVOption option = {.write_batch_m = BENCH_WRITE_BATCH_M,
                             .read_batch_m = BENCH_READ_BATCH_M,
                             .sync_mode = LV_SYNC_BATCH,
                             .file_def_size = POSIX_FILE_DEF_SIZE,
                             .io_ops = &IO_OPS,
                             .max_top_k = 64,
                             .rerank_factor = 2};

    Livero *db = NULL;
    int result = -1;

    if (fs_reset() < 0) {
        return -1;
    }

    LVStatus s = lv_create(BENCH_DIR, &config, &option, &db);
    if (s != LV_OK) {
        printf("Failed to create a db. status=%d\n", (int)s);
        goto cleanup;
    }

    fill_random_chr(value, BENCH_VALUE_LEN);

    // put
    LVSeq_t first_seq = 0;
    int64_t put_busy_us = 0;
    for (int j = 0; j < count; ++j) {
        fill_random_int8(vector);

        LVSeq_t seq = 0;
        const int64_t t0 = now_us();
        s = lv_put(db, vector, value, BENCH_VALUE_LEN, &date, &seq);
        times[j] = now_us() - t0;
        put_busy_us += times[j];

        if (s != LV_OK) {
            printf("lv_put failed at record %d. status=%d\n", j, (int)s);
            goto cleanup;
        }
        if (j == 0) {
            first_seq = seq;
        }
        maybe_yield(j);
    }

    printf("Record Count: %d\n", count);
    report("put", times, count);
    // Throughput from time spent inside lv_put only; yields and input generation are excluded.
    printf("--- put throughput: %.1f puts/sec (lv_put time only)\n", count / (put_busy_us / 1e6));

    // get
    LVGetResult get_result = {.value = value_out};
    LVSeq_t seq = first_seq + (LVSeq_t)rand_int(0, count - 1);
    /*Check the very first get time (cold start)*/
    const int64_t cold_get_t0 = now_us();
    s = lv_get(db, seq, &get_result);
    const int64_t cold_get_us = now_us() - cold_get_t0;

    /*Warm up before measuring main get*/
    for (int w = 1; w < BENCH_WARMUP_COUNT; ++w) {
        seq = first_seq + (LVSeq_t)rand_int(0, count - 1);
        lv_get(db, seq, &get_result);
    }

    for (int k = 0; k < BENCH_GET_COUNT; ++k) {
        // Seqs in a fresh db are contiguous, so any seq in [first, first + count) exists.
        seq = first_seq + (LVSeq_t)rand_int(0, count - 1);

        const int64_t t0 = now_us();
        s = lv_get(db, seq, &get_result);
        times[k] = now_us() - t0;

        if (s != LV_OK) {
            printf("lv_get failed at seq %" PRIu64 ". status=%d\n", seq, (int)s);
            goto cleanup;
        }
        maybe_yield(k);
    }
    report("get", times, BENCH_GET_COUNT);
    printf("--- get cold (first get): %" PRId64 " us\n", cold_get_us);

    // query
    /*Check the very first query time (cold start)*/
    LVSize32_t size = 0;
    fill_random_int8(vector);
    BENCH_QUERY_OPTION.use_postfilter = 1;
    const int64_t cold_query_t0 = now_us();
    s = lv_query(db, BENCH_TOP_K, vector, &BENCH_QUERY_OPTION, query_results, &size);
    const int64_t cold_query_us = now_us() - cold_query_t0;
    if (s != LV_OK) {
        printf("cold lv_query failed. status=%d\n", (int)s);
        goto cleanup;
    }

    for (int i = 0; i < 2; ++i) {
        BENCH_QUERY_OPTION.use_postfilter = 1 - i;

        /*Warm up each mode before measuring it*/
        for (int w = 0; w < BENCH_WARMUP_COUNT; ++w) {
            fill_random_int8(vector);
            lv_query(db, BENCH_TOP_K, vector, &BENCH_QUERY_OPTION, query_results, &size);
        }

        for (int k = 0; k < BENCH_QUERY_COUNT; ++k) {
            fill_random_int8(vector);

            const int64_t t0 = now_us();
            s = lv_query(db, BENCH_TOP_K, vector, &BENCH_QUERY_OPTION, query_results, &size);
            times[k] = now_us() - t0;

            if (s != LV_OK) {
                printf("lv_query failed at iteration %d. status=%d\n", k, (int)s);
                goto cleanup;
            }
            // Fewer results than k would mean the query skipped records.
            if (size != (LVSize32_t)(count < BENCH_TOP_K ? count : BENCH_TOP_K)) {
                printf("lv_query returned %" PRIu32 " results for k=%d.\n", size, BENCH_TOP_K);
                goto cleanup;
            }
            maybe_yield(k);
        }
        char label[32];
        snprintf(label, sizeof(label), "top%d (use_postfilter: %d)", BENCH_TOP_K, 1 - i);
        report(label, times, BENCH_QUERY_COUNT);
    }

    printf("--- top%d cold (first query): %" PRId64 " us\n", BENCH_TOP_K, cold_query_us);

    result = 0;

cleanup:
    lv_close(db);
    return result;
}

// Print the build settings that change the numbers, so every result carries its conditions.
static void print_build_conditions(void) {
#if defined(CONFIG_ESPTOOLPY_FLASHMODE_QIO)
    const char *flash_mode = "qio";
#elif defined(CONFIG_ESPTOOLPY_FLASHMODE_QOUT)
    const char *flash_mode = "qout";
#elif defined(CONFIG_ESPTOOLPY_FLASHMODE_DIO)
    const char *flash_mode = "dio";
#elif defined(CONFIG_ESPTOOLPY_FLASHMODE_DOUT)
    const char *flash_mode = "dout";
#else
    const char *flash_mode = "?";
#endif
#if defined(CONFIG_ESPTOOLPY_FLASHFREQ)
    const char *flash_freq = CONFIG_ESPTOOLPY_FLASHFREQ;
#else
    const char *flash_freq = "?";
#endif
#if defined(CONFIG_COMPILER_OPTIMIZATION_PERF)
    const char *opt = "-O2 (perf)";
#elif defined(CONFIG_COMPILER_OPTIMIZATION_SIZE)
    const char *opt = "-Os (size)";
#else
    const char *opt = "-Og (debug)";
#endif
#if defined(CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ)
    const int cpu_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
#else
    const int cpu_mhz = -1;  // option name differs across ESP-IDF versions
#endif
    printf("target=%s storage=LittleFS flash_mode=%s flash_freq=%s opt=%s cpu=%d MHz\n", CONFIG_IDF_TARGET, flash_mode,
           flash_freq, opt, cpu_mhz);
}

void app_main(void) {
    srand(42);
    IO_OPS = POSIX_IO_OPS;

    int64_t *times = malloc(BENCH_MAX_RECORDS * sizeof(int64_t));
    if (!times) {
        printf("Failed to allocate the elapsed times buffer.\n");
        return;
    }

    print_build_conditions();
    printf("dim=%d get_count=%d query_count=%d warmup_count=%d value_len=%d write_batch_m=%d read_batch_m=%d\n",
           BENCH_DIM, BENCH_GET_COUNT, BENCH_QUERY_COUNT, BENCH_WARMUP_COUNT, BENCH_VALUE_LEN, BENCH_WRITE_BATCH_M,
           BENCH_READ_BATCH_M);

    int rc = 0;
    for (int i = 0; i < BENCH_RECORD_COUNTS_N; ++i) {
        if (BENCH_RECORD_COUNTS[i] > BENCH_MAX_RECORDS) {
            printf("Record count %d exceeds BENCH_MAX_RECORDS.\n", BENCH_RECORD_COUNTS[i]);
            rc = -1;
            break;
        }
        if (bench_one(BENCH_RECORD_COUNTS[i], times) < 0) {
            rc = -1;
            break;
        }
    }

    free(times);
    if (g_mounted) {
        esp_vfs_littlefs_unregister(LFS_LABEL);
    }
    printf("%s\n", rc == 0 ? "BENCHMARK DONE" : "BENCHMARK FAILED");
}
