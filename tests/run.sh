#!/bin/bash
# Local test: synthetic table, server and proxy (ideally built with -DSPLE_SANITIZE=ON); byte-exact rows through the server, through the proxy
# (with evictions), the fallback to the server when the proxy is down, and the proxy alone on the local file.
set -eu
B=${1:-build}; T=$(mktemp -d); trap 'kill $(jobs -p) 2>/dev/null; rm -rf $T; rm -f /dev/shm/service-ple-4bd43c9068f6c2f5*' EXIT
python3 "$(dirname "$0")/sintetica.py" $T/t.safetensors
$B/service-ple-server --fichero $T/t.safetensors --puerto 18499 > $T/s.log 2>&1 & sleep 1
P="$B/service-ple-test-prueba --fichero $T/t.safetensors --comprobar 8000"
$P --servidor 127.0.0.1:18499 | tail -1
$B/service-ple-proxy --servidor 127.0.0.1:18499 --socket $T/a.sock --filas 1024 > $T/a.log 2>&1 & A=$!; sleep 2
$P --servidor "unix:$T/a.sock;127.0.0.1:18499" | tail -1
kill $A; wait $A 2>/dev/null || true
$P --servidor "unix:$T/a.sock;127.0.0.1:18499" | tail -1
$B/service-ple-proxy --socket $T/b.sock --filas 1024 --fichero $T/t.safetensors > $T/b.log 2>&1 & AB=$!; sleep 2
$P --servidor "unix:$T/b.sock" | tail -1
# the proxy alone under load (16 connections, random rows, cache of 1024): rows still byte-exact and no request fails
$B/service-ple-carga "unix:$T/b.sock" 16 256 4 > $T/carga.out 2>&1 & L=$!
v=$($P --servidor "unix:$T/b.sock" | tail -1); wait $L || true
[ "$v" = "RESULTADO: OK" ] && grep -q "errores 0$" $T/carga.out && echo "RESULTADO: OK" || echo "RESULTADO: FALLO (proxy solo con carga: $v; $(cat $T/carga.out))"
# a local proxy that takes longer than the server wait (2 s; here stopped for 3 s mid-load) is waited for: no request fails or goes with zeros
SERVICE_PLE_DEGRADAR=0 $B/service-ple-carga "unix:$T/b.sock" 1 256 6 > $T/lento.out 2>&1 & L=$!
sleep 2; kill -STOP $AB; sleep 3; kill -CONT $AB; wait $L || true
grep -q "errores 0$" $T/lento.out && echo "RESULTADO: OK" || echo "RESULTADO: FALLO (proxy lento: $(cat $T/lento.out))"
# one proxy per cache: a second proxy on the same table (other --filas) must refuse to start and leave the first one's cache alone
r=0; timeout 10 $B/service-ple-proxy --socket $T/b2.sock --filas 4096 --fichero $T/t.safetensors > $T/b2.log 2>&1 || r=$?
v=$($P --servidor "unix:$T/b.sock" | tail -1)
[ $r != 0 ] && [ $r != 124 ] && grep -q "otro proxy" $T/b2.log && [ "$v" = "RESULTADO: OK" ] && kill -0 $AB && echo "RESULTADO: OK" || echo "RESULTADO: FALLO (segundo proxy: salida $r, $(tail -1 $T/b2.log))"
kill $AB; wait $AB 2>/dev/null || true
# the engine starts before the proxy (falls back to the server) and must move to the proxy when it appears (about 35 s)
$B/service-ple-test-preferido "unix:$T/c.sock;127.0.0.1:18499" 36 > $T/p.out 2>&1 & Q=$!; sleep 2
$B/service-ple-proxy --servidor 127.0.0.1:18499 --socket $T/c.sock --filas 1024 > $T/c.log 2>&1 & C=$!
wait $Q || true; tail -1 $T/p.out; kill $C; wait $C 2>/dev/null || true
$B/service-ple-test-robustez $T | tail -1
# no threads left (RLIMIT_NPROC soft limit 1): the server and the proxy refuse that connection and keep running
$B/service-ple-proxy --socket $T/d.sock --filas 1024 --fichero $T/t.safetensors > $T/d.log 2>&1 & D=$!
$B/service-ple-server --fichero $T/t.safetensors --puerto 18498 > $T/s2.log 2>&1 & S2=$!; sleep 2
H=$(ulimit -Hu); prlimit --pid $D --nproc=1:$H; prlimit --pid $S2 --nproc=1:$H
$P --servidor "unix:$T/d.sock" >/dev/null 2>&1 || true; $P --servidor 127.0.0.1:18498 >/dev/null 2>&1 || true
prlimit --pid $D --nproc=$H:$H; prlimit --pid $S2 --nproc=$H:$H
v=$($P --servidor "unix:$T/d.sock;127.0.0.1:18498" | tail -1); w=$($P --servidor 127.0.0.1:18498 | tail -1)
[ "$v" = "RESULTADO: OK" ] && [ "$w" = "RESULTADO: OK" ] && kill -0 $D $S2 && echo "RESULTADO: OK" || echo "RESULTADO: FALLO (sin hilos: proxy o servidor caído)"
kill $D $S2; wait $D $S2 2>/dev/null || true
# a bad numeric option is a usage error (exit 2), not an abort
r=0; $B/service-ple-server --fichero $T/t.safetensors --puerto abc 2>/dev/null || r=$?; a=0; $B/service-ple-proxy --socket $T/x.sock --filas abc 2>/dev/null || a=$?
[ $r = 2 ] && [ $a = 2 ] && echo "RESULTADO: OK" || echo "RESULTADO: FALLO (opciones: servidor $r, proxy $a)"
# proxy with server and local file: the server dies mid-load; requests below the disk threshold are served from the file at once, so
# no request fails or goes with zeros (before: about ten requests got an error and the engine ran those steps with zero rows)
$B/service-ple-server --fichero $T/t.safetensors --puerto 18497 > $T/s3.log 2>&1 & S3=$!; sleep 1
$B/service-ple-proxy --servidor 127.0.0.1:18497 --socket $T/e.sock --filas 1024 --fichero $T/t.safetensors > $T/e.log 2>&1 & E=$!; sleep 2
SERVICE_PLE_DEGRADAR=0 $B/service-ple-carga "unix:$T/e.sock" 1 256 6 > $T/corte.out 2>&1 & L=$!
sleep 2; kill $S3; wait $S3 2>/dev/null || true; wait $L || true
v=$($P --servidor "unix:$T/e.sock" | tail -1)
grep -q "errores 0$" $T/corte.out && [ "$v" = "RESULTADO: OK" ] && echo "RESULTADO: OK" || echo "RESULTADO: FALLO (servidor caído con disco: $v; $(tail -1 $T/corte.out))"
kill $E; wait $E 2>/dev/null || true
# "file:" destination (the engine reads its local copy itself): file only; proxy and server down from the start; the proxy dies mid-load
# (no request fails or goes with zeros); a file of another table is refused and the network is used.
$P --servidor "file:$T/t.safetensors" | tail -1
$P --servidor "unix:$T/nada.sock;127.0.0.1:1;file:$T/t.safetensors" 2>/dev/null | tail -1
$B/service-ple-server --fichero $T/t.safetensors --puerto 18496 > $T/s4.log 2>&1 & S4=$!; sleep 1
$B/service-ple-proxy --servidor 127.0.0.1:18496 --socket $T/f.sock --filas 1024 > $T/f.log 2>&1 & F=$!; sleep 2
SERVICE_PLE_DEGRADAR=0 $B/service-ple-carga "unix:$T/f.sock;file:$T/t.safetensors" 1 256 6 > $T/ff.out 2>&1 & L=$!
sleep 2; kill $F $S4; wait $F $S4 2>/dev/null || true; wait $L || true
grep -q "errores 0$" $T/ff.out && grep -q "fichero local" $T/ff.out && echo "RESULTADO: OK" || echo "RESULTADO: FALLO (file: tras caer proxy y servidor: $(tail -2 $T/ff.out))"
SINTETICA_BYTES_FILA=128 python3 "$(dirname "$0")/sintetica.py" $T/otra.safetensors > /dev/null
$B/service-ple-server --fichero $T/t.safetensors --puerto 18495 > $T/s5.log 2>&1 & S5=$!; sleep 1
v=$($P --servidor "127.0.0.1:18495;file:$T/otra.safetensors" 2>$T/otra.err | tail -1)
[ "$v" = "RESULTADO: OK" ] && grep -q "otra tabla" $T/otra.err && echo "RESULTADO: OK" || echo "RESULTADO: FALLO (file: de otra tabla: $v; $(tail -1 $T/otra.err))"
kill $S5; wait $S5 2>/dev/null || true
