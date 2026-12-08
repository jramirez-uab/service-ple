# vllm-service-ple (deprecated)

Renamed to **`service-ple-connector-vllm`**, installed through the connector core. This package only depends on it, so existing installs
keep working:

```bash
pip install "service-ple-connector[vllm]"
```

`import vllm_service_ple` still works for one more version and warns. The vLLM configuration does not change
(`--additional-config '{"service_ple": "..."}'`).
