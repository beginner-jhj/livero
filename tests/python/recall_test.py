"""
Recall experiment: how close is livero's query result to exact fp32 cosine search,
on real text embeddings?

For each embedding model:
  1. Embed a corpus (AG News train) and a disjoint query set (AG News test).
  2. Ground truth = exact fp32 cosine top-10 per query (numpy brute force).
  3. Put the whole corpus into a fresh livero DB (stored as ternary by livero).
  4. For each rerank_factor, reopen the DB with that option, call lv_query with
     k = 10, and measure:

     recall@10 = |ground_truth_top10 ∩ livero_top10| / 10

     This is livero's own end-to-end result, including its internal rerank.
     Nothing is reranked or rescored in Python.

Run from the same folder as livero.py:
    pip install sentence-transformers datasets numpy
    python recall_test.py
"""

import csv
import os
import shutil
import statistics
import time

import numpy as np
from datasets import load_dataset
from sentence_transformers import SentenceTransformer

from livero import Livero, LVDate, LVStatus, LVSyncMode, LVVectorType

HERE = os.path.dirname(os.path.abspath(__file__))
DB_DIR = os.path.join(HERE, "tmp_recall")
OUT_CSV = os.path.join(HERE, "recall_results.csv")
CACHE_DIR = os.path.join(HERE, "emb_cache")

N_CORPUS = 10_000
N_QUERIES = 500
TOP = 10

MODELS = [
    "sentence-transformers/all-MiniLM-L6-v2",  # 384
    "BAAI/bge-base-en-v1.5",  # 768
]

DATASET = "fancyzhx/ag_news"

# livero's internal rerank keeps TOP * rerank_factor candidates before reranking.
# Each value reopens the DB with that option, the data on disk is same.
RERANK_FACTORS = [1, 2, 3]

# No date filter is used, so both modes should return the same items;
# this only picks which query path is measured.
USE_POSTFILTER = False

FIXED_DATE = LVDate(year=2026, month=1, day=1, hour=0, min=0, sec=0)

DISK_BYTES = 64 << 20

# Values are the corpus index as text ("0" .. "9999"), so a few bytes suffice.
MAX_VALUE_LEN = 16

# Session options. The batch sizes only affect speed, not which items are returned.
BASE_OPTION = {
    "read_batch_m": 100,
    "write_batch_m": 100,
    "sync_mode": LVSyncMode.LV_SYNC_BATCH,
    "max_top_k": TOP,
}


def embed(model_name: str, texts: list[str], tag: str) -> np.ndarray:
    """Embed texts, caching to disk: re-embedding 10k texts is the slowest step."""
    os.makedirs(CACHE_DIR, exist_ok=True)
    path = os.path.join(
        CACHE_DIR, f"{model_name.replace('/', '_')}_{tag}_{len(texts)}.npy"
    )

    if os.path.exists(path):
        return np.load(path)
    model = SentenceTransformer(model_name)
    # normalize_embeddings=True makes every vector unit length, so a plain dot
    # product equals cosine similarity in the ground-truth computation below.
    emb = model.encode(
        texts,
        batch_size=128,
        normalize_embeddings=True,
        show_progress_bar=True,
        convert_to_numpy=True,
    )
    emb = emb.astype(np.float32)
    np.save(path, emb)
    return emb


def ground_truth_top(corpus: np.ndarray, queries: np.ndarray, top: int) -> np.ndarray:
    """Exact fp32 cosine top-`top` corpus indices for each query (best first)."""
    scores = queries @ corpus.T  # (n_queries, n_corpus), cosine because unit-norm
    return np.argsort(-scores, axis=1)[:, :top]


def make_option(rerank_factor: int) -> dict:
    return {**BASE_OPTION, "rerank_factor": rerank_factor}


