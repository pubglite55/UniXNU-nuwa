// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// fuxi-sapd.mm — On-device FairPlay SAP (Mescal) signing daemon for fuxi iOS 27.
//
// Runs Apple Music arm64-v8a libstoreapi.so + libCoreFP.so inside a pure arm64
// Unicorn v2.1.1 (strict W^X) sandbox, performs live FairPlay SAP v1 (mode 200)
// handshake against Apple's setup endpoints via NSURLSession, and exposes:
//   GET  /health  -> JSON status
//   POST /sign    -> raw payload bytes -> 200 OK raw FairPlay SAP signature bytes
//
// Compiled as standard arm64 (NOT arm64e) so Unicorn JIT calls do not emit PAC.

#import <Foundation/Foundation.h>
#include <os/log.h>
#include <unicorn/unicorn.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <string>
#include <vector>

#include "fuxi-anisetted-http.h"

static os_log_t g_log = NULL;
static volatile sig_atomic_t g_stop = 0;

static void handle_signal(int /*sig*/) { g_stop = 1; }

static int64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
}

static void set_socket_flags(int fd) {
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    int fl = fcntl(fd, F_GETFD, 0);
    if (fl >= 0) (void)fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
}

// ============================================================================
// ELF64 structures (AArch64)
// ============================================================================
struct Elf64_Ehdr {
    uint8_t  e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
};
struct Elf64_Phdr {
    uint32_t p_type, p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
};
struct Elf64_Shdr {
    uint32_t sh_name, sh_type;
    uint64_t sh_flags, sh_addr, sh_offset, sh_size;
    uint32_t sh_link, sh_info;
    uint64_t sh_addralign, sh_entsize;
};
struct Elf64_Sym {
    uint32_t st_name;
    uint8_t  st_info, st_other;
    uint16_t st_shndx;
    uint64_t st_value, st_size;
};
struct Elf64_Rela {
    uint64_t r_offset, r_info;
    int64_t  r_addend;
};

static constexpr uint32_t PT_LOAD = 1;
static constexpr uint32_t R_AARCH64_ABS64 = 257;
static constexpr uint32_t R_AARCH64_GLOB_DAT = 1025;
static constexpr uint32_t R_AARCH64_JUMP_SLOT = 1026;
static constexpr uint32_t R_AARCH64_RELATIVE = 1027;

// Linux AArch64 struct stat (128 bytes)
struct linux_aarch64_stat {
    uint64_t st_dev;
    uint64_t st_ino;
    uint32_t st_mode;
    uint32_t st_nlink;
    uint32_t st_uid;
    uint32_t st_gid;
    uint64_t st_rdev;
    uint64_t __pad1;
    int64_t  st_size;
    int32_t  st_blksize;
    int32_t  __pad2;
    int64_t  st_blocks;
    int64_t  st_atim_sec, st_atim_nsec;
    int64_t  st_mtim_sec, st_mtim_nsec;
    int64_t  st_ctim_sec, st_ctim_nsec;
    uint32_t __pad3[2];
};

static uint64_t page_align_down(uint64_t x) { return x & ~0xFFFULL; }
static uint64_t page_align_up(uint64_t x) { return (x + 0xFFFULL) & ~0xFFFULL; }

// ============================================================================
// Unicorn ARM64 Guest Runtime with Free-List Heap Allocator
// ============================================================================
static constexpr uint64_t kHeapBase    = 0x30000000ULL;
static constexpr uint64_t kHeapSize    = 0x01000000ULL; // 16 MiB
static constexpr uint64_t kStackBase   = 0x40000000ULL;
static constexpr uint64_t kStackSize   = 0x00200000ULL; // 2 MiB
static constexpr uint64_t kTlsBase     = 0x42000000ULL;
static constexpr uint64_t kTlsSize     = 0x00010000ULL;
static constexpr uint64_t kErrnoAddr   = 0x42001000ULL;
static constexpr uint64_t kStubBase         = 0x50000000ULL;
static constexpr uint64_t kStubSize         = 0x00020000ULL;
static constexpr uint64_t kPthreadOnceTramp = 0x5001F000ULL;
static constexpr uint64_t kPthreadOnceSize  = 36ULL;
static constexpr uint64_t kRetSentinel      = 0x5001FFF0ULL;

struct HeapBlock {
    uint64_t addr;
    size_t   size;
    bool     used;
};

struct LoadedElf {
    std::string name;
    uint64_t base = 0;
    uint64_t size = 0;
    std::map<std::string, uint64_t> exports;
    std::vector<uint64_t> init_funcs;
};

struct GuestEngine {
    uc_engine *uc = nullptr;
    uc_hook stub_hook = 0;
    uc_hook unmapped_hook = 0;
    std::string lib_dir;
    std::string serial = "FUXI24A4460001";

    uint64_t next_elf_base = 0x10000000ULL;
    std::vector<HeapBlock> heap_blocks;
    std::map<std::string, LoadedElf> elfs;
    std::map<uint64_t, std::string> dl_handles;
    uint64_t next_dl_handle = 0x70000001ULL;

    std::vector<std::string> stub_names;
    std::map<std::string, uint64_t> stub_addrs;
    std::map<uint32_t, uint64_t> tls_keys;
    uint32_t next_tls_key = 1;
    bool last_call_completed = false;

    void init_heap() {
        heap_blocks.clear();
        heap_blocks.push_back({kHeapBase, (size_t)kHeapSize, false});
    }

    void reset() {
        if (uc) {
            uc_close(uc);
            uc = nullptr;
        }
        stub_hook = 0;
        unmapped_hook = 0;
        elfs.clear();
        dl_handles.clear();
        stub_names.clear();
        stub_addrs.clear();
        tls_keys.clear();
        next_tls_key = 1;
        last_call_completed = false;
        next_elf_base = 0x10000000ULL;
        next_dl_handle = 0x70000001ULL;
        init_heap();
    }

    uint64_t gmalloc(size_t sz) {
        if (sz == 0) sz = 16;
        sz = (sz + 15ULL) & ~15ULL;
        for (size_t i = 0; i < heap_blocks.size(); ++i) {
            if (!heap_blocks[i].used && heap_blocks[i].size >= sz) {
                uint64_t addr = heap_blocks[i].addr;
                size_t rem = heap_blocks[i].size - sz;
                heap_blocks[i].size = sz;
                heap_blocks[i].used = true;
                if (rem >= 16) {
                    heap_blocks.insert(heap_blocks.begin() + (ptrdiff_t)i + 1, {addr + sz, rem, false});
                }
                return addr;
            }
        }
        return 0;
    }

    uint64_t gcalloc(size_t n, size_t sz) {
        if (n != 0 && sz > SIZE_MAX / n) return 0;
        size_t total = n * sz;
        uint64_t addr = gmalloc(total);
        if (addr && total) {
            std::vector<uint8_t> zeros(total, 0);
            uc_mem_write(uc, addr, zeros.data(), total);
        }
        return addr;
    }

    size_t gsize(uint64_t addr) const {
        for (const auto &b : heap_blocks) {
            if (b.used && b.addr == addr) return b.size;
        }
        return 0;
    }

    void gfree(uint64_t addr) {
        if (!addr) return;
        for (size_t i = 0; i < heap_blocks.size(); ++i) {
            if (heap_blocks[i].addr == addr && heap_blocks[i].used) {
                heap_blocks[i].used = false;
                if (i + 1 < heap_blocks.size() && !heap_blocks[i + 1].used) {
                    heap_blocks[i].size += heap_blocks[i + 1].size;
                    heap_blocks.erase(heap_blocks.begin() + (ptrdiff_t)i + 1);
                }
                if (i > 0 && !heap_blocks[i - 1].used) {
                    heap_blocks[i - 1].size += heap_blocks[i].size;
                    heap_blocks.erase(heap_blocks.begin() + (ptrdiff_t)i);
                }
                return;
            }
        }
    }

    uint64_t grealloc(uint64_t old_addr, size_t new_sz) {
        if (!old_addr) return gmalloc(new_sz);
        if (new_sz == 0) {
            gfree(old_addr);
            return 0;
        }
        size_t old_sz = gsize(old_addr);
        if (old_sz >= new_sz) return old_addr;
        uint64_t fresh = gmalloc(new_sz);
        if (!fresh) return 0;
        if (old_sz > 0) {
            std::vector<uint8_t> tmp(old_sz);
            uc_mem_read(uc, old_addr, tmp.data(), old_sz);
            uc_mem_write(uc, fresh, tmp.data(), old_sz);
        }
        gfree(old_addr);
        return fresh;
    }

