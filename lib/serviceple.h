/* libserviceple: C ABI of the service-ple client (proxy or server connection). Shipped in the service-ple-connector package
 * (service_ple_connector/include) for engines written in C or C++; Python engines load it with ctypes (service_ple_connector.load()). */
#ifndef SERVICEPLE_H
#define SERVICEPLE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* "dest[;dest...]", each "unix:/path" (local proxy) or "host:port" (server), tried in that order, plus at most one "file:/path" (local
 * copy of the table, read by the caller itself as the last resort) → handle, or NULL with the reason in err */
void* sple_abrir(const char* direccion, char* err, int errlen);
/* Do not close while work queued with sple_encolar, or CUDA graphs that captured it, still use the handle. */
void sple_cerrar(void* h);
/* Table geometry: rows, bytes per row, global scale (bf16 bits) and table fingerprint. */
int sple_info(void* h, uint64_t* filas, uint32_t* bytes_fila, uint16_t* escala_bf16, uint64_t* huella);
/* ids[n] (global row ids) → out[n × bytes_fila]; zeros outside [lo, hi) or the table. 0 = ok, -1 = error in err. Retries once. */
int sple_filas(void* h, const int64_t* ids, uint64_t n, int64_t lo, int64_t hi, uint8_t* out, char* err, int errlen);
/* Same as sple_filas, queued on a CUDA stream (cudaStream_t / CUstream); ids and out must be pinned memory alive until the GPU gets
 * there. persistente=1 while the stream captures a graph. Errors write zeros and are reported by sple_errores. */
int sple_encolar(void* h, void* stream, const int64_t* ids, uint64_t n, int64_t lo, int64_t hi, uint8_t* out, int persistente,
                 char* err, int errlen);
/* Number of failed queued requests since start; the last reason in err. */
uint64_t sple_errores(char* err, int errlen);

#ifdef __cplusplus
}
#endif
#endif
