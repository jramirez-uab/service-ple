"""service-ple-connector-vllm: the Qwen3.8 / Swift Flash-Next PLE table served by service-ple instead of being pinned in host RAM.

A vLLM general plugin (entry point `vllm.general_plugins`). Inert unless the server is started with
`--additional-config '{"service_ple": "unix:/run/service-ple/proxy.sock;HOST:18460"}'` (local proxy first, then the server).
The network code is the C++ library libserviceple.so, from the core package service-ple-connector (or SERVICE_PLE_LIB).
"""


def register():
    from .service_ple import patch
    patch()
