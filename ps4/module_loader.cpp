// Adapted from la-ps5/ps5/module/loader.cpp (MIT) for MHGURecomp PS4.
// Loads user-built mhgugame.so (ELF64 ET_DYN, -Bsymbolic, no PT_TLS, no
// SHT_INIT_ARRAY) with strict W^X page permissions and a fixed 76-symbol
// runtime import table so eboot.bin contains zero lifted game code.
#include "module_loader.h"
#include "filesystem.h"

#include <ps4_kit.h>
#include <elf.h>
#include <limits.h>
#ifndef R_X86_64_JUMP_SLOT
#define R_X86_64_JUMP_SLOT R_X86_64_JMP_SLOT
#endif
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" {
#include "gamelib.h"
}

// Declare the exact 76 runtime symbols imported by mhgugame.so.
// Taking their address in kRuntimeSymbols also keeps them alive under --gc-sections.
extern "C" {
// Function symbols (68) + data symbols (7) + local ps4_signbitf (1) = 76
extern char backend_photo_requested[];
extern char ballista_aim_add[];
extern char buffcycle_reload[];
extern char buffcycle_tick[];
extern char camera_aspect[];
extern char camera_fovy[];
extern char combowin_begin[];
extern char combowin_end[];
extern char combowin_tick[];
extern char config_live_fix_kerning[];
extern char emjump_acc[];
extern char emjump_launch[];
extern char emjump_pos[];
extern char emjump_vel[];
extern char emstall_scale[];
extern char emsync_filter[];
extern char emtrace_cmd[];
extern char emturn_div[];
extern char emturn_per_update[];
extern char equipcheck_class[];
extern char equipcheck_panel_class[];
extern char equipcheck_swap[];
extern char evskip_update[];
extern char g_gpu_pool_size[];
extern char g_render_size[];
extern char g_ui_size[];
extern char hle__ZN2nn4diag6detail10VAbortImplEPKcS3_S3_iPKNS_6ResultEPKNS_2os17UserExceptionInfoES3_St9__va_list[];
extern char hle___aeabi_idiv[];
extern char hle___aeabi_idivmod[];
extern char hle___aeabi_ldivmod[];
extern char hle___aeabi_memclr8[];
extern char hle___aeabi_memcpy8[];
extern char hle___aeabi_memmove8[];
extern char hle___aeabi_memset8[];
extern char hle___aeabi_uidivmod[];
extern char hle___aeabi_uldivmod[];
extern char hle___divdi3[];
extern char hle___moddi3[];
extern char hle___modsi3[];
extern char hle___udivdi3[];
extern char hle___udivmoddi4[];
extern char hle___udivsi3[];
extern char hle___umoddi3[];
extern char hle___umodsi3[];
extern char hle_abort[];
extern char hle_exit[];
extern char hle_memcmp[];
extern char hle_memcpy[];
extern char hle_memmove[];
extern char hle_memset[];
extern char hle_strcmp[];
extern char hle_strcpy[];
extern char hle_strlen[];
extern char hle_strncmp[];
extern char input_view_weapon_held[];
extern char input_view_window_press[];
extern char neon_aesd[];
extern char neon_aese[];
extern char neon_aesimc[];
extern char neon_aesmc[];
extern char npc_fade_dist2[];
extern char plcarry_push[];
extern char stageview_skip_push[];
}

static int ps4_signbitf(float x) {
    uint32_t bits = 0;
    std::memcpy(&bits, &x, sizeof(bits));
    return static_cast<int>(bits >> 31);
}