    std::string read_cstr(uint64_t addr, size_t maxLen = 4096) {
        if (!addr) return "";
        std::string s;
        char buf[256];
        while (s.size() < maxLen) {
            size_t chunk = std::min(sizeof(buf), maxLen - s.size());
            if (uc_mem_read(uc, addr + s.size(), buf, chunk) != UC_ERR_OK) break;
            for (size_t i = 0; i < chunk; ++i) {
                if (buf[i] == '\0') return s;
                s.push_back(buf[i]);
            }
        }
        return s;
    }

    uint64_t alloc_cstr(const std::string &s) {
        uint64_t addr = gmalloc(s.size() + 1);
        if (addr) uc_mem_write(uc, addr, s.c_str(), s.size() + 1);
        return addr;
    }

    uint64_t get_or_create_stub(const std::string &name) {
        if (name == "pthread_once") return kPthreadOnceTramp;
        auto it = stub_addrs.find(name);
        if (it != stub_addrs.end()) return it->second;
        uint64_t idx = stub_names.size();
        uint64_t addr = kStubBase + idx * 4;
        stub_names.push_back(name);
        stub_addrs[name] = addr;
        uint32_t ret_insn = 0xd65f03c0U;
        uc_mem_write(uc, addr, &ret_insn, 4);
        return addr;
    }

    uint64_t resolve_symbol(const std::string &name) {
        for (auto &kv : elfs) {
            auto it = kv.second.exports.find(name);
            if (it != kv.second.exports.end()) return it->second;
        }
        return get_or_create_stub(name);
    }

    bool load_elf(const std::string &filename, LoadedElf **out = nullptr) {
        auto existing = elfs.find(filename);
        if (existing != elfs.end()) {
            if (out) *out = &existing->second;
            return true;
        }
        std::string full = (filename.find('/') != std::string::npos) ? filename : (lib_dir + "/" + filename);
        FILE *f = fopen(full.c_str(), "rb");
        if (!f) {
            os_log_error(g_log, "fuxi-sapd: failed to open ELF %{public}s errno=%d", full.c_str(), errno);
            return false;
        }
        fseek(f, 0, SEEK_END);
        long fsz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (fsz <= 0) {
            fclose(f);
            return false;
        }
        std::vector<uint8_t> data((size_t)fsz);
        if (fread(data.data(), 1, data.size(), f) != data.size()) {
            fclose(f);
            return false;
        }
        fclose(f);

        if (data.size() < sizeof(Elf64_Ehdr) || memcmp(data.data(), "\x7f""ELF", 4) != 0) return false;
        const auto *eh = (const Elf64_Ehdr *)data.data();

        uint64_t min_va = UINT64_MAX, max_va = 0;
        for (uint16_t i = 0; i < eh->e_phnum; ++i) {
            const auto *ph = (const Elf64_Phdr *)(data.data() + eh->e_phoff + i * eh->e_phentsize);
            if (ph->p_type == PT_LOAD) {
                if (ph->p_vaddr < min_va) min_va = ph->p_vaddr;
                if (ph->p_vaddr + ph->p_memsz > max_va) max_va = ph->p_vaddr + ph->p_memsz;
            }
        }
        uint64_t base = next_elf_base;
        uint64_t map_size = page_align_up(max_va - page_align_down(min_va));
        next_elf_base = page_align_up(base + map_size + 0x01000000ULL);

        uc_err err = uc_mem_map(uc, base, map_size, UC_PROT_ALL);
        if (err != UC_ERR_OK) {
            os_log_error(g_log, "fuxi-sapd: uc_mem_map(%{public}s) failed: %{public}s",
                         filename.c_str(), uc_strerror(err));
            return false;
        }

        for (uint16_t i = 0; i < eh->e_phnum; ++i) {
            const auto *ph = (const Elf64_Phdr *)(data.data() + eh->e_phoff + i * eh->e_phentsize);
            if (ph->p_type == PT_LOAD && ph->p_filesz > 0) {
                uc_mem_write(uc, base + ph->p_vaddr, data.data() + ph->p_offset, ph->p_filesz);
            }
        }

        LoadedElf &elf = elfs[filename];
        elf.name = filename;
        elf.base = base;
        elf.size = map_size;

        const auto *shs = (const Elf64_Shdr *)(data.data() + eh->e_shoff);
        const char *shstr = (const char *)(data.data() + shs[eh->e_shstrndx].sh_offset);
        const Elf64_Shdr *dynsym_sh = nullptr, *dynstr_sh = nullptr;
        std::vector<const Elf64_Shdr *> rela_shs;
        for (uint16_t i = 0; i < eh->e_shnum; ++i) {
            const char *sn = shstr + shs[i].sh_name;
            if (shs[i].sh_type == 11) dynsym_sh = &shs[i];
            else if (!strcmp(sn, ".dynstr")) dynstr_sh = &shs[i];
            else if (shs[i].sh_type == 4) rela_shs.push_back(&shs[i]);
            else if (shs[i].sh_type == 14) {
                for (uint64_t o = 0; o + 8 <= shs[i].sh_size; o += 8) {
                    uint64_t fn = 0;
                    memcpy(&fn, data.data() + shs[i].sh_offset + o, 8);
                    if (fn && fn != UINT64_MAX) elf.init_funcs.push_back(base + fn);
                }
            }
        }

        const auto *syms = dynsym_sh ? (const Elf64_Sym *)(data.data() + dynsym_sh->sh_offset) : nullptr;
        size_t nsyms = dynsym_sh ? (dynsym_sh->sh_size / sizeof(Elf64_Sym)) : 0;
        const char *dynstr = dynstr_sh ? (const char *)(data.data() + dynstr_sh->sh_offset) : "";

        for (size_t i = 0; i < nsyms; ++i) {
            if (syms[i].st_name && syms[i].st_shndx != 0 && syms[i].st_value != 0) {
                elf.exports[dynstr + syms[i].st_name] = base + syms[i].st_value;
            }
        }

        for (const auto *rsh : rela_shs) {
            size_t count = rsh->sh_size / sizeof(Elf64_Rela);
            const auto *relas = (const Elf64_Rela *)(data.data() + rsh->sh_offset);
            for (size_t i = 0; i < count; ++i) {
                uint32_t rtype = (uint32_t)(relas[i].r_info & 0xFFFFFFFFULL);
                uint32_t rsym  = (uint32_t)(relas[i].r_info >> 32);
                uint64_t target_addr = base + relas[i].r_offset;
                uint64_t val = 0;
                if (rtype == R_AARCH64_RELATIVE) {
                    val = base + (uint64_t)relas[i].r_addend;
                } else if (rtype == R_AARCH64_GLOB_DAT || rtype == R_AARCH64_JUMP_SLOT || rtype == R_AARCH64_ABS64) {
                    if (rsym < nsyms) {
                        const char *sname = dynstr + syms[rsym].st_name;
                        if (syms[rsym].st_shndx != 0 && syms[rsym].st_value != 0) {
                            val = base + syms[rsym].st_value + (uint64_t)relas[i].r_addend;
                        } else {
                            val = resolve_symbol(sname) + (uint64_t)relas[i].r_addend;
                        }
                    }
                } else {
                    continue;
                }
                uc_mem_write(uc, target_addr, &val, 8);
            }
        }

        os_log_error(g_log, "fuxi-sapd: loaded %{public}s @ 0x%llx (size=0x%llx, exports=%zu)",
                     filename.c_str(), (unsigned long long)base, (unsigned long long)map_size, elf.exports.size());
        if (out) *out = &elf;
        return true;
    }

