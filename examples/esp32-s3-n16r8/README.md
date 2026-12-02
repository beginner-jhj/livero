# livero on ESP32-S3-N16R8

Two ESP-IDF projects that run livero on an ESP32-S3-N16R8 (16 MB flash, 8 MB octal PSRAM),
storing the database on LittleFS through the builtin POSIX io_ops.

| Project | What it does |
|---|---|
| `smoketest/` | Put, get, query, delete, close and reopen 350 records, and check every result. |
| `bench/` | Put / get / query latency for 500, 1,000 and 1,500 records. Results are in [BENCHMARK.md](../../BENCHMARK.md). |

Both use the livero sources straight from this repository through `components/livero`, so there is no copy to keep in sync.

> [!WARNING]
> Both projects **format the `storage` partition** at every boot.

## Build and run

Tested with ESP-IDF v6.1.

```bash
cd smoketest        # or: cd bench
idf.py set-target esp32s3
idf.py build flash monitor
```

The first build downloads the LittleFS component. Exit the monitor with `Ctrl+]`.

## Board settings

`sdkconfig.defaults` sets: CPU 240 MHz, 16 MB flash in QIO at 80 MHz, octal PSRAM, `-O2`, and the partition table in `partitions.csv`
(2 MB app, 8 MB LittleFS `storage`).

For a different board, change the flash size and PSRAM mode first: a board with quad PSRAM won't boot with `CONFIG_SPIRAM_MODE_OCT`.
`sdkconfig.defaults` only applies when `sdkconfig` doesn't exist, so delete `sdkconfig` and `build/` after changing it.
