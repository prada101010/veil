#include "core/mem.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <sys/uio.h>
#include <unistd.h>

namespace esp {

ProcessMem::~ProcessMem() {
    close_fd();
}

ProcessMem::ProcessMem(ProcessMem &&other) noexcept
    : pid(other.pid), fd(other.fd), write_fd(other.write_fd), base(other.base),
      lib_maps(std::move(other.lib_maps)), exec_ranges(std::move(other.exec_ranges)),
      lib_bases(std::move(other.lib_bases)) {
    other.pid = 0;
    other.fd = -1;
    other.write_fd = -1;
    other.base = 0;
}

ProcessMem &ProcessMem::operator=(ProcessMem &&other) noexcept {
    if (this != &other) {
        close_fd();
        pid = other.pid;
        fd = other.fd;
        write_fd = other.write_fd;
        base = other.base;
        lib_maps = std::move(other.lib_maps);
        exec_ranges = std::move(other.exec_ranges);
        lib_bases = std::move(other.lib_bases);
        other.pid = 0;
        other.fd = -1;
        other.write_fd = -1;
        other.base = 0;
    }
    return *this;
}

void ProcessMem::close_fd() {
    if (fd >= 0) {
        close(fd);
    }
    if (write_fd >= 0) {
        close(write_fd);
    }
    fd = -1;
    write_fd = -1;
}

static bool parse_hex_range(const std::string &text, uint64_t &start, uint64_t &end) {
    auto dash = text.find('-');
    if (dash == std::string::npos) {
        return false;
    }
    char *endp = nullptr;
    errno = 0;
    uint64_t a = std::strtoull(text.substr(0, dash).c_str(), &endp, 16);
    if (errno != 0 || endp == nullptr || *endp != '\0') {
        return false;
    }
    errno = 0;
    uint64_t b = std::strtoull(text.substr(dash + 1).c_str(), &endp, 16);
    if (errno != 0 || endp == nullptr || *endp != '\0') {
        return false;
    }
    start = a;
    end = b;
    return end > start;
}

bool ProcessMem::connect(int target_pid, std::string &err) {
    close_fd();
    *this = ProcessMem();
    if (target_pid <= 0) {
        err = "pid tidak valid";
        return false;
    }

    std::ifstream maps("/proc/" + std::to_string(target_pid) + "/maps");
    if (!maps) {
        err = "baca maps pid " + std::to_string(target_pid) + " gagal";
        return false;
    }

    std::vector<MapRange> lib_maps_found;
    std::string line;
    while (std::getline(maps, line)) {
        std::istringstream iss(line);
        std::string range, perms, offset_text, dev, inode;
        if (!(iss >> range >> perms >> offset_text >> dev >> inode)) {
            continue;
        }
        std::string path;
        std::getline(iss, path);
        size_t first = path.find_first_not_of(' ');
        if (first == std::string::npos) {
            continue;
        }
        path = path.substr(first);
        if (path.find("libil2cpp.so") == std::string::npos) {
            continue;
        }
        MapRange m;
        if (!parse_hex_range(range, m.start, m.end)) {
            continue;
        }
        char *endp = nullptr;
        m.offset = std::strtoull(offset_text.c_str(), &endp, 16);
        m.exec = perms.size() >= 3 && perms[2] == 'x';
        lib_maps_found.push_back(m);
    }
    if (lib_maps_found.empty()) {
        err = "libil2cpp.so tidak ditemukan di maps pid " + std::to_string(target_pid);
        return false;
    }

    int mem_fd = open(("/proc/" + std::to_string(target_pid) + "/mem").c_str(),
                      O_RDONLY | O_CLOEXEC);
    if (mem_fd < 0) {
        err = "buka /proc/" + std::to_string(target_pid) + "/mem gagal (root?): " +
              std::strerror(errno);
        return false;
    }

    pid = target_pid;
    fd = mem_fd;

    uint64_t lowest = UINT64_MAX;
    uint64_t candidate_base = UINT64_MAX;
    for (const auto &m : lib_maps_found) {
        lowest = std::min(lowest, m.start);
        candidate_base = std::min(candidate_base, m.start >= m.offset ? m.start - m.offset : 0);
    }

    // Satu ELF bisa punya beberapa mapping (LOAD normal + segmen tambahan). Cari
    // setiap salinan dari map file-offset 0 yang berisi ELF magic.
    std::vector<uint64_t> bases;
    for (const auto &m : lib_maps_found) {
        if (m.offset != 0) {
            continue;
        }
        uint32_t magic = 0;
        if (read_u32(m.start, magic) && magic == ELF_MAGIC) {
            bases.push_back(m.start);
        }
    }
    if (bases.empty()) {
        uint32_t magic = 0;
        if (read_u32(candidate_base, magic) && magic == ELF_MAGIC) {
            bases.push_back(candidate_base);
        } else if (read_u32(lowest, magic) && magic == ELF_MAGIC) {
            bases.push_back(lowest);
        }
    }
    if (bases.empty()) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "ELF magic tidak cocok di base 0x%llX",
                      static_cast<unsigned long long>(candidate_base));
        err = buf;
        close_fd();
        pid = 0;
        return false;
    }
    std::sort(bases.begin(), bases.end());
    bases.erase(std::unique(bases.begin(), bases.end()), bases.end());

    auto base_ready = [&](uint64_t b) {
        uint64_t table = 0;
        return read_u64(b + RVA_IL2CPP_TYPE_INFO_TABLE, table) && is_user_ptr(table) &&
               (table & 7) == 0;
    };

    auto groups = group_lib_instances(lib_maps_found, bases);
    int chosen = -1;
    for (size_t i = 0; i < groups.size(); ++i) {
        bool has_exec = false;
        for (const auto &m : groups[i]) {
            if (m.exec) {
                has_exec = true;
                break;
            }
        }
        if (!has_exec) {
            continue;
        }
        if (base_ready(bases[i])) {
            chosen = static_cast<int>(i);
            break;
        }
        if (chosen < 0) {
            chosen = static_cast<int>(i);
        }
    }
    if (chosen < 0) {
        err = "libil2cpp.so tidak punya segmen executable";
        close_fd();
        pid = 0;
        return false;
    }

    base = bases[static_cast<size_t>(chosen)];
    lib_maps = std::move(groups[static_cast<size_t>(chosen)]);
    for (const auto &m : lib_maps) {
        if (m.exec) {
            exec_ranges.emplace_back(m.start, m.end);
        }
    }
    lib_bases = std::move(bases);
    return true;
}

