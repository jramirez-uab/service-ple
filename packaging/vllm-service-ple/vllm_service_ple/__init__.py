"""Deprecated name of service_ple_connector_vllm (kept for one more version)."""

import warnings

warnings.warn("vllm_service_ple was renamed to service_ple_connector_vllm", DeprecationWarning, stacklevel=2)

from service_ple_connector_vllm import *  # noqa: E402,F401,F403
from service_ple_connector_vllm import register  # noqa: E402,F401
