# Architecture

Livero targets environments with hard limits.

- **RAM is small.** An ESP32-S3 has 512 KB of internal SRAM, plus up to 8 MB of PSRAM on some boards. There may be no MMU.
- **Storage is small.** A few MB of flash, which can't be overwritten in place, and there may be no file system to manage it.
- **Crashes are normal.** Battery devices lose power at any moment, and a crash must never corrupt the database.
- **Latency must be predictable.** A device often has a deadline, so the worst case matters more than the average.
- **The CPU is slow.** At high dimensions, the similarity calculation itself becomes the bottleneck.

To fit there, livero gave some things up:

| Gave up | Got instead |
|---|---|
| Full-precision vectors | Ternary vectors, 16x smaller than fp32 (384 dims: 1,536 B → 96 B). recall@10 is about 0.82–0.84 with reranking. |
| ANN indexes (HNSW, IVF, ...) | Flat search: query time is linear in the record count, but almost constant run to run (p99 ≈ p50). Nothing to rebuild or repair on flash. |
| User-defined keys | A monotonic 8-byte seq that is never reused, even after a crash. Rows stay sorted by seq. |
| In-place updates | Append-only files that suit flash. The only in-place write is the tombstone flag of a deleted row. |
| Growing memory | One allocation at open. The size is set by options and known before the database starts. |

## Contents

