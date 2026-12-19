// real.h over the arm64 library itself, in a static bionic program: no linker, so it maps and relocates the .so here.
// imports.inc (real.sh) lists the library's imports, answered by this program's own bionic. No thread_local variables.
#include "real.h"

#include <elf.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <map>
#include <string>

extern "C" {
int __android_log_print(int, const char *, const char *, ...) { return 1; }
int __android_log_write(int, const char *, const char *) { return 1; }
// A static program has no dynamic linker.
void *dlopen(const char *, int) { return nullptr; }
void *dlsym(void *, const char *) { return nullptr; }
int dlclose(void *) { return -1; }
char *dlerror() { return (char *) "no dynamic linker"; }
}
#define IMPORT(n, name) extern "C" char import_##n[] __asm__(name);
#include "imports.inc"
#undef IMPORT
static const struct { const char *name; void *at; } imports[] = {
#define IMPORT(n, name) {name, import_##n},
#include "imports.inc"
};
static std::map<std::string, uint64_t> symbols;

static void fail(const char *what, const char *which) {
  fprintf(stderr, "real_arm64: %s %s\n", what, which);
  exit(1);
}
void real_load(const char *path) {
  int fd = open(path, O_RDONLY);
  struct stat st;
  if (fd < 0 || fstat(fd, &st)) fail("cannot open", path);
  auto *f = (const uint8_t *) mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (f == MAP_FAILED) fail("cannot map", path);
  auto *eh = (const Elf64_Ehdr *) f;
  auto *ph = (const Elf64_Phdr *) (f + eh->e_phoff);
  uint64_t span = 0, dyn = 0;
  for (int i = 0; i < eh->e_phnum; i++) {
    if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr + ph[i].p_memsz > span) span = ph[i].p_vaddr + ph[i].p_memsz;
    if (ph[i].p_type == PT_DYNAMIC) dyn = ph[i].p_vaddr;
    if (ph[i].p_type == PT_TLS) fail("thread_local variables in", path);
  }
  auto *base = (uint8_t *) mmap(nullptr, span, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (base == MAP_FAILED) fail("no memory for", path);
  for (int i = 0; i < eh->e_phnum; i++)
    if (ph[i].p_type == PT_LOAD) memcpy(base + ph[i].p_vaddr, f + ph[i].p_offset, ph[i].p_filesz);
  std::map<int64_t, uint64_t> tag;
  for (auto *d = (Elf64_Dyn *) (base + dyn); d->d_tag != DT_NULL; d++) tag[d->d_tag] = d->d_un.d_val;
  if (tag.count(DT_INIT) || tag.count(35)) fail("DT_INIT or DT_RELR in", path);
  auto *sym = (const Elf64_Sym *) (base + tag[DT_SYMTAB]);
  auto *str = (const char *) (base + tag[DT_STRTAB]);
  std::map<std::string, void *> host;
  for (auto &i : imports) host[i.name] = i.at;
  for (int pass = 0; pass < 2; pass++) {
    auto *r = (const Elf64_Rela *) (base + tag[pass ? DT_JMPREL : DT_RELA]);
    for (uint64_t n = tag[pass ? DT_PLTRELSZ : DT_RELASZ] / sizeof *r; n--; r++) {
      auto *where = (uint64_t *) (base + r->r_offset);
      uint32_t type = ELF64_R_TYPE(r->r_info);
      if (type == R_AARCH64_RELATIVE) {
        *where = P(base) + r->r_addend;
        continue;
      }
      if (type != R_AARCH64_JUMP_SLOT && type != R_AARCH64_GLOB_DAT && type != R_AARCH64_ABS64) fail("a relocation of another type in", path);
      auto &s = sym[ELF64_R_SYM(r->r_info)];
      auto h = host.find(str + s.st_name);
      if (s.st_shndx) *where = P(base) + s.st_value + r->r_addend;
      else if (h != host.end()) *where = P(h->second) + r->r_addend;
      else if (ELF64_ST_BIND(s.st_info) == STB_WEAK) *where = 0;
      else fail("no import", str + s.st_name);
    }
  }
  __builtin___clear_cache((char *) base, (char *) base + span);
  if (!tag.count(DT_HASH)) fail("no DT_HASH in", path);  // the only table that tells how many symbols there are
  for (auto *s = sym + 1, *end = sym + ((const uint32_t *) (base + tag[DT_HASH]))[1]; s < end; s++)
    if (s->st_shndx && s->st_name) symbols[str + s->st_name] = P(base) + s->st_value;
  auto *init = (void (**)(int, char **, char **)) (base + tag[DT_INIT_ARRAY]);
  for (uint64_t n = tag[DT_INIT_ARRAYSZ] / 8; n--; init++)
    if (*init) (*init)(0, nullptr, environ);
}
uint64_t real_call(const char *name, std::initializer_list<uint64_t> x, std::initializer_list<double> v, double *d) {
  auto it = symbols.find(name);
  if (it == symbols.end()) printf("no %s\n", name), fflush(stdout), real_exit(1);
  uint64_t a[8] = {};
  double b[8] = {};
  memcpy(a, x.begin(), 8 * x.size());
  memcpy(b, v.begin(), 8 * v.size());
  register uint64_t x0 __asm__("x0") = a[0], x1 __asm__("x1") = a[1], x2 __asm__("x2") = a[2], x3 __asm__("x3") = a[3],
                    x4 __asm__("x4") = a[4], x5 __asm__("x5") = a[5], x6 __asm__("x6") = a[6], x7 __asm__("x7") = a[7];
  register double d0 __asm__("d0") = b[0], d1 __asm__("d1") = b[1];
  register uint64_t f __asm__("x16") = it->second;
  __asm__ volatile("blr x16" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7), "+w"(d0), "+w"(d1), "+r"(f)
                   : : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x17", "x30", "cc", "memory", "v2", "v3", "v4", "v5", "v6",
                     "v7", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31");
  if (d) *d = d0;
  return x0;
}
void real_exit(int code) { _Exit(code); }
