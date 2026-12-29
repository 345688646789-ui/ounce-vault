// Host unit test for the actual OunceVault MTP filesystem implementations.
#include "protect_mtp_fs.inc" // Actual SD and NAND MTP implementations, extracted by the runner.
#include <algorithm>
#include <cstdarg>
#include <map>

struct Entry { bool dir = false; std::string data; };
struct MemFs { std::map<std::string, Entry> entries; };

static int checks = 0, fails = 0;
static std::vector<std::string> logs;
#define CHECK(c, ...) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static std::string norm(const char *p) {
    std::string out;
    std::string in = p ? p : "";
    size_t i = 0;
    while (i < in.size()) {
        while (i < in.size() && in[i] == 47) ++i;
        size_t j = i;
        while (j < in.size() && in[j] != 47) ++j;
        std::string part = in.substr(i, j - i);
        if (!part.empty() && part != ".") {
            std::transform(part.begin(), part.end(), part.begin(), [](unsigned char c) {
                return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
            });
            out += "/";
            out += part;
        }
        i = j;
    }
    return out.empty() ? "/" : out;
}
static MemFs *mem(FsFileSystem *fs) { return static_cast<MemFs *>(fs->impl); }
static bool has(MemFs &m, const char *p) { return m.entries.count(norm(p)) != 0; }
static void put(MemFs &m, const char *p, std::string data = "data") { m.entries[norm(p)] = Entry{false, data}; }
static void dir(MemFs &m, const char *p) { m.entries[norm(p)] = Entry{true, ""}; }

extern "C" void app_log(const char *fmt, ...) {
    char b[1024];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
    logs.push_back(b);
}


extern "C" {
Result fsFsCreateDirectory(FsFileSystem *, const char *) { return 1; }
Result fsFsOpenDirectory(FsFileSystem *, const char *, uint32_t, FsDir *) { return 1; }
Result fsFsGetFreeSpace(FsFileSystem *, const char *, int64_t *) { return 1; }
Result fsFsGetTotalSpace(FsFileSystem *, const char *, int64_t *) { return 1; }
}
Result fsDirRead(FsDir *, int64_t *, size_t, FsDirectoryEntry *) { return 1; }
Result fsDirGetEntryCount(FsDir *, int64_t *) { return 1; }
void fsDirClose(FsDir *) {}

struct Open { MemFs *m; std::string path; };

extern "C" {
Result fsFsCreateFile(FsFileSystem *fs, const char *p, int64_t size, uint32_t) {
    if (has(*mem(fs), p)) return 2; // Horizon does not replace an existing file on CreateFile.
    mem(fs)->entries[norm(p)] = Entry{false, std::string(static_cast<size_t>(size), 0)};
    return 0;
}
Result fsFsDeleteFile(FsFileSystem *fs, const char *p) {
    auto it = mem(fs)->entries.find(norm(p));
    if (it == mem(fs)->entries.end() || it->second.dir) return 1;
    mem(fs)->entries.erase(it); return 0;
}
Result fsFsDeleteDirectoryRecursively(FsFileSystem *fs, const char *p) {
    auto &e = mem(fs)->entries;
    std::string n = norm(p);
    auto it = e.find(n);
    if (it == e.end() || !it->second.dir) return 1;
    for (auto i = e.begin(); i != e.end();) {
        if (i->first == n || i->first.compare(0, n.size() + 1, n + "/") == 0) i = e.erase(i);
        else ++i;
    }
    return 0;
}
static Result rename_mock(FsFileSystem *fs, const char *a, const char *b, bool directory) {
    auto &e = mem(fs)->entries;
    std::string x = norm(a), y = norm(b);
    auto it = e.find(x);
    if (it == e.end() || it->second.dir != directory || e.count(y)) return 1;
    std::vector<std::string> keys;
    for (auto &kv : e) {
        if (kv.first == x || (directory && kv.first.compare(0, x.size() + 1, x + "/") == 0)) keys.push_back(kv.first);
    }
    for (auto &k : keys) {
        Entry v = e[k]; e.erase(k); e[y + k.substr(x.size())] = v;
    }
    return 0;
}
Result fsFsRenameFile(FsFileSystem *fs, const char *a, const char *b) { return rename_mock(fs, a, b, false); }
Result fsFsRenameDirectory(FsFileSystem *fs, const char *a, const char *b) { return rename_mock(fs, a, b, true); }
Result fsFsGetEntryType(FsFileSystem *fs, const char *p, FsDirEntryType *t) {
    std::string n = norm(p);
    if (n == "/") { *t = FsDirEntryType_Dir; return 0; }
    auto it = mem(fs)->entries.find(n);
    if (it == mem(fs)->entries.end()) return 1;
    *t = it->second.dir ? FsDirEntryType_Dir : FsDirEntryType_File;
    return 0;
}
Result fsFsOpenFile(FsFileSystem *fs, const char *p, uint32_t, FsFile *out) {
    auto it = mem(fs)->entries.find(norm(p));
    if (it == mem(fs)->entries.end() || it->second.dir) return 1;
    out->impl = new Open{mem(fs), it->first}; return 0;
}
Result fsFsCommit(FsFileSystem *) { return 0; }
}

