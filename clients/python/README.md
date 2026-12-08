# service-ple-connector

**Experimental, early stage.** Engine-independent core of the [service-ple](https://github.com/jramirez-uab/service-ple) connectors:
the client library `libserviceple.so` (C ABI), its header `serviceple.h` and a small ctypes loader. Each inference engine gets a thin
adapter package that depends on this one, installed as an extra:

```
pip install "service-ple-connector[vllm]"     # core + vLLM adapter (service-ple-connector-vllm)
pip install service-ple-connector             # core only (C/C++ engines, or your own adapter)
```

| Extra | Adapter | Engine |
|---|---|---|
| `vllm` | `service-ple-connector-vllm` | vLLM general plugin |

Engines written in C or C++ link the library directly:

```python
import service_ple_connector as c
c.library_path()   # .../service_ple_connector/libserviceple.so  (SERVICE_PLE_LIB overrides it)
c.include_dir()    # .../service_ple_connector/include            (serviceple.h)
c.load()           # the library through ctypes, with the C ABI types set
c.Connection("unix:/run/service-ple/proxy.sock;SERVER_HOST:18460")   # rows, row_bytes, fingerprint
```

The proxy and the server are system services, not part of this package (`pip install service-ple` or the repository's
`deploy/install.sh`). Every package of the project shares one version; adapters pin the core exactly.
