// service-ple fase 2: caché de filas en memoria compartida (/dev/shm/service-ple-<huella>), común a todos los motores de una máquina.
// Asociativa por conjuntos (VIAS huecos por conjunto); expulsión CLOCK (bit de uso que ponen los lectores); un escritor (el proxy) y
// muchos lectores (los motores) sin cerrojos: cada hueco lleva un contador de versión (seqlock). Una fila nunca cambia de valor (tabla de
// solo lectura), así que no hay problema de coherencia: como mucho, un lector ve el hueco a medio escribir y lo trata como fallo.
#pragma once
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>

#include "formato.hpp"

namespace sple {

// "SPLECHE2": huecos de tamaño según el ancho de fila (SPLECHE1 los tenía fijos de 160 B; un cliente antiguo no abre esta caché)
inline constexpr uint64_t MAGIA_CACHE = 0x32454843454c5053ull;
inline constexpr uint32_t VIAS = 8;
inline constexpr uint32_t MAX_BYTES_FILA = 1u << 16;  // Flash-Next: 160 B (FP8); Qwen4: 4 KB (BF16 × 2048)

struct alignas(64) CabeceraCache {
  alignas(8) uint64_t magia;  // se accede con std::atomic_ref: la escribe el proxy al final, la leen los motores
  uint64_t huella;      // tabla a la que pertenecen las filas
  uint64_t conjuntos;   // potencia de 2
  uint32_t bytes_fila;
  uint32_t vias;
  std::atomic<uint64_t> aciertos, fallos, insertadas;  // contadores (los suman los clientes y el proxy)
};

// Hueco = esta cabecera + la fila (bytes_fila redondeado a 16). Conjunto = VIAS huecos + 64 B con la manecilla de CLOCK.
// Con filas de 160 B queda igual que SPLECHE1 (huecos de 176 B, conjuntos de 1.472 B).
struct Hueco {
  std::atomic<uint32_t> version;  // impar = escribiéndose
  std::atomic<uint8_t> uso;       // bit de uso para CLOCK
  uint8_t relleno[3];
  alignas(8) uint64_t id;         // id + 1 (0 = vacío); se accede con std::atomic_ref
  uint8_t* fila() { return reinterpret_cast<uint8_t*>(this) + sizeof(Hueco); }
};
static_assert(sizeof(Hueco) == 16);
inline constexpr size_t COLA_CONJUNTO = 64;  // manecilla (uint32 atómico) + relleno hasta la línea de caché

inline size_t bytes_hueco(uint32_t bytes_fila) { return sizeof(Hueco) + ((static_cast<size_t>(bytes_fila) + 15) & ~size_t{15}); }
inline size_t bytes_conjunto(uint32_t bytes_fila) { return VIAS * bytes_hueco(bytes_fila) + COLA_CONJUNTO; }

// SERVICE_PLE_DIR_CACHE: otro directorio (p. ej. para medir con un proxy aparte sin tocar la caché del proxy de la máquina); por defecto /dev/shm
inline std::string ruta_cache(uint64_t huella) {
  const char* d = std::getenv("SERVICE_PLE_DIR_CACHE");
  return formato("{}/service-ple-{:016x}", d && *d ? d : "/dev/shm", huella);
}

class Cache {
 public:
  // crear (proxy): conjuntos = filas / VIAS redondeado a potencia de 2
  static Cache crear(uint64_t huella, uint32_t bytes_fila, uint64_t filas) {
    if (bytes_fila == 0 || bytes_fila > MAX_BYTES_FILA) throw std::runtime_error("filas demasiado anchas para la caché");
    if (filas > (uint64_t{1} << 36)) throw std::runtime_error("caché demasiado grande");  // y el bucle de abajo no puede desbordar
    uint64_t c = 1;
    while (c * VIAS < filas) c <<= 1;
    std::string ruta = ruta_cache(huella);
    // un solo proxy por caché: un segundo la sustituiría (otro --filas; los motores se irían a una caché sin escritor) o escribiría a la
    // vez que el primero (mismo tamaño; el seqlock admite un solo escritor). El cerrojo dura lo que el proxy (lo suelta el núcleo al morir)
    int cerrojo = ::open((ruta + ".cerrojo").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0660);
    if (cerrojo < 0) throw std::runtime_error("no se puede crear " + ruta + ".cerrojo");
    if (::flock(cerrojo, LOCK_EX | LOCK_NB) != 0) {
      const int e = errno;
      ::close(cerrojo);
      throw std::runtime_error(e == EWOULDBLOCK ? "otro proxy usa ya la caché de esta tabla en esta máquina (" + ruta + ")" : "flock " + ruta + ".cerrojo");
    }
    struct Guarda { int& fd; ~Guarda() { if (fd >= 0) ::close(fd); } } guarda{cerrojo};  // si algo de abajo lanza, se suelta
    size_t tam = sizeof(CabeceraCache) + c * bytes_conjunto(bytes_fila);
    // de otro tamaño (otro --filas): fichero nuevo, nunca ftruncate del que tienen mapeado los motores (con uno más pequeño, SIGBUS);
    // los motores siguen con el antiguo, que sigue siendo correcto (filas que no cambian), hasta que ven el nuevo (vigente())
    int fd = ::open(ruta.c_str(), O_RDWR | O_CLOEXEC);
    bool reutilizar = false;
    if (fd >= 0) {
      struct stat st{};
      reutilizar = ::fstat(fd, &st) == 0 && static_cast<size_t>(st.st_size) == tam;
      if (!reutilizar) { ::close(fd); ::unlink(ruta.c_str()); fd = -1; }
    }
    if (fd < 0) {
      fd = ::open(ruta.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0660);
      if (fd < 0) throw std::runtime_error("no se puede crear " + ruta);
      if (::ftruncate(fd, static_cast<off_t>(tam)) != 0) { ::close(fd); throw std::runtime_error("ftruncate " + ruta); }
    }
    Cache k(fd, tam);
    k.geometria(c, bytes_fila);
    auto* cab = k.cab_;
    if (!reutilizar || std::atomic_ref<uint64_t>(cab->magia).load(std::memory_order_acquire) != MAGIA_CACHE || cab->huella != huella || cab->conjuntos != c || cab->bytes_fila != bytes_fila) {
      std::memset(static_cast<void*>(k.base_), 0, tam);  // nueva (o de otra tabla/tamaño): vacía
      cab->huella = huella; cab->conjuntos = c; cab->bytes_fila = bytes_fila; cab->vias = VIAS;
      std::atomic_ref<uint64_t>(cab->magia).store(MAGIA_CACHE, std::memory_order_release);  // la última: un motor no ve una cabecera a medias
      k.reutilizada_ = false;
    } else {
      // un proxy anterior que murió a medio escribir deja huecos con versión impar: los lectores los saltarían siempre y el escritor,
      // al reutilizarlos, pondría la versión en par mientras escribe. Se vacían (aquí no hay otro escritor).
      for (uint64_t i = 0; i < c; ++i)
        for (uint32_t w = 0; w < VIAS; ++w) {
          Hueco& h = k.hueco(i, w);
          if (uint32_t v = h.version.load(std::memory_order_relaxed); v & 1u) {
            std::atomic_ref<uint64_t>(h.id).store(0, std::memory_order_relaxed);
            h.version.store(v + 1, std::memory_order_release);
          }
        }
      k.reutilizada_ = true;
    }
    k.huella_ = huella;
    k.cerrojo_ = cerrojo; cerrojo = -1;
    return k;
  }

