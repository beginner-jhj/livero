# Livero

**English** | [한국어](README.ko.md)

### TL;DR

- Livero is a small database engine which can store and search vector data in constrained environments like microcontroller and mobile devices.

- Runs on an ESP32-S3 board (ESP-IDF, LittleFS)

- recall@10 is about 0.82-0.84 (Ternary quantization + Asymmetric Rerank: Original query × Ternary docs)

- Allocates memory once at the open, no more runtime allocation.

- Uses seq numbers as a key instead of custom keys, they never reused even after a crash.

## Quick Start

**Caution: Currently all test files(including python binding) only run on Linux and macOS. They don't build on Windows.**

```bash
git clone https://github.com/beginner-jhj/livero.git
cd livero
```

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
```
Livero defaults to a Debug build if CMAKE_BUILD_TYPE is not set.

```bash
cmake --build build # build the library, tests, and benchmark
```

```bash
ctest --test-dir build
```

**C API example**

```c
#include <stdint.h>
#include <string.h>

#include "livero.h"
#include "livero_io_builtin.h"

int main(void) {
    LVIOOps io = POSIX_IO_OPS;  // builtin io_ops for Linux, macOS and ESP-IDF (VFS)

    const LVConfig cfg = {.max_disk_bytes = 64u << 20, .max_value_len = 64,
                          .vector_dimension = 384, .vector_type = LV_VEC_TYPE_INT8};
    const LVOption opt = {.write_batch_m = 100, .read_batch_m = 100, .sync_mode = LV_SYNC_BATCH,
                          .file_def_size = POSIX_FILE_DEF_SIZE, .io_ops = &io,
                          .max_top_k = 10, .rerank_factor = 2};

    Livero *db = NULL;
    lv_create("./mydb/", &cfg, &opt, &db);  // the directory must exist; use lv_open() next time

    int8_t vec[384] = {0};                    // your embedding
    const char *value = "photos/dog.jpg";     // returned as-is by lv_get()
    const LVDate date = {.year = 2026, .month = 12, .day = 1};
    LVSeq_t seq;
    lv_put(db, vec, value, strlen(value), &date, &seq);

    LVQueryResult results[10];
    LVSize32_t n = 0;
    const LVQueryOption qopt = {.date1 = NULL, .date2 = NULL, .use_postfilter = 1};
    lv_query(db, 10, vec, &qopt, results, &n);  // results[i].seq -> lv_get() for the value

    lv_close(db);  // required on shutdown: commits records still pending
    return 0;
}
```

Every function returns `LVStatus`. Error handling is omitted to keep the example short.

**Python Binding**

Only CFFI is required for a smoke test.

```bash
pip install cffi
```

To run a recall test, you also need the packages below. (They download embedding models, which are large.)
```bash
pip install numpy sentence-transformers datasets
```

```bash
cd tests/python
```

```bash
python build.py
```

```bash
python livero.py # it runs a smoke test.
```

```bash
python recall_test.py # it uses two models (all-MiniLM-L6-v2, bge-base-en-v1.5).
```
## Recall

| Model | Dim | rerank_factor | recall@10 | Mean latency (ms) | p99 latency (ms) |
|---|---:|---:|---:|---:|---:|
| all-MiniLM-L6-v2 | 384 | 1 | 0.7686 | 0.16 | 0.76 |
| all-MiniLM-L6-v2 | 384 | 2 | 0.8202 | 0.14 | 0.22 |
| all-MiniLM-L6-v2 | 384 | 3 | 0.8234 | 0.15 | 0.19 |
| bge-base-en-v1.5 | 768 | 1 | 0.7862 | 0.21 | 0.55 |
| bge-base-en-v1.5 | 768 | 2 | 0.8370 | 0.19 | 0.29 |
| bge-base-en-v1.5 | 768 | 3 | 0.8418 | 0.21 | 0.30 |

Test was run under below conditions.

Environment: Python with CFFI (The latency above includes Python call overhead.)

Docs: 10_000 (AG News), Query: 500 

Ground truth: exact fp32 cosine top-10.

Neither model was trained with quantization in mind.

Choose k × rerank_factor candidates, and choose top k of them after reranking. With rerank_factor=1 there are only k candidates, so reranking can't change the result.

Both models show about 5 percentage points of improvement in recall. But rerank_factor=3 is pretty much the same as rerank_factor=2.

## C Benchmark

### MacBook Pro (macOS, M5)

| Records | Query p50 (postfilter / prefilter) | Query p99 (postfilter / prefilter) | Get p50 | Put p50 |
|---:|---:|---:|---:|---:|
| 1,000 | 41 / 34 µs | 62 / 46 µs | 3 µs | 19 µs |
| 10,000 | 96 / 100 µs | 279 / 123 µs | 4 µs | 12 µs |
| 100,000 | 678 / 710 µs | 1,050 / 785 µs | 4 µs | 20 µs |

Conditions: dim=384, top-10, value_len=487, write_batch_m=100, read_batch_m=170. (1000 operations after 10 warm-ups)

### LG Gram (Fedora, Intel i7-1260P)

| Records | Query p50 (postfilter / prefilter) | Query p99 (postfilter / prefilter) | Get p50 | Put p50 |
|---:|---:|---:|---:|---:|
| 1,000 | 25 / 30 µs | 35 / 39 µs | 1.1 µs | 12 µs |
| 10,000 | 101 / 115 µs | 126 / 149 µs | 1.8 µs | 15 µs |
| 100,000 | 956 / 990 µs | 1,216 / 1,389 µs | 1.6 µs | 10 µs |

Conditions: Same as macOS


### ESP32-S3-N16R8 (ESP-IDF, LittleFS)

| Records | Query p50 (postfilter / prefilter) | Query p99 (postfilter / prefilter) | Get p50 | Put p50 |
|---:|---:|---:|---:|---:|
| 500 | 12.6 / 14.7 ms | 13.1 / 16.7 ms | 1.5 ms | 0.29 ms |
| 1,000 | 26.8 / 32.0 ms | 27.4 / 34.5 ms | 1.7 ms | 0.29 ms |
| 1,500 | 37.6 / 45.1 ms | 38.2 / 48.4 ms | 1.8 ms | 0.29 ms |

Conditions: CPU 240 MHz, flash QIO 80 MHz, -O2, dim=384, top-10, value_len=487, write_batch_m=100, read_batch_m=170.
200 quaries / 1000 gets (After 10 warm-ups). 

Every write_batch_m puts, a batch is flushed to disk. That put takes about 5–23 ms on desktop and about 0.7 s on the ESP32.

You can see more detailed benchmark in the [BENCHMARK.md](./BENCHMARK.md).

## Why did I build it?

I wanted to make a vector database that runs locally without external connections. So I divided environments into 3 classes.

1. Laptop, Mobile: Relatively rich in resources. There are already lots of local vector databases.

2. Advanced MCU: It can use external memory. Tiny models can generate embeddings.

3. Ordinary MCU: Few resources, it receives embeddings from other devices.

I wanted to make a database that can run on all three environments. Therefore I had to design for the bottom one.

## Constraints of the environment
Specific constraints in the MCU are as follows.

1. RAM is not abundant, and it might not have MMU.

2. Storage is also small, and it might not have a flash memory management system.

3. Crash can happen easily.

4. Response time should be predictable.

5. CPU is slow, similarity calculation may become a bottleneck in the high dimensions.

## Design
As a vector database, the most important thing is the accuracy and the speed of the similarity calculation.

Also I had to find a happy medium with the above 5 constraints.

Considering constraint 2, storing raw embeddings takes too much space, and an ANN index is hard to maintain on flash, which may not allow in-place updates, and it hurts predictability.

Hence I had to quantize the embeddings, and store only the minimum to fit in the small storage.
I designed as follows after some experiments.

1. Make user able to adjust memory usage through an option, and Allocate fixed size memory at first.

2. Do not use a user defined key, Use a 8-byte, monotonically increasing seq number as a key.

3. Store time information and a value(BLOB) that has a fixed upper bound. Avoid in-place-modification for the flash memory.

4. Use ternary quantization and Calculate similarity by using AND, XOR dot product and asymmetric reranking.

5. Remove complex indices, Use flat-search.

You can see more specific information in the [ARCHITECTURE.md](./ARCHITECTURE.md).

## Current Status

- It's confirmed that Livero can run on MacBook, LG Gram and ESP32-S3.

- It passed various CRUD and torn write tests.

- Seq keys are issued after they are reserved, and they are not reused even after a crash.

- You must call lv_close on normal shutdown, otherwise uncommitted data is lost.

- Real power-loss tests have not been performed yet.

- Windows can't build Livero.

## Roadmap

- Implement ESP32-S3 builtin IO ops.

Currently POSIX IO ops are used in ESP32.
This is convenient, but it has to go through ESP-IDF's vfs, LittleFS which makes it really slow.

Previous experiment, Query showed 58ms on 7000 docs.

My goal is to improve current query performace (37ms, 1500docs) up to the above level by implementing esp32-s3 builtin ops.

Contributions are always welcome.

## License

Licensed under either of

- Apache License, Version 2.0 ([LICENSE-APACHE](LICENSE-APACHE))
- MIT license ([LICENSE-MIT](LICENSE-MIT))

at your option.

Unless you explicitly state otherwise, any contribution intentionally submitted
for inclusion in livero by you shall be dual licensed as above, without any
additional terms or conditions.