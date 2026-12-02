/*
    livero smoke test on ESP32-S3 + LittleFS, using the builtin POSIX io_ops
    over ESP-IDF's VFS.

    Steps
      1. Format and mount the "storage" LittleFS partition (clean slate every
   boot)
      2. Create a db, put 350 records (3 flushed batches + 50 pending)
      3. Get every record and compare value and date
      4. Query with a stored vector: its own seq must be in the top-k
      5. Delete one record: get returns LV_ERR_DELETED, query never returns it
      6. Close and reopen: repeat 3-5, then put one more and check the seq
         continues with no gap (clean close)

    Vectors and values are regenerated from the record index instead of being
    kept in RAM: 350 x 384 bytes would not fit comfortably on the stack.
*/

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "livero.h"
#include "livero_io_builtin.h"
#include "livero_types.h"

static const char *TAG = "livero_smoke";

#define LFS_LABEL "storage"
#define LFS_BASE "/littlefs"
// Trailing slash: livero joins this with its file names.
#define DB_DIR LFS_BASE "/lv/"

#define RECORD_COUNT 350
#define DIM 384
#define MAX_VALUE_LEN 32
#define TOP_K 10
#define TIMED_QUERIES 20

// Index of the record deleted in step 5, and of the record used as a query.
#define DELETE_INDEX 47
#define QUERY_INDEX 123

static LVIOOps IO_OPS;

// Static buffers keep the main task stack small.
static LVSeq_t SEQS[RECORD_COUNT];
static int8_t VEC[DIM];
static char VALUE[MAX_VALUE_LEN];
static uint8_t GET_BUF[MAX_VALUE_LEN];
static LVQueryResult RESULTS[TOP_K];
static LVQueryOption QUERY_OPTION = {
    .date1 = NULL, .date2 = NULL, .use_postfilter = 1};

// Integer hash (lowbias32): turns an index into well-spread pseudo-random bits.
static uint32_t mix32(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352dU;
  x ^= x >> 15;
  x *= 0x846ca68bU;
  x ^= x >> 16;
  return x;
}

// The same index always gives the same vector, so nothing has to be stored.
static void make_vector(uint32_t index, int8_t *out) {
  for (uint32_t d = 0; d < DIM; ++d) {
    out[d] = (int8_t)(mix32(index * 1000003U + d) & 0xFF);
  }
}

static LVSize16_t make_value(uint32_t index, char *out) {
  const int n = snprintf(out, MAX_VALUE_LEN, "rec-%03" PRIu32, index);
  return (LVSize16_t)n;
}

static LVDate make_date(uint32_t index) {
  LVDate d = {
      .year = 2026,
      .month = (uint8_t)(1 + index % 12),
      .day = (uint8_t)(1 + index % 28),
      .hour = (uint8_t)(index % 24),
      .min = (uint8_t)(index % 60),
      .sec = (uint8_t)((index * 7) % 60),
  };
  return d;
}

static int same_date(const LVDate *a, const LVDate *b) {
  return a->year == b->year && a->month == b->month && a->day == b->day &&
         a->hour == b->hour && a->min == b->min && a->sec == b->sec;
}

/* ------------------------------------------------------------------------- */
/* Checks                                                                     */
/* ------------------------------------------------------------------------- */

#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      ESP_LOGE(TAG, __VA_ARGS__);                                              \
      return -1;                                                               \
    }                                                                          \
  } while (0)

static LVOption make_option(void) {
  LVOption opt = {
      .write_batch_m = 100,
      .read_batch_m = 100,
      .sync_mode = LV_SYNC_BATCH,
      .file_def_size = POSIX_FILE_DEF_SIZE,
      .io_ops = &IO_OPS,
      .max_top_k = TOP_K,
      .rerank_factor = 2,
  };
  return opt;
}

