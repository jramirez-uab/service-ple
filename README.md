# service-ple

Keep the **PLE / n-gram embedding table** of Qwen3.8 / Swift **Flash-Next** (and Engram-style models) out of the inference server process.

The Flash-Next table is 51.2 GB (fp8, 320 M rows × 160 B). vLLM keeps it in pinned host memory, rounded up to a power of two by PyTorch's
pinned allocator: **64 GiB of RAM per server instance**, on every machine that runs one. The rows a token needs depend only on the token ids
(16 rows per token: bigram + trigram × 8 heads), so they can come from anywhere, as long as they arrive in time.

## Modes

1. **A local service instead of a table inside the engine.** With the plugin, vLLM no longer loads the table: it allocates a 1-row
   placeholder and asks service-ple for the rows of each step. The 64 GiB of pinned RAM per server go away.
2. **One proxy per machine, with a cache shared by every engine on it** (`/dev/shm`, read by the engines without locks). Rows that are not in
   the cache come from one of two sources, or both; which ones to use depends on your infrastructure and hardware:
   - **2.1 the local table file** (no network). Needs the file on a file system with fast 4 KB random reads (XFS on NVMe measured; not ZFS,
     see below).
   - **2.2 a central server** that holds the one copy of the table in RAM for all the machines, for example on a separate virtual machine
     without GPU. The proxy forwards the misses to it.

   **Combined**, the proxy asks the server and falls back to the local file after N consecutive network failures, retrying the network
   every 30 s. Without either source at hand, the engine goes on with zeros for the missing rows (measured cost below) and reconnects on
   its own.

```
  engine ──(thin plugin)──→ libserviceple.so ──→ service-ple-proxy (per machine) ──→ service-ple-server (table in RAM)   [2.2]
                                 │                   ├─ shared cache in /dev/shm         (one per site / cluster)
                                 └─ reads the shared └─ local table file                [2.1, or fallback when combined]
                                    cache directly
```

**Read path.** The engine gives the client library an address such as
`unix:/run/service-ple/proxy.sock;SERVER:18460;file:/xfs/ple.safetensors` and each row comes from the first source that has it:

1. the machine's shared cache in `/dev/shm`, read by the engine itself (no request);
2. the proxy over its Unix socket, which asks the server and, if the server fails, answers from its own local file (`--fichero`);
3. the server directly, if the proxy itself is down (next entry of the address; the client goes back to the proxy every 30 s);
4. `file:`, the engine's own local copy (pread), if neither proxy nor server give the rows;
5. zeros for whatever is still missing, with a warning (`SERVICE_PLE_DEGRADAR=0` fails instead).

The proxy answers a request from its file as soon as the server fails it; after 10 consecutive network failures it stops asking the
server and tries again every 30 s. Every source must hold the same table (fingerprint checked at connection).

| Component | What it does |
|---|---|
| `service-ple-server` | Loads the table once into RAM (1 GiB pages when available) and returns rows over TCP. No GPU, no fp8 hardware: it only copies bytes. An old 64 GB machine is enough. |
| `service-ple-proxy` | One per machine, shared by every engine on it. Keeps a cache of hot rows in shared memory (set-associative, CLOCK eviction, seqlock per slot) that engines read without locks; asks the server for misses; falls back to the local table file after N consecutive network failures, or works disk-only without a server. |
| `libserviceple.so` | Client library with a C ABI. Requests unique sorted ids, scatters rows, fills zeros outside the rank's vocabulary range (exact under tensor parallelism). Degrades to zeros if nothing answers, reconnects on its own, warns in stderr. `sple_encolar` enqueues the fetch as a CUDA **host node** (`cuLaunchHostFunc`), so it works inside captured CUDA graphs. |
| `clients/python` | Connector core (`service-ple-connector`): ships `libserviceple.so`, its header `serviceple.h` and a ctypes loader; engine adapters are extras (`service-ple-connector[vllm]`). |
| `clients/vllm` | vLLM adapter, a general plugin (`service-ple-connector-vllm`, pure Python, depends on the core). Enabled per server with `--additional-config '{"service_ple": "unix:/run/service-ple/proxy.sock;HOST:18460"}'`; inert otherwise. Skips loading the table file, allocates a 1-row placeholder, checks the server's table fingerprint and scale. |

