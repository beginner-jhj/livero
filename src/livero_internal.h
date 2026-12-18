#ifndef LIVERO_INTERNAL
#define LIVERO_INTERNAL

#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "livero_types.h"
#include "struct/commit.h"
#include "struct/config.h"
#include "struct/query_heap.h"
#include "struct/row.h"
#include "vector/ternary.h"
#include "helper/helper.h"

struct Livero {
    LVConfig config;
    LVOption option;
    LVSeq_t next_seq;
    LVSeq_t next_commit_seq;
    LVSeq_t durable_seq;
    LVTernaryChunk* ternary_scratch;
    LVTernaryChunk* ternary_window;
    LVTernaryChunk* ternary_pending;
    LVTernaryChunk* heap_entries_ternaries;
    LVQueryHeapEntry* heap_entries;
    LVFILEDef* row_file;
    LVFILEDef* ter_file;
    LVFILEDef* val_file;
    LVFILEDef* commit_file;
    uint8_t* row_window;
    uint8_t* row_pending;
    uint8_t* value_pending;
    uint8_t* commit_sector;
    LVSize32_t row_file_bytes;
    LVSize32_t ternary_file_bytes;
    LVSize32_t value_file_bytes;
    LVCount_t pending_count;
    LVSize16_t value_pending_bytes;
};

static void lv_log_error(const char* file, int line, const char* func, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "[ERROR] At %s %d (%s): ", file, line, func);
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
    va_end(args);
}

#ifndef NDEBUG
#define LIVERO_ERROR(...) lv_log_error(__FILE__, __LINE__, __func__, __VA_ARGS__)
#else
#define LIVERO_ERROR(...) ((void)0)
#endif

#define LIVERO_CHECK_MISSING(arg, name)             \
    do {                                            \
        if ((arg) == NULL) {                        \
            LIVERO_ERROR("%s is missing.", (name)); \
            return LV_ERR_INVALID_PARAM;            \
        }                                           \
    } while (0)

#define LIVERO_CHECK_GT(arg, name, fmt, lower)                                                          \
    do {                                                                                                \
        if ((arg) <= (lower)) {                                                                         \
            LIVERO_ERROR("%s is too small. %s must be greater than " fmt ".", (name), (name), (lower)); \
            return LV_ERR_INVALID_PARAM;                                                                \
        }                                                                                               \
    } while (0)

#define LIVERO_CHECK_LT(arg, name, fmt, upper)                                                     \
    do {                                                                                           \
        if ((arg) >= (upper)) {                                                                    \
            LIVERO_ERROR("%s is too big. %s must be less than " fmt ".", (name), (name), (upper)); \
            return LV_ERR_INVALID_PARAM;                                                           \
        }                                                                                          \
    } while (0)

#define LV_MEMORY_ALIGNMENT 16
#define LV_MAX_BATCH_M 512
#define LV_SEQ_RESERVE_M LV_MAX_BATCH_M * 10

#define LV_ROW_FILE_NAME "row.lv"
#define LV_TERNARY_FILE_NAME "ter.lv"
#define LV_VAL_FILE_NAME "val.lv"
#define LV_COMMIT_FILE_NAME "commit.lv"
#define LV_CONFIG_FILE_NAME "config.lv"
#define LV_RUNNING_FILE_COUNT 4  // config.lv is closed as soon as it is opened.

#define LV_SEQ_START 0

#define LV_MAX_PATH_LEN 512
#define LV_MAX_VLA_LEN 512

/*
    Aliveness flag is used to mark a new row as alive.
    Tombstone flag is used to mark a past row that a user wants to delete as dead.

    I intentionally set bits of the aliveness flag to 1, and of the tombstone flag to 0 
    to do an in-place modification without erasing the whole sector on an ESP32-S3's NOR memory.

    Without erasing, only '1' -> '0' in-place modification is possible on NOR memory.
    Do not change the values of the flags below; it won't be able to delete a row on the raw flash memory.
*/
#define LV_ALIVENESS_FLAG 0xff
#define LV_TOMBSTONE_FLAG 0x00

#define LV_BASELINE_DISK_USAGE (LV_CONFIG_DISK_BYTES + LV_COMMIT_SECTOR_BYTES * LV_COMMIT_SLOT_M)

/*
    Count of flushed rows (on disk)
*/
static inline LVCount_t lv_disk_record_count(const Livero* db) {
    assert(db);
    return db->row_file_bytes / LV_ROW_BYTES;
}

/*
    Count of flushed rows (on diks) and pending rows (on memory)
*/
static inline LVCount_t lv_total_record_count(const Livero* db) {
    assert(db);
    return db->row_file_bytes / LV_ROW_BYTES + db->pending_count;
}