// Every record must come back with its value and date; the deleted one must be
// LV_ERR_DELETED.
static int check_all_gets(Livero *db, int deleted_index, const char *phase) {
  for (uint32_t i = 0; i < RECORD_COUNT; ++i) {
    LVGetResult got = {.value = GET_BUF};
    // Poison the buffer so a get that forgets to fill it can't pass.
    memset(GET_BUF, 0xAA, sizeof(GET_BUF));

    const LVStatus s = lv_get(db, SEQS[i], &got);
    if ((int)i == deleted_index) {
      CHECK(s == LV_ERR_DELETED,
            "[%s] seq %" PRIu64 ": expected LV_ERR_DELETED, got %d", phase,
            SEQS[i], (int)s);
      continue;
    }
    CHECK(s == LV_OK, "[%s] lv_get(seq %" PRIu64 ") returned %d", phase,
          SEQS[i], (int)s);

    const LVSize16_t len = make_value(i, VALUE);
    CHECK(got.value_len == len,
          "[%s] seq %" PRIu64 ": value_len %u, expected %u", phase, SEQS[i],
          (unsigned)got.value_len, (unsigned)len);
    CHECK(memcmp(GET_BUF, VALUE, len) == 0,
          "[%s] seq %" PRIu64 ": value differs", phase, SEQS[i]);

    const LVDate want = make_date(i);
    CHECK(same_date(&got.date, &want), "[%s] seq %" PRIu64 ": date differs",
          phase, SEQS[i]);
  }
  ESP_LOGI(TAG, "[%s] get: all %d records OK", phase, RECORD_COUNT);
  return 0;
}

// Query with record `index`'s own vector: that seq must be in the result,
// and the deleted seq must never be.
static int check_query(Livero *db, uint32_t index, int deleted_index,
                       const char *phase) {
  make_vector(index, VEC);
  LVSize32_t size = 0;

  const LVStatus s = lv_query(db, TOP_K, VEC, &QUERY_OPTION, RESULTS, &size);
  CHECK(s == LV_OK, "[%s] lv_query returned %d", phase, (int)s);
  CHECK(size == TOP_K,
        "[%s] lv_query returned %" PRIu32 " results, expected %d", phase, size,
        TOP_K);

  int found = 0;
  for (LVSize32_t r = 0; r < size; ++r) {
    if (RESULTS[r].seq == SEQS[index]) {
      found = 1;
    }
    if (deleted_index >= 0) {
      CHECK(RESULTS[r].seq != SEQS[deleted_index],
            "[%s] query returned deleted seq %" PRIu64, phase,
            SEQS[deleted_index]);
    }
  }
  if ((int)index != deleted_index) {
    CHECK(found,
          "[%s] query with record %" PRIu32
          "'s vector did not return its seq %" PRIu64,
          phase, index, SEQS[index]);
  }
  ESP_LOGI(TAG, "[%s] query: OK", phase);
  return 0;
}

