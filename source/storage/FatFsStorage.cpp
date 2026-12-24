#ifdef ARDUINO_ARCH_ESP32

#include "storage/FatFsStorage.h"
#include "ff.h"
#include "util/ILog.h"
#include "util/ISpiLock.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace
{
/**
 * A card pulled without Eject fails every call, and every failing call holds the bus that the display and the
 * radio share through the card driver's waits. After this many calls in a row that failed with an I/O error the
 * storage counts as gone until it is mounted again.
 */
constexpr uint8_t c_lostAfter = 3;

// the card or the link to it failed, as opposed to a name that does not exist and the like
bool cardFault(int result)
{
    return result == FR_DISK_ERR || result == FR_NOT_READY || result == FR_INVALID_OBJECT || result == FR_NOT_ENABLED;
}
} // namespace

class FatFsFile : public IFile
{
  public:
    FatFsFile(FatFsStorage &owner, FIL *fil) : owner(owner), fil(fil) {}

    ~FatFsFile() override
    {
        ISpiLock::Guard bus;
        std::lock_guard<std::mutex> io(owner.ioLock);
        close();
        owner.files.erase(std::remove(owner.files.begin(), owner.files.end(), this), owner.files.end());
    }

    int32_t read(void *buf, uint32_t len) override
    {
        ISpiLock::Guard bus;
        std::lock_guard<std::mutex> io(owner.ioLock);
        UINT n = 0;
        if (!fil || !owner.usable())
            return -1;
        // a file keeps its first error and returns it without asking the card: only a new one counts. FatFs checks
        // the card (FR_INVALID_OBJECT) before it returns the kept error, so that result is always new
        const bool fresh = !fil->err;
        const FRESULT res = f_read(fil, buf, len, &n);
        owner.note(res, fresh || res == FR_INVALID_OBJECT);
        if (res != FR_OK)
            return -1;
        return (int32_t)n;
    }

    int32_t write(const void *buf, uint32_t len) override
    {
        ISpiLock::Guard bus;
        std::lock_guard<std::mutex> io(owner.ioLock);
        UINT n = 0;
        if (!fil || !owner.usable())
            return -1;
        const bool fresh = !fil->err;
        const FRESULT res = f_write(fil, buf, len, &n);
        owner.note(res, fresh || res == FR_INVALID_OBJECT);
        if (res != FR_OK)
            return -1;
        return (int32_t)n;
    }

    bool seek(uint64_t pos) override
    {
        ISpiLock::Guard bus;
        std::lock_guard<std::mutex> io(owner.ioLock);
        // FSIZE_t is 32 bit unless FatFs was built with exFAT
        if (!fil || !owner.usable() || pos > (uint64_t)(FSIZE_t)-1)
            return false;
        const bool fresh = !fil->err;
        const FRESULT res = f_lseek(fil, (FSIZE_t)pos);
        owner.note(res, fresh || res == FR_INVALID_OBJECT);
        // f_lseek clamps past EOF instead of failing, so confirm where we landed
        return res == FR_OK && (uint64_t)f_tell(fil) == pos;
    }

    uint64_t size(void) override
    {
        std::lock_guard<std::mutex> io(owner.ioLock);
        return fil ? (uint64_t)f_size(fil) : 0;
    }

    // caller holds ioLock
    void close(void)
    {
        if (fil) {
            f_close(fil);
            free(fil);
            fil = nullptr;
        }
    }

  private:
    FatFsStorage &owner;
    FIL *fil;
};

FatFsStorage::FatFsStorage(std::unique_ptr<ISdBus> bus) : bus(std::move(bus)) {}

FatFsStorage::~FatFsStorage()
{
    ISpiLock::Guard guard;
    release();
}

void FatFsStorage::release(void)
{
    {
        std::lock_guard<std::mutex> io(ioLock);
        for (FatFsFile *file : files)
            file->close();
    }
    if (mounted) {
        bus->unmount();
        mounted = false;
    }
    lost = false;
    cardErrors = 0;
    gen++;
}

void FatFsStorage::note(int result, bool fresh)
{
    if (!cardFault(result)) {
        cardErrors = 0;
        return;
    }
    if (!fresh || lost || ++cardErrors < c_lostAfter)
        return;
    // the volume stays mounted underneath until the next mount() or eject() closes it from outside a file call
    lost = true;
    gen++; // open files and the view learn that the card is gone
    ILOG_WARN("SD card stopped answering (%d calls failed in a row, last %d): taken as gone until mounted again",
              (int)cardErrors, result);
}

std::string FatFsStorage::fatPath(const char *path) const
{
    std::string p(1, (char)('0' + bus->drive()));
    p += ':';
    if (!path || path[0] != '/')
        p += '/';
    if (path)
        p += path;
    while (p.size() > 3 && p.back() == '/')
        p.pop_back();
    return p;
}

