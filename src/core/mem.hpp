#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace esp {

constexpr uint32_t ELF_MAGIC = 0x464C457Fu;
constexpr const char *GAME_PACKAGE = "com.dts.freefireth";

class Memory {
public:
    virtual ~Memory() = default;
    virtual bool read(uint64_t addr, void *buf, size_t len) const = 0;
};

struct MapRange {
    uint64_t start = 0;
    uint64_t end = 0;
    uint64_t offset = 0;
    bool exec = false;
};

class ProcessMem final : public Memory {
public:
    ProcessMem() = default;
    ~ProcessMem() override;
    ProcessMem(const ProcessMem &) = delete;
    ProcessMem &operator=(const ProcessMem &) = delete;
    ProcessMem(ProcessMem &&other) noexcept;
    ProcessMem &operator=(ProcessMem &&other) noexcept;

    bool connect(int pid, std::string &err);

    bool read(uint64_t addr, void *buf, size_t len) const override;
    bool read_bytes(uint64_t addr, void *buf, size_t len) const { return read(addr, buf, len); }
    bool write(uint64_t addr, const void *buf, size_t len);
    bool write_bytes(uint64_t addr, const void *buf, size_t len) {
        return write(addr, buf, len);
    }

    bool read_u8(uint64_t addr, uint8_t &out) const;
    bool read_u32(uint64_t addr, uint32_t &out) const;
    bool read_i32(uint64_t addr, int32_t &out) const;
    bool read_u64(uint64_t addr, uint64_t &out) const;
    bool read_f32(uint64_t addr, float &out) const;

    bool in_exec(uint64_t addr) const;
    bool resolve_rva(uint64_t rva, uint64_t &addr, const char **mode = nullptr) const;

    int pid = 0;
    int fd = -1;
    int write_fd = -1;
    uint64_t base = 0;
    std::vector<MapRange> lib_maps;
    std::vector<std::pair<uint64_t, uint64_t>> exec_ranges;

private:
    void close_fd();
};

std::vector<int> find_game_pids();
bool is_user_ptr(uint64_t addr);

} // namespace esp