def run_model(
    model_name: str, corpus_texts: list[str], query_texts: list[str]
) -> list[dict]:
    corpus = embed(model_name, corpus_texts, "corpus")
    queries = embed(model_name, query_texts, "queries")
    dim = corpus.shape[1]

    truth_top = ground_truth_top(corpus, queries, TOP)

    shutil.rmtree(DB_DIR, ignore_errors=True)
    os.makedirs(DB_DIR)

    db = Livero()
    status = db.create(
        DB_DIR,
        {
            "max_disk_bytes": DISK_BYTES,
            "max_value_len": MAX_VALUE_LEN,
            "vector_type": LVVectorType.LV_VEC_TYPE_FP32,
            "vector_dimension": dim,
        },
        make_option(RERANK_FACTORS[0]),
    )
    if status != LVStatus.LV_OK:
        raise RuntimeError(f"create failed: {status.name}")

    rows = []
    try:
        # Map livero seq -> corpus index explicitly instead of assuming seq order.
        seq_to_doc: dict[int, int] = {}
        for doc, vec in enumerate(corpus):
            status, seq = db.put(vec.tolist(), str(doc).encode(), FIXED_DATE)
            if status != LVStatus.LV_OK or seq is None:
                raise RuntimeError(f"put #{doc} failed: {status.name}")
            seq_to_doc[seq] = doc

        for rerank_factor in RERANK_FACTORS:
            # rerank_factor is a session option, so reopen to apply it.
            # Closing also flushes the pending batch before the first measurement.
            db.close()
            status = db.open(DB_DIR, make_option(rerank_factor))
            if status != LVStatus.LV_OK:
                raise RuntimeError(f"open failed: {status.name}")

            recalls, latencies_ms = [], []
            for q, qvec in enumerate(queries):
                qlist = qvec.tolist()
                t0 = time.perf_counter()
                status, results = db.query(qlist, TOP, use_postfilter=USE_POSTFILTER)
                latencies_ms.append((time.perf_counter() - t0) * 1000)
                if status != LVStatus.LV_OK or results is None:
                    raise RuntimeError(f"query #{q} failed: {status.name}")
                if len(results) != TOP:
                    raise RuntimeError(
                        f"query #{q}: expected {TOP} results, got {len(results)}"
                    )

                returned = {seq_to_doc[r.seq] for r in results}
                truth = set(truth_top[q].tolist())
                recalls.append(len(truth & returned) / TOP)

            row = {
                "model": model_name,
                "dim": dim,
                "rerank_factor": rerank_factor,
                "use_postfilter": USE_POSTFILTER,
                "recall_at_10": round(statistics.mean(recalls), 4),
                # Includes Python + cffi call overhead, so this is an upper
                # bound on livero's own query time, not a C-level benchmark.
                "latency_ms_mean": round(statistics.mean(latencies_ms), 3),
                "latency_ms_p99": round(float(np.percentile(latencies_ms, 99)), 3),
            }
            rows.append(row)
            print(
                f"  rerank_factor={rerank_factor}: "
                f"recall@10={row['recall_at_10']:.4f}  "
                f"latency mean={row['latency_ms_mean']:.2f} ms  "
                f"p99={row['latency_ms_p99']:.2f} ms"
            )
    finally:
        db.close()
        shutil.rmtree(DB_DIR, ignore_errors=True)

    return rows


def main() -> None:
    train = load_dataset(DATASET, split="train")
    test = load_dataset(DATASET, split="test")
    corpus_texts = train["text"][:N_CORPUS]
    query_texts = test["text"][:N_QUERIES]

    all_rows = []
    for model_name in MODELS:
        print(f"\n== {model_name}")
        all_rows.extend(run_model(model_name, corpus_texts, query_texts))

    fields = list(dict.fromkeys(key for row in all_rows for key in row))
    with open(OUT_CSV, "w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        writer.writerows(all_rows)
    print(f"\nwrote {len(all_rows)} rows to {OUT_CSV}")


if __name__ == "__main__":
    main()