- [Data](#data)
  - [Preliminary assumtions and experiments](#preliminary-assumptions-and-experiments)
  - [Record: epoch time and value](#record-epoch-time-and-value)
  - [Ternary vectors](#ternary-vectors)
- [Memory](#memory)
  - [Layout](#layout)
  - [Allocated once](#allocated-once)
- [Storage](#storage)
  - [LVIOOps and LVFILEDef](#lvioops-and-lvfiledef)
  - [Data files: row.lv, val.lv, ter.lv](#data-files-rowlv-vallv-terlv)
  - [commit.lv: two slots](#commitlv-two-slots)
  - [Durability](#durability)
  - [Disk Budget](#disk-budget-max_disk_bytes)

## Data

### Preliminary assumptions and experiments

Before writing the engine, I made one assumption about scale and checked it with an experiment.

**On-device scale is small, so flat search is enough.**

I assumed an on-device database holds hundreds to thousands of records, and at most a few hundred thousand.
At that scale, scanning every vector might be fast enough, and it would avoid an index that is hard to keep on flash.

An early in-memory benchmark of ternary scoring alone was fast enough at that scale, so I dropped the index.
I didn't keep its exact numbers, but livero's own benchmark now confirms the choice:
100k records at 384 dims take about 0.7 ms per query on an M5 MacBook Pro,
and 1,500 records take about 38 ms on the ESP32-S3 (see [BENCHMARK.md](./BENCHMARK.md)).

### Record: epoch time and value

A record is one put. It has four parts:

| Part | Stored as | Notes |
|---|---|---|
| seq | `uint64` | Issued by livero, monotonic, never reused. |
| date | `uint64` epoch seconds | The caller passes an `LVDate`, livero converts it with integer math only. Used by date filters. |
| value | up to `max_value_len` bytes | Opaque. Livero never parses, indexes or filters it. A file path, an ID into another store, or a short text. |
| vector | ternary chunks | See below. |

Each record has one fixed-size row:

```c
typedef struct LVRow {
    LVSeq_t seq;
    uint64_t epoch_date;
    LVOffset_t value_offset;  // where the value starts in val.lv
    LVSize16_t value_len;
    uint8_t tombstone_flag;   // set in place by lv_delete
    uint32_t checksum;        // CRC32C: covers the row fields, the ternary vector and the value
} LVRow;
```

The checksum covers all three pieces of a record, in this order: row fields, ternary vector, value.
So a record that was only partly written can't pass as valid.

### Ternary vectors

**Quantization.** Each input vector (int8 or fp32) becomes a vector of -1, 0 and +1 with a BitNet-style rule:

```
gamma = mean(|x|)                        // per vector
q[i]  = clip(round(x[i] / gamma), -1, 1) // round half away from zero
```

**Encoding.** Each value is split into two bit planes, 64 dimensions per chunk:

```c
typedef struct {
    uint64_t mask;  // 1 = non-zero
    uint64_t sign;  // 1 = negative (only meaningful where mask is 1)
} LVTernaryChunk;   // 16 bytes per 64 dimensions; 384 dims = 6 chunks = 96 bytes
```

**Scoring, stage 1: scan.** The query is quantized the same way, and every stored vector is scored with bit operations only.
Only positions where both vectors are non-zero contribute; equal signs add 1 and different signs subtract 1:

```
both = mask_a & mask_b
diff = both & (sign_a ^ sign_b)
dot  = popcount(both) - 2 * popcount(diff)
```

The best `k × rerank_factor` candidates are kept in a fixed-size heap.

**Scoring, stage 2: asymmetric rerank.** The candidates are rescored with the original (fp32) query against their ternary vectors:

```
score = dot(q, t) / sqrt(nnz(t))   // = cosine(q, t) * ||q||
```

`||t||` is `sqrt(nnz)` because every non-zero is ±1, so it comes from a popcount of the mask.
`||q||` is the same for every candidate in one query, so it is skipped: the order matches cosine, but the raw score is not a cosine.
This stage uses only data livero already stores, so it costs no extra storage.

**Filters.** A date filter can run in two places:

- **prefilter**: every row's date and tombstone are checked during the scan.
- **postfilter**: the scan ranks by score only, then dates and tombstones are checked for the candidates.
  It reads far fewer rows, which matters on flash, but it can return fewer than k results when many candidates are filtered out.

## Memory

### Layout

All working memory is one region, laid out in this order (`lv_total_memory_bytes()`):

| # | Region | Size |
|---:|---|---|
| 1 | `Livero` handle | `sizeof(Livero)` |
| 2 | Query vector (ternary) | `ternary_bytes` |
| 3 | Read batch: ternary vectors | `ternary_bytes × read_batch_m` |
| 4 | Write batch: ternary vectors | `ternary_bytes × write_batch_m` |
| 5 | Rerank candidates: ternary vectors | `ternary_bytes × max_top_k × rerank_factor` |
| 6 | Candidate heap | `sizeof(LVQueryHeapEntry) × max_top_k × rerank_factor` |
| 7 | File handles | `LV_RUNNING_FILE_COUNT × file_def_size` |
| 8 | Read batch: rows | `LV_ROW_BYTES × read_batch_m` |
| 9 | Write batch: rows | `LV_ROW_BYTES × write_batch_m` |
| 10 | Write batch: values | `max_value_len × write_batch_m` |
| 11 | Commit sector | `LV_COMMIT_SECTOR_BYTES` |

`ternary_bytes` is `16 × ceil(dim / 64)`.

What each option trades:

- `read_batch_m`: records read per I/O during a scan. Larger means fewer reads, more RAM.
- `write_batch_m`: puts buffered before a flush. Larger means fewer syncs, more RAM, and more data lost if the process dies before a flush.
- `max_top_k × rerank_factor`: the most candidates a query can keep.
- `max_value_len`: the largest value; the write buffer reserves this much per pending record.

### Allocated once

The region is allocated when a database is created or opened, and freed by `lv_close`.
Put, get, delete and query never allocate: they only reuse these buffers.
So the memory a database needs is known before it starts, and it never grows.

## Storage

### LVIOOps and LVFILEDef

Livero doesn't call any file API directly. The caller gives it a table of five functions and the size of its own file handle:

```c
typedef struct {
    lv_file_open open;
    lv_file_close close;
    lv_file_write write;
    lv_file_read read;
    lv_file_sync sync;
} LVIOOps;

typedef struct LVFILEDef LVFILEDef;  // defined by the caller; livero only knows its size
```

Livero allocates `file_def_size` bytes per file inside its own memory region, and passes them to these functions.
This keeps livero independent of any OS: the same engine runs on POSIX, and on an MCU it can talk to flash without a middle layer.

The builtin `POSIX_IO_OPS` (in `livero_io_builtin.h`) works on Linux, macOS, and ESP-IDF through its VFS.

**The contract.** Livero's crash safety depends on these rules, so a custom io_ops must keep them:

- `open`: with `is_create`, the directory must be empty; return `LV_ERR_EXIST` if it already holds a database. Without it, return `LV_ERR_NOT_EXIST` if there is none. Never report these two as `LV_ERR_IO`.
- `read`: read exactly `len` bytes at `offset`, or fail. Reading past the end of a file is an error, never a short read.
- `write`: write exactly `len` bytes at `offset`, or fail. A read-only target must fail; a silent `LV_OK` would let livero commit data that was never written.
- `sync`: when it returns `LV_OK`, every earlier write to that file survives power loss. (On macOS this needs `F_FULLFSYNC`; plain `fsync` only reaches the drive's cache.)
- `close`: close the handle, but don't free it; livero owns that memory.

### Data files: row.lv, val.lv, ter.lv

Every file is append-only.

| File | Content | Record i is at |
|---|---|---|
| `row.lv` | fixed-size rows, sorted by seq | `i × LV_ROW_BYTES` |
| `ter.lv` | fixed-size ternary vectors | `i × ternary_bytes` |
| `val.lv` | values, back to back | `row.value_offset` (length `row.value_len`) |

- **Scan.** A query reads `ter.lv` in blocks of `read_batch_m` vectors, front to back.
- **Get by seq.** Seqs are sorted but can have gaps after a crash, so `i` can't be computed from the seq. Get tries one interpolation probe, then falls back to binary search over `row.lv`.
- **Delete.** `lv_delete` sets the row's tombstone flag in place. This is the only in-place write.
- **Sizes come from the commit.** The number of valid records and value bytes is read from the latest commit, not from the file sizes. Bytes past that point are leftovers of an unfinished batch and are overwritten by the next one.

### commit.lv: two slots

`commit.lv` holds two slots, each `LV_COMMIT_SECTOR_BYTES` long (4 KB by default). Each slot stores one 45-byte commit:

| Field | Meaning |
|---|---|
| `commit_seq` | Increases by one per commit. The higher valid one is the latest. |
| `committed_next_seq` | The seq right after the last durable record. |
| `durable_seq` | Every seq ever returned to a caller is below this. |
| `total_count`, `total_value_bytes` | Durable records and value bytes in the files. |
| `batch_count`, `batch_value_bytes` | What this commit added. |
| `flag` | `CLEAN_CLOSE`, ... |
| `checksum` | CRC32C of everything above. |

A commit is a **snapshot**: it describes only data that is already durable.

The two slots are written in turn (ping-pong), so a new commit never overwrites the latest valid one.
If power fails during a commit write, at most one slot is torn, and the other still holds the previous snapshot.

`LV_COMMIT_SECTOR_BYTES` is part of the on-disk format: slot offsets depend on it, so a database must always be opened by a build using the same value.
Keeping each slot in its own flash sector also means erasing one slot can never touch the other.

### Durability

**Write order.** A flush writes and syncs the data before the commit that points to it:

```
value → sync,  ternary → sync,  row → sync,  commit → sync
```

Until the commit is synced, the new batch doesn't exist as far as recovery is concerned.

**Seq reservation.** A seq can't be handed to a caller before a durable commit covers it:

- Invariant: every seq ever returned is `< durable_seq`.
- When `next_seq` reaches `durable_seq`, livero first writes and syncs a reservation commit with `durable_seq = next_seq + LV_SEQ_RESERVE_M` (no records, same totals), and only then issues the seq.
- `lv_close` writes a commit with the `CLEAN_CLOSE` flag and `durable_seq = next_seq`. So the next session's first put always writes a fresh reservation, which also stops the clean flag from being trusted after a later crash.

**Recovery.** `lv_open` reads both slots. Each is *valid* (checksum ok), *corrupt* (checksum fails) or *empty* (all zero):

| Slots | Result |
|---|---|
| at least one valid | Use the valid one with the higher `commit_seq`. If it is a clean close, resume at `committed_next_seq`; otherwise resume at `durable_seq`. |
| slot 0 corrupt, slot 1 empty | The very first commit was torn. Nothing was ever issued: start as a new database. |
| slot 1 corrupt, slot 0 empty | Impossible in normal operation: `LV_ERR_MEDIA_CRASHED`. |
| both corrupt | `LV_ERR_MEDIA_CRASHED`. |
| both empty | Start as a new database. |

Two valid slots with the same `commit_seq` can't happen under ping-pong writes, so recovery refuses instead of guessing.

**What this guarantees**

- A seq is never reused, even after a crash. A crash may skip up to `LV_SEQ_RESERVE_M` seqs, which is harmless with 64-bit seqs.
- After a crash, the database is exactly the snapshot of the latest valid commit: no half-written records.
- After `lv_close` returns `LV_OK`, every record put before it survives.


### Disk budget: max_disk_bytes

`max_disk_bytes` caps the total size of a database on disk. It is set at create and stored with the config.

On every put, livero checks the budget before accepting the record:

```
baseline + stored + pending + this record > max_disk_bytes  →  LV_ERR_DISK_FULL
```

- **baseline**: the config file and both commit slots (`LV_CONFIG_DISK_BYTES + LV_COMMIT_SECTOR_BYTES × 2`). They exist from create on.
- **stored**: records already flushed to disk.
- **pending**: records buffered in RAM, waiting for the next flush.
- **this record**: its row, ternary vector and value.

The check runs before anything is buffered, so a full database rejects the put cleanly ...