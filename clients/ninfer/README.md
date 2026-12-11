# NInfer (ninfer-3090, Qwen4-35B-A3B): n-gram rows from service-ple

`ninfer-3090-ple.patch` (`git am`) applies to [ninfer-3090](https://github.com/ashalliants/ninfer-3090) at 76f5310. With
`NINFER_PLE_SERVICE` set, the `qwen4_exp` model reads its PLE rows from service-ple as the exact BF16 table (same row ids) instead of the
`.ngram` volume:

```
export NINFER_PLE_SERVICE="unix:/run/service-ple/proxy.sock;HOST:18460"
export SERVICE_PLE_LIB=/usr/local/lib/libserviceple.so      # default: libserviceple.so on the loader's search path
ninfer-serve MODEL.ninfer --ngram-volume MODEL.ngram ...
```

Unset, NInfer behaves as upstream. If the library cannot be loaded or the service cannot be reached, start-up fails with a
`NINFER_PLE_SERVICE: ...` message rather than silently falling back.

Tested on one A40 with ThinkingCap-Qwen4-35B-A3B Q4_K_M (converted from GGUF, text only): rows confirmed from the service, the `.ngram`
volume not read; tools, needles to 241k and 8 concurrent sessions passed.