    uint64_t call(uint64_t fn, uint64_t a0 = 0, uint64_t a1 = 0, uint64_t a2 = 0,
                  uint64_t a3 = 0, uint64_t a4 = 0, uint64_t a5 = 0, uint64_t a6 = 0,
                  uint64_t a7 = 0) {
        uint64_t sp = kStackBase + kStackSize - 0x4000;
        uint64_t lr = kRetSentinel;
        uc_reg_write(uc, UC_ARM64_REG_SP, &sp);
        uc_reg_write(uc, UC_ARM64_REG_LR, &lr);
        uc_reg_write(uc, UC_ARM64_REG_X0, &a0);
        uc_reg_write(uc, UC_ARM64_REG_X1, &a1);
        uc_reg_write(uc, UC_ARM64_REG_X2, &a2);
        uc_reg_write(uc, UC_ARM64_REG_X3, &a3);
        uc_reg_write(uc, UC_ARM64_REG_X4, &a4);
        uc_reg_write(uc, UC_ARM64_REG_X5, &a5);
        uc_reg_write(uc, UC_ARM64_REG_X6, &a6);
        uc_reg_write(uc, UC_ARM64_REG_X7, &a7);

        /* Bound guest execution while allowing cold translation of libCoreFP.so
         * (bsawCXd translates ~3.2k TBs / ~4.55M block execs under strict W^X on SM8550,
         * which can exceed 5s during boot contention). Unicorn returns UC_ERR_OK even
         * when stopped early by timeout_us/max_insns, so always verify pc == kRetSentinel. */
        last_call_completed = false;
        const uint64_t timeout_us = 30ULL * 1000ULL * 1000ULL;
        const uint64_t max_insns = 1000ULL * 1000ULL * 1000ULL;
        uc_err err = uc_emu_start(uc, fn, kRetSentinel, timeout_us, max_insns);
        uint64_t pc = 0;
        uc_reg_read(uc, UC_ARM64_REG_PC, &pc);
        if (err != UC_ERR_OK) {
            os_log_error(g_log, "fuxi-sapd: uc_emu_start(0x%llx) error=%{public}s pc=0x%llx timeout=%llus insns=%llu",
                         (unsigned long long)fn, uc_strerror(err), (unsigned long long)pc,
                         (unsigned long long)(timeout_us / 1000000ULL), (unsigned long long)max_insns);
            return 0xFFFFFFFFULL;
        }
        if (pc != kRetSentinel) {
            os_log_error(g_log, "fuxi-sapd: uc_emu_start(0x%llx) incomplete pc=0x%llx expected=0x%llx timeout=%llus insns=%llu",
                         (unsigned long long)fn, (unsigned long long)pc, (unsigned long long)kRetSentinel,
                         (unsigned long long)(timeout_us / 1000000ULL), (unsigned long long)max_insns);
            return 0xFFFFFFFFULL;
        }
        last_call_completed = true;
        uint64_t ret = 0;
        uc_reg_read(uc, UC_ARM64_REG_X0, &ret);
        return ret;
    }
};

// ============================================================================
// Linux <-> Darwin helpers & HLE Stub Dispatcher
// ============================================================================
static int translate_linux_oflags(int lf) {
    int df = lf & 3;
    if (lf & 0x0040) df |= O_CREAT;
    if (lf & 0x0080) df |= O_EXCL;
    if (lf & 0x0200) df |= O_TRUNC;
    if (lf & 0x0400) df |= O_APPEND;
    if (lf & 0x0800) df |= O_NONBLOCK;
    if (lf & 0x80000) df |= O_CLOEXEC;
    return df;
}

static void fill_linux_stat(const struct stat &st, linux_aarch64_stat &lst) {
    memset(&lst, 0, sizeof(lst));
    lst.st_dev = (uint64_t)st.st_dev;
    lst.st_ino = (uint64_t)st.st_ino;
    lst.st_mode = (uint32_t)st.st_mode;
    lst.st_nlink = (uint32_t)st.st_nlink;
    lst.st_uid = (uint32_t)st.st_uid;
    lst.st_gid = (uint32_t)st.st_gid;
    lst.st_rdev = (uint64_t)st.st_rdev;
    lst.st_size = (int64_t)st.st_size;
    lst.st_blksize = (int32_t)st.st_blksize;
    lst.st_blocks = (int64_t)st.st_blocks;
    lst.st_atim_sec = st.st_atimespec.tv_sec;
    lst.st_atim_nsec = st.st_atimespec.tv_nsec;
    lst.st_mtim_sec = st.st_mtimespec.tv_sec;
    lst.st_mtim_nsec = st.st_mtimespec.tv_nsec;
    lst.st_ctim_sec = st.st_ctimespec.tv_sec;
    lst.st_ctim_nsec = st.st_ctimespec.tv_nsec;
}

static void set_guest_errno(GuestEngine *eng, int e) {
    int32_t v = e;
    uc_mem_write(eng->uc, kErrnoAddr, &v, 4);
}