std::vector<std::vector<MapRange>> group_lib_instances(
    const std::vector<MapRange> &maps, const std::vector<uint64_t> &bases) {
    std::vector<std::vector<MapRange>> groups(bases.size());
    for (const auto &m : maps) {
        size_t best = bases.size();
        for (size_t i = 0; i < bases.size(); ++i) {
            if (m.start < bases[i] || m.start - bases[i] >= 0x10000000ULL) {
                continue;
            }
            if (best == bases.size() || bases[i] > bases[best]) {
                best = i;
            }
        }
        if (best < bases.size()) {
            groups[best].push_back(m);
        }
    }
    return groups;
}

bool il2cpp_metadata_ready(const ProcessMem &mem) {
    if (mem.base < 0x1000) {
        return false;
    }
    uint64_t table = 0;
    return mem.read_u64(mem.base + RVA_IL2CPP_TYPE_INFO_TABLE, table) &&
           is_user_ptr(table) && (table & 7) == 0;
}

bool ProcessMem::read(uint64_t addr, void *buf, size_t len) const {
    if (fd < 0 || buf == nullptr || len == 0) {
        return len == 0 && fd >= 0;
    }
    if (addr < 0x1000 || addr > UINT64_MAX - len) {
        return false;
    }
    uint8_t *out = static_cast<uint8_t *>(buf);
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, out + done, len - done,
                          static_cast<off_t>(addr + done));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

