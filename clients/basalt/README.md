# Basalt (Qwen4-35B-A3B): n-gram rows from service-ple

`basalt-0.7.3-ple.diff` applies to [Basalt](https://github.com/jesdga95/basalt) tag `v0.7.3` (fc721de) and adds three `--exp` keys
(engine `exp` string in `config.json`):

| Key | Meaning |
|---|---|
| `ple_service=ADDRESS` | Read the n-gram rows from service-ple: `unix:/run/service-ple/proxy.sock`, `HOST:18460`, or both as `unix:SOCKET;HOST:PORT`. The service must hold the BF16 table with the pack's row count and width (both checked at connect; the fingerprint is logged). |
| `ple_service_lib=FILE` | The client library, `libserviceple.so` (default: the loader's search path). Loaded at run time, so the build does not depend on it. |
| `ple_file=PATH` | The n-gram table from a BF16 safetensors file instead of the pack; with `ple_service`, the last resort for rows the service cannot give. Lets you use packs built without the table. |

`ple_file` also covers the vision path (image tokens). Apply and build as upstream:

```
git clone https://github.com/jesdga95/basalt && cd basalt && git checkout v0.7.3
git apply /path/to/service-ple/clients/basalt/basalt-0.7.3-ple.diff
```

Example engine section:

```
"engine": {"exp": "ple_service=unix:/run/service-ple/proxy.sock,ple_service_lib=/usr/local/lib/libserviceple.so,ple_file=/srv/ple/qwen4-35b-a3b-ple-bf16.safetensors", ...}
```

At load the log prints the source; at the end of a run, `ple service-ple: N rows from the service, M from the pack (last resort), K failures`.
`service-ple off: REASON; the pack's own table is used` means the service was not reachable at load.

Tested: Qwen4-35B-A3B and ThinkingCap-Qwen4-35B-A3B packs (NVFP4, EXL3 converted), RTX PRO 5000 / RTX PRO 6000 / A40, 524,288 and
1,048,576 tokens per session, 8 sessions, with a proxy in front of a central server.
