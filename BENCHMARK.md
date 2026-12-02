# Benchmark

All numbers below are single runs of the C benchmarks in this repository.
Read them as a picture of how livero behaves, not as exact figures: absolute values move between runs and machines.

## Common conditions

- dim=384 (int8 input, stored as ternary), top-10, `rerank_factor=2`, no date filter
- value_len=487 bytes, `write_batch_m=100`, `read_batch_m=170`, `sync_mode=LV_SYNC_BATCH`
- Each record count starts from an empty database.
- Percentiles are nearest-rank. "Cold" is the very first call after the data was written.

### How to read the put numbers

livero buffers puts in RAM and flushes a batch every `write_batch_m` puts (here, every 100th put).
A normal put only quantizes the vector and copies it into the buffer, so **p50 is the usual cost**.
The put that triggers a flush writes and syncs the batch, so **max is the flush cost**.
Because flushes are exactly 1% of puts, p99 lands right on the edge between the two and is not a stable number.

## macOS — MacBook Pro (M5)

Storage: APFS, `F_FULLFSYNC` on sync. 1,000 gets and 1,000 queries per mode, after 10 warm-up calls.

**Query**

| Records | Filter | Avg (µs) | p50 (µs) | p99 (µs) | Max (µs) | Cold, 1st query (µs) |
|---:|---|---:|---:|---:|---:|---:|
| 1,000 | postfilter | 42 | 41 | 62 | 121 | 64 |
| 1,000 | prefilter | 34 | 34 | 46 | 91 | |
| 10,000 | postfilter | 115 | 96 | 279 | 521 | 320 |
| 10,000 | prefilter | 101 | 100 | 123 | 226 | |
| 100,000 | postfilter | 693 | 678 | 1,050 | 1,546 | 2,714 |
| 100,000 | prefilter | 715 | 710 | 785 | 1,387 | |

**Get**

| Records | Avg (µs) | p50 (µs) | p99 (µs) | Max (µs) | Cold, 1st get (µs) |
|---:|---:|---:|---:|---:|---:|
| 1,000 | 3 | 3 | 6 | 9 | 16 |
| 10,000 | 4 | 4 | 8 | 10 | 17 |
| 100,000 | 4 | 4 | 8 | 10 | 15 |

**Put** (throughput includes generating the random input)

| Records | Avg (µs) | p50 (µs) | p99 (µs) | Max (µs) | Throughput (puts/s) |
|---:|---:|---:|---:|---:|---:|
| 1,000 | 154 | 19 | 25 | 16,029 | 6,228.2 |
| 10,000 | 161 | 12 | 3,434 | 20,650 | 6,007.3 |
| 100,000 | 171 | 20 | 4,042 | 23,155 | 5,596.1 |

## Linux — LG Gram (Fedora, Intel i7-1260P)

1,000 gets and 1,000 queries per mode, after 10 warm-up calls.

**Query**

| Records | Filter | Avg (µs) | p50 (µs) | p99 (µs) | Max (µs) | Cold, 1st query (µs) |
|---:|---|---:|---:|---:|---:|---:|
| 1,000 | postfilter | 26.4 | 24.8 | 34.5 | 55.5 | 59.0 |
| 1,000 | prefilter | 30.6 | 30.1 | 38.6 | 57.4 | |
| 10,000 | postfilter | 102.2 | 100.7 | 125.7 | 160.1 | 310.7 |
| 10,000 | prefilter | 117.2 | 115.4 | 149.0 | 164.1 | |
| 100,000 | postfilter | 970.7 | 955.6 | 1,216.2 | 2,056.1 | 1,923.0 |
| 100,000 | prefilter | 1,015.4 | 990.4 | 1,389.0 | 1,537.4 | |

**Get**

| Records | Avg (µs) | p50 (µs) | p99 (µs) | Max (µs) | Cold, 1st get (µs) |
|---:|---:|---:|---:|---:|---:|
| 1,000 | 1.08 | 1.06 | 1.80 | 6.26 | 11.51 |
| 10,000 | 1.92 | 1.78 | 3.93 | 13.04 | 10.72 |
| 100,000 | 1.68 | 1.55 | 4.21 | 15.40 | 9.60 |