void fsFileClose(FsFile *f) { delete static_cast<Open *>(f->impl); f->impl = nullptr; }
static Entry &entry(FsFile *f) { auto *o = static_cast<Open *>(f->impl); return o->m->entries.at(o->path); }
Result fsFileGetSize(FsFile *f, int64_t *out) { *out = static_cast<int64_t>(entry(f).data.size()); return 0; }
Result fsFileSetSize(FsFile *f, int64_t n) { entry(f).data.resize(static_cast<size_t>(n)); return 0; }
Result fsFileRead(FsFile *f, int64_t off, void *buf, uint64_t size, uint32_t, uint64_t *out) {
    auto &d = entry(f).data;
    size_t n = off >= 0 && static_cast<size_t>(off) < d.size() ? std::min<size_t>(size, d.size() - static_cast<size_t>(off)) : 0;
    if (n) std::memcpy(buf, d.data() + off, n);
    *out = n; return 0;
}
Result fsFileWrite(FsFile *f, int64_t off, const void *buf, uint64_t size, uint32_t) {
    auto &d = entry(f).data;
    if (d.size() < static_cast<size_t>(off) + size) d.resize(static_cast<size_t>(off) + size);
    if (size) std::memcpy(&d[static_cast<size_t>(off)], buf, size);
    return 0;
}

static void capture(const char *s) {
    if (!s) { ov_protect_capture_running_nro(0, nullptr); return; }
    char b[512]; std::snprintf(b, sizeof(b), "%s", s);
    char *argv[] = {b, nullptr};
    ov_protect_capture_running_nro(1, argv);
}

static std::string nro(char fill, size_t size = 256) {
    std::string s(size, fill);
    std::memcpy(&s[0x10], "NRO0", 4);
    return s;
}

static Result upload(haze::FileSystemProxyImpl &fs, const char *p, const std::string &data, bool partial) {
    Result rc = fs.CreateFile(p, 0, 0);
    if (rc) return rc;
    fs.SetIncomingObjectSize(p, static_cast<s64>(data.size()));
    FsFile f{};
    rc = fs.OpenFile(p, FsOpenMode_Write | FsOpenMode_Append, &f);
    if (rc) return rc;
    if (!partial) rc = fs.SetFileSize(&f, static_cast<s64>(data.size()));
    if (!rc) rc = fs.WriteFile(&f, 0, data.data(), data.size(), 0);
    fs.CloseFile(&f);
    return rc;
}

static void denied(Result rc, const char *what) {
    CHECK(rc == kErrAccessDenied, "%s: expected AccessDenied, got %u", what, rc);
}
static void ok(Result rc, const char *what) {
    CHECK(rc == 0, "%s: expected success, got %u", what, rc);
}

