// WLED's file system: a folder on the Bevel OS drive (WLED_ROOT). Files are the C library's, as the OS
// gives them to programs; folder listings come from the OS (bevel.h dir_list).
#include "Arduino.h"
#include <sys/stat.h>

LittleFSFS LittleFS;

namespace fs {

void full_path(const char *path, char *out, int size)
{
    if (!path) path = "/";
    while (*path == '/') path++;
    snprintf(out, size, "%s/%s", WLED_ROOT, path);
    int n = strlen(out);
    if (n > 1 && out[n - 1] == '/') out[n - 1] = 0;
}

struct FileImpl {
    int refs = 1;
    FILE *f = nullptr;
    bool dir = false;
    char path[128] = "";      // as WLED names it: "/presets.json"
    const char *name = "";    // the last part of path
    char *list = nullptr;     // a folder's entries, one per line
    char *next = nullptr;
};

static void impl_close(FileImpl *p)
{
    if (p->f) { fclose(p->f); p->f = nullptr; }
    free(p->list);
    p->list = p->next = nullptr;
}

File::File(const File &o) : _p(o._p) { if (_p) _p->refs++; }
File &File::operator=(const File &o)
{
    if (o._p) o._p->refs++;
    if (_p && --_p->refs == 0) { impl_close(_p); delete _p; }
    _p = o._p;
    return *this;
}
File::~File() { if (_p && --_p->refs == 0) { impl_close(_p); delete _p; } }

size_t File::write(uint8_t c) { return write(&c, 1); }
size_t File::write(const uint8_t *buf, size_t size) { return _p && _p->f ? fwrite(buf, 1, size, _p->f) : 0; }
size_t File::read(uint8_t *buf, size_t size) { return _p && _p->f ? fread(buf, 1, size, _p->f) : 0; }
int File::read() { uint8_t c; return read(&c, 1) == 1 ? c : -1; }
int File::peek()
{
    int c = read();
    if (c >= 0) fseek(_p->f, -1, SEEK_CUR);
    return c;
}
int File::available() { return _p && _p->f ? (int)(size() - position()) : 0; }
void File::flush() { if (_p && _p->f) fflush(_p->f); }
bool File::seek(uint32_t pos, SeekMode mode)
{
    if (!_p || !_p->f) return false;
    return fseek(_p->f, (long)pos, mode == SeekCur ? SEEK_CUR : mode == SeekEnd ? SEEK_END : SEEK_SET) == 0;
}
size_t File::position() const { return _p && _p->f ? (size_t)ftell(_p->f) : 0; }
size_t File::size() const
{
    if (!_p || !_p->f) return 0;
    long here = ftell(_p->f);
    fseek(_p->f, 0, SEEK_END);
    long end = ftell(_p->f);
    fseek(_p->f, here, SEEK_SET);
    return end < 0 ? 0 : (size_t)end;
}
void File::close() { if (_p) impl_close(_p); }
File::operator bool() const { return _p && (_p->f || _p->dir); }
const char *File::name() const { return _p ? _p->name : ""; }
const char *File::path() const { return _p ? _p->path : ""; }
bool File::isDirectory() const { return _p && _p->dir; }
void File::rewindDirectory() { if (_p) _p->next = _p->list; }

File File::openNextFile(const char *mode)
{
    if (!_p || !_p->dir || !_p->next || !*_p->next) return File();
    char *line = _p->next;
    char *nl = strchr(line, '\n');
    if (nl) { *nl = 0; _p->next = nl + 1; } else _p->next = line + strlen(line);
    char sub[128];
    int base = strlen(_p->path);
    snprintf(sub, sizeof(sub), "%s%s%s", _p->path, base && _p->path[base - 1] == '/' ? "" : "/", line);
    int n = strlen(sub);
    if (n > 1 && sub[n - 1] == '/') sub[n - 1] = 0;   // a folder
    return LittleFS.open(sub, mode);
}

// ---------------------------------------------------------------- the file system

bool FS::begin(bool, const char *, uint8_t, const char *)
{
    ::mkdir("/disk", 0777);
    ::mkdir(WLED_ROOT, 0777);
    char probe[200];
    return bv && bv->dir_list(WLED_ROOT, probe, sizeof(probe)) >= 0;
}

File FS::open(const char *path, const char *mode, bool create)
{
    if (!path || !bv) return File();
    char full[200];
    full_path(path, full, sizeof(full));
    FileImpl *p = new FileImpl;
    snprintf(p->path, sizeof(p->path), "%s%s", path[0] == '/' ? "" : "/", path);
    const char *slash = strrchr(p->path, '/');
    p->name = slash ? slash + 1 : p->path;
    char probe[8];
    if (mode[0] == 'r' && bv->dir_list(full, probe, sizeof(probe)) >= 0) {   // a folder
        int size = 16384;
        p->list = (char *)malloc(size);
        if (p->list && bv->dir_list(full, p->list, size) >= 0) {
            p->dir = true;
            p->next = p->list;
            return File(p);
        }
        free(p->list);
        p->list = nullptr;
    }
    // WLED's "w" and "a" create the file; "r+" is reading and writing an existing one
    char m[4] = {mode[0], mode[1] == '+' ? '+' : 'b', mode[1] == '+' ? 'b' : 0, 0};
    p->f = fopen(full, m);
    if (!p->f) { delete p; return File(); }
    return File(p);
}

bool FS::exists(const char *path)
{
    char full[200], probe[64];
    full_path(path, full, sizeof(full));
    FILE *f = fopen(full, "rb");
    if (f) { fclose(f); return true; }
    return bv && bv->dir_list(full, probe, sizeof(probe)) >= 0;
}

bool FS::remove(const char *path)
{
    char full[200];
    full_path(path, full, sizeof(full));
    return ::remove(full) == 0;
}

bool FS::rename(const char *from, const char *to)
{
    char a[200], b[200];
    full_path(from, a, sizeof(a));
    full_path(to, b, sizeof(b));
    return ::rename(a, b) == 0;
}

bool FS::mkdir(const char *path)
{
    char full[200];
    full_path(path, full, sizeof(full));
    return ::mkdir(full, 0777) == 0;
}

// sizes of the files in the folder (not counting sub-folders)
static size_t folder_bytes()
{
    File d = LittleFS.open("/", "r");
    size_t total = 0;
    for (File f = d.openNextFile(); f; f = d.openNextFile()) if (!f.isDirectory()) total += f.size();
    return total;
}
bool FS::format()
{
    File d = open("/", "r");
    for (File f = d.openNextFile(); f; f = d.openNextFile()) {
        if (f.isDirectory()) continue;
        String p = f.path();
        f.close();
        remove(p.c_str());
    }
    return true;
}
size_t FS::usedBytes() { return folder_bytes(); }
size_t FS::totalBytes() { return folder_bytes() + 4 * 1024 * 1024; }   // the drive has room to spare: report 4 MB free

} // namespace fs