  // abrir (motor): nullptr-equivalente si no existe o no es de esta tabla
  static bool abrir(uint64_t huella, Cache& out) {
    std::string ruta = ruta_cache(huella);
    int fd = ::open(ruta.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || static_cast<size_t>(st.st_size) < sizeof(CabeceraCache)) { ::close(fd); return false; }
    Cache k(fd, static_cast<size_t>(st.st_size));
    // la cabecera viene de un fichero de /dev/shm: se valida todo lo que luego da tamaños o índices
    const auto& cab = *k.cab_;
    const uint64_t c = cab.conjuntos;
    const uint32_t bf = cab.bytes_fila;
    if (std::atomic_ref<uint64_t>(k.cab_->magia).load(std::memory_order_acquire) != MAGIA_CACHE || cab.huella != huella || cab.vias != VIAS || bf == 0 || bf > MAX_BYTES_FILA ||
        c == 0 || (c & (c - 1)) != 0 || c > (static_cast<size_t>(st.st_size) - sizeof(CabeceraCache)) / bytes_conjunto(bf) ||
        sizeof(CabeceraCache) + c * bytes_conjunto(bf) != static_cast<size_t>(st.st_size)) return false;
    // copia propia de la geometría: lo que haya después en la cabecera compartida no puede llevar a este proceso fuera de su mmap
    k.geometria(c, bf); k.huella_ = huella;
    out = std::move(k);
    return true;
  }

  Cache() = default;
  Cache(Cache&& o) noexcept { *this = std::move(o); }
  Cache& operator=(Cache&& o) noexcept {
    if (this != &o) {
      cerrar();
      base_ = o.base_; tam_ = o.tam_; cab_ = o.cab_; conj_ = o.conj_; reutilizada_ = o.reutilizada_;
      conjuntos_ = o.conjuntos_; bf_ = o.bf_; sh_ = o.sh_; sc_ = o.sc_; huella_ = o.huella_; ino_ = o.ino_; cerrojo_ = o.cerrojo_;
      o.base_ = nullptr; o.cerrojo_ = -1;
    }
    return *this;
  }
  ~Cache() { cerrar(); }
  explicit operator bool() const { return base_ != nullptr; }
  bool reutilizada() const { return reutilizada_; }
  uint64_t capacidad() const { return conjuntos_ * VIAS; }
  uint32_t bytes_fila() const { return bf_; }
  // el fichero de /dev/shm sigue siendo este (el proxy no lo ha sustituido por otro de distinto tamaño)
  bool vigente() const {
    struct stat st{};
    return ::stat(ruta_cache(huella_).c_str(), &st) == 0 && st.st_ino == ino_;
  }
  CabeceraCache& cabecera() { return *cab_; }