## Measured: proxy on the local file (mode 2.1, 2026-10-16)

vLLM 0.31, Flash-Next EXL3 4.05 bpw on one RTX PRO 6000 (KV fp8, 262k context), proxy with a 16 M-row cache (3 GB), table file on XFS on NVMe.
Prompts are real text (documents and code, 17k-23.5k tokens), each sent once with a new prefix so vLLM recomputes the prefill.

| | server on the same machine, no proxy | proxy on the local file, cold cache | same, warm cache |
|---|---|---|---|
| Prefill, 21,328 tokens | 4.98 s | 5.13 s | 4.98 s |
| Prefill, 23,528 tokens | 5.81 s | 5.85 s | 5.78 s |
| Prefill, 17,153 tokens | 4.00 s | 4.06 s | 3.99 s |
| Cache hits | — | 22-39 % | 99 % |
| Decode, 1 session | 90-105 tok/s | 85-108 tok/s | 85-108 tok/s |

**The file system matters.** Each missing row is one random 4 KB read, for 160 bytes. Random 4 KB reads on the same NVMe
(`service-ple-lecturas`, 64 threads): XFS 409,000-426,000/s; **ZFS about 95,000/s even with recordsize=4K** (dataset or zvol, with or without
O_DIRECT); ZFS with the default 1 MB records, about 3,000/s. With a cold cache and a 15,600-token prompt of random dictionary words (worst case: ~190,000 missing rows), the prefill took 3.9 s
with the server, 6.0 s with the proxy on ZFS (4K) and 4.3 s on XFS. ext4 has not been measured.
The proxy warns at startup when the file is on ZFS or has blocks over 16 KB. `bench/disco.sh table.safetensors` measures a file system
and a proxy on it (rows/s and latency) without touching the machine's proxy.

## Measured: central server (2026-10-15, vLLM 0.31, Flash-Next EXL3 2.25 bpw, TP 2 + EP)

| | local pinned table | service-ple (1 GbE) |
|---|---|---|
| Host RAM of the job (2 × RTX 3090) | 77 GB | **7.3 GB** |
| 1 / 8 sessions | 48.3 / 151.7 tok/s | 47.6 / 150.6 tok/s (−1.4 % / −0.7 %) |
| Prefill, 10.8k tokens | 6.19 s | 6.29 s |
| Log-likelihood | identical within run-to-run noise (rows are byte-identical) | |

- 2 × L40S, KV fp8, MTP 3: 107 tok/s with one session; 8 sessions of ~138k tokens at once without preemption; 8/8 needles at 236k; 10 GB of host RAM.
- Proxy with a 16 M-row cache (2.8 GB): 97 % hits on repeated content; 26-32 % on new text.
- Access profile (6 sources, 24 M tokens): an LRU cache of 16 M rows gets ~62 % hits on a mix; strong cross-domain bias (a cache learned on
  Spanish Wikipedia gets 10-26 % on other sources), so the cache must learn online. 17-30 % of a prompt's rows are duplicates.
- Missing rows filled with zeros: +0.1 % NLL at 5 % missing, +0.4 % at 20 %, +3.0 % without the table at all. Zeros are fine for short outages.
- Server killed in the middle of a 2,500-token answer: the answer completes; the engine reconnects when the server is back.

Details and raw numbers: `docs/RESULTS.md` and the access-profile reports in `docs/`.

## Prior and related work (what is new here and what is not)

- The idea of a **hierarchical embedding parameter server** (GPU cache → CPU → SSD / remote) is well established in recommender systems:
  NVIDIA Merlin HugeCTR's Hierarchical Parameter Server (arXiv 2210.08804), TorchRec, Monolith. service-ple applies it to LLM inference.