namespace {

struct RuntimeSym {
    const char *name;
    const volatile void *addr;
};

#define RT_SYM(s) { #s, reinterpret_cast<const volatile void *>(&(s)) }

static const RuntimeSym kRuntimeSymbols[] = {
    { "__signbitf", reinterpret_cast<void *>(&ps4_signbitf) },
    RT_SYM(backend_photo_requested),
    RT_SYM(ballista_aim_add),
    RT_SYM(buffcycle_reload),
    RT_SYM(buffcycle_tick),
    RT_SYM(camera_aspect),
    RT_SYM(camera_fovy),
    RT_SYM(combowin_begin),
    RT_SYM(combowin_end),
    RT_SYM(combowin_tick),
    RT_SYM(config_live_fix_kerning),
    RT_SYM(emjump_acc),
    RT_SYM(emjump_launch),
    RT_SYM(emjump_pos),
    RT_SYM(emjump_vel),
    RT_SYM(emstall_scale),
    RT_SYM(emsync_filter),
    RT_SYM(emtrace_cmd),
    RT_SYM(emturn_div),
    RT_SYM(emturn_per_update),
    RT_SYM(equipcheck_class),
    RT_SYM(equipcheck_panel_class),
    RT_SYM(equipcheck_swap),
    RT_SYM(evskip_update),
    RT_SYM(fnhook_enter),
    RT_SYM(fnprof_hit),
    RT_SYM(g_fnhook),
    RT_SYM(g_fnprof),
    RT_SYM(g_gpu_pool_size),
    RT_SYM(g_render_size),
    RT_SYM(g_ui_size),
    RT_SYM(hle__ZN2nn4diag6detail10VAbortImplEPKcS3_S3_iPKNS_6ResultEPKNS_2os17UserExceptionInfoES3_St9__va_list),
    RT_SYM(hle___aeabi_idiv),
    RT_SYM(hle___aeabi_idivmod),
    RT_SYM(hle___aeabi_ldivmod),
    RT_SYM(hle___aeabi_memclr8),
    RT_SYM(hle___aeabi_memcpy8),
    RT_SYM(hle___aeabi_memmove8),
    RT_SYM(hle___aeabi_memset8),
    RT_SYM(hle___aeabi_uidivmod),
    RT_SYM(hle___aeabi_uldivmod),
    RT_SYM(hle___divdi3),
    RT_SYM(hle___moddi3),
    RT_SYM(hle___modsi3),
    RT_SYM(hle___udivdi3),
    RT_SYM(hle___udivmoddi4),
    RT_SYM(hle___udivsi3),
    RT_SYM(hle___umoddi3),
    RT_SYM(hle___umodsi3),
    RT_SYM(hle_abort),
    RT_SYM(hle_exit),
    RT_SYM(hle_memcmp),
    RT_SYM(hle_memcpy),
    RT_SYM(hle_memmove),
    RT_SYM(hle_memset),
    RT_SYM(hle_strcmp),
    RT_SYM(hle_strcpy),
    RT_SYM(hle_strlen),
    RT_SYM(hle_strncmp),
    RT_SYM(input_view_weapon_held),
    RT_SYM(input_view_window_press),
    RT_SYM(neon_aesd),
    RT_SYM(neon_aese),
    RT_SYM(neon_aesimc),
    RT_SYM(neon_aesmc),
    RT_SYM(npc_fade_dist2),
    RT_SYM(plcarry_push),
    RT_SYM(rt_bad_return),
    RT_SYM(rt_bkpt),
    RT_SYM(rt_crc32_tab),
    RT_SYM(rt_crc32c_tab),
    RT_SYM(rt_dispatch),
    RT_SYM(rt_svc),
    RT_SYM(rt_ticks),
    RT_SYM(rt_udf),
    RT_SYM(stageview_skip_push),
};

#undef RT_SYM

static void *ps4_resolve_runtime_symbol(const char *name) {
    // Table is kept sorted by ASCII name; simple linear scan over 76 items is
    // only executed once per undefined import at module load time.
    for (const auto &entry : kRuntimeSymbols) {
        if (std::strcmp(entry.name, name) == 0) {
            return const_cast<void *>(entry.addr);
        }
    }
    return nullptr;
}

constexpr size_t kModuleLimit = 256 * 1024 * 1024;

bool inside(uint64_t start, uint64_t length, uint64_t total) {
    return start <= total && length <= total - start;
}

template <class T>
T read_val(const std::vector<char> &bytes, size_t offset) {
    if (!inside(offset, sizeof(T), bytes.size())) {
        throw std::runtime_error("Truncated game module");
    }
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

const char *name_at(const std::string &strings, uint32_t offset) {
    if (offset >= strings.size() || !std::memchr(strings.data() + offset, 0, strings.size() - offset)) {
        throw std::runtime_error("Invalid game module symbol name");
    }
    return strings.data() + offset;
}

class ModuleImage {
public:
    ModuleImage() = default;
    ~ModuleImage() {
        if (memory_) {
            munmap(memory_, size_);
        }
    }
    ModuleImage(const ModuleImage &) = delete;
    ModuleImage &operator=(const ModuleImage &) = delete;

    void *symbol(const char *name, size_t minimum_size = 1) const {
        if (!memory_) return nullptr;
        for (size_t i = 0; i < symbols_.size(); i += sizeof(Elf64_Sym)) {
            Elf64_Sym sym;
            std::memcpy(&sym, symbols_.data() + i, sizeof(sym));
            if (sym.st_shndx != SHN_UNDEF && sym.st_shndx != SHN_ABS &&
                std::strcmp(name_at(strings_, sym.st_name), name) == 0 &&
                sym.st_size >= minimum_size &&
                inside(sym.st_value, sym.st_size, size_)) {
                return static_cast<char *>(memory_) + sym.st_value;
            }
        }
        return nullptr;
    }

    bool load(const char *path, std::string &error) {
        if (memory_) {
            error = "A game module is already loaded";
            return false;
        }
        if (ps4_exec_probe() < 0) {
            error = "PS4 executable-memory probe failed";
            return false;
        }
        char tidy_path[PATH_MAX];
        if (mhgu_ps4_tidy_path(path, tidy_path, sizeof(tidy_path)) < 0) {
            error = std::string("Invalid game module path: ") + std::strerror(errno);
            return false;
        }
        void *mapping = MAP_FAILED;
        size_t span = 0;
        try {
            std::ifstream file(tidy_path, std::ios::binary | std::ios::ate);
            if (!file) {
                throw std::runtime_error(std::string("Missing game module: ") + path);
            }
            const auto length = file.tellg();
            if (length < static_cast<std::streamoff>(sizeof(Elf64_Ehdr)) ||
                length > static_cast<std::streamoff>(kModuleLimit)) {
                throw std::runtime_error("Invalid game module size");
            }
            std::vector<char> bytes(static_cast<size_t>(length));
            file.seekg(0);
            file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            if (!file) {
                throw std::runtime_error("Cannot read game module");
            }

            const auto eh = read_val<Elf64_Ehdr>(bytes, 0);
            if (std::memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 ||
                eh.e_ident[EI_CLASS] != ELFCLASS64 ||
                eh.e_ident[EI_DATA] != ELFDATA2LSB ||
                eh.e_ident[EI_VERSION] != EV_CURRENT ||
                eh.e_type != ET_DYN ||
                eh.e_machine != EM_X86_64 ||
                eh.e_version != EV_CURRENT ||
                eh.e_phentsize != sizeof(Elf64_Phdr) ||
                eh.e_shentsize != sizeof(Elf64_Shdr) ||
                !eh.e_phnum || !eh.e_shnum ||
                !inside(eh.e_phoff, uint64_t(eh.e_phnum) * sizeof(Elf64_Phdr), bytes.size()) ||
                !inside(eh.e_shoff, uint64_t(eh.e_shnum) * sizeof(Elf64_Shdr), bytes.size())) {
                throw std::runtime_error("Unsupported game module format");
            }

            const long raw_page = sysconf(_SC_PAGESIZE);
            const size_t page = (raw_page > 0) ? static_cast<size_t>(raw_page) : 16384;
            if (!page || page > 65536 || (page & (page - 1))) {
                throw std::runtime_error("Invalid page size");
            }

            std::vector<Elf64_Phdr> segments;
            for (unsigned i = 0; i < eh.e_phnum; ++i) {
                auto ph = read_val<Elf64_Phdr>(bytes, eh.e_phoff + i * sizeof(Elf64_Phdr));
                if (ph.p_type == PT_TLS) {
                    throw std::runtime_error("Game module must not contain TLS");
                }
                if (ph.p_type != PT_LOAD) continue;
                if (ph.p_filesz > ph.p_memsz ||
                    !inside(ph.p_offset, ph.p_filesz, bytes.size()) ||
                    !inside(ph.p_vaddr, ph.p_memsz, kModuleLimit) ||
                    (ph.p_flags & ~(PF_R | PF_W | PF_X))) {
                    throw std::runtime_error("Invalid game module segment");
                }
                for (const auto &old : segments) {
                    if (ph.p_vaddr < old.p_vaddr + old.p_memsz &&
                        old.p_vaddr < ph.p_vaddr + ph.p_memsz) {
                        throw std::runtime_error("Overlapping game module segments");
                    }
                }
                segments.push_back(ph);
                span = std::max(span, static_cast<size_t>(ph.p_vaddr + ph.p_memsz));
            }
            if (!span) {
                throw std::runtime_error("Empty game module");
            }
            span = (span + page - 1) & ~(page - 1);

            mapping = mmap(nullptr, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (mapping == MAP_FAILED) {
                throw std::runtime_error(std::string("Cannot allocate game module memory: ") + std::strerror(errno));
            }
            auto *base = static_cast<char *>(mapping);
            for (const auto &ph : segments) {
                std::memcpy(base + ph.p_vaddr, bytes.data() + ph.p_offset, ph.p_filesz);
            }

            auto mapped = [&](uint64_t offset, uint64_t size, bool writable = false) {
                for (const auto &ph : segments) {
                    if ((!writable || (ph.p_flags & PF_W)) &&
                        offset >= ph.p_vaddr &&
                        inside(offset - ph.p_vaddr, size, ph.p_memsz)) {
                        return true;
                    }
                }
                return false;
            };

            std::vector<Elf64_Shdr> sections;
            int dynsym = -1;
            for (unsigned i = 0; i < eh.e_shnum; ++i) {
                auto sh = read_val<Elf64_Shdr>(bytes, eh.e_shoff + i * sizeof(Elf64_Shdr));
                if (sh.sh_type != SHT_NOBITS && !inside(sh.sh_offset, sh.sh_size, bytes.size())) {
                    throw std::runtime_error("Invalid game module section");
                }
                if (sh.sh_type == SHT_DYNSYM) {
                    if (dynsym != -1) {
                        throw std::runtime_error("Multiple game module symbol tables");
                    }
                    dynsym = static_cast<int>(i);
                }
                if ((sh.sh_flags & SHF_ALLOC) && sh.sh_size &&
                    (sh.sh_type == SHT_INIT_ARRAY || sh.sh_type == SHT_FINI_ARRAY || sh.sh_type == SHT_REL)) {
                    throw std::runtime_error("Unsupported game module initialization or relocation");
                }
                sections.push_back(sh);
            }
            if (dynsym < 0) {
                throw std::runtime_error("Missing game module symbols");
            }
            auto syms = sections[dynsym];
            if (syms.sh_entsize != sizeof(Elf64_Sym) || syms.sh_size % sizeof(Elf64_Sym) ||
                syms.sh_link >= sections.size()) {
                throw std::runtime_error("Invalid game module symbol table");
            }
            auto names = sections[syms.sh_link];
            if (names.sh_type != SHT_STRTAB) {
                throw std::runtime_error("Invalid game module string table");
            }
            std::string strings(bytes.data() + names.sh_offset, names.sh_size);

            std::vector<uintptr_t> addresses;
            addresses.reserve(syms.sh_size / sizeof(Elf64_Sym));
            for (size_t off = 0; off < syms.sh_size; off += sizeof(Elf64_Sym)) {
                auto sym = read_val<Elf64_Sym>(bytes, syms.sh_offset + off);
                const char *name = name_at(strings, sym.st_name);
                if (ELF64_ST_TYPE(sym.st_info) == STT_TLS || ELF64_ST_TYPE(sym.st_info) == STT_GNU_IFUNC) {
                    throw std::runtime_error("Unsupported game module symbol type");
                }
                void *host = (sym.st_shndx == SHN_UNDEF || ELF64_ST_BIND(sym.st_info) == STB_WEAK) && *name
                                 ? ps4_resolve_runtime_symbol(name)
                                 : nullptr;
                if (host) {
                    addresses.push_back(reinterpret_cast<uintptr_t>(host));
                } else if (sym.st_shndx == SHN_UNDEF) {
                    if (*name && ELF64_ST_BIND(sym.st_info) != STB_WEAK) {
                        throw std::runtime_error(std::string("Missing runtime symbol: ") + name);
                    }
                    addresses.push_back(0);
                } else if (sym.st_shndx < sections.size() &&
                           mapped(sym.st_value, std::max<uint64_t>(sym.st_size, 1))) {
                    addresses.push_back(reinterpret_cast<uintptr_t>(base + sym.st_value));
                } else {
                    throw std::runtime_error("Invalid game module symbol address");
                }
            }

            for (const auto &sh : sections) {
                if (sh.sh_type != SHT_RELA || !(sh.sh_flags & SHF_ALLOC)) continue;
                if (sh.sh_link != static_cast<unsigned>(dynsym) ||
                    sh.sh_entsize != sizeof(Elf64_Rela) ||
                    sh.sh_size % sizeof(Elf64_Rela)) {
                    throw std::runtime_error("Invalid game module relocation table");
                }
                for (size_t off = 0; off < sh.sh_size; off += sizeof(Elf64_Rela)) {
                    auto rel = read_val<Elf64_Rela>(bytes, sh.sh_offset + off);
                    const auto type = ELF64_R_TYPE(rel.r_info);
                    const auto index = ELF64_R_SYM(rel.r_info);
                    if (type == R_X86_64_NONE) continue;
                    if (!mapped(rel.r_offset, 8, true) || index >= addresses.size()) {
                        throw std::runtime_error("Invalid game module relocation target");
                    }
                    uint64_t value = 0;
                    if (type == R_X86_64_RELATIVE) {
                        if (index || rel.r_addend < 0 || !mapped(static_cast<uint64_t>(rel.r_addend), 1)) {
                            throw std::runtime_error("Invalid relative game module relocation");
                        }
                        value = reinterpret_cast<uintptr_t>(base) + static_cast<uint64_t>(rel.r_addend);
                    } else if (type == R_X86_64_64) {
                        value = addresses[index] + static_cast<uint64_t>(rel.r_addend);
                    } else if (type == R_X86_64_GLOB_DAT || type == R_X86_64_JUMP_SLOT) {
                        value = addresses[index];
                    } else {
                        throw std::runtime_error("Unsupported game module relocation type: " + std::to_string(type));
                    }
                    std::memcpy(base + rel.r_offset, &value, 8);
                }
            }

            // Strict W^X: apply final per-page permissions after all relocations complete.
            std::vector<int> permissions(span / page, 0);
            for (const auto &ph : segments) {
                const int bits = ((ph.p_flags & PF_R) ? PROT_READ : 0) |
                                 ((ph.p_flags & PF_W) ? PROT_WRITE : 0) |
                                 ((ph.p_flags & PF_X) ? PROT_EXEC : 0);
                for (size_t i = ph.p_vaddr / page; i < (ph.p_vaddr + ph.p_memsz + page - 1) / page; ++i) {
                    permissions[i] |= bits;
                }
            }
            for (size_t i = 0; i < permissions.size(); ++i) {
                if ((permissions[i] & (PROT_WRITE | PROT_EXEC)) == (PROT_WRITE | PROT_EXEC)) {
                    throw std::runtime_error("Game module segments share a writable executable page");
                }
                if (mprotect(base + i * page, page, permissions[i]) != 0) {
                    throw std::runtime_error(std::string("Cannot protect game module memory: ") + std::strerror(errno));
                }
            }

            // Skip .eh_frame registration: mhgugame.so is pure C with no exceptions,
            // and __register_frame/__deregister_frame are not exported by eboot.elf.

            symbols_.assign(bytes.data() + syms.sh_offset, syms.sh_size);
            strings_ = std::move(strings);
            memory_ = mapping;
            size_ = span;
            std::fprintf(stderr, "[ps4-loader] mapped %s (%zu MiB span, %zu pages)\n",
                         path, span / (1024 * 1024), permissions.size());
            return true;
        } catch (const std::exception &ex) {
            if (mapping != MAP_FAILED) {
                munmap(mapping, span);
            }
            error = ex.what();
            return false;
        }
    }

private:
    void *memory_ = nullptr;
    size_t size_ = 0;
    std::string symbols_;
    std::string strings_;
};

// Module-lifetime instance so mapped code outlives all guest threads.
static ModuleImage g_game_image;

} // namespace

extern "C" bool ps4_gamelib_load(const char *path, const void **out_tables, const uint32_t **out_cpu_needs,
                                 char *why, size_t why_size) {
    if (!path || !out_tables) {
        if (why && why_size) std::snprintf(why, why_size, "Invalid gamelib loader arguments");
        return false;
    }
    std::string error;
    if (!g_game_image.load(path, error)) {
        if (why && why_size) std::snprintf(why, why_size, "%s", error.c_str());
        return false;
    }
    auto entry = reinterpret_cast<GameLibEntry>(g_game_image.symbol(GAMELIB_ENTRY, 1));
    if (!entry) {
        if (why && why_size) std::snprintf(why, why_size, "%s: missing %s export", path, GAMELIB_ENTRY);
        return false;
    }
    if (out_cpu_needs) {
        *out_cpu_needs = reinterpret_cast<const uint32_t *>(g_game_image.symbol(GAMELIB_CPU_NEEDS, sizeof(uint32_t)));
    }
    const GameLibTables *t = entry();
    if (!t) {
        if (why && why_size) std::snprintf(why, why_size, "%s: %s returned NULL", path, GAMELIB_ENTRY);
        return false;
    }
    *out_tables = t;
    return true;
}
