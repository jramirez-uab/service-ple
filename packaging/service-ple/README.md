# service-ple

**Experimental, early stage.** The server and the proxy of [service-ple](https://github.com/jramirez-uab/service-ple) as ready-built
Linux commands (C++, x86-64, glibc ≥ 2.24): they keep the PLE / n-gram embedding table of Qwen3.8 / Swift **Flash-Next** (51 GB) out of
the inference engines.

- `service-ple-proxy`: one per machine, a cache shared by every engine on it; the rows it does not have come from the local table file
  (XFS on NVMe; not ZFS), a central server, or both.
- `service-ple-server`: the table in RAM, served over TCP to many machines (no GPU needed).
- `service-ple-install`: installs either one as a systemd service (idempotent; `-n` is a dry run).
- `service-ple-lecturas`: random 4 KB reads per second of a file system (is it fast enough for the proxy?).

```
uv tool install service-ple                                                      # or: pipx install service-ple
sudo "$(command -v service-ple-install)" proxy --table /xfs/ple-fp8.safetensors                 # local file
sudo "$(command -v service-ple-install)" proxy --server HOST:18460 --table /xfs/ple-fp8.safetensors   # central server, file as fallback
sudo "$(command -v service-ple-install)" server --table /path/ple-fp8.safetensors --allow "ENGINE_HOST_1 ENGINE_HOST_2"
```

The engine side is the `service-ple-connector` package with one extra per engine (`pip install "service-ple-connector[vllm]"` in the vLLM environment). Design, measurements and
source: https://github.com/jramirez-uab/service-ple