  // lector: copia la fila si está; marca el bit de uso
  bool leer(uint64_t id, uint8_t* dst) const {
    const uint64_t c = conjunto(id);
    const uint32_t bf = bf_;
    for (uint32_t w = 0; w < VIAS; ++w) {
      Hueco& h = hueco(c, w);
      uint32_t v1 = h.version.load(std::memory_order_acquire);
      if (v1 & 1u) continue;
      if (id_de(h) != id + 1) continue;
      std::memcpy(dst, h.fila(), bf);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (h.version.load(std::memory_order_relaxed) != v1 || id_de(h) != id + 1) return false;  // a medio cambiar: fallo
      h.uso.store(1, std::memory_order_relaxed);
      return true;
    }
    return false;
  }

  // escritor (un solo hilo a la vez): inserta o refresca; expulsa con CLOCK
  void escribir(uint64_t id, const uint8_t* src) {
    const uint64_t c = conjunto(id);
    for (uint32_t w = 0; w < VIAS; ++w)
      if (Hueco& h = hueco(c, w); id_de(h) == id + 1) { h.uso.store(1, std::memory_order_relaxed); return; }
    Hueco* v = nullptr;
    for (uint32_t w = 0; w < VIAS && !v; ++w) if (Hueco& h = hueco(c, w); id_de(h) == 0) v = &h;
    std::atomic<uint32_t>& mano = mano_de(c);
    while (!v) {
      uint32_t m = mano.load(std::memory_order_relaxed);
      Hueco& h = hueco(c, m % VIAS);
      mano.store(m + 1, std::memory_order_relaxed);
      if (h.uso.exchange(0, std::memory_order_relaxed) == 0) v = &h;
    }
    uint32_t ver = v->version.load(std::memory_order_relaxed);
    v->version.store(ver + 1, std::memory_order_relaxed);  // impar: escribiéndose
    std::atomic_thread_fence(std::memory_order_release);
    std::atomic_ref<uint64_t>(v->id).store(id + 1, std::memory_order_relaxed);
    std::memcpy(v->fila(), src, bf_);
    v->uso.store(1, std::memory_order_relaxed);
    v->version.store(ver + 2, std::memory_order_release);
    cab_->insertadas.fetch_add(1, std::memory_order_relaxed);
  }

  // hueco w del conjunto c (también para las pruebas)
  Hueco& hueco(uint64_t c, uint32_t w) const { return *reinterpret_cast<Hueco*>(conj_ + c * sc_ + w * sh_); }

 private:
  Cache(int fd, size_t tam) : tam_(tam) {
    struct stat st{};
    if (::fstat(fd, &st) == 0) ino_ = st.st_ino;
    // MAP_POPULATE: map every page up front. Without it each first touch of a slot is a minor fault (~6 us on shmem), which
    // doubled the proxy's cost for misses (120 new rows: 1.46 ms vs 0.74 ms) and also hit engines reading the cache.
    // Costs ~1.3 s at open for a 4.7 GB cache and commits its RAM at start instead of lazily.
    void* p = ::mmap(nullptr, tam, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, 0);
    ::close(fd);
    if (p == MAP_FAILED) throw std::runtime_error("mmap de la caché");
    base_ = static_cast<uint8_t*>(p);
    cab_ = reinterpret_cast<CabeceraCache*>(base_);
    conj_ = base_ + sizeof(CabeceraCache);
  }
  void geometria(uint64_t conjuntos, uint32_t bytes_fila) {
    conjuntos_ = conjuntos; bf_ = bytes_fila; sh_ = bytes_hueco(bytes_fila); sc_ = bytes_conjunto(bytes_fila);
  }
  std::atomic<uint32_t>& mano_de(uint64_t c) const { return *reinterpret_cast<std::atomic<uint32_t>*>(conj_ + c * sc_ + VIAS * sh_); }
  // id lo escribe el proxy mientras los motores lo leen: atómico (relajado; el orden lo da la versión)
  static uint64_t id_de(Hueco& h) { return std::atomic_ref<uint64_t>(h.id).load(std::memory_order_relaxed); }
  void cerrar() { if (base_) ::munmap(base_, tam_); base_ = nullptr; if (cerrojo_ >= 0) ::close(cerrojo_); cerrojo_ = -1; }
  uint64_t conjunto(uint64_t id) const { return (id * 0x9E3779B97F4A7C15ull >> 20) & (conjuntos_ - 1); }

  uint8_t* base_ = nullptr;
  size_t tam_ = 0;
  CabeceraCache* cab_ = nullptr;
  uint8_t* conj_ = nullptr;
  bool reutilizada_ = false;
  uint64_t conjuntos_ = 0, huella_ = 0;
  size_t sh_ = 0, sc_ = 0;  // bytes de un hueco y de un conjunto
  uint32_t bf_ = 0;
  ino_t ino_ = 0;
  int cerrojo_ = -1;  // solo en la del proxy (crear)
};

}  // namespace sple