static void stub_dispatcher(uc_engine *uc, uint64_t address, uint32_t /*size*/, void *user_data) {
    auto *eng = (GuestEngine *)user_data;
    if (address == kRetSentinel) {
        uc_emu_stop(uc);
        return;
    }
    if (address >= kPthreadOnceTramp && address < kPthreadOnceTramp + kPthreadOnceSize) {
        return;
    }
    uint64_t idx = (address - kStubBase) / 4;
    if (idx >= eng->stub_names.size()) return;
    const std::string &sym = eng->stub_names[idx];

    uint64_t x[8];
    int regs[8] = {UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
                   UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7};
    for (int i = 0; i < 8; ++i) uc_reg_read(uc, regs[i], &x[i]);
    uint64_t ret = 0;

    if (sym == "malloc") {
        ret = eng->gmalloc((size_t)x[0]);
    } else if (sym == "calloc") {
        ret = eng->gcalloc((size_t)x[0], (size_t)x[1]);
    } else if (sym == "realloc") {
        ret = eng->grealloc(x[0], (size_t)x[1]);
    } else if (sym == "free") {
        eng->gfree(x[0]);
    } else if (sym == "posix_memalign") {
        uint64_t ptr = eng->gmalloc((size_t)x[2]);
        uc_mem_write(uc, x[0], &ptr, 8);
        ret = ptr ? 0 : ENOMEM;
    } else if (sym == "memcpy" || sym == "memmove" || sym == "__memcpy_chk") {
        if (x[2] > 0) {
            std::vector<uint8_t> buf((size_t)x[2]);
            uc_mem_read(uc, x[1], buf.data(), buf.size());
            uc_mem_write(uc, x[0], buf.data(), buf.size());
        }
        ret = x[0];
    } else if (sym == "memset" || sym == "__memset_chk") {
        if (x[2] > 0) {
            std::vector<uint8_t> buf((size_t)x[2], (uint8_t)(x[1] & 0xFF));
            uc_mem_write(uc, x[0], buf.data(), buf.size());
        }
        ret = x[0];
    } else if (sym == "memcmp") {
        std::vector<uint8_t> a((size_t)x[2]), b((size_t)x[2]);
        uc_mem_read(uc, x[0], a.data(), a.size());
        uc_mem_read(uc, x[1], b.data(), b.size());
        ret = (uint64_t)(int64_t)memcmp(a.data(), b.data(), a.size());
    } else if (sym == "memchr" || sym == "__memchr_chk") {
        std::vector<uint8_t> a((size_t)x[2]);
        uc_mem_read(uc, x[0], a.data(), a.size());
        void *p = memchr(a.data(), (int)(x[1] & 0xFF), a.size());
        ret = p ? (x[0] + (uint64_t)((uint8_t *)p - a.data())) : 0;
    } else if (sym == "strncpy") {
        std::string src = eng->read_cstr(x[1], (size_t)x[2]);
        std::vector<char> dst((size_t)x[2], 0);
        memcpy(dst.data(), src.data(), std::min(src.size(), dst.size()));
        uc_mem_write(uc, x[0], dst.data(), dst.size());
        ret = x[0];
    } else if (sym == "strlcpy") {
        std::string src = eng->read_cstr(x[1], 65536);
        size_t cap = (size_t)x[2];
        if (cap > 0) {
            size_t copy = std::min(src.size(), cap - 1);
            std::vector<char> dst(copy + 1, 0);
            memcpy(dst.data(), src.data(), copy);
            uc_mem_write(uc, x[0], dst.data(), dst.size());
        }
        ret = src.size();
    } else if (sym == "strlen") {
        ret = eng->read_cstr(x[0], 65536).size();
    } else if (sym == "strnlen") {
        ret = eng->read_cstr(x[0], (size_t)x[1]).size();
    } else if (sym == "strcmp") {
        ret = (uint64_t)(int64_t)strcmp(eng->read_cstr(x[0]).c_str(), eng->read_cstr(x[1]).c_str());
    } else if (sym == "strncmp") {
        ret = (uint64_t)(int64_t)strncmp(eng->read_cstr(x[0], (size_t)x[2]).c_str(),
                                         eng->read_cstr(x[1], (size_t)x[2]).c_str(), (size_t)x[2]);
    } else if (sym == "arc4random") {
        ret = arc4random();
    } else if (sym == "arc4random_buf") {
        if (x[0] && x[1] > 0) {
            std::vector<uint8_t> buf((size_t)x[1]);
            arc4random_buf(buf.data(), buf.size());
            uc_mem_write(uc, x[0], buf.data(), buf.size());
        }
        ret = 0;
    } else if (sym == "getrandom") {
        if (x[0] && x[1] > 0) {
            std::vector<uint8_t> buf((size_t)x[1]);
            arc4random_buf(buf.data(), buf.size());
            uc_mem_write(uc, x[0], buf.data(), buf.size());
        }
        ret = x[1];
    } else if (sym == "rand") {
        ret = (uint64_t)(arc4random() & 0x7fffffffU);
    } else if (sym == "srand") {
        ret = 0;
    } else if (sym == "time") {
        time_t t = time(nullptr);
        if (x[0]) {
            int64_t v = (int64_t)t;
            uc_mem_write(uc, x[0], &v, 8);
        }
        ret = (uint64_t)(int64_t)t;
    } else if (sym == "gettimeofday") {
        struct timeval tv;
        int rc = gettimeofday(&tv, nullptr);
        if (rc == 0 && x[0]) {
            int64_t out[2] = { (int64_t)tv.tv_sec, (int64_t)tv.tv_usec };
            uc_mem_write(uc, x[0], out, sizeof(out));
        }
        ret = (uint64_t)(int64_t)rc;
    } else if (sym == "clock_gettime") {
        struct timespec ts;
        int rc = clock_gettime(CLOCK_REALTIME, &ts);
        if (rc == 0 && x[1]) {
            int64_t out[2] = { (int64_t)ts.tv_sec, (int64_t)ts.tv_nsec };
            uc_mem_write(uc, x[1], out, sizeof(out));
        }
        ret = (uint64_t)(int64_t)rc;
    } else if (sym == "__errno") {
        ret = kErrnoAddr;
    } else if (sym == "__system_property_get") {
        std::string prop = eng->read_cstr(x[0]);
        std::string val = "";
        if (prop == "ro.product.model") val = "Xiaomi 13";
        else if (prop == "ro.build.version.release") val = "14";
        else if (prop == "ro.build.version.sdk") val = "34";
        else if (prop == "ro.serialno" || prop == "ro.boot.serialno" || prop == "ril.serialnumber") val = eng->serial;
        uc_mem_write(uc, x[1], val.c_str(), val.size() + 1);
        ret = val.size();
    } else if (sym == "open") {
        std::string path = eng->read_cstr(x[0]);
        int flags = translate_linux_oflags((int)x[1]);
        mode_t mode = (mode_t)(x[2] & 0777);
        int fd = ::open(path.c_str(), flags, mode ? mode : 0644);
        if (fd < 0) set_guest_errno(eng, errno);
        ret = (uint64_t)(int64_t)fd;
    } else if (sym == "close") {
        int rc = ::close((int)x[0]);
        if (rc < 0) set_guest_errno(eng, errno);
        ret = (uint64_t)(int64_t)rc;
    } else if (sym == "read") {
        std::vector<uint8_t> buf((size_t)x[2]);
        ssize_t n = ::read((int)x[0], buf.data(), buf.size());
        if (n > 0) uc_mem_write(uc, x[1], buf.data(), (size_t)n);
        if (n < 0) set_guest_errno(eng, errno);
        ret = (uint64_t)(int64_t)n;
    } else if (sym == "pread") {
        std::vector<uint8_t> buf((size_t)x[2]);
        ssize_t n = ::pread((int)x[0], buf.data(), buf.size(), (off_t)x[3]);
        if (n > 0) uc_mem_write(uc, x[1], buf.data(), (size_t)n);
        if (n < 0) set_guest_errno(eng, errno);
        ret = (uint64_t)(int64_t)n;
    } else if (sym == "write") {
        std::vector<uint8_t> buf((size_t)x[2]);
        uc_mem_read(uc, x[1], buf.data(), buf.size());
        ssize_t n = ::write((int)x[0], buf.data(), buf.size());
        if (n < 0) set_guest_errno(eng, errno);
        ret = (uint64_t)(int64_t)n;
    } else if (sym == "fstat") {
        struct stat st;
        int rc = ::fstat((int)x[0], &st);
        if (rc == 0 && x[1]) {
            linux_aarch64_stat lst;
            fill_linux_stat(st, lst);
            uc_mem_write(uc, x[1], &lst, sizeof(lst));
        } else if (rc < 0) set_guest_errno(eng, errno);
        ret = (uint64_t)(int64_t)rc;
    } else if (sym == "lstat" || sym == "stat") {
        std::string path = eng->read_cstr(x[0]);
        struct stat st;
        int rc = (sym == "lstat") ? ::lstat(path.c_str(), &st) : ::stat(path.c_str(), &st);
        if (rc == 0 && x[1]) {
            linux_aarch64_stat lst;
            fill_linux_stat(st, lst);
            uc_mem_write(uc, x[1], &lst, sizeof(lst));
        } else if (rc < 0) set_guest_errno(eng, errno);
        ret = (uint64_t)(int64_t)rc;
    } else if (sym == "mkdir") {
        std::string path = eng->read_cstr(x[0]);
        int rc = ::mkdir(path.c_str(), (mode_t)(x[1] ? x[1] : 0755));
        if (rc < 0) set_guest_errno(eng, errno);
        ret = (uint64_t)(int64_t)rc;
    } else if (sym == "chmod") {
        std::string path = eng->read_cstr(x[0]);
        int rc = ::chmod(path.c_str(), (mode_t)x[1]);
        if (rc < 0) set_guest_errno(eng, errno);
        ret = (uint64_t)(int64_t)rc;
    } else if (sym == "ftruncate") {
        int rc = ::ftruncate((int)x[0], (off_t)x[1]);
        if (rc < 0) set_guest_errno(eng, errno);
        ret = (uint64_t)(int64_t)rc;
    } else if (sym == "unlink") {
        std::string path = eng->read_cstr(x[0]);
        int rc = ::unlink(path.c_str());
        if (rc < 0) set_guest_errno(eng, errno);
        ret = (uint64_t)(int64_t)rc;
    } else if (sym == "umask") {
        ret = (uint64_t)::umask((mode_t)x[0]);
    } else if (sym == "getpagesize") {
        ret = 4096;
    } else if (sym == "dlopen") {
        std::string path = eng->read_cstr(x[0]);
        std::string baseName = path;
        auto slash = path.rfind('/');
        if (slash != std::string::npos) baseName = path.substr(slash + 1);
        LoadedElf *loaded = nullptr;
        if (eng->load_elf(baseName, &loaded)) {
            uint64_t h = eng->next_dl_handle++;
            eng->dl_handles[h] = baseName;
            ret = h;
        } else {
            ret = 0;
        }
    } else if (sym == "dlsym") {
        std::string sname = eng->read_cstr(x[1]);
        auto hit = eng->dl_handles.find(x[0]);
        if (hit != eng->dl_handles.end()) {
            auto &elf = eng->elfs[hit->second];
            auto sit = elf.exports.find(sname);
            if (sit != elf.exports.end()) ret = sit->second;
        }
        if (!ret) ret = eng->resolve_symbol(sname);
    } else if (sym == "dlclose" || sym == "dlerror") {
        ret = 0;
    } else if (sym == "pthread_key_create") {
        uint32_t k = eng->next_tls_key++;
        eng->tls_keys[k] = 0;
        if (x[0]) uc_mem_write(uc, x[0], &k, 4);
        ret = 0;
    } else if (sym == "pthread_getspecific") {
        ret = eng->tls_keys[(uint32_t)x[0]];
    } else if (sym == "pthread_setspecific") {
        eng->tls_keys[(uint32_t)x[0]] = x[1];
        ret = 0;
    } else if (sym.rfind("pthread_", 0) == 0 || sym == "__cxa_atexit" || sym == "__cxa_finalize" ||
               sym == "__register_atfork" || sym == "flock" || sym == "openlog" || sym == "closelog" ||
               sym == "__android_log_vprint") {
        ret = 0;
    } else if (sym == "atoi") {
        ret = (uint64_t)(int64_t)atoi(eng->read_cstr(x[0]).c_str());
    } else if (sym == "atoll") {
        ret = (uint64_t)(int64_t)atoll(eng->read_cstr(x[0]).c_str());
    } else {
        os_log_error(g_log, "fuxi-sapd: unhandled stub %{public}s(0x%llx, 0x%llx)",
                     sym.c_str(), (unsigned long long)x[0], (unsigned long long)x[1]);
        ret = 0;
    }

    uc_reg_write(uc, UC_ARM64_REG_X0, &ret);
}

static bool unmapped_mem_hook(uc_engine *uc, uc_mem_type type, uint64_t address,
                              int size, int64_t value, void * /*user_data*/) {
    uint64_t pc = 0, lr = 0;
    uc_reg_read(uc, UC_ARM64_REG_PC, &pc);
    uc_reg_read(uc, UC_ARM64_REG_LR, &lr);
    os_log_error(g_log, "fuxi-sapd: UNMAPPED type=%d addr=0x%llx size=%d val=0x%llx pc=0x%llx lr=0x%llx",
                 (int)type, (unsigned long long)address, size, (unsigned long long)value,
                 (unsigned long long)pc, (unsigned long long)lr);
    return false;
}

