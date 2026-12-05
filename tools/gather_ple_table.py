#!/usr/bin/env python3
"""Gather the PLE / n-gram embedding table of this checkpoint into one safetensors file for service-ple.

Qwen4 keeps its n-gram table (128 shards, `...ngram_embedding.shard_N.weight`, BF16) inside the model files
`model-ple-*.safetensors`. service-ple's server and agent read the table from ONE safetensors file. This script copies the
shard tensors byte for byte into that file: no torch, no conversion, and it streams, so it needs no RAM beyond a buffer.

usage: python3 gather_ple_table.py MODEL_DIR OUT.safetensors
"""
import json
import os
import struct
import sys


def header(path):
    with open(path, "rb") as f:
        n = struct.unpack("<Q", f.read(8))[0]
        return json.loads(f.read(n)), 8 + n


def main(model_dir, out):
    with open(os.path.join(model_dir, "model.safetensors.index.json")) as f:
        weight_map = json.load(f)["weight_map"]
    keys = sorted((k for k in weight_map if ".ngram_embedding.shard_" in k and k.endswith(".weight")),
                  key=lambda k: int(k.rsplit(".shard_", 1)[1].split(".")[0]))
    if not keys:
        sys.exit("no `.ngram_embedding.shard_N.weight` tensors in the index")
    plan, meta, offset = [], {}, 0
    headers = {}
    for k in keys:
        fname = weight_map[k]
        if fname not in headers:
            headers[fname] = header(os.path.join(model_dir, fname))
        h, base = headers[fname]
        t = h[k]
        start, end = t["data_offsets"]
        meta[k] = {"dtype": t["dtype"], "shape": t["shape"], "data_offsets": [offset, offset + end - start]}
        plan.append((fname, base + start, end - start))
        offset += end - start
    dtypes = {m["dtype"] for m in meta.values()}
    if len(dtypes) != 1:
        sys.exit(f"mixed shard dtypes: {sorted(dtypes)}")
    blob = json.dumps(meta, separators=(",", ":")).encode()
    blob += b" " * (-len(blob) % 8)
    tmp = out + ".partial"
    with open(tmp, "wb") as w:
        w.write(struct.pack("<Q", len(blob)))
        w.write(blob)
        for fname, pos, size in plan:
            with open(os.path.join(model_dir, fname), "rb") as r:
                r.seek(pos)
                while size:
                    chunk = r.read(min(size, 64 << 20))
                    if not chunk:
                        sys.exit(f"{fname}: file shorter than its header says")
                    w.write(chunk)
                    size -= len(chunk)
    os.replace(tmp, out)
    print(f"{out}: {len(keys)} shards, {dtypes.pop()}, {offset / 1e9:.2f} GB")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