**Put** (throughput includes generating the random input)

| Records | Avg (µs) | p50 (µs) | p99 (µs) | Max (µs) | Throughput (puts/s) |
|---:|---:|---:|---:|---:|---:|
| 1,000 | 59.7 | 11.9 | 141.8 | 5,540.3 | 16,073.5 |
| 10,000 | 71.4 | 14.9 | 1,249.3 | 9,671.9 | 13,404.0 |
| 100,000 | 63.4 | 9.9 | 1,400.1 | 12,452.4 | 15,224.2 |

## ESP32-S3-N16R8 (ESP-IDF, LittleFS)

Build: ESP-IDF, `-O2`, flash QIO 80 MHz, CPU 240 MHz. Storage: LittleFS through the builtin POSIX io_ops (ESP-IDF VFS).
1,000 gets and 200 queries per mode, after 10 warm-up calls per mode. Timer resolution is 1 µs.

**Query**

| Records | Filter | Avg (ms) | p50 (ms) | p99 (ms) | Max (ms) | Cold, 1st query (ms) |
|---:|---|---:|---:|---:|---:|---:|
| 500 | postfilter | 12.6 | 12.6 | 13.1 | 13.3 | 13.8 |
| 500 | prefilter | 14.8 | 14.7 | 16.7 | 16.9 | |
| 1,000 | postfilter | 26.8 | 26.8 | 27.4 | 27.5 | 27.4 |
| 1,000 | prefilter | 32.0 | 32.0 | 34.5 | 34.7 | |
| 1,500 | postfilter | 37.6 | 37.6 | 38.2 | 38.3 | 38.5 |
| 1,500 | prefilter | 45.1 | 45.1 | 48.4 | 49.0 | |

**Get**

| Records | Avg (ms) | p50 (ms) | p99 (ms) | Max (ms) | Cold, 1st get (ms) |
|---:|---:|---:|---:|---:|---:|
| 500 | 1.28 | 1.51 | 2.03 | 2.06 | 2.04 |
| 1,000 | 1.62 | 1.75 | 2.30 | 2.40 | 2.69 |
| 1,500 | 1.73 | 1.85 | 2.39 | 2.50 | 1.84 |

**Put** (throughput counts only the time spent inside `lv_put`)

| Records | Avg (µs) | p50 (µs) | p99 (µs) | Max (µs) | Throughput (puts/s) |
|---:|---:|---:|---:|---:|---:|
| 500 | 5,491 | 288 | 352 | 660,764 | 182.1 |
| 1,000 | 6,471 | 287 | 354 | 750,791 | 154.5 |
| 1,500 | 6,705 | 287 | 357 | 770,764 | 149.1 |

### CPU clock: 160 MHz vs 240 MHz

Same board and flash settings, only the CPU clock changed. A 1.5x clock would cut purely CPU-bound work by about 33%.

| Metric (1,500 records) | 160 MHz | 240 MHz | Change |
|---|---:|---:|---:|
| Put p50 | 418 µs | 287 µs | -31% |
| Query p50, postfilter | 52.0 ms | 37.6 ms | -28% |
| Query p50, prefilter | 62.4 ms | 45.1 ms | -28% |
| Get p50 | 2.5 ms | 1.8 ms | -27% |
| Put max (batch flush) | 801.0 ms | 770.8 ms | -4% |

Put p50 and query scale almost with the clock, so they are mostly CPU work (quantization, scoring).
The flush barely changes, so it is dominated by flash erase/program time.

## Observations

- Query time grows linearly with the record count (flat search), and stays very stable: query p99 is within about 5% of p50 on the ESP32.
- Which filter mode is faster depends on the platform. On the ESP32 (flash, no page cache) postfilter is faster in both p50 and p99, because it reads rows only for the k × rerank_factor candidates. On the desktops the two are close, and on macOS prefilter had the shorter tail at 10k+ records.
- Get stays nearly flat as the record count grows.
- The flush cost depends on how much each batch writes. With value_len=487, one batch of 100 puts writes about 60 KB.