// ============================================================================
// FairPlay SAP Session Manager (serialized under g_sap_mu)
// ============================================================================
struct FairPlayHWInfo {
    uint32_t idLength;
    uint8_t  id[20];
};

static constexpr int64_t kSapSessionTtlMs = 40LL * 60LL * 1000LL; // 40 min
static NSString *const kSapCertURL   = @"https://s.mzstatic.com/sap/setupCert.plist";
static NSString *const kSapSetupURL1 = @"https://fpinit.itunes.apple.com/v1/signSapSetup/legacy";
static NSString *const kSapSetupURL2 = @"https://fpinit.itunes.apple.com/v1/signSapSetup";
static NSString *const kSapUserAgent = @"AppStore/3.0 iOS/18.6.2 model/iPhone14,3 hwp/t8110 build/22G100 (6; dt:256) AMS/1";

struct SapService {
    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    GuestEngine eng;
    std::string state_dir = "/private/var/db/fuxi-redwood-adi";
    bool engine_ready = false;

    uint64_t fn_load = 0;
    uint64_t fn_set_android_id = 0;
    uint64_t fn_init = 0;
    uint64_t fn_exch = 0;
    uint64_t fn_sign = 0;
    uint64_t fn_tear = 0;
    uint64_t fn_dispose = 0;

    uint64_t hw_g = 0;
    uint64_t sap_ctx = 0;
    int64_t  sap_established_ms = 0;
    std::vector<uint8_t> cached_cert;

    uint64_t signed_count = 0;
    uint64_t handshake_count = 0;

    std::atomic<bool> atomic_engine_ready{false};
    std::atomic<bool> atomic_sap_ready{false};
    std::atomic<uint64_t> atomic_signed{0};
    std::atomic<uint64_t> atomic_handshakes{0};

    void sync_health_atomics_locked() {
        atomic_engine_ready.store(engine_ready, std::memory_order_release);
        atomic_sap_ready.store(sap_ctx != 0, std::memory_order_release);
        atomic_signed.store(signed_count, std::memory_order_release);
        atomic_handshakes.store(handshake_count, std::memory_order_release);
    }

    void load_or_create_hwid(FairPlayHWInfo &hw) {
        memset(&hw, 0, sizeof(hw));
        hw.idLength = 6;
        uint8_t def[6] = { 0x3c, 0x22, 0xfb, 0xd4, 0xf2, 0x12 };
        memcpy(hw.id, def, 6);

        std::string path = state_dir + "/sap_hwid.bin";
        FILE *f = fopen(path.c_str(), "rb");
        if (f) {
            uint8_t buf[6];
            if (fread(buf, 1, 6, f) == 6) {
                memcpy(hw.id, buf, 6);
                fclose(f);
                return;
            }
            fclose(f);
        }
        uint8_t fresh[6];
        arc4random_buf(fresh, 6);
        fresh[0] = (fresh[0] & 0xfe) | 0x02; // locally administered unicast MAC shape
        memcpy(hw.id, fresh, 6);
        (void)mkdir(state_dir.c_str(), 0755);
        FILE *wf = fopen(path.c_str(), "wb");
        if (wf) {
            (void)fwrite(fresh, 1, 6, wf);
            fclose(wf);
        }
    }

