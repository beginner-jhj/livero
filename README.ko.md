# Livero

**한국어** | [English](README.md)

### TL;DR

- Livero는 마이크로컨트롤러, 모바일 같은 제약적인 환경에서 벡터 데이터를 저장하고 검색할 수 있는 작은 데이터베이스 엔진입니다.

- ESP32-S3에서 동작 확인 (ESP-IDF, LittleFS)

- recall@10 약 0.82–0.84 (3진 저장 + 비대칭 재정렬: 원본 쿼리 × 3진 docs)

- open 시점에 메모리를 한 번만 할당, 이후 할당 없음

- 사용자 정의 키 대신, seq 숫자를 키로 사용, 크래시 후에도 재사용되지 않음.

## 빠른 시작

**주의: 현재 모든 테스트 파일들(파이썬 바인딩 포함)은 Linux, macOS 머신에서만 동작합니다. Windows에서는 빌드되지 않습니다.**

```bash
git clone https://github.com/beginner-jhj/livero.git
cd livero
```

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
```
CMAKE_BUILD_TYPE을 설정하지 않을 시 기본적으로 debug 모드입니다.

```bash
cmake --build build # build the library, tests, and benchmark
```

```bash
ctest --test-dir build
```

**C API 사용 예제**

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

모든 함수는 `LVStatus`를 반환합니다. 예제에서는 짧게 보이기 위해 에러 처리를 생략했습니다.

**Python Binding**

스모크 테스트에는 cffi만 필요합니다.

```bash
pip install cffi
```

recall 테스트를 실행하려면 아래 패키지도 필요합니다. (임베딩 모델을 내려받으므로 용량이 큽니다.)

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

위의 테스트에서 사용된 조건은 아래와 같습니다.

Environment: Python with CFFI (위의 latency는 파이썬 오버헤드가 포함된 값입니다.)

Docs: 10_000 (AG News), Query: 500 

Ground truth: exact fp32 cosine top-10.

사용된 두 모델 모두, 사후 양자화를 고려하지 않고 학습된 모델들입니다. 

후보는 k × rerank_factor개를 뽑고, 그 후보를 재정렬해서 상위 k개를 고릅니다. rerank_factor=1이면 후보가 k개뿐이라 재정렬 후에도 순위가 바뀌지 않습니다.

두 모델 모두 재정렬 시 약 5%p의 recall 향상을 보여줍니다. 그러나 rerank_factor=3과 rerank_factor=2는 큰 차이를 보이지 않습니다.

## C Benchmark

### MacBook Pro (macOS, M5)

| Records | Query p50 (postfilter / prefilter) | Query p99 (postfilter / prefilter) | Get p50 | Put p50 |
|---:|---:|---:|---:|---:|
| 1,000 | 41 / 34 µs | 62 / 46 µs | 3 µs | 19 µs |
| 10,000 | 96 / 100 µs | 279 / 123 µs | 4 µs | 12 µs |
| 100,000 | 678 / 710 µs | 1,050 / 785 µs | 4 µs | 20 µs |

조건: dim=384, top-10, value_len=487, write_batch_m=100, read_batch_m=170. (10번의 warm-up 후, 1000번 실행)

### LG Gram (Fedora, Intel i7-1260P)

| Records | Query p50 (postfilter / prefilter) | Query p99 (postfilter / prefilter) | Get p50 | Put p50 |
|---:|---:|---:|---:|---:|
| 1,000 | 25 / 30 µs | 35 / 39 µs | 1.1 µs | 12 µs |
| 10,000 | 101 / 115 µs | 126 / 149 µs | 1.8 µs | 15 µs |
| 100,000 | 956 / 990 µs | 1,216 / 1,389 µs | 1.6 µs | 10 µs |

조건: macOS와 같음.


### ESP32-S3-N16R8 (ESP-IDF, LittleFS)

| Records | Query p50 (postfilter / prefilter) | Query p99 (postfilter / prefilter) | Get p50 | Put p50 |
|---:|---:|---:|---:|---:|
| 500 | 12.6 / 14.7 ms | 13.1 / 16.7 ms | 1.5 ms | 0.29 ms |
| 1,000 | 26.8 / 32.0 ms | 27.4 / 34.5 ms | 1.7 ms | 0.29 ms |
| 1,500 | 37.6 / 45.1 ms | 38.2 / 48.4 ms | 1.8 ms | 0.29 ms |

조건: CPU 240 MHz, flash QIO 80 MHz, -O2, dim=384, top-10, value_len=487, write_batch_m=100, read_batch_m=170.
Query 200회 / Get 1,000회 (각 10회 warm-up 후). 

PUT은 write_batch_m개마다 디스크에 기록(flush)되며, 이때 데스크톱에서 약 5~23ms, ESP32에서 약 0.7초가 걸립니다.

더 자세한 벤치마크 정보는 [BENCHMARK.md](./BENCHMARK.md) 에서 확인할 수 있습니다.

## 만든 이유

외부 환경과의 통신 없이, 로컬에서 동작하는 벡터 데이터베이스를 만들고 싶어 시작했으며, 이를 위해 먼저 로컬 환경을 세 등급으로 나눴습니다.

1. 랩탑, 모바일: 비교적 자원이 풍부함, 이미 많은 로컬 벡터 데이터베이스들의 환경.
2. 좋은 MCU: 외부 추가 메모리에 연결할 수 있고, 작은 모델이 임베딩을 생성할 수 있음.
3. 일반 MCU: 자원이 적고, 다른 기기에서 임베딩을 받아 저장.

가능한 세 환경 모두에서 돌 수 있는 데이터베이스를 만들고 싶었고, 
그러기 위해서는 가장 아래 단계에 맞춰 설계해야 했습니다. 

## 환경의 제약 사항
MCU 환경의 구체적인 제약 사항들은 다음과 같았습니다.

1. RAM 자원이 충분하지 않으며, MMU가 없을 수 있음.

2. 디스크 저장 공간 역시 작고, flash 메모리를 관리하는 시스템이 없을 수 있음.

3. 크래시가 쉽게 일어날 수 있음.

4. 응답 시간이 예측 가능해야 함.

5. CPU가 느려, 차원이 높아지면 유사도 계산 자체가 병목이 될 수 있음.

## 설계
벡터 데이터베이스로서 가장 중요한 문제는 유사도 검색의 정확성과 속도였습니다.

또한 동시에 위의 다섯 가지 제약과의 타협점을 찾아야 했습니다.

제약사항 2를 고려했을 때, 원본 임베딩 데이터를 그대로 저장하는 것은 저장 공간 측면에서 어려웠고, 근사 탐색을 위한 인덱스를 만드는 것은 제자리 수정이 어려울 수 있는 flash 환경과 예측 가능성 측면에서 어려웠습니다.

따라서 임베딩은 압축 후 저장해야 했고, 적은 저장 공간에 맞게 최소한의 정보만 저장해야 했습니다.
이후 몇 가지 사전 실험을 거쳐, 다음과 같은 설계를 만들었습니다.

1. 사용자가 옵션을 통해 메모리 사용량을 조정하며, 처음 한 번만 고정된 크기의 메모리를 할당하자.

2. 사용자 정의 키를 사용하지 않고, 순차적으로 증가하는 8바이트 seq 숫자를 키로 사용하자.

3. 시간 정보, 고정된 길이 상한이 있는 value(BLOB)를 저장하고 또한 플래시 메모리 관리를 위해 제자리 수정을 지양하자.

4. 벡터를 3진으로 압축하여 저장하고, AND, XOR을 이용한 내적과 비대칭 재정렬을 통해 유사도를 계산하자.

5. 복잡한 인덱스를 없애고, flat-search로 검색하자.

더 자세한 사항은 [ARCHITECTURE.md](./ARCHITECTURE.md) 에서 확인할 수 있습니다.

## 현재 상태

- MacBook, LG Gram, ESP32-S3 기기에서 돌아가는 것을 확인했습니다.

- 다양한 CRUD 테스트와 torn write 테스트를 통과했습니다.

- Seq 키는 예약된 후, 사용자에게 반환되며, 크래시 후에도 재사용되지 않습니다.

- 정상 종료 시 반드시 lv_close를 호출해야 하며, 호출하지 않으면 아직 커밋되지 않은 데이터는 사라집니다.

- 실제 전원 차단 테스트는 수행되지 않았습니다.

- Windows에서는 빌드되지 않습니다.

## 향후 로드맵

- ESP32-S3용 builtin io ops 구현.

현재 esp32-s3 테스트에서는 POSIX IO Ops를 사용하고 있습니다.
간편하지만, ESP-IDF의 vfs, littlefs를 거치며 IO 동작이 매우 느려집니다.

이전 esp32실험에서 esp raw mmap 사용시 7000건에 58ms 정도를 보였습니다.

ESP32전용 builtin io ops를 구현함으로써 현재 1500건의 37ms를 위의 수준까지 향상시키는 것이 목표입니다.

또한 기여는 언제든지 환영합니다.

## License

Licensed under either of

- Apache License, Version 2.0 ([LICENSE-APACHE](LICENSE-APACHE))
- MIT license ([LICENSE-MIT](LICENSE-MIT))

at your option.

Unless you explicitly state otherwise, any contribution intentionally submitted
for inclusion in livero by you shall be dual licensed as above, without any
additional terms or conditions.