IStorage::Status FatFsStorage::mount(void)
{
    ISpiLock::Guard guard;
    release();
    Status status = bus->mount(false);
    mounted = status == Status::Ok;
    return status;
}

bool FatFsStorage::eject(void)
{
    ISpiLock::Guard guard;
    if (!mounted)
        return false;
    release();
    return true;
}

bool FatFsStorage::format(void)
{
    ISpiLock::Guard guard;
    release();
    mounted = bus->mount(true) == Status::Ok;
    return mounted;
}

bool FatFsStorage::info(StorageInfo &out)
{
    ISpiLock::Guard guard;
    if (!usable())
        return false;
    FATFS *fs = nullptr;
    DWORD freeClusters = 0;
    char drv[3] = {(char)('0' + bus->drive()), ':', '\0'};
    const FRESULT res = f_getfree(drv, &freeClusters, &fs);
    note(res);
    if (res != FR_OK || !fs)
        return false;
#if FF_MAX_SS != FF_MIN_SS
    uint64_t clusterBytes = (uint64_t)fs->csize * fs->ssize;
#else
    uint64_t clusterBytes = (uint64_t)fs->csize * FF_MAX_SS;
#endif
    out = StorageInfo();
    out.card = bus->cardType();
    out.fat = fs->fs_type == FS_EXFAT   ? StorageInfo::eExFat
              : fs->fs_type == FS_FAT32 ? StorageInfo::eFat32
              : fs->fs_type != 0        ? StorageInfo::eFat16
                                        : StorageInfo::eNA;
    out.size = (uint64_t)(fs->n_fatent - 2) * clusterBytes;
    out.free = (uint64_t)freeClusters * clusterBytes;
    out.used = out.size - out.free;
    return true;
}

std::unique_ptr<IFile> FatFsStorage::open(const char *path, OpenMode mode)
{
    ISpiLock::Guard guard;
    if (!usable() || !path)
        return nullptr;
    // FIL embeds a sector cache of FF_MAX_SS bytes, so it never goes on the stack
    FIL *fil = (FIL *)malloc(sizeof(FIL));
    if (!fil)
        return nullptr;
    BYTE flags = mode == OpenMode::Read    ? FA_READ
                 : mode == OpenMode::Write ? (BYTE)(FA_WRITE | FA_CREATE_ALWAYS)
                                           : (BYTE)(FA_WRITE | FA_OPEN_APPEND);
    const FRESULT res = f_open(fil, fatPath(path).c_str(), flags);
    note(res);
    if (res != FR_OK) {
        free(fil);
        return nullptr;
    }
    FatFsFile *file = new FatFsFile(*this, fil);
    std::lock_guard<std::mutex> io(ioLock);
    files.push_back(file);
    return std::unique_ptr<IFile>(file);
}

bool FatFsStorage::exists(const char *path)
{
    ISpiLock::Guard guard;
    if (!usable())
        return false;
    std::string p = fatPath(path);
    if (p.size() <= 3) // the root has no directory entry
        return true;
    FILINFO fno;
    const FRESULT res = f_stat(p.c_str(), &fno);
    note(res);
    return res == FR_OK;
}

bool FatFsStorage::mkdir(const char *path)
{
    ISpiLock::Guard guard;
    if (!usable())
        return false;
    std::string p = fatPath(path);
    if (p.size() <= 3)
        return true;
    for (size_t pos = 3; pos <= p.size(); pos++) {
        if (pos == p.size() || p[pos] == '/') {
            FRESULT res = f_mkdir(p.substr(0, pos).c_str());
            if (res != FR_OK && res != FR_EXIST) {
                note(res);
                return false;
            }
        }
    }
    note(FR_OK);
    return true;
}

bool FatFsStorage::remove(const char *path)
{
    ISpiLock::Guard guard;
    if (!usable())
        return false;
    const FRESULT res = f_unlink(fatPath(path).c_str());
    note(res);
    return res == FR_OK;
}

bool FatFsStorage::rename(const char *from, const char *to)
{
    ISpiLock::Guard guard;
    if (!usable())
        return false;
    f_unlink(fatPath(to).c_str());
    const FRESULT res = f_rename(fatPath(from).c_str(), fatPath(to).c_str());
    note(res);
    return res == FR_OK;
}

bool FatFsStorage::list(const char *dir, const std::function<void(const char *name, bool isDir)> &cb)
{
    ISpiLock::Guard guard;
    if (!usable())
        return false;
    FF_DIR d;
    FRESULT res = f_opendir(&d, fatPath(dir).c_str());
    if (res != FR_OK) {
        note(res);
        return false;
    }
    FILINFO fno;
    while ((res = f_readdir(&d, &fno)) == FR_OK && fno.fname[0])
        cb(fno.fname, (fno.fattrib & AM_DIR) != 0);
    f_closedir(&d);
    note(res);
    return true;
}

fs::FS *FatFsStorage::arduinoFS(void)
{
    return usable() ? bus->arduinoFS() : nullptr;
}

#endif