    void load_or_create_android_id(char out[17]) {
        std::string path = state_dir + "/sap_android_id.txt";
        FILE *f = fopen(path.c_str(), "rb");
        if (f) {
            char buf[16];
            if (fread(buf, 1, 16, f) == 16) {
                bool valid = true;
                for (int i = 0; i < 16; ++i) {
                    char c = buf[i];
                    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
                        valid = false;
                        break;
                    }
                }
                if (valid) {
                    memcpy(out, buf, 16);
                    out[16] = '\0';
                    fclose(f);
                    return;
                }
            }
            fclose(f);
        }
        uint8_t raw[8];
        arc4random_buf(raw, sizeof(raw));
        static const char kHex[] = "0123456789abcdef";
        for (int i = 0; i < 8; ++i) {
            out[i * 2]     = kHex[(raw[i] >> 4) & 0x0f];
            out[i * 2 + 1] = kHex[raw[i] & 0x0f];
        }
        out[16] = '\0';
        (void)mkdir(state_dir.c_str(), 0755);
        FILE *wf = fopen(path.c_str(), "wb");
        if (wf) {
            (void)fwrite(out, 1, 16, wf);
            fclose(wf);
            (void)chmod(path.c_str(), 0600);
        }
    }

    void dispose_guest_buf(uint64_t ptr) {
        if (!ptr) return;
        if (fn_dispose && engine_ready) {
            (void)eng.call(fn_dispose, ptr);
        } else {
            eng.gfree(ptr);
        }
    }

    void reset_engine_locked() {
        eng.reset();
        engine_ready = false;
        fn_load = 0;
        fn_set_android_id = 0;
        fn_init = 0;
        fn_exch = 0;
        fn_sign = 0;
        fn_tear = 0;
        fn_dispose = 0;
        hw_g = 0;
        sap_ctx = 0;
        sap_established_ms = 0;
        sync_health_atomics_locked();
    }

    bool ensure_engine_locked() {
        if (engine_ready) return true;
        int64_t t_eng0 = monotonic_ms();
        reset_engine_locked();
        uc_err err = uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &eng.uc);
        if (err != UC_ERR_OK) {
            os_log_error(g_log, "fuxi-sapd: uc_open failed: %{public}s", uc_strerror(err));
            reset_engine_locked();
            return false;
        }
        uint64_t cpacr = (3ULL << 20);
        uc_reg_write(eng.uc, UC_ARM64_REG_CPACR_EL1, &cpacr);
        if (uc_mem_map(eng.uc, kHeapBase, kHeapSize, UC_PROT_READ | UC_PROT_WRITE) != UC_ERR_OK ||
            uc_mem_map(eng.uc, kStackBase, kStackSize, UC_PROT_READ | UC_PROT_WRITE) != UC_ERR_OK ||
            uc_mem_map(eng.uc, kTlsBase, kTlsSize, UC_PROT_READ | UC_PROT_WRITE) != UC_ERR_OK ||
            uc_mem_map(eng.uc, kStubBase, kStubSize, UC_PROT_READ | UC_PROT_EXEC) != UC_ERR_OK) {
            os_log_error(g_log, "fuxi-sapd: uc_mem_map init failed");
            reset_engine_locked();
            return false;
        }
        uint64_t tpidr = kTlsBase + 0x100;
        uc_reg_write(eng.uc, UC_ARM64_REG_TPIDR_EL0, &tpidr);
        uint32_t ret_insn = 0xd65f03c0U;
        uc_mem_write(eng.uc, kRetSentinel, &ret_insn, 4);
        /* Pure-ARM64 pthread_once(x0=ctrl, x1=init_fn) trampoline: avoids UC_HOOK_CODE PC
         * rewrite hazards, preserves LR across init_fn, and guarantees X0=0 on return. */
        const uint32_t po_tramp[9] = {
            0xb9400009U, /* ldr  w9, [x0]            */
            0x350000c9U, /* cbnz w9, +24 (done)      */
            0x52800029U, /* mov  w9, #1              */
            0xb9000009U, /* str  w9, [x0]            */
            0xa9bf7bfdU, /* stp  x29, x30, [sp, #-16]! */
            0xd63f0020U, /* blr  x1                  */
            0xa8c17bfdU, /* ldp  x29, x30, [sp], #16 */
            0xd2800000U, /* mov  x0, #0              */
            0xd65f03c0U, /* ret                      */
        };
        uc_mem_write(eng.uc, kPthreadOnceTramp, po_tramp, sizeof(po_tramp));
        if (uc_hook_add(eng.uc, &eng.stub_hook, UC_HOOK_CODE, (void *)stub_dispatcher, &eng, kStubBase, kStubBase + kStubSize - 1) != UC_ERR_OK ||
            uc_hook_add(eng.uc, &eng.unmapped_hook, UC_HOOK_MEM_UNMAPPED, (void *)unmapped_mem_hook, &eng, 1, 0) != UC_ERR_OK) {
            os_log_error(g_log, "fuxi-sapd: uc_hook_add failed");
            reset_engine_locked();
            return false;
        }
        eng.init_heap();

        LoadedElf *corefp = nullptr, *storeapi = nullptr;
        if (!eng.load_elf("libCoreFP.so", &corefp) || !eng.load_elf("libstoreapi.so", &storeapi) ||
            !corefp || !storeapi) {
            reset_engine_locked();
            return false;
        }
        for (uint64_t fn : corefp->init_funcs) {
            (void)eng.call(fn);
            if (!eng.last_call_completed) {
                os_log_error(g_log, "fuxi-sapd: libCoreFP.so init_func 0x%llx did not complete", (unsigned long long)fn);
                reset_engine_locked();
                return false;
            }
        }
        for (uint64_t fn : storeapi->init_funcs) {
            (void)eng.call(fn);
            if (!eng.last_call_completed) {
                os_log_error(g_log, "fuxi-sapd: libstoreapi.so init_func 0x%llx did not complete", (unsigned long long)fn);
                reset_engine_locked();
                return false;
            }
        }

        fn_load           = storeapi->exports["N8jdR29h"];
        fn_set_android_id = storeapi->exports["bsawCXd"];
        fn_init           = storeapi->exports["cp2g1b9ro"];
        fn_exch           = storeapi->exports["Mib5yocT"];
        fn_sign           = storeapi->exports["Fc3vhtJDvr"];
        fn_tear           = storeapi->exports["IPaI1oem5iL"];
        fn_dispose        = storeapi->exports["jEHf8Xzsv8K"];
        if (!fn_load || !fn_init || !fn_exch || !fn_sign) {
            os_log_error(g_log, "fuxi-sapd: missing libstoreapi.so SAP exports");
            reset_engine_locked();
            return false;
        }

        uint64_t dir_g = eng.alloc_cstr(eng.lib_dir);
        if (!dir_g) {
            os_log_error(g_log, "fuxi-sapd: SAP guest alloc failed (lib_dir)");
            reset_engine_locked();
            return false;
        }
        int32_t lrc = (int32_t)eng.call(fn_load, dir_g);
        bool load_ok = eng.last_call_completed;
        eng.gfree(dir_g);
        if (!load_ok || lrc != 0) {
            os_log_error(g_log, "fuxi-sapd: FairPlayLoadLibraryWithPath failed completed=%d rc=%d",
                         load_ok ? 1 : 0, lrc);
            reset_engine_locked();
            return false;
        }

        char aid[17];
        load_or_create_android_id(aid);
        int64_t bsaw_ms = 0;
        if (fn_set_android_id) {
            uint64_t aid_g = eng.alloc_cstr(aid);
            if (!aid_g) {
                os_log_error(g_log, "fuxi-sapd: SAP guest alloc failed (android_id)");
                reset_engine_locked();
                return false;
            }
            int64_t t_aid0 = monotonic_ms();
            int32_t brc = (int32_t)eng.call(fn_set_android_id, aid_g, 16ULL);
            bool aid_ok = eng.last_call_completed;
            bsaw_ms = monotonic_ms() - t_aid0;
            eng.gfree(aid_g);
            if (!aid_ok || brc != 0) {
                os_log_error(g_log, "fuxi-sapd: bsawCXd failed completed=%d rc=%d in %lld ms",
                             aid_ok ? 1 : 0, brc, (long long)bsaw_ms);
                reset_engine_locked();
                return false;
            }
        }

        FairPlayHWInfo hw;
        load_or_create_hwid(hw);
        hw_g = eng.gmalloc(sizeof(hw));
        if (!hw_g) {
            os_log_error(g_log, "fuxi-sapd: SAP guest alloc failed (hw)");
            reset_engine_locked();
            return false;
        }
        uc_mem_write(eng.uc, hw_g, &hw, sizeof(hw));

        engine_ready = true;
        sync_health_atomics_locked();
        os_log_error(g_log, "fuxi-sapd: Unicorn ARM64 SAP engine ready in %lld ms (bsawCXd=%lld ms hwid=%02x%02x%02x%02x%02x%02x aid=%{public}.4s...)",
                     (long long)(monotonic_ms() - t_eng0), (long long)bsaw_ms,
                     hw.id[0], hw.id[1], hw.id[2], hw.id[3], hw.id[4], hw.id[5], aid);
        return true;
    }

    NSData *http_sync(NSString *urlStr, NSString *method, NSData *body, NSString *contentType, NSInteger *codeOut) {
        if (codeOut) *codeOut = 0;
        NSURL *url = [NSURL URLWithString:urlStr];
        if (!url) return nil;
        NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url
                                                           cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                       timeoutInterval:15.0];
        req.HTTPMethod = method;
        [req setValue:kSapUserAgent forHTTPHeaderField:@"User-Agent"];
        if (contentType) [req setValue:contentType forHTTPHeaderField:@"Content-Type"];
        if (body) req.HTTPBody = body;

        NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        cfg.timeoutIntervalForRequest = 15.0;
        cfg.timeoutIntervalForResource = 20.0;
        NSURLSession *sess = [NSURLSession sessionWithConfiguration:cfg];

        __block NSData *respData = nil;
        __block NSInteger status = 0;
        __block NSError *respErr = nil;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        NSURLSessionDataTask *task = [sess dataTaskWithRequest:req completionHandler:^(NSData *d, NSURLResponse *r, NSError *e) {
            respData = d;
            respErr = e;
            if ([r isKindOfClass:NSHTTPURLResponse.class]) {
                status = [(NSHTTPURLResponse *)r statusCode];
            }
            dispatch_semaphore_signal(sem);
        }];
        [task resume];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(20 * NSEC_PER_SEC)));
        [sess finishTasksAndInvalidate];

        if (codeOut) *codeOut = status;
        if (respErr || status != 200 || respData.length == 0) {
            os_log_error(g_log, "fuxi-sapd: HTTP %{public}@ %{public}@ -> status=%ld err=%{public}@",
                         method, urlStr, (long)status, respErr.localizedDescription ?: @"");
            return nil;
        }
        return respData;
    }

    void teardown_sap_locked() {
        if (sap_ctx && fn_tear && engine_ready) {
            eng.call(fn_tear, sap_ctx);
        }
        sap_ctx = 0;
        sap_established_ms = 0;
        sync_health_atomics_locked();
    }

    void prewarm_engine() {
        pthread_mutex_lock(&mu);
        (void)ensure_engine_locked();
        pthread_mutex_unlock(&mu);
    }

    bool ensure_sap_session_locked() {
        if (!ensure_engine_locked()) return false;
        int64_t now = monotonic_ms();
        if (sap_ctx != 0 && (now - sap_established_ms) < kSapSessionTtlMs) {
            return true;
        }
        teardown_sap_locked();

        int64_t t0 = monotonic_ms();
        if (cached_cert.empty()) {
            NSInteger code = 0;
            NSData *raw = http_sync(kSapCertURL, @"GET", nil, nil, &code);
            if (!raw) return false;
            id pl = [NSPropertyListSerialization propertyListWithData:raw options:0 format:NULL error:nil];
            NSData *certData = [pl isKindOfClass:NSDictionary.class] ? ((NSDictionary *)pl)[@"sign-sap-setup-cert"] : nil;
            if (![certData isKindOfClass:NSData.class] || certData.length == 0) {
                os_log_error(g_log, "fuxi-sapd: setupCert.plist missing sign-sap-setup-cert");
                return false;
            }
            cached_cert.assign((const uint8_t *)certData.bytes, (const uint8_t *)certData.bytes + certData.length);
        }

        uint64_t zero = 0;
        uint64_t ctx_ptr = eng.gmalloc(8);
        if (!ctx_ptr) {
            os_log_error(g_log, "fuxi-sapd: SAP guest alloc failed (ctx)");
            return false;
        }
        uc_mem_write(eng.uc, ctx_ptr, &zero, 8);
        int32_t rc = (int32_t)eng.call(fn_init, ctx_ptr, hw_g);
        bool init_ok = eng.last_call_completed;
        uint64_t ctx = 0;
        uc_mem_read(eng.uc, ctx_ptr, &ctx, 8);
        eng.gfree(ctx_ptr);
        if (!init_ok || rc != 0 || !ctx) {
            os_log_error(g_log, "fuxi-sapd: FairPlaySAPInit failed completed=%d rc=%d", init_ok ? 1 : 0, rc);
            if (!init_ok || rc == -42151) {
                reset_engine_locked();
            }
            return false;
        }

        uint64_t cert_g = eng.gmalloc(cached_cert.size());
        uint64_t out_ptr_g = eng.gmalloc(8);
        uint64_t out_len_g = eng.gmalloc(4);
        uint64_t ret_val_g = eng.gmalloc(4);
        if (!cert_g || !out_ptr_g || !out_len_g || !ret_val_g) {
            os_log_error(g_log, "fuxi-sapd: SAP guest alloc failed (step1=%llu/%llu/%llu/%llu)",
                         (unsigned long long)cert_g, (unsigned long long)out_ptr_g,
                         (unsigned long long)out_len_g, (unsigned long long)ret_val_g);
            if (cert_g) eng.gfree(cert_g);
            if (out_ptr_g) eng.gfree(out_ptr_g);
            if (out_len_g) eng.gfree(out_len_g);
            if (ret_val_g) eng.gfree(ret_val_g);
            if (fn_tear) eng.call(fn_tear, ctx);
            return false;
        }
        uc_mem_write(eng.uc, cert_g, cached_cert.data(), cached_cert.size());
        uc_mem_write(eng.uc, out_ptr_g, &zero, 8);
        uc_mem_write(eng.uc, out_len_g, &zero, 4);
        uc_mem_write(eng.uc, ret_val_g, &zero, 4);

        rc = (int32_t)eng.call(fn_exch, 200, hw_g, ctx, cert_g, cached_cert.size(), out_ptr_g, out_len_g, ret_val_g);
        bool ex1_ok = eng.last_call_completed;
        uint64_t out1_p = 0;
        uint32_t out1_len = 0;
        int32_t rv1 = 0;
        uc_mem_read(eng.uc, out_ptr_g, &out1_p, 8);
        uc_mem_read(eng.uc, out_len_g, &out1_len, 4);
        uc_mem_read(eng.uc, ret_val_g, &rv1, 4);
        eng.gfree(cert_g);

        if (!ex1_ok || rc != 0 || !out1_p || out1_len == 0) {
            os_log_error(g_log, "fuxi-sapd: FairPlaySAPExchange step1 failed completed=%d rc=%d len=%u rv=%d",
                         ex1_ok ? 1 : 0, rc, out1_len, rv1);
            if (ex1_ok && out1_p) dispose_guest_buf(out1_p);
            eng.gfree(out_ptr_g);
            eng.gfree(out_len_g);
            eng.gfree(ret_val_g);
            if (!ex1_ok) reset_engine_locked();
            else if (fn_tear) eng.call(fn_tear, ctx);
            return false;
        }
        std::vector<uint8_t> req1(out1_len);
        uc_mem_read(eng.uc, out1_p, req1.data(), out1_len);
        dispose_guest_buf(out1_p);

        NSData *reqPlist = [NSPropertyListSerialization dataWithPropertyList:@{
            @"sign-sap-setup-buffer": [NSData dataWithBytes:req1.data() length:req1.size()]
        } format:NSPropertyListXMLFormat_v1_0 options:0 error:nil];
        NSInteger code = 0;
        NSData *servRaw = http_sync(kSapSetupURL1, @"POST", reqPlist, @"application/x-apple-plist", &code);
        if (!servRaw) {
            servRaw = http_sync(kSapSetupURL2, @"POST", reqPlist, @"application/x-apple-plist", &code);
        }
        NSData *servBuf = nil;
        if (servRaw) {
            id pl = [NSPropertyListSerialization propertyListWithData:servRaw options:0 format:NULL error:nil];
            if ([pl isKindOfClass:NSDictionary.class]) {
                id v = ((NSDictionary *)pl)[@"sign-sap-setup-buffer"];
                if ([v isKindOfClass:NSData.class]) servBuf = (NSData *)v;
            }
        }
        if (!servBuf || servBuf.length == 0) {
            os_log_error(g_log, "fuxi-sapd: signSapSetup missing server buffer (status=%ld)", (long)code);
            eng.gfree(out_ptr_g);
            eng.gfree(out_len_g);
            eng.gfree(ret_val_g);
            if (fn_tear) eng.call(fn_tear, ctx);
            return false;
        }

        uint64_t serv_g = eng.gmalloc(servBuf.length);
        if (!serv_g) {
            os_log_error(g_log, "fuxi-sapd: SAP guest alloc failed (server buffer %lu B)", (unsigned long)servBuf.length);
            eng.gfree(out_ptr_g);
            eng.gfree(out_len_g);
            eng.gfree(ret_val_g);
            if (fn_tear) eng.call(fn_tear, ctx);
            return false;
        }
        uc_mem_write(eng.uc, serv_g, servBuf.bytes, servBuf.length);
        uc_mem_write(eng.uc, out_ptr_g, &zero, 8);
        uc_mem_write(eng.uc, out_len_g, &zero, 4);
        uc_mem_write(eng.uc, ret_val_g, &zero, 4);
        rc = (int32_t)eng.call(fn_exch, 200, hw_g, ctx, serv_g, servBuf.length, out_ptr_g, out_len_g, ret_val_g);
        bool ex2_ok = eng.last_call_completed;
        uint64_t out2_p = 0;
        int32_t rv2 = 0;
        uc_mem_read(eng.uc, out_ptr_g, &out2_p, 8);
        uc_mem_read(eng.uc, ret_val_g, &rv2, 4);
        eng.gfree(serv_g);
        if (ex2_ok && out2_p) dispose_guest_buf(out2_p);
        eng.gfree(out_ptr_g);
        eng.gfree(out_len_g);
        eng.gfree(ret_val_g);

        if (!ex2_ok || rc != 0 || rv2 != 0) {
            os_log_error(g_log, "fuxi-sapd: FairPlaySAPExchange step2 failed completed=%d rc=%d rv=%d",
                         ex2_ok ? 1 : 0, rc, rv2);
            if (!ex2_ok) reset_engine_locked();
            else if (fn_tear) eng.call(fn_tear, ctx);
            return false;
        }

        sap_ctx = ctx;
        sap_established_ms = monotonic_ms();
        handshake_count++;
        sync_health_atomics_locked();
        os_log_error(g_log, "fuxi-sapd: SAP v1 handshake #%llu OK in %lld ms (cert=%zu req=%zu serv=%lu)",
                     (unsigned long long)handshake_count,
                     (long long)(sap_established_ms - t0),
                     cached_cert.size(), req1.size(), (unsigned long)servBuf.length);
        return true;
    }

    bool sign_bytes(const uint8_t *data, size_t len, std::vector<uint8_t> &sig_out) {
        sig_out.clear();
        pthread_mutex_lock(&mu);
        bool ok = false;
        for (int attempt = 0; attempt < 2 && !ok; ++attempt) {
            if (!ensure_sap_session_locked()) break;
            uint64_t msg_g = eng.gmalloc(len ? len : 1);
            if (!msg_g) {
                os_log_error(g_log, "fuxi-sapd: sign guest alloc failed (msg %zu B)", len);
                teardown_sap_locked();
                continue;
            }
            if (len > 0) {
                uc_mem_write(eng.uc, msg_g, data, len);
            }
            uint64_t out_ptr_g = eng.gmalloc(8);
            uint64_t out_len_g = eng.gmalloc(4);
            if (!out_ptr_g || !out_len_g) {
                os_log_error(g_log, "fuxi-sapd: sign guest alloc failed (out)");
                eng.gfree(msg_g);
                if (out_ptr_g) eng.gfree(out_ptr_g);
                if (out_len_g) eng.gfree(out_len_g);
                teardown_sap_locked();
                continue;
            }
            uint64_t zero = 0;
            uc_mem_write(eng.uc, out_ptr_g, &zero, 8);
            uc_mem_write(eng.uc, out_len_g, &zero, 4);

            int32_t rc = (int32_t)eng.call(fn_sign, sap_ctx, msg_g, len, out_ptr_g, out_len_g);
            bool sign_ok = eng.last_call_completed;
            uint64_t sig_p = 0;
            uint32_t sig_len = 0;
            uc_mem_read(eng.uc, out_ptr_g, &sig_p, 8);
            uc_mem_read(eng.uc, out_len_g, &sig_len, 4);

            eng.gfree(msg_g);
            eng.gfree(out_ptr_g);
            eng.gfree(out_len_g);

            if (sign_ok && rc == 0 && sig_p && sig_len > 0) {
                sig_out.resize(sig_len);
                uc_mem_read(eng.uc, sig_p, sig_out.data(), sig_len);
                dispose_guest_buf(sig_p);
                signed_count++;
                sync_health_atomics_locked();
                if (signed_count <= 10 || (signed_count % 25) == 0) {
                    os_log_error(g_log, "fuxi-sapd: signed #%llu (%zu B -> %u B)",
                                 (unsigned long long)signed_count, len, sig_len);
                }
                ok = true;
            } else {
                if (sign_ok && sig_p) dispose_guest_buf(sig_p);
                os_log_error(g_log, "fuxi-sapd: FairPlaySAPSign attempt=%d failed completed=%d rc=%d len=%u; resetting session",
                             attempt, sign_ok ? 1 : 0, rc, sig_len);
                if (!sign_ok) reset_engine_locked();
                else teardown_sap_locked();
            }
        }
        pthread_mutex_unlock(&mu);
        return ok;
    }

    std::string health_json() {
        char buf[256];
        snprintf(buf, sizeof(buf),
                 "{\"ok\":true,\"engine_loaded\":%s,\"sap_ready\":%s,\"signed\":%llu,\"handshakes\":%llu}",
                 atomic_engine_ready.load(std::memory_order_acquire) ? "true" : "false",
                 atomic_sap_ready.load(std::memory_order_acquire) ? "true" : "false",
                 (unsigned long long)atomic_signed.load(std::memory_order_acquire),
                 (unsigned long long)atomic_handshakes.load(std::memory_order_acquire));
        return std::string(buf);
    }
};