static int run_smoke(void) {
  Livero *db = NULL;
  LVOption opt = make_option();
  int result = -1;

  if (mkdir(LFS_BASE "/lv", 0755) != 0) {
    ESP_LOGE(TAG, "mkdir failed");
    return -1;
  }

  const LVConfig cfg = {
      .max_disk_bytes = 4u << 20,
      .max_value_len = MAX_VALUE_LEN,
      .vector_dimension = DIM,
      .vector_type = LV_VEC_TYPE_INT8,
  };
  LVStatus s = lv_create(DB_DIR, &cfg, &opt, &db);
  if (s != LV_OK || !db) {
    ESP_LOGE(TAG, "lv_create returned %d", (int)s);
    return -1;
  }

  // 2. put
  const int64_t put_t0 = esp_timer_get_time();
  for (uint32_t i = 0; i < RECORD_COUNT; ++i) {
    make_vector(i, VEC);
    const LVSize16_t len = make_value(i, VALUE);
    const LVDate date = make_date(i);
    s = lv_put(db, VEC, VALUE, len, &date, &SEQS[i]);
    if (s != LV_OK) {
      ESP_LOGE(TAG, "lv_put #%" PRIu32 " returned %d", i, (int)s);
      goto done;
    }
    // Seqs within one fresh session must be consecutive.
    if (i > 0 && SEQS[i] != SEQS[i - 1] + 1) {
      ESP_LOGE(TAG,
               "put #%" PRIu32 ": seq %" PRIu64 " does not follow %" PRIu64, i,
               SEQS[i], SEQS[i - 1]);
      goto done;
    }
  }
  ESP_LOGI(TAG, "put: %d records in %.1f ms", RECORD_COUNT,
           (esp_timer_get_time() - put_t0) / 1000.0);

  // 3-4. get and query before any delete (some records still pending)
  if (check_all_gets(db, -1, "before delete") < 0 ||
      check_query(db, QUERY_INDEX, -1, "before delete") < 0) {
    goto done;
  }

  // 5. delete
  s = lv_delete(db, SEQS[DELETE_INDEX]);
  if (s != LV_OK) {
    ESP_LOGE(TAG, "lv_delete returned %d", (int)s);
    goto done;
  }
  if (check_all_gets(db, DELETE_INDEX, "after delete") < 0 ||
      check_query(db, DELETE_INDEX, DELETE_INDEX, "after delete") < 0) {
    // Querying with the deleted record's own vector is the hardest case:
    // it would score highest if the tombstone were ignored.
    goto done;
  }

  // 6. clean close and reopen
  lv_close(db);
  db = NULL;
  s = lv_open(DB_DIR, &opt, &db);
  if (s != LV_OK || !db) {
    ESP_LOGE(TAG, "lv_open returned %d", (int)s);
    goto done;
  }
  if (check_all_gets(db, DELETE_INDEX, "after reopen") < 0 ||
      check_query(db, QUERY_INDEX, DELETE_INDEX, "after reopen") < 0 ||
      check_query(db, DELETE_INDEX, DELETE_INDEX, "after reopen") < 0) {
    goto done;
  }

  // A clean close must continue at the exact next seq.
  {
    LVSeq_t next = 0;
    make_vector(RECORD_COUNT, VEC);
    const LVSize16_t len = make_value(RECORD_COUNT, VALUE);
    const LVDate date = make_date(RECORD_COUNT);
    s = lv_put(db, VEC, VALUE, len, &date, &next);
    if (s != LV_OK) {
      ESP_LOGE(TAG, "lv_put after reopen returned %d", (int)s);
      goto done;
    }
    if (next != SEQS[RECORD_COUNT - 1] + 1) {
      ESP_LOGE(TAG, "seq after clean reopen is %" PRIu64 ", expected %" PRIu64,
               next, SEQS[RECORD_COUNT - 1] + 1);
      goto done;
    }
    ESP_LOGI(TAG, "seq continues after clean reopen: %" PRIu64, next);
  }

  result = 0;

done:
  lv_close(db);
  return result;
}

void app_main(void) {
  // Start from an empty filesystem every boot, so old db files can't affect the
  // test.
  esp_err_t err = esp_littlefs_format(LFS_LABEL);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "format failed: %s", esp_err_to_name(err));
    return;
  }

  const esp_vfs_littlefs_conf_t conf = {
      .base_path = LFS_BASE,
      .partition_label = LFS_LABEL,
      .format_if_mount_failed = false,
      .dont_mount = false,
  };
  err = esp_vfs_littlefs_register(&conf);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "mount failed: %s", esp_err_to_name(err));
    return;
  }

  IO_OPS = POSIX_IO_OPS;

  const int result = run_smoke();
  ESP_LOGI(TAG, "%s", result == 0 ? "SMOKE TEST PASSED" : "SMOKE TEST FAILED");

  esp_vfs_littlefs_unregister(LFS_LABEL);
}