static inline const uint8_t* lv_first_pending_row(const Livero* db) {
    assert(db);
    return db->pending_count == 0 ? NULL : db->row_pending;
}

static inline const uint8_t* lv_last_pending_row(const Livero* db) {
    assert(db);
    return db->pending_count == 0 ? NULL : db->row_pending + (db->pending_count - 1) * LV_ROW_BYTES;
}

static inline const uint8_t* lv_n_pending_row(const Livero* db, const LVOffset_t idx) {
    assert(db);
    return db->pending_count == 0 ? NULL : db->row_pending + (idx)*LV_ROW_BYTES;
}

static inline const uint8_t* lv_n_window_row(const Livero* db, const LVOffset_t idx) {
    assert(db);
    return db->option.read_batch_m == 0 ? NULL : db->row_window + idx * LV_ROW_BYTES;
}

static inline const LVTernaryChunk* lv_n_pending_ternary(const Livero* db, const LVOffset_t idx) {
    assert(db);
    const LVCount_t ternary_chunk_count = ternary_chunks_count(db->config.vector_dimension);
    return db->pending_count == 0 ? NULL : &db->ternary_pending[idx * ternary_chunk_count];
}

static inline const LVTernaryChunk* lv_n_window_ternary(const Livero* db, const LVOffset_t idx) {
    assert(db);
    const LVCount_t ternary_chunk_count = ternary_chunks_count(db->config.vector_dimension);
    return db->option.read_batch_m == 0 ? NULL : &db->ternary_window[idx * ternary_chunk_count];
}

static inline const uint8_t* lv_n_pending_value(const Livero* db, const LVOffset_t idx) {
    assert(db);
    return db->value_pending_bytes == 0 ? NULL : db->value_pending + idx * db->config.max_value_len;
}

static inline LVSize32_t lv_pending_row_bytes(const Livero* db) {
    assert(db);
    return db->pending_count * LV_ROW_BYTES;
}

static inline LVSize32_t lv_pending_ternary_bytes(const Livero* db) {
    assert(db);
    return db->pending_count * ternary_chunks_bytes(db->config.vector_dimension);
}

static inline LVSize32_t lv_pending_val_bytes(const Livero* db) {
    assert(db);
    return db->value_pending_bytes;
}

static inline int lv_is_disk_full(const Livero* db, const LVSize16_t new_record_value_len) {
    assert(db);
    const uint64_t ternary_bytes = ternary_chunks_bytes(db->config.vector_dimension);
    const uint64_t record_fixed_bytes = LV_ROW_BYTES + ternary_bytes;

    const uint64_t current_disk_bytes = (uint64_t)db->row_file_bytes + db->ternary_file_bytes + db->value_file_bytes;
    const uint64_t current_pending_bytes =
        (uint64_t)lv_pending_row_bytes(db) + lv_pending_ternary_bytes(db) + lv_pending_val_bytes(db);
    const uint64_t new_record_bytes = record_fixed_bytes + new_record_value_len;

    const uint64_t needed = LV_BASELINE_DISK_USAGE + current_disk_bytes + current_pending_bytes + new_record_bytes;
    return needed > (uint64_t)db->config.max_disk_bytes;
}

struct LVMLayout {
    uint8_t* p;
    LVOffset_t offset;
};

static inline LVSize32_t lv_memory_layout(uint8_t* m_arena, const LVConfig* config, const LVOption* option) {
    assert(lv_check_config(config) && lv_check_option(option));
    if (m_arena) {
        assert((uintptr_t)m_arena % LV_MEMORY_ALIGNMENT == 0);
    }
    struct LVMLayout l = {m_arena, sizeof(Livero)};
    Livero* db_p = m_arena ? (Livero*)m_arena : NULL;

#define LV_M_LAYOUT(field, cast, size, align)                                 \
    do {                                                                      \
        const LVOffset_t aligned = ((size) + ((align) - 1)) & ~((align) - 1); \
        if (db_p) {                                                           \
            db_p->field = (cast)(l.p + l.offset);                             \
        }                                                                     \
        l.offset += aligned;                                                  \
    } while (0)

    const LVSize32_t ternary_bytes = ternary_chunks_bytes(config->vector_dimension);
    LV_M_LAYOUT(ternary_scratch, LVTernaryChunk*, ternary_bytes, 64);
    LV_M_LAYOUT(ternary_window, LVTernaryChunk*, ternary_bytes * option->read_batch_m, 64);
    LV_M_LAYOUT(ternary_pending, LVTernaryChunk*, ternary_bytes * option->write_batch_m, 64);
    LV_M_LAYOUT(heap_entries_ternaries, LVTernaryChunk*, ternary_bytes * option->max_top_k * option->rerank_factor, 64);
    LV_M_LAYOUT(heap_entries, LVQueryHeapEntry*, sizeof(LVQueryHeapEntry) * option->max_top_k * option->rerank_factor,
                8);
    LV_M_LAYOUT(row_file, LVFILEDef*, option->file_def_size, 8);
    LV_M_LAYOUT(ter_file, LVFILEDef*, option->file_def_size, 8);
    LV_M_LAYOUT(val_file, LVFILEDef*, option->file_def_size, 8);
    LV_M_LAYOUT(commit_file, LVFILEDef*, option->file_def_size, 8);
    LV_M_LAYOUT(row_window, uint8_t*, LV_ROW_BYTES * option->read_batch_m, 8);
    LV_M_LAYOUT(row_pending, uint8_t*, LV_ROW_BYTES * option->write_batch_m, 8);
    LV_M_LAYOUT(value_pending, uint8_t*, config->max_value_len * option->write_batch_m, 8);
    LV_M_LAYOUT(commit_sector, uint8_t*, LV_COMMIT_SECTOR_BYTES, 8);

    #undef LV_M_LAYOUT

    return (LVSize32_t)l.offset;
}