static SapService g_sap;

// ============================================================================
// Minimal Local HTTP Server on 127.0.0.1:8099
// ============================================================================
static void send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

static void send_http_response(int fd, int status, const char *reason,
                               const char *ctype, const void *body, size_t len) {
    char hdr[256];
    int hl = snprintf(hdr, sizeof(hdr),
                      "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                      status, reason, ctype, len);
    if (hl > 0) send_all(fd, hdr, (size_t)hl);
    if (body && len > 0) send_all(fd, body, len);
}

static bool recv_http_request(int cfd, std::string &method_out, std::string &path_out,
                              std::vector<uint8_t> &body_out, int &err_status_out) {
    method_out.clear();
    path_out.clear();
    body_out.clear();
    err_status_out = 400;

    std::vector<uint8_t> raw;
    raw.reserve(1024u);
    size_t hdr_end = 0u;
    char chunk[2048];

    while (!fuxi_ani_find_hdr_end((const char *)raw.data(), raw.size(), &hdr_end)) {
        if (raw.size() >= FUXI_ANI_MAX_HDR_BYTES) { err_status_out = 400; return false; }
        size_t want = std::min(sizeof(chunk), FUXI_ANI_MAX_HDR_BYTES - raw.size());
        ssize_t n = recv(cfd, chunk, want, 0);
        if (n < 0 && errno == EINTR) {
            if (g_stop) { err_status_out = 0; return false; }
            continue;
        }
        if (n <= 0) {
            err_status_out = (n == 0 && raw.empty()) ? 0 : 400;
            return false;
        }
        raw.insert(raw.end(), (const uint8_t *)chunk, (const uint8_t *)chunk + n);
    }

    size_t rl_end = 0u;
    while (rl_end + 1u < hdr_end && !(raw[rl_end] == '\r' && raw[rl_end + 1u] == '\n')) rl_end++;
    const char *rl = (const char *)raw.data();
    size_t sp1 = 0u;
    while (sp1 < rl_end && rl[sp1] != ' ') sp1++;
    if (sp1 == 0u || sp1 > 15u || sp1 + 1u >= rl_end) return false;
    size_t pstart = sp1 + 1u;
    size_t sp2 = pstart;
    while (sp2 < rl_end && rl[sp2] != ' ') sp2++;
    size_t plen = sp2 - pstart;
    if (plen == 0u || plen > 255u || rl[pstart] != '/') return false;

    method_out.assign(rl, sp1);
    path_out.assign(rl + pstart, plen);

    size_t content_len = 0u;
    if (!fuxi_ani_parse_content_length((const char *)raw.data(), hdr_end, &content_len, &err_status_out)) {
        return false;
    }

    size_t total_need = hdr_end + content_len;
    while (raw.size() < total_need) {
        size_t want = std::min(sizeof(chunk), total_need - raw.size());
        ssize_t n = recv(cfd, chunk, want, 0);
        if (n < 0 && errno == EINTR) {
            if (g_stop) { err_status_out = 0; return false; }
            continue;
        }
        if (n <= 0) { err_status_out = 400; return false; }
        raw.insert(raw.end(), (const uint8_t *)chunk, (const uint8_t *)chunk + n);
    }
    if (content_len > 0u) {
        body_out.assign(raw.begin() + (ptrdiff_t)hdr_end, raw.begin() + (ptrdiff_t)total_need);
    }
    return true;
}

static void handle_client(int cfd) {
    @autoreleasepool {
        struct timeval tv = {45, 0};
        (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        std::string method, path;
        std::vector<uint8_t> body;
        int err_st = 400;
        if (!recv_http_request(cfd, method, path, body, err_st)) {
            if (err_st != 0) {
                const char *msg = (err_st == 413) ? "{\"error\":\"payload_too_large\"}" : "{\"error\":\"bad_request\"}";
                send_http_response(cfd, err_st, "Error", "application/json", msg, strlen(msg));
            }
            close(cfd);
            return;
        }

        if (fuxi_ani_path_is_endpoint(path.c_str(), "/health")) {
            std::string h = g_sap.health_json();
            send_http_response(cfd, 200, "OK", "application/json", h.data(), h.size());
            close(cfd);
            return;
        }

        if (fuxi_ani_path_is_endpoint(path.c_str(), "/sign")) {
            if (method != "POST") {
                const char *m = "{\"error\":\"method_not_allowed\"}";
                send_http_response(cfd, 405, "Method Not Allowed", "application/json", m, strlen(m));
                close(cfd);
                return;
            }
            std::vector<uint8_t> sig;
            if (g_sap.sign_bytes(body.data(), body.size(), sig) && !sig.empty()) {
                send_http_response(cfd, 200, "OK", "application/octet-stream", sig.data(), sig.size());
            } else {
                const char *m = "{\"error\":\"sap_sign_failed\"}";
                send_http_response(cfd, 503, "Service Unavailable", "application/json", m, strlen(m));
            }
            close(cfd);
            return;
        }

        const char *nf = "{\"error\":\"not_found\"}";
        send_http_response(cfd, 404, "Not Found", "application/json", nf, strlen(nf));
        close(cfd);
    }
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa_term;
    memset(&sa_term, 0, sizeof(sa_term));
    sa_term.sa_handler = handle_signal;
    (void)sigaction(SIGTERM, &sa_term, NULL);
    (void)sigaction(SIGINT, &sa_term, NULL);

    g_log = os_log_create("org.unixnu.fuxi.sapd", "daemon");
    g_sap.eng.lib_dir = "/private/var/ngpu/fp-engines";
    uint16_t port = 8099;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            unsigned long p = strtoul(argv[++i], NULL, 10);
            if (p > 0 && p <= 65535) port = (uint16_t)p;
        } else if (strcmp(argv[i], "--lib-dir") == 0 && i + 1 < argc) {
            g_sap.eng.lib_dir = argv[++i];
        } else if (strcmp(argv[i], "--state-dir") == 0 && i + 1 < argc) {
            g_sap.state_dir = argv[++i];
        }
    }

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        os_log_error(g_log, "fuxi-sapd: socket() failed errno=%d", errno);
        return 1;
    }
    set_socket_flags(lfd);
    int one = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        os_log_error(g_log, "fuxi-sapd: bind 127.0.0.1:%u failed errno=%d", (unsigned)port, errno);
        close(lfd);
        return 2;
    }
    if (listen(lfd, 16) != 0) {
        os_log_error(g_log, "fuxi-sapd: listen() failed errno=%d", errno);
        close(lfd);
        return 3;
    }

    os_log_error(g_log, "fuxi-sapd: listening on 127.0.0.1:%u lib_dir=%{public}s",
                 (unsigned)port, g_sap.eng.lib_dir.c_str());

    /* Pre-warm Unicorn ARM64 + libCoreFP.so/bsawCXd cold translation in background
     * immediately after bind/listen so the first App Store /sign hits a warm engine
     * without racing launchd startup or client timeouts. */
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        @autoreleasepool {
            g_sap.prewarm_engine();
        }
    });

    while (!g_stop) {
        struct pollfd pfd = { lfd, POLLIN, 0 };
        int pr = poll(&pfd, 1, -1);
        if (pr <= 0) continue;
        if ((pfd.revents & (POLLERR | POLLNVAL)) != 0 && (pfd.revents & POLLIN) == 0) break;
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EMFILE || errno == ENFILE) {
                struct timespec nap = {0, 50000000L};
                (void)nanosleep(&nap, NULL);
            }
            continue;
        }
        set_socket_flags(cfd);
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            handle_client(cfd);
        });
    }

    close(lfd);
    os_log_error(g_log, "fuxi-sapd: clean shutdown");
    return 0;
}
