#!/bin/bash
# Every package of the repository has the version of clients/python/pyproject.toml, and the packages pin each other at exactly that version.
set -eu
cd "$(dirname "$0")/.."
v=$(sed -n 's/^version = "\(.*\)"/\1/p' clients/python/pyproject.toml)
fail=0
check() { grep -qF -- "$2" "$1" || { echo "versions: $1 lacks $2" >&2; fail=1; }; }
check clients/vllm/pyproject.toml "version = \"$v\""
check clients/vllm/pyproject.toml "\"service-ple-connector==$v\""
check clients/python/pyproject.toml "\"service-ple-connector-vllm==$v\""
check pyproject.toml "\"service-ple-connector-vllm==$v\""
check packaging/vllm-service-ple/pyproject.toml "version = \"$v\""
check packaging/vllm-service-ple/pyproject.toml "\"service-ple-connector[vllm]==$v\""
[ $fail = 0 ] && echo "versions: OK ($v)" || exit 1