LVStatus lv_allocate_memory(const LVSize32_t size, void** ptr_out);

void lv_init_memory(uint8_t* m_arena, Livero** db_out, const LVConfig* config, const LVOption* option);

typedef enum {
    LV_RECOVER_CLEAN = -1,   // The latest commit is non-corrupted and clean closed.
    LV_RECOVER_DURABLE = 0,  // The latest commit is non-currupted, but not clean closed.
    LV_RECOVER_NEW = 1,
} LVRecoverStatus;

LVStatus lv_recover(Livero* db);

void lv_init_seq(Livero* db, const LVCommit* commit, const LVRecoverStatus recover_status);
void lv_init_file_stat(Livero* db, const LVCount_t total_count, const LVSize32_t total_value_bytes);

LVStatus lv_flush(Livero* db, const int flag);

typedef struct {
    uint8_t* row_window;
    LVFILEDef* row_file;
    LVFILEDef* val_file;
    lv_file_read read;
    LVCount_t disk_record_count;
    LVCount_t read_batch_m;
} LVDiskSearchCtx;

static inline LVDiskSearchCtx lv_disk_search_ctx(const Livero* db) {
    assert(db);
    return (LVDiskSearchCtx){
        .disk_record_count = lv_disk_record_count(db),
        .row_file = db->row_file,
        .val_file = db->val_file,
        .read = db->option.io_ops->read,
        .row_window = db->row_window,
        .read_batch_m = db->option.read_batch_m,
    };
}

LVStatus lv_interpolation_search_from_disk(LVDiskSearchCtx* ctx, const LVSeq_t target, LVGetResult* result,
                                           LVOffset_t* row_offset_out);

LVStatus lv_binary_search_from_disk(LVDiskSearchCtx* ctx, const LVSeq_t target, LVGetResult* result,
                                    LVOffset_t* row_offset_out);

/* Append one record (row, ternary, value) to the pending (uncommitted)
  write buffers. */
int lv_pending_append(Livero* db, const LVRow* row, const LVTernaryChunk* ternary, const void* value,
                      const LVSize16_t value_len);

/* Find target among pending records, still in RAM, not yet on disk.
 */
LVStatus lv_pending_search(const Livero* db, const LVSeq_t target, LVGetResult* result, LVOffset_t* row_offset_out);

typedef struct {
    int start_idx;
    int end_idx;
} LVWindowRange;

LVWindowRange lv_window_range(const int p, const int low, const int high, const int m);

static inline LVOffset_t lv_window_target_offset(const int p, const int start_idx, const LVSize32_t item_size) {
    return (p - start_idx) * item_size;
}

/* Find target in the window; the value is read from disk through the
 * row's value_offset, since values have no window of their own.
 */

typedef struct {
    const uint8_t* row_window;
    LVFILEDef* value_file;
    lv_file_read read;
    LVSeq_t target_seq;
    LVOffset_t target_offset;
    LVCount_t count_on_window;
} LVWindowSearchCtx;
LVStatus lv_window_search(LVWindowSearchCtx* ctx, LVGetResult* result, LVOffset_t* row_offset_out);

typedef struct {
    const uint8_t* row;
    const void* value_memory_src;
    LVFILEDef* value_file;  // fallback if value_memory_src is NULL.
    lv_file_read read;
} LVFillGetResultCtx;
LVStatus lv_fill_get_result(LVFillGetResultCtx* ctx, LVGetResult* result);

void lv_update_query_heap_from_pending(Livero* db, LVQueryHeap* heap, const LVTernaryChunk* query_ternary,
                                       const int use_postfilter);
LVStatus lv_update_query_heap_from_disk(Livero* db, LVQueryHeap* heap, const LVTernaryChunk* query_ternary,
                                        const int use_postfilter);

#endif