- **DeepSeek Engram** (arXiv 2601.07372) keeps a 100B-parameter table in host DRAM and prefetches rows (≤2.8 % overhead). **TF-Engram**
  (arXiv 2607.07388) adds an SSD-DRAM-GPU hierarchy. Gemma 3n caches its PLE on fast local storage.
- In engines: vLLM pins the table in host memory (default) and has a draft for mmap-from-disk offload (#54070) and a request for
  auxiliary-GPU offload (#53908); SGLang has an open PR streaming PLE from NVMe with io_uring (#36567). All of these are **per machine**.
- New in service-ple, as far as we found: one copy of the table **shared over the network** by many engines and machines; a per-machine
  shared cache that learns online; graceful degradation measured on the model (zeros, disk fallback); CUDA-graph-compatible remote fetch;
  works with tensor/expert parallelism; engine-independent protocol.

## Deploy (idempotent)

```
deploy/install.sh server --table /path/ple-fp8.safetensors --allow "ENGINE_HOST_1 ENGINE_HOST_2"   # machine with the table in RAM
deploy/install.sh proxy  --table /xfs/ple-fp8.safetensors                                         # mode 2.1: proxy on the local file
deploy/install.sh proxy  --server SERVER_HOST:18460                                               # mode 2.2: central server
deploy/install.sh proxy  --server SERVER_HOST:18460 --table /local/copy/ple-fp8.safetensors      # modes 2.2 + 2.1: server, local file as fallback
deploy/install.sh plugin --python /path/to/vllm-venv/bin/python                                  # each vLLM environment
```
Without building, from PyPI (x86-64 Linux, glibc ≥ 2.24):
```
uv tool install service-ple                                                    # server, proxy, installer (or: pipx install service-ple)
sudo "$(command -v service-ple-install)" proxy --table /xfs/ple-fp8.safetensors   # same options as deploy/install.sh
pip install "service-ple-connector[vllm]"                                               # in the vLLM environment: core (client library) + vLLM adapter
```
The engine then uses `unix:/run/service-ple/proxy.sock` (mode 2) or `HOST:18460` (straight to a server). The client waits up to 30 s for
the local proxy (`SERVICE_PLE_ESPERA_LOCAL_MS`) and 2 s for a server (`SERVICE_PLE_ESPERA_MS`); only one proxy per table runs on a machine.
Each run compares what is installed with what it would install, replaces only what differs (atomically), restarts only what uses a
changed file, and prints what changed; a second run prints `no changes`. `-n` is a dry run, `--no-restart` leaves restarts pending.

## Qwen4 checkpoints

Qwen4 (`Qwen4MoeForConditionalGeneration`, e.g. Qwen/Qwen4-35B-A3B) has the same kind of table: 128 BF16 shards
(`...ngram_embedding.shard_N.weight`, 41 GB for the 35B-A3B) stored **inside the model files** (`model-ple-*.safetensors`).
Without service-ple, vLLM pins the whole table in the RAM of every server. With it:

```
python3 tools/gather_ple_table.py MODEL_DIR /srv/ple/qwen4-ple-bf16.safetensors   # byte copy of the 128 shards into one file
sudo "$(command -v service-ple-install)" server --table /srv/ple/qwen4-ple-bf16.safetensors --allow "VLLM_HOST"
vllm serve MODEL_DIR ... --additional-config '{"service_ple": "SERVER_HOST:18460"}'      # vLLM nightly with Qwen4 support
```

The gathered table is published, with a step-by-step setup (server, proxies, vLLM / Basalt / NInfer settings): [JRamirez-UAB/Qwen4-35B-A3B-PLE-BF16](https://huggingface.co/datasets/JRamirez-UAB/Qwen4-35B-A3B-PLE-BF16)
(41 GB, checkpoint tensor names, fingerprint `b47716215bcbc001`). Fine-tunes that keep the base table (e.g. ThinkingCap-Qwen4-35B-A3B)
use the same file, so one table per machine serves all of them:
```
hf download JRamirez-UAB/Qwen4-35B-A3B-PLE-BF16 --repo-type dataset --local-dir /srv/ple
```

### Other engines

| Engine | How | Where |
|---|---|---|
| vLLM | `service-ple-connector-vllm` plugin, `--additional-config '{"service_ple": "..."}'`; the log must show `tabla PLE remota` | `clients/vllm` |
| [Basalt](https://github.com/jesdga95/basalt) 0.7.3 | patch adding `--exp ple_service=...,ple_service_lib=...,ple_file=...` | `clients/basalt` |
| [ninfer-3090](https://github.com/ashalliants/ninfer-3090) | patch adding `NINFER_PLE_SERVICE` / `SERVICE_PLE_LIB` | `clients/ninfer` |

Basalt and NInfer load `libserviceple.so` at run time (C ABI in `lib/serviceple.h`), so neither build depends on service-ple.

The gatherer streams (no torch, no RAM beyond a buffer) and refuses mixed shard dtypes. The server needs the table size in free RAM
(42 GB for the 35B-A3B). The plugin skips the table at load (a 1-row placeholder), checks the server's fingerprint, and asks for the
rows of each step. Measured on Qwen4-35B-A3B (BF16 weights, one RTX PRO 6000 96 GB, table on a separate VM): the vLLM job ran with a
12 GB RAM limit (59 GB with the table pinned in host RAM, even in FP8); KLD against the BF16 reference on the public trace 0.0257
with the BF16 table through service-ple (0.0285 with an FP8 table in host RAM); the full test battery passed (tools 29/30, needle 8/8
up to 965k tokens).

## Build and test

```
cmake -S . -B build && cmake --build build -j
cmake -S . -B build-asan -DSPLE_SANITIZE=ON && cmake --build build-asan -j && tests/run.sh build-asan
```
C++20 (GCC ≥ 11), Linux, no dependencies beyond the standard library (`libcuda.so.1` is loaded at run time, only for `sple_encolar`).
Built and tested (`tests/run.sh`, no warnings) on Ubuntu 22.04 (GCC 11.4), Ubuntu 24.04 (GCC 13.3), Debian 12 (GCC 12.2), Rocky Linux 9
(GCC 11.5) and Ubuntu 26.04 (GCC 15.2), x86-64. The protocol assumes little-endian hosts (x86-64, ARM64); ARM64 is untested.
`deploy/install.sh` needs systemd (and nftables for `--allow`).

## Status

**Experimental.** Tested with Qwen3.8 / Swift Flash-Next in vLLM 0.31 (EXL3 checkpoints, TP 1/2 + EP, RTX 3090, L40S, RTX PRO 6000) and
Qwen4-35B-A3B and ThinkingCap-Qwen4-35B-A3B in vLLM nightly (BF16, GPTQ W4A16 and EXL3 checkpoints, L40S, A40, RTX PRO 6000), Basalt
(0.7.3, NVFP4 and EXL3 packs; with a proxy in front of a central server, one production engine since 2026-12-08) and ninfer-3090 (A40);
mode 2.1 (proxy on XFS) serves one production engine.
Tables: fp8 e4m3 shards with one bf16 scale (Flash-Next), or bf16 shards without a scale (Qwen4 checkpoints, which keep the PLE
shards inside the model files: gather them into one safetensors file for the server). Mixed shard dtypes are rejected.
Code comments and the measurement reports in `docs/` are mostly in Spanish.

## License

Apache License 2.0 (`LICENSE`). Copyright 2026 Jorge Ramírez Espejo (`NOTICE`).

Developed with the support of the Department of Computer Science (Departament de Ciències de la Computació), Universitat Autònoma de
Barcelona, which provided the hardware. Claude (Anthropic) co-authored the code, as the commit trailers show.