bool ProcessMem::write(uint64_t addr, const void *buf, size_t len) {
    if (buf == nullptr || len == 0 || pid <= 0) {
        return false;
    }
    if (addr < 0x1000 || addr > UINT64_MAX - len) {
        return false;
    }
    if (write_fd < 0) {
        // Dibuka malas: mode --diag/--once dan overlay tanpa silent aim tetap read-only.
        write_fd = open(("/proc/" + std::to_string(pid) + "/mem").c_str(),
                        O_RDWR | O_CLOEXEC);
    }
    if (write_fd >= 0) {
        const uint8_t *in = static_cast<const uint8_t *>(buf);
        size_t done = 0;
        bool ok = true;
        while (done < len) {
            ssize_t n = pwrite(write_fd, in + done, len - done,
                               static_cast<off_t>(addr + done));
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                ok = false;
                break;
            }
            if (n == 0) {
                ok = false;
                break;
            }
            done += static_cast<size_t>(n);
        }
        if (ok) {
            return true;
        }
    }
    // Beberapa ROM menolak open /proc/pid/mem O_RDWR; process_vm_writev
    // menulis langsung ke mapping writable tanpa file descriptor.
    size_t done = 0;
    while (done < len) {
        iovec local{const_cast<uint8_t *>(static_cast<const uint8_t *>(buf) + done),
                    len - done};
        iovec remote{reinterpret_cast<void *>(addr + done), len - done};
        ssize_t n = process_vm_writev(pid, &local, 1, &remote, 1, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

bool ProcessMem::read_u8(uint64_t addr, uint8_t &out) const {
    return read(addr, &out, sizeof(out));
}

bool ProcessMem::read_u32(uint64_t addr, uint32_t &out) const {
    uint8_t b[4];
    if (!read(addr, b, sizeof(b))) {
        return false;
    }
    out = static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) |
          (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24);
    return true;
}

bool ProcessMem::read_i32(uint64_t addr, int32_t &out) const {
    uint32_t v = 0;
    if (!read_u32(addr, v)) {
        return false;
    }
    out = static_cast<int32_t>(v);
    return true;
}

bool ProcessMem::read_u64(uint64_t addr, uint64_t &out) const {
    uint8_t b[8];
    if (!read(addr, b, sizeof(b))) {
        return false;
    }
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(b[i]) << (i * 8);
    }
    out = v;
    return true;
}

bool ProcessMem::read_f32(uint64_t addr, float &out) const {
    uint32_t bits = 0;
    if (!read_u32(addr, bits)) {
        return false;
    }
    std::memcpy(&out, &bits, sizeof(out));
    return true;
}

bool ProcessMem::in_exec(uint64_t addr) const {
    for (const auto &r : exec_ranges) {
        if (addr >= r.first && addr < r.second) {
            return true;
        }
    }
    return false;
}

bool ProcessMem::resolve_rva(uint64_t rva, uint64_t &addr, const char **mode) const {
    uint64_t va = base + rva;
    if (in_exec(va)) {
        addr = va;
        if (mode) {
            *mode = "va";
        }
        return true;
    }
    for (const auto &m : lib_maps) {
        if (!m.exec) {
            continue;
        }
        uint64_t len = m.end - m.start;
        if (rva >= m.offset && rva < m.offset + len) {
            uint64_t candidate = m.start + (rva - m.offset);
            if (in_exec(candidate)) {
                addr = candidate;
                if (mode) {
                    *mode = "fileoff";
                }
                return true;
            }
        }
    }
    return false;
}

std::vector<int> find_game_pids() {
    std::vector<int> exact;
    std::vector<int> partial;
    DIR *dir = opendir("/proc");
    if (!dir) {
        return {};
    }
    const std::string prefix = std::string(GAME_PACKAGE) + ":";
    while (dirent *entry = readdir(dir)) {
        const char *name = entry->d_name;
        if (!*name) {
            continue;
        }
        bool digits = true;
        for (const char *p = name; *p; ++p) {
            if (*p < '0' || *p > '9') {
                digits = false;
                break;
            }
        }
        if (!digits) {
            continue;
        }
        int pid = std::atoi(name);
        if (pid <= 0) {
            continue;
        }
        std::string path = "/proc/" + std::to_string(pid) + "/cmdline";
        int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        char buf[512];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) {
            continue;
        }
        buf[n] = '\0';
        std::string first(buf);
        if (first == GAME_PACKAGE) {
            exact.push_back(pid);
        } else if (first.rfind(prefix, 0) == 0) {
            partial.push_back(pid);
        }
    }
    closedir(dir);
    std::sort(exact.begin(), exact.end());
    std::sort(partial.begin(), partial.end());
    exact.insert(exact.end(), partial.begin(), partial.end());
    return exact;
}

bool is_user_ptr(uint64_t addr) {
    return addr >= 0x1000 && addr < 0x0000800000000000ULL;
}

} // namespace esp