int main() {
    capture("sdmc:/switch/OunceVault/OunceVault_v2b.nro");
    MemFs sdmem, usermem;
    FsFileSystem sdf{&sdmem}, userf{&usermem};
    {
        FsSdCard sd(&sdf);
        FsRootUserNand user(&userf);
        FsProjectSpider spider(&userf);

        const std::string old = nro('A', 512), updated = nro('B', 256);
        const char *running = "sdmc:/switch/OunceVault/OunceVault_v2b.nro";
        put(sdmem, "/switch/OunceVault/OunceVault_v2b.nro", old);
        put(sdmem, "/switch/other.nro");
        put(sdmem, "/switch/OunceVault/other.nro");
        put(sdmem, "/hbmenu.nro");
        dir(sdmem, "/switch"); dir(sdmem, "/switch/OunceVault");
        dir(sdmem, "/kaihen"); dir(sdmem, "/kaihen/bin"); dir(sdmem, "/kaihen/bin/hen");
        put(sdmem, "/kaihen/bin/hen/main");
        dir(sdmem, "/destination");

        for (const char *p : {
            running, "SDMC:/SWITCH/OUNCEVAULT/ouncevault_v2b.NRO",
            "/sdmc://switch/./OunceVault/OunceVault_v2b.nro",
            "sdmc:/hbmenu.nro", "/HBMENU.NRO", "sdmc:/kaihen/bin/hen/main"
        }) {
            size_t before = logs.size();
            denied(sd.CheckProtectedMutation(p, "DeleteObject"), p);
            denied(sd.DeleteFile(p), p);
            denied(sd.RenameFile(p, "sdmc:/destination/moved.nro"), p);
            CHECK(logs.size() == before + 3 && logs.back().find("Protected:") != std::string::npos,
                  "MTP refusal logged for %s", p);
        }
        for (const char *p : {"sdmc:/switch/OunceVault", "SDMC:/SWITCH/", "sdmc:/kaihen", "sdmc:/kaihen/bin"}) {
            denied(sd.CheckProtectedMutation(p, "MoveObject"), p);
            denied(sd.DeleteDirectoryRecursively(p), p);
            denied(sd.RenameDirectory(p, "sdmc:/destination/moved"), p);
        }
        denied(sd.CheckProtectedMutation("/", "DeleteObject"), "SD root");
        CHECK(!has(sdmem, "/destination/moved.nro") && !has(sdmem, "/destination/moved"), "blocked moves created nothing");
        CHECK(sdmem.entries[norm("/switch/OunceVault/OunceVault_v2b.nro")].data == old, "running NRO unchanged after refusals");

        // Direct replacement: SendObjectInfo or SendObjectPropList -> SendObject.
        ok(upload(sd, "SDMC:/switch/OunceVault/OUNCEVAULT_V2B.NRO", updated, false), "direct overwriting upload");
        CHECK(sdmem.entries[norm( "/switch/OunceVault/OunceVault_v2b.nro")].data == updated, "direct upload replaced content and truncated old tail");
        denied(sd.DeleteFile(running), "still protected after direct update");

        // Existing Mac companion: upload a sibling .ovpart, attempt deletion, rename staged file.
        const char *part = "sdmc:/switch/OunceVault/OunceVault_v2b.nro.ovpart";
        ok(upload(sd, part, old, true), "companion staged upload");
        denied(sd.DeleteFile(running), "companion deletion of previous NRO");
        ok(sd.RenameFile(part, "/sdmc:/switch/OunceVault/OunceVault_v2b.nro"), "companion staged replacement");
        CHECK(sdmem.entries[norm("/switch/OunceVault/OunceVault_v2b.nro")].data == old, "staged content installed");
        CHECK(!has(sdmem, "/switch/OunceVault/OunceVault_v2b.nro.ovpart"), "staged upload removed after success");

        ok(upload(sd, part, "not an NRO", true), "invalid staged upload");
        CHECK(sd.RenameFile(part, running) != 0, "invalid staged update refused");
        CHECK(sdmem.entries[norm("/switch/OunceVault/OunceVault_v2b.nro")].data == old, "invalid update preserves running NRO");
        ok(sd.DeleteFile(part), "temporary staged upload can be deleted");

        // Other existing files retain the previous create behavior.
        CHECK(sd.CreateFile("sdmc:/switch/other.nro", 0, 0) != 0, "unrelated existing file is not overwritten");
        CHECK(sd.CreateFile("sdmc:/hbmenu.nro", 0, 0) != 0, "hbmenu retains previous upload behavior");

        ok(sd.RenameFile("sdmc:/switch/other.nro", "sdmc:/destination/other.nro"), "move sibling NRO");
        ok(sd.DeleteFile("sdmc:/destination/other.nro"), "delete moved sibling NRO");
        ok(sd.DeleteFile("sdmc:/switch/OunceVault/other.nro"), "delete sibling in running folder");

        dir(sdmem, "/games"); put(sdmem, "/games/foo.nup");
        ok(sd.RenameFile("/games/foo.nup", "/destination/foo.nup"), "move unrelated dump");
        ok(sd.DeleteFile("/destination/foo.nup"), "delete unrelated dump");
        dir(sdmem, "/my_kaihen_backup"); put(sdmem, "/my_kaihen_backup/a");
        ok(sd.RenameDirectory("/my_kaihen_backup", "/destination/my_kaihen_backup"), "move similarly named folder");
        ok(sd.DeleteDirectoryRecursively("/destination/my_kaihen_backup"), "delete similarly named folder");

        dir(usermem, "/project_spider");
        for (const char *p : {"/Contents", "/save", "/saveMeta", "/project_spider"}) {
            dir(usermem, p);
            std::string full = std::string("user:") + p;
            denied(user.CheckProtectedMutation(full.c_str(), "DeleteObject"), full.c_str());
            denied(user.DeleteDirectoryRecursively(full.c_str()), full.c_str());
            denied(user.RenameDirectory(full.c_str(), "user:/moved"), full.c_str());
            if (std::string(p) != "/project_spider") {
                std::string child = std::string(p) + "/data";
                put(usermem, child.c_str());
                std::string cf = "user:" + child;
                denied(user.DeleteFile(cf.c_str()), cf.c_str());
                denied(user.RenameFile(cf.c_str(), "user:/moved"), cf.c_str());
            }
        }
        denied(spider.CheckProtectedMutation("/", "DeleteObject"), "Project Spider MTP root");
        put(usermem, "/project_spider/a");
        ok(spider.RenameFile("spider:/a", "spider:/b"), "Project Spider child move");
        ok(spider.DeleteFile("spider:/b"), "Project Spider child delete");
        put(usermem, "/unrelated");
        ok(user.DeleteFile("user:/unrelated"), "unrelated unlocked user file delete");

        // Running from user storage protects that copy through both NAND views.
        put(usermem, "/project_spider/OunceVault.nro", old);
        capture("user:/project_spider/OunceVault.nro");
        denied(spider.DeleteFile("spider:/OunceVault.nro"), "running NRO in Project Spider view");
        denied(user.RenameFile("user:/project_spider/OunceVault.nro", "user:/moved.nro"), "running NRO in root user view");
        ok(upload(spider, "spider:/OunceVault.nro", updated, false), "update NRO running from NAND");
        CHECK(usermem.entries[norm("/project_spider/OunceVault.nro")].data == updated, "NAND update content");

        capture(nullptr);
        denied(sd.DeleteFile("sdmc:/switch/OunceVault/OunceVault_v2b.nro"), "fallback protects OunceVault");
        denied(sd.DeleteDirectoryRecursively("sdmc:/switch"), "fallback protects switch folder");
        ok(upload(sd, running, updated, true), "fallback direct update");
        CHECK(sdmem.entries[norm("/switch/OunceVault/OunceVault_v2b.nro")].data == updated, "fallback update content");
    }
    std::printf("%s: protect_mtp_test %d checks, %d failures\n", fails ? "FAILED" : "PASSED", checks, fails);
    return fails ? 1 : 0;
}
