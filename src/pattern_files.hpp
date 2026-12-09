#pragma once

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

namespace step32 {

constexpr int patternSlots = 32;
enum class Recall { LegacyCombined, Midi, Patch, Project };
enum class PatternStatus { Ready, Saved, Loaded, Empty, NoDrive, Invalid, Failed, BankMissing, VoiceLoaded, UserBankMissing };

class PatternFiles {
public:
    void locate(const void* anchor)
    {
        Dl_info info{};
        std::array<char, PATH_MAX> path{};
        if (!dladdr(anchor, &info) || !info.dli_fname || !realpath(info.dli_fname, path.data())) return;
        auto* rootEnd = std::strstr(path.data(), "/VST2 Plugins/");
        if (!rootEnd) return;
        *rootEnd = '\0';
        const auto n = std::snprintf(folder_.data(), folder_.size(), "%s/Vulquencer Patterns", path.data());
        if (n < 0 || size_t(n) >= folder_.size()) folder_[0] = '\0';
        const auto old = std::snprintf(fmFolder_.data(), fmFolder_.size(), "%s/FMQuencer Patterns", path.data());
        if (old < 0 || size_t(old) >= fmFolder_.size()) fmFolder_[0] = '\0';
    }

    bool located() const { return folder_[0] != '\0'; }

    PatternStatus save(Recall kind, int slot, const uint8_t* data, size_t size) const
    {
        if (!located()) return PatternStatus::NoDrive;
        if (mkdir(folder_.data(), 0775) != 0 && errno != EEXIST) return PatternStatus::Failed;
        const int dir = openFolder(folder_.data());
        if (dir < 0) return PatternStatus::Failed;

        char file[24], temp[48];
        filename(kind, slot, file);
        std::snprintf(temp, sizeof(temp), ".pattern-%ld-%u.tmp", long(getpid()), serial_.fetch_add(1));
        const int fd = openat(dir, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0664);
        if (fd < 0) {
            close(dir);
            return PatternStatus::Failed;
        }
        bool ok = writeAll(fd, data, size) && fsync(fd) == 0;
        if (close(fd) != 0) ok = false;
        if (ok) ok = renameat(dir, temp, dir, file) == 0;
        if (ok) fsync(dir); // Some removable-drive filesystems do not support directory sync.
        else unlinkat(dir, temp, 0);
        close(dir);
        return ok ? PatternStatus::Saved : PatternStatus::Failed;
    }

    PatternStatus load(Recall kind, int slot, uint8_t* data, size_t capacity, size_t& size) const
    {
        char file[24];
        filename(kind, slot, file);
        return readFile(file, data, capacity, size);
    }

    PatternStatus loadLegacyMidi(int slot, uint8_t* data, size_t capacity, size_t& size) const
    {
        char file[24];
        std::snprintf(file, sizeof(file), "Pattern-%02u.vqp", unsigned(slot) % 100);
        return readFile(file, data, capacity, size);
    }

    PatternStatus readFile(const char* file, uint8_t* data, size_t capacity, size_t& size) const
    {
        if (!located()) return PatternStatus::NoDrive;
        const auto status = readFrom(folder_.data(), file, data, capacity, size);
        if (status == PatternStatus::Empty && fmFolder_[0])
            return readFrom(fmFolder_.data(), file, data, capacity, size);
        return status;
    }

private:
    static PatternStatus readFrom(const char* folder, const char* file, uint8_t* data, size_t capacity, size_t& size)
    {
        const int dir = openFolder(folder);
        if (dir < 0) return errno == ENOENT ? PatternStatus::Empty : PatternStatus::Failed;
        const int fd = openat(dir, file, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        const int error = errno;
        close(dir);
        if (fd < 0) return error == ENOENT ? PatternStatus::Empty : PatternStatus::Failed;
        struct stat st{};
        const bool valid = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 &&
                           static_cast<uint64_t>(st.st_size) <= capacity;
        if (!valid) {
            close(fd);
            return PatternStatus::Invalid;
        }
        size = 0;
        bool ok = true;
        while (size < capacity) {
            const auto n = read(fd, data + size, capacity - size);
            if (n > 0) size += n;
            else if (n == 0) break;
            else if (errno != EINTR) { ok = false; break; }
        }
        close(fd);
        if (!ok) return PatternStatus::Failed;
        return size == static_cast<uint64_t>(st.st_size) ? PatternStatus::Loaded : PatternStatus::Invalid;
    }

    static int openFolder(const char* folder) { return openat(AT_FDCWD, folder, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC); }

    static void filename(Recall kind, int slot, char (&file)[24])
    {
        constexpr const char* formats[] = {"Pattern-%02u.fqp", "MIDI-%02u.fqs", "Patch-%02u.fqv"};
        std::snprintf(file, sizeof(file), formats[unsigned(kind)], unsigned(slot) % 100);
    }

    static bool writeAll(int fd, const uint8_t* data, size_t size)
    {
        while (size) {
            const auto n = write(fd, data, size);
            if (n > 0) { data += n; size -= n; }
            else if (n == 0 || errno != EINTR) return false;
        }
        return true;
    }

    inline static std::atomic<unsigned> serial_{0};
    std::array<char, PATH_MAX> folder_{}, fmFolder_{};
};

}
