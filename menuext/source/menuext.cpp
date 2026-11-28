// bread-menuext: add extension applications to the firmware's compiled activity maps.
//
// Baker and appmenu bind menu rows to processes only through header-inline
// std::map<unsigned, std::string> tables from hwtools/libBaseApp/AppIds.h.
// See docs/research.md for the launch and map-resolution findings. This preload injects
// at the right moment for each launcher: appmenu just before AppMenuConfig::parse
// resolves its menu rows over libBaseApp's maps, baker in its wrapped main (its
// executable map is built in its init_array and read later). It finds the maps by content
// in writable segments. Every failure leaves the process untouched.
// In the stock file manager it instead routes registry-claimed file extensions
// to their applications (see "File manager" below).
#include "menuext.h"
#include "sha256.h"

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <string>
#include <vector>

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <syslog.h>
#include <unistd.h>

// The reader runs glibc 2.26 while the cross headers are much newer. Newer
// headers redirect strtoul/sscanf/fscanf to __isoc23_* and make stat/fstat/lstat
// real functions; none of those exist on the reader, and one unresolved import
// makes every preloaded process fail to start. This file therefore uses none
// of them (build.sh verifies every import against the firmware libraries).
namespace {

// Decimal or hexadecimal digits only; false on overflow or any other byte.
bool parse_unsigned(const char *begin, const char *end, unsigned base, unsigned long long limit, unsigned long long &out) {
    if (begin == end) return false;
    unsigned long long value = 0;
    for (const char *p = begin; p != end; ++p) {
        unsigned digit;
        if (*p >= '0' && *p <= '9') digit = static_cast<unsigned>(*p - '0');
        else if (base == 16 && *p >= 'a' && *p <= 'f') digit = static_cast<unsigned>(*p - 'a' + 10);
        else return false;
        if (value > (limit - digit) / base) return false;
        value = value * base + digit;
    }
    out = value;
    return true;
}

struct FileInfo { unsigned mode = 0, uid = 0; };
#if defined(__arm__) && !defined(__aarch64__)
// ARM EABI kernel stat64, read through the syscall (same layout the Package
// Manager compatibility layer uses on this firmware).
struct KernelStat64 {
    uint64_t dev; unsigned char pad0[4]; uint32_t old_ino, mode, nlink, uid, gid;
    uint64_t rdev; unsigned char pad3[4]; int64_t size; uint32_t blksize;
    uint64_t blocks; uint32_t atime_sec, atime_ns, mtime_sec, mtime_ns, ctime_sec, ctime_ns;
    uint64_t ino;
};
static_assert(sizeof(KernelStat64) == 104, "ARM EABI kernel stat64 layout");
bool fill(long result, const KernelStat64 &k, FileInfo &out) {
    if (result != 0) return false;
    out.mode = k.mode; out.uid = k.uid;
    return true;
}
bool info_path(const char *path, bool follow, FileInfo &out) {
    KernelStat64 k{};
    return fill(syscall(follow ? SYS_stat64 : SYS_lstat64, path, &k), k, out);
}
bool info_fd(int fd, FileInfo &out) {
    KernelStat64 k{};
    return fill(syscall(SYS_fstat64, fd, &k), k, out);
}
#else
bool info_path(const char *path, bool follow, FileInfo &out) {
    struct stat st;
    if ((follow ? ::stat(path, &st) : ::lstat(path, &st)) != 0) return false;
    out.mode = st.st_mode; out.uid = st.st_uid;
    return true;
}
bool info_fd(int fd, FileInfo &out) {
    struct stat st;
    if (::fstat(fd, &st) != 0) return false;
    out.mode = st.st_mode; out.uid = st.st_uid;
    return true;
}
#endif
bool exists(const std::string &path) { return access(path.c_str(), F_OK) == 0; }

using Map = std::map<unsigned, std::string>;
using Node = std::_Rb_tree_node<Map::value_type>;

// Executables whose maps were inspected statically. Anything else stays inert
// unless the registry directory contains an "allow-unpinned" marker.
struct Pin { const char *sha256, *label; };
constexpr Pin pins[] = {
    {"62c46daeee19e7c29ac059a430a0e4401593e98d473d6ebfdc503aeb9c29d53d", "nls-3.0.1 baker"},
    {"a49271d04096438c75fb0c7e6c1eef1eda2512fd8496b5c7f50221febbca568b", "nls-3.0.1 appmenu"},
    {"6ee4576bab78bdb43f897521305c8944ba0937868ebf362005145d3496b4bd6a", "nls-3.1.0 baker"},
    {"978de3a6d92277dbeb033c785a6dcddac0b83a37aec81a537690e15b605e4ac8", "nls-3.1.0 appmenu"},
    {"d485659b3b68c7345b255b9edfdca7b5f582a129683c8b9dcd5b8e29bd9c449c", "commercial-2.6 baker"},
    {"5a742ae229b641c211a951aae58c9f5124a78443bcb00527953b003c26d45a65", "commercial-2.6 appmenu"},
    // Stock file managers (only the open-file calls are interposed).
    {"03afe62d19eda785807ae716c45e43629a93c327c816713fc826c073d33554f4", "nls-3.0.1 filemanager"},
    {"2e1ac52c67d789e5f789af281dc1b4da0b18edcd12386856df1c68fb033148f1", "nls-3.1.0 filemanager"},
    {"654f7090728f71162d962fe68bcaaee24b200239dbd1738fb0f23d2e6351e189", "commercial-2.6 filemanager"},
};

constexpr const char *default_dir = "/opt/etc/bread-menu/apps.d";
constexpr size_t max_entries = 1024, max_file = 4096, max_nodes = 4096;

bool debug_enabled;
// Function-local: hooks may log before this library's static initializers run.
std::string &status_text() { static std::string text; return text; }

void note(int priority, const char *format, ...) {
    char text[512];
    va_list args; va_start(args, format); vsnprintf(text, sizeof text, format, args); va_end(args);
    syslog(priority, "%s", text);
    if (debug_enabled) fprintf(stderr, "bread-menuext: %s\n", text);
    status_text() += text; status_text() += '\n';
}

// Readable address ranges from /proc/self/maps; every pointer is checked
// against them before it is dereferenced.
struct Ranges {
    std::vector<std::pair<uintptr_t, uintptr_t>> spans;
    bool load() {
        FILE *f = fopen("/proc/self/maps", "re");
        if (!f) return false;
        char line[512];
        while (fgets(line, sizeof line, f)) {
            // "start-end perms ..." with lowercase hexadecimal addresses.
            const char *dash = strchr(line, '-'), *space = dash ? strchr(dash, ' ') : nullptr;
            unsigned long long a, b;
            if (!space || space[1] != 'r') continue;
            if (parse_unsigned(line, dash, 16, UINTPTR_MAX, a) && parse_unsigned(dash + 1, space, 16, UINTPTR_MAX, b) && a < b)
                spans.emplace_back(static_cast<uintptr_t>(a), static_cast<uintptr_t>(b));
        }
        fclose(f);
        std::sort(spans.begin(), spans.end());
        return !spans.empty();
    }
    bool ok(const void *p, size_t n) const {
        auto a = reinterpret_cast<uintptr_t>(p);
        if (!a || a + n < a) return false;
        for (auto &s : spans) if (a >= s.first && a + n <= s.second) return true;
        return false;
    }
};

enum Kind { kExec, kAppId, kName, kKinds };
const char *kind_names[kKinds] = {"exec", "app-id", "name"};
const char *key0_values[kKinds] = {"appmenu", "com.humanware.main_menu", "main menu"};

struct Found { Map *map; Kind kind; std::string object; uintptr_t off; };

// Each launcher reads its menu maps from one module:
//   - appmenu resolves and names items through libBaseApp's AppConfig tables
//     (id->app_id, id->name, id->exec).
//   - baker launches and logs through its compiled tables.
// The hwtools/libBaseApp/AppIds.h header also compiles duplicate copies of
// those tables into libBreadCommon, libhwcommon and the other executable, so a
// content scan of every object finds 60-72 identical maps. Patching all of them
// (or a false positive) is what corrupted baker's startup and caused the boot
// loop. Insert only into the module the running process actually reads.
// BREAD_MENUEXT_MAP_OBJECT overrides the required object-name substring; the
// host tests set it because their fixture carries the maps in the executable.
bool contains_maps(const char *process, const std::string &object) {
    if (const char *o = getenv("BREAD_MENUEXT_MAP_OBJECT"); o && *o)
        return object.find(o) != std::string::npos;
    if (!strcmp(process, "baker")) return object == "<executable>";
    if (!strcmp(process, "appmenu")) return object.find("libBaseApp") != std::string::npos;
    return false;
}

// Exact targets: the one authoritative copy of each map that the launch path
// reads, pinned per executable hash. AppIds.h is compiled with internal linkage,
// so each translation unit gets a separate static copy (baker: 2 TUs, libBaseApp:
// 13 TUs), all with identical content. Only the copy in the launch TU is read:
//   - baker: findVal(execMap) in launchApp -> exec @ +0x96c08; GetAppNameFromID
//     (logging) -> name @ +0x96c60 (REA: AppIds.h:299, baker 0x96c0c tree body).
//   - appmenu: AppConfig::parse findValPos -> libBaseApp appId @ +0x160be8, with
//     its sibling name @ +0x160bd0 and exec @ +0x160c00 (REA: libBaseApp static
//     init 0x982fc, Ghidra base +0x10000). Offsets confirmed on-device.
// module="" means the main executable; otherwise a substring of the containing .so.
// Patching only these avoids growing a copy some other TU reads with a size
// assumption (the residual risk behind the earlier boot loop).
struct MapTarget { Kind kind; uintptr_t off; };
struct ExeTarget { const char *sha256, *module; const MapTarget *maps; size_t n; };
constexpr MapTarget baker_31_maps[] = {{kExec, 0x96c08}, {kName, 0x96c60}};
constexpr MapTarget appmenu_31_maps[] = {{kAppId, 0x160be8}, {kName, 0x160bd0}, {kExec, 0x160c00}};
constexpr ExeTarget exe_targets[] = {
    {"6ee4576bab78bdb43f897521305c8944ba0937868ebf362005145d3496b4bd6a", "", baker_31_maps, 2},
    {"978de3a6d92277dbeb033c785a6dcddac0b83a37aec81a537690e15b605e4ac8", "libBaseApp", appmenu_31_maps, 3},
};

const ExeTarget *find_target(const std::string &sha) {
    for (auto &t : exe_targets) if (sha == t.sha256) return &t;
    return nullptr;
}

bool target_has(const ExeTarget *t, const std::string &object, Kind kind, uintptr_t off) {
    bool mod = t->module[0] ? object.find(t->module) != std::string::npos : object == "<executable>";
    if (!mod) return false;
    for (size_t i = 0; i < t->n; ++i) if (t->maps[i].kind == kind && t->maps[i].off == off) return true;
    return false;
}

size_t header_offset() {
    static Map probe;
    return reinterpret_cast<char *>(probe.end()._M_node) - reinterpret_cast<char *>(&probe);
}

bool sane_string(const Ranges &r, const std::string *s, std::string &out, size_t limit = 256) {
    if (!r.ok(s, sizeof *s)) return false;
    // libstdc++ cxx11 layout: {char *p; size_t length; union{buf[16]; capacity}}.
    const char *p; size_t length;
    memcpy(&p, s, sizeof p); memcpy(&length, reinterpret_cast<const char *>(s) + sizeof p, sizeof length);
    if (length > limit || !r.ok(p, length + 1) || p[length]) return false;
    for (size_t i = 0; i < length; ++i) if (p[i] < 0x20 || p[i] > 0x7e) return false;
    out.assign(p, length);
    return true;
}

// Validate a candidate header completely before treating it as a map.
bool validate(const Ranges &r, std::_Rb_tree_node_base *h, Kind &kind) {
    if (!r.ok(h, sizeof *h + sizeof(size_t))) return false;
    size_t count; memcpy(&count, reinterpret_cast<char *>(h) + sizeof *h, sizeof count);
    if (h->_M_color != std::_S_red || count < 3 || count > max_nodes) return false;
    auto *root = h->_M_parent;
    if (!r.ok(root, sizeof(Node)) || root->_M_parent != h || root->_M_color != std::_S_black) return false;
    if (!r.ok(h->_M_left, sizeof(Node)) || !r.ok(h->_M_right, sizeof(Node))) return false;
    // Bounded in-order walk with explicit parent checks.
    std::vector<std::_Rb_tree_node_base *> stack;
    std::_Rb_tree_node_base *n = root, *first = nullptr, *last = nullptr;
    size_t seen = 0; long long previous = -1; std::string value, key0;
    while (n || !stack.empty()) {
        while (n) {
            if (!r.ok(n, sizeof(Node)) || stack.size() > 64) return false;
            if (n->_M_left && (!r.ok(n->_M_left, sizeof(Node)) || n->_M_left->_M_parent != n)) return false;
            if (n->_M_right && (!r.ok(n->_M_right, sizeof(Node)) || n->_M_right->_M_parent != n)) return false;
            stack.push_back(n); n = n->_M_left;
        }
        n = stack.back(); stack.pop_back();
        auto *v = static_cast<Node *>(n)->_M_valptr();
        if (static_cast<long long>(v->first) <= previous || ++seen > count) return false;
        if (!sane_string(r, &v->second, value)) return false;
        if (!first) { first = n; key0 = value; }
        last = n; previous = v->first;
        n = n->_M_right;
    }
    if (seen != count || first != h->_M_left || last != h->_M_right) return false;
    if (static_cast<Node *>(first)->_M_valptr()->first != 0) return false;
    for (int k = 0; k < kKinds; ++k) if (key0 == key0_values[k]) { kind = static_cast<Kind>(k); return true; }
    return false;
}

struct ScanContext { const Ranges *ranges; std::vector<Found> *found; const void *self; };

int scan_object(dl_phdr_info *info, size_t, void *data) {
    auto *c = static_cast<ScanContext *>(data);
    std::string name = info->dlpi_name && *info->dlpi_name ? info->dlpi_name : "<executable>";
    if (c->self && name.find("bread-menuext") != std::string::npos) return 0;
    const size_t off = header_offset(), align = alignof(void *);
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto &ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_LOAD || !(ph.p_flags & PF_W)) continue;
        uintptr_t start = info->dlpi_addr + ph.p_vaddr, end = start + ph.p_memsz;
        start = (start + align - 1) & ~(align - 1);
        for (uintptr_t a = start; a + sizeof(Map) <= end; a += align) {
            auto *h = reinterpret_cast<std::_Rb_tree_node_base *>(a + off);
            // Cheap filter first: red header whose root points back to it.
            if (h->_M_color != std::_S_red || !h->_M_parent) continue;
            if (!c->ranges->ok(h->_M_parent, sizeof(Node)) || h->_M_parent->_M_parent != h) continue;
            Kind kind;
            if (validate(*c->ranges, h, kind)) c->found->push_back({reinterpret_cast<Map *>(a), kind, name, a - info->dlpi_addr});
        }
    }
    return 0;
}

bool valid_chars(const std::string &s, const char *extra) {
    for (unsigned char ch : s) if (!isalnum(ch) && (!ch || !strchr(extra, ch))) return false;
    return true;
}

bool secure(const FileInfo &st) {
    return st.uid == 0 || st.uid == geteuid() ? !(st.mode & 022) : false;
}

bool parse_file(int dirfd, const char *name, menuext::Entry &e, std::string &why) {
    int fd = openat(dirfd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) { why = "cannot open"; return false; }
    FileInfo st; char buf[max_file + 1]; ssize_t n = -1;
    if (!info_fd(fd, st) || !S_ISREG(st.mode) || !secure(st)) why = "not a private regular file";
    else if ((n = read(fd, buf, max_file + 1)) < 0 || (size_t)n > max_file) why = "unreadable or too large";
    close(fd);
    return why.empty() && menuext::parse_text(std::string(buf, static_cast<size_t>(n)), e, why);
}

std::string lower(std::string s) {
    for (auto &ch : s) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return s;
}

// Calls the next definition of an interposed firmware symbol (resolved once).
template <class F> F next_symbol(F &cache, const char *name) {
    if (!cache) cache = reinterpret_cast<F>(dlsym(RTLD_NEXT, name));
    return cache;
}

void scrub_preload() {
    const char *value = getenv("LD_PRELOAD");
    if (!value) return;
    std::string kept, item, all = value;
    for (size_t i = 0; i <= all.size(); ++i) {
        if (i == all.size() || all[i] == ':' || all[i] == ' ') {
            if (!item.empty() && item.find("bread-menuext") == std::string::npos) kept += (kept.empty() ? "" : ":") + item;
            item.clear();
        } else item += all[i];
    }
    if (kept.empty()) unsetenv("LD_PRELOAD"); else setenv("LD_PRELOAD", kept.c_str(), 1);
}

// Boot-loop protection. Baker dying at startup makes monit reboot the unit, so
// each injected start is counted in persistent state and the count is cleared
// once the process has survived guard_seconds. After max_unconfirmed starts
// in a row the preload stays inert until the attempts file is removed.
constexpr int max_unconfirmed = 3;
std::string guard_path;
unsigned guard_seconds = 90;

bool write_count(const std::string &path, int value) {
    std::string tmp = path + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    char text[16]; int len = snprintf(text, sizeof text, "%d\n", value);
    bool good = write(fd, text, len) == len && fsync(fd) == 0;
    close(fd);
    if (!good || rename(tmp.c_str(), path.c_str())) { unlink(tmp.c_str()); return false; }
    std::string dir = path.substr(0, path.find_last_of('/'));
    int dfd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) { fsync(dfd); close(dfd); }
    return true;
}

// The timer must survive daemonizing: DAEMONIZE_APPS makes baker fork after this
// preload has started it, which leaves the thread in the exiting parent. Every
// fork child therefore re-arms a fresh timer, and a child that execs discards it
// with the rest of the process image.
volatile int guard_pending = 0;

void *confirm_start(void *) {
    unsigned left = guard_seconds;
    while (left) left = sleep(left);
    write_count(guard_path, 0);
    guard_pending = 0;
    return nullptr;
}

bool start_timer() {
    pthread_attr_t attr; pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    int failed = pthread_create(&thread, &attr, confirm_start, nullptr);
    pthread_attr_destroy(&attr);
    return !failed;
}

void rearm_in_child() {
    if (guard_pending) start_timer();
}

bool start_guard(const std::string &parent, const char *process) {
    std::string dir = parent + "/state";
    FileInfo st;
    if (!info_path(dir.c_str(), false, st) || !S_ISDIR(st.mode) || !secure(st)) {
        note(LOG_WARNING, "no private %s; start guard off", dir.c_str());
        return true;
    }
    if (const char *s = getenv("BREAD_MENUEXT_GUARD_SECONDS")) {
        unsigned long long v;
        if (parse_unsigned(s, s + strlen(s), 10, 86400, v)) guard_seconds = static_cast<unsigned>(v);
    }
    guard_path = dir + "/" + process + ".attempts";
    int count = 0;
    int gfd = open(guard_path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (gfd >= 0) {
        char text[16] = {}; ssize_t got = read(gfd, text, sizeof text - 1); close(gfd);
        unsigned long long v; size_t len = got > 0 ? static_cast<size_t>(got) : 0;
        while (len && (text[len - 1] == '\n' || text[len - 1] == ' ')) --len;
        count = parse_unsigned(text, text + len, 10, 1000, v) ? static_cast<int>(v) : max_unconfirmed;
    }
    if (count >= max_unconfirmed) {
        note(LOG_ERR, "%d unconfirmed starts; inert until %s is removed", count, guard_path.c_str());
        return false;
    }
    if (!write_count(guard_path, count + 1)) { note(LOG_ERR, "cannot record start attempt; inert"); return false; }
    guard_pending = 1;
    if (!start_timer()) note(LOG_WARNING, "cannot start confirmation timer");
    pthread_atfork(nullptr, nullptr, rearm_in_child);
    return true;
}

void write_status(const char *process) {
    const char *dir = getenv("BREAD_MENUEXT_STATUS_DIR");
    if (!dir || !*dir) dir = "/tmp";
    char path[256]; snprintf(path, sizeof path, "%s/bread-menuext.%s.status", dir, process);
    char tmp[300]; snprintf(tmp, sizeof tmp, "%s.%d", path, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644);
    if (fd < 0) return;
    bool good = write(fd, status_text().data(), status_text().size()) == (ssize_t)status_text().size();
    close(fd);
    if (!good || rename(tmp, path)) unlink(tmp);
}

}  // namespace

namespace menuext {

// A launcher pin never admits the file manager, nor the reverse.
const char *pin_label(const std::string &sha256, const char *process) {
    const bool filemanager = !strcmp(process, "filemanager");
    for (auto &p : pins) if (sha256 == p.sha256 && (strstr(p.label, "filemanager") != nullptr) == filemanager) return p.label;
    return nullptr;
}

bool check_entry(const std::string *id, Entry &e, std::string &why) {
    unsigned long long v = 0;
    if (id && (!parse_unsigned(id->data(), id->data() + id->size(), 10, max_id, v) || v < min_id)) {
        why = "id must be " + std::to_string(min_id) + ".." + std::to_string(max_id); return false;
    }
    e.id = static_cast<unsigned>(v);  // 0: the number bread-menu sync allocated
    // Any name outside the stock applications' com.humanware.; unique (load_registry).
    if (e.app_id.empty() || e.app_id.size() > 96 || !valid_chars(e.app_id, "._-") || e.app_id.rfind("com.humanware.", 0) == 0) { why = "bad app_id"; return false; }
    if (e.id >= 1000 && e.id <= 1999) {
        const char *owner = nullptr;
        for (auto &r : reserved_ids) if (r.id == e.id) owner = r.app_id;
        if (!owner) { why = "ids 1000-1999 are reserved for system apps"; return false; }
        if (e.app_id != owner) { why = "id " + std::to_string(e.id) + " is reserved for " + owner; return false; }
    }
    if (e.name.empty() || e.name.size() > 64 || !valid_chars(e.name, " ._-+()")) { why = "bad name"; return false; }
    // Generated by bread-menu sync: a service alone gets its D-Bus policy, a menu
    // also its launcher, activity configuration and row.
    if (!e.menu.empty() || !e.service.empty()) {
        if (!e.menu.empty() && (e.menu.size() > 64 || !valid_chars(e.menu, " ._-+()"))) { why = "bad menu"; return false; }
        if (e.service.empty() || e.service.size() > 48 || e.service[0] < 'a' || e.service[0] > 'z' ||
            e.service.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos) { why = "bad service"; return false; }
    }
    // Baker runs "DAEMONIZE_APPS=1 " + exec + "&" through /bin/sh: allow no metacharacters.
    if (e.exec.empty() || e.exec.size() > 400 || e.exec[0] != '/' || !valid_chars(e.exec, " _./=:+,@%-")) { why = "bad exec"; return false; }
    if (e.exec.back() != ' ') e.exec += ' ';
    return true;
}

bool parse_text(const std::string &text, Entry &e, std::string &why) {
    e = Entry();
    if (text.find('\0') != std::string::npos) { why = "NUL byte"; return false; }
    static const char *const keys[] = {"id", "app_id", "name", "exec", "extensions", "extensions_mode", "menu", "service"};
    constexpr unsigned count = sizeof keys / sizeof *keys, extensions_key = 4, mode_key = 5, menu_key = 6, service_key = 7;
    std::string id, extensions, mode;
    std::string *values[count] = {&id, &e.app_id, &e.name, &e.exec, &extensions, &mode, &e.menu, &e.service};
    unsigned seen = 0;
    for (size_t start = 0, end; start < text.size(); start = end + 1) {
        if ((end = text.find('\n', start)) == std::string::npos) end = text.size();
        if (end == start || text[start] == '#') continue;
        size_t eq = text.find('=', start);
        if (eq >= end) { why = "malformed line"; return false; }
        std::string key = text.substr(start, eq - start);
        unsigned k = 0;
        while (k < count && key != keys[k]) ++k;
        if (k == count) { why = "unknown key " + key; return false; }
        if (seen & 1u << k) { why = "duplicate key " + key; return false; }
        seen |= 1u << k; *values[k] = text.substr(eq + 1, end - eq - 1);
    }
    const bool menu = seen & 1u << menu_key, service = seen & 1u << service_key;
    if (menu && !service) { why = "menu without service"; return false; }
    if (menu && e.menu.empty()) { why = "bad menu"; return false; }
    if (service && e.service.empty()) { why = "bad service"; return false; }
    return check_entry(seen & 1u ? &id : nullptr, e, why) &&
           parse_extensions(seen & 1u << extensions_key ? &extensions : nullptr, seen & 1u << mode_key ? &mode : nullptr, e, why);
}

// extensions=.txt|.brf (each "." plus 1-15 of [a-z0-9_+-] after lowercasing, at
// most 32, no duplicates); extensions_mode=fallback (default) or override.
bool parse_extensions(const std::string *extensions, const std::string *mode, Entry &e, std::string &why) {
    e.extensions.clear(); e.override_extensions = false;
    if (mode) {
        if (!extensions) { why = "extensions_mode without extensions"; return false; }
        if (*mode == "override") e.override_extensions = true;
        else if (*mode != "fallback") { why = "bad extensions_mode"; return false; }
    }
    if (!extensions) return true;
    std::string list = lower(*extensions);
    if (list.empty()) { why = "empty extensions"; return false; }
    for (size_t start = 0;;) {
        size_t bar = list.find('|', start);
        std::string item = list.substr(start, bar == std::string::npos ? std::string::npos : bar - start);
        if (item.size() < 2 || item.size() > max_extension_length || item[0] != '.' || !valid_chars(item.substr(1), "_+-")) {
            e.extensions.clear(); why = "bad extension"; return false;
        }
        if (std::find(e.extensions.begin(), e.extensions.end(), item) != e.extensions.end()) {
            e.extensions.clear(); why = "duplicate extension " + item; return false;
        }
        if (e.extensions.size() >= max_extensions) { e.extensions.clear(); why = "too many extensions"; return false; }
        e.extensions.push_back(item);
        if (bar == std::string::npos) return true;
        start = bar + 1;
    }
}

Claims build_claims(const std::vector<Entry> &entries, std::vector<std::string> &notes) {
    Claims claims;
    for (auto &e : entries)
        for (auto &x : e.extensions) {
            auto it = claims.find(x);
            if (it == claims.end()) { claims[x] = {e.id, e.override_extensions}; continue; }
            if (e.override_extensions && !it->second.override_) {
                notes.push_back("override by " + std::to_string(e.id) + " replaces fallback " + std::to_string(it->second.id) + " for " + x);
                it->second = {e.id, true};
            } else {
                notes.push_back("ignored " + x + " from " + std::to_string(e.id) + "; claimed by " + std::to_string(it->second.id));
            }
        }
    return claims;
}

ExtSet split_extensions(const std::string &list) {
    ExtSet out;
    for (size_t start = 0; start <= list.size();) {
        size_t bar = list.find('|', start);
        if (bar == std::string::npos) bar = list.size();
        if (bar > start) out.insert(lower(list.substr(start, bar - start)));
        start = bar + 1;
    }
    return out;
}

void apply_claims(const Claims &claims, const std::map<std::string, ExtSet> &fresh_stock,
                  std::map<std::string, std::string> &lists, FileTypes &state) {
    for (auto &model : lists) {
        auto known = state.stock.find(model.first);
        if (known == state.stock.end()) {
            auto fresh = fresh_stock.find(model.first);
            known = state.stock.emplace(model.first, fresh != fresh_stock.end() ? fresh->second : ExtSet{}).first;
        }
        ExtSet present = split_extensions(model.second);
        auto &remap = state.remap[model.first];
        for (auto &c : claims) {
            // A fallback never displaces a stock application for this model.
            if (!c.second.override_ && known->second.count(c.first)) continue;
            remap[c.first] = c.second.id;
            if (present.insert(c.first).second) model.second += (model.second.empty() ? "" : "|") + c.first;
        }
    }
    // Models only the editor or notes cover still veto unclaimed launches.
    for (auto &f : fresh_stock) state.stock.emplace(f.first, f.second);
}

int launch_target(const FileTypes &state, const std::string *model, int id, const std::string &argument) {
    if (id != 1 && id != 3 && id != 29) return id;  // Keypad, book reader, notes
    std::string path = argument;
    if (path.compare(0, 8, "content=") == 0) path.erase(0, 8);
    if (!path.empty() && path.front() == '"') path.erase(0, 1);
    if (!path.empty() && path.back() == '"') path.pop_back();
    size_t slash = path.rfind('/'), dot = path.rfind('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return id;
    std::string ext = lower(path.substr(dot));
    if (model) {
        auto m = state.remap.find(*model);
        if (m == state.remap.end()) return id;
        auto x = m->second.find(ext);
        return x == m->second.end() ? id : static_cast<int>(x->second);
    }
    // Unknown model: only an unambiguous mapping applies. A model whose stock
    // application opens this extension unclaimed disagrees with any mapping.
    for (auto &m : state.stock) {
        if (!m.second.count(ext)) continue;
        auto r = state.remap.find(m.first);
        if (r == state.remap.end() || !r->second.count(ext)) return id;
    }
    long found = -1;
    for (auto &m : state.remap) {
        auto x = m.second.find(ext);
        if (x == m.second.end()) continue;
        if (found >= 0 && found != static_cast<long>(x->second)) return id;
        found = x->second;
    }
    return found >= 0 ? static_cast<int>(found) : id;
}

// The activity numbers bread-menu sync allocated: "<id> <app_id>" lines.
struct Ids { std::map<std::string, unsigned> number; std::map<unsigned, std::string> owner; };
const Ids &allocated() {
    static Ids *ids;
    if (!ids) {
        ids = new Ids;
        const char *path = getenv("BREAD_MENUEXT_IDS");
        int fd = open(path && *path ? path : "/opt/var/lib/bread-menu/ids", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        FileInfo st; std::string text; char buf[4096]; ssize_t n;
        if (fd >= 0 && info_fd(fd, st) && S_ISREG(st.mode) && secure(st))
            while (text.size() < 256 * 1024 && ((n = read(fd, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))) if (n > 0) text.append(buf, n);
        if (fd >= 0) close(fd);
        for (size_t start = 0, end; start < text.size(); start = end + 1) {
            if ((end = text.find('\n', start)) == std::string::npos) end = text.size();
            size_t space = text.find(' ', start);
            unsigned long long v;
            if (space < end && parse_unsigned(text.data() + start, text.data() + space, 10, max_id, v) && v >= min_id) {
                std::string app_id = text.substr(space + 1, end - space - 1);
                ids->number[app_id] = static_cast<unsigned>(v);
                ids->owner[static_cast<unsigned>(v)] = app_id;
            }
        }
    }
    return *ids;
}

std::vector<Entry> load_registry(const char *dir, bool system) {
    std::vector<Entry> out;
    int dirfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    FileInfo st;
    if (dirfd < 0) { note(LOG_INFO, "no registry at %s", dir); return out; }
    if (!info_fd(dirfd, st) || !secure(st)) { note(LOG_ERR, "registry %s is not private; ignored", dir); close(dirfd); return out; }
    DIR *d = fdopendir(dirfd);
    if (!d) { close(dirfd); return out; }
    std::vector<std::string> names;
    while (dirent *de = readdir(d)) {
        std::string n = de->d_name;
        if (n.size() > 5 && n.compare(n.size() - 5, 5, ".conf") == 0) names.push_back(n);
    }
    std::sort(names.begin(), names.end());
    for (auto &n : names) {
        if (out.size() >= max_entries) { note(LOG_ERR, "more than %zu entries; rest ignored", max_entries); break; }
        Entry e; std::string why;
        if (!parse_file(dirfd, n.c_str(), e, why)) { note(LOG_ERR, "rejected %s: %s", n.c_str(), why.c_str()); continue; }
        // As bread-menu sync: an id= that the table gives another app is refused.
        const Ids &ids = allocated();
        auto owner = ids.owner.find(e.id);
        if (e.id && owner != ids.owner.end() && owner->second != e.app_id) {
            note(LOG_ERR, "rejected %s: id %u is allocated to %s", n.c_str(), e.id, owner->second.c_str()); continue;
        }
        if (!e.id && system) { note(LOG_ERR, "rejected %s: system registry entries need id=", n.c_str()); continue; }
        auto number = ids.number.find(e.app_id);
        if (!e.id && number == ids.number.end()) { note(LOG_ERR, "rejected %s: no activity number; run bread-menu sync", n.c_str()); continue; }
        if (!e.id) e.id = number->second;
        bool dup = false;
        for (auto &o : out) if (o.id == e.id || o.app_id == e.app_id) dup = true;
        if (dup) { note(LOG_ERR, "rejected %s: duplicate id or app_id", n.c_str()); continue; }
        out.push_back(std::move(e));  // Entry copies would import GLIBCXX_3.4.29
    }
    closedir(d);
    return out;
}

/* What bread-menu's launcher (/usr/bin/bread-<dash>) exports too, for the launches that go through
 * Baker's activity table instead: its number, and its D-Bus name and name, so that an app that
 * opens activity 0 with no name or service is whatever its registry file says. check_entry has
 * limited service and name to characters that need no quoting here but the name's spaces. */
std::string launch_command(const Entry &e) {
    std::string command = "BREAD_ACTIVITY=" + std::to_string(e.id);
    if (!e.service.empty()) command += " BREAD_SERVICE=com.humanware.app." + e.service;
    return command + " BREAD_APP_NAME='" + e.name + "' " + e.exec;
}

Result inject(const std::vector<Entry> &entries, const char *process, const std::string &exe_sha) {
    Result result{};
    Ranges ranges;
    if (!ranges.load()) { note(LOG_ERR, "cannot read /proc/self/maps"); return result; }
    std::vector<Found> all;
    ScanContext c{&ranges, &all, reinterpret_cast<const void *>(&inject)};
    dl_iterate_phdr(scan_object, &c);
    // Which copies to patch. AppIds.h has internal linkage, so each TU gets its
    // separate static copy and different read paths use different copies (menu-row
    // resolution uses a copy distinct from AppConfig::parse's). Every copy is
    // read only by findVal/findValPos lookups, so inserting higher-keyed entries
    // into all of them is safe. Default "all"; "exact"/"module" narrow it.
    //   all    - every validated copy in every module (guaranteed to cover the
    //            reader, at the cost of patching duplicates)
    //   module - every validated copy in the launcher's module (contains_maps)
    //   exact  - only the pinned authoritative copy per kind (exe_targets)
    const char *scope = getenv("BREAD_MENUEXT_SCOPE");
    if (!scope || !*scope) scope = "all";
    const ExeTarget *target = find_target(exe_sha);
    std::vector<Found> found;
    for (auto &f : all) {
        bool keep;
        if (!strcmp(scope, "exact") && target) keep = target_has(target, f.object, f.kind, f.off);
        else if (!strcmp(scope, "module")) keep = contains_maps(process, f.object);
        else keep = true;  // "all"
        if (keep) found.push_back(f);
    }
    result.maps = found.size();
    if (all.size() != found.size())
        note(LOG_INFO, "ignored %zu other map copy(ies)", all.size() - found.size());
    if (target && found.size() != target->n)
        note(LOG_WARNING, "matched %zu of %zu pinned target maps", found.size(), target->n);
    for (auto &f : found) note(LOG_INFO, "found %s map (%zu entries) at %s+%#lx", kind_names[f.kind], f.map->size(), f.object.c_str(), (unsigned long)f.off);
    bool have_exec = false, have_id = false;
    for (auto &f : found) { have_exec |= f.kind == kExec; have_id |= f.kind == kAppId; }
    if (!have_exec && !have_id) { note(LOG_ERR, "no activity maps found; nothing changed"); return result; }
    for (auto &e : entries) {
        // Reject an entry that collides with any vendor ID or app ID in any map.
        bool clash = false;
        for (auto &f : found) {
            if (f.map->count(e.id)) clash = true;
            if (f.kind == kAppId) for (auto &kv : *f.map) if (kv.second == e.app_id) clash = true;
        }
        if (clash) { note(LOG_ERR, "skipped id %u (%s): collides with an existing activity", e.id, e.app_id.c_str()); ++result.rejected; continue; }
        try {
            for (auto &f : found) {
                f.map->emplace(e.id, f.kind == kExec ? launch_command(e) : f.kind == kAppId ? e.app_id : e.name);
            }
            ++result.inserted;
        } catch (...) {
            note(LOG_ERR, "allocation failed at id %u", e.id); ++result.rejected; break;
        }
    }
    note(LOG_INFO, "inserted %zu entries into %zu maps, rejected %zu", result.inserted, result.maps, result.rejected);
    return result;
}

// Shared start: disable marker and executable pin. False leaves the process stock.
static bool admit(const char *process, std::string &dir, std::string &parent, std::string &digest) {
    debug_enabled = getenv("BREAD_MENUEXT_DEBUG") != nullptr;
    openlog("bread-menuext", LOG_PID, LOG_USER);
    const char *d = getenv("BREAD_MENUEXT_DIR");
    dir = d && *d ? d : default_dir;
    parent = dir.substr(0, dir.find_last_of('/'));
    if (exists(parent + "/disable")) { note(LOG_WARNING, "disabled by %s/disable", parent.c_str()); return false; }
    Sha256 hash; unsigned char bytes[4096]; ssize_t n;
    int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (fd < 0) { note(LOG_ERR, "cannot read executable"); return false; }
    while ((n = read(fd, bytes, sizeof bytes)) > 0 || (n < 0 && errno == EINTR)) for (ssize_t i = 0; i < n; ++i) hash.put(bytes[i]);
    close(fd);
    digest = hash.finish();
    const char *label = pin_label(digest, process);
    if (!label && !exists(parent + "/allow-unpinned")) {
        note(LOG_WARNING, "unrecognized %s %s; inert", process, digest.c_str()); return false;
    }
    note(LOG_INFO, "%s (%s)", process, label ? label : "unpinned, allowed");
    return true;
}

// apps.d plus the system registry; false when the two collide.
static bool load_all(const std::string &dir, std::vector<Entry> &entries) {
    entries = load_registry(dir.c_str());
    // Firmware-installed applications keep their records on the system
    // partition, independently of the Entware storage mount in recovery.
    const char *system = getenv("BREAD_MENUEXT_SYSTEM_DIR");
    if (!system && dir == default_dir) system = "/etc/bread-menu/apps.d";
    if (system && *system) {
        for (auto &entry : load_registry(system, true)) {
            bool collision = false;
            for (const auto &other : entries)
                if (other.id == entry.id || other.app_id == entry.app_id) collision = true;
            if (collision) { note(LOG_ERR, "duplicate system activity %u; registry rejected", entry.id); return false; }
            entries.push_back(std::move(entry));
        }
    }
    return true;
}

void run(const char *process) {
    std::string dir, parent, digest;
    std::vector<Entry> entries;
    if (admit(process, dir, parent, digest) && start_guard(parent, process) && load_all(dir, entries))
        inject(entries, process, digest);
    write_status(process);
}

// The file manager is launched on demand, so it gets neither map injection nor
// the start guard (short runs would otherwise exhaust it). Only the registry's
// file-type claims are loaded; empty claims mean the hooks stay pass-through.
static Claims load_file_types() {
    std::string dir, parent, digest;
    std::vector<Entry> entries;
    Claims claims;
    if (admit("filemanager", dir, parent, digest) && load_all(dir, entries)) {
        std::vector<Entry> typed;
        for (auto &e : entries) if (!e.extensions.empty()) typed.push_back(std::move(e));
        std::vector<std::string> notes;
        claims = build_claims(typed, notes);
        for (auto &n : notes) note(LOG_WARNING, "%s", n.c_str());
        note(LOG_INFO, "%zu application(s) claim %zu extension(s)", typed.size(), claims.size());
    }
    return claims;
}

}  // namespace menuext

// Interpose __libc_start_main: the dynamic loader's _dl_init has already run
// every shared library's constructors (libBaseApp builds the AppIds maps
// there), but the real __libc_start_main has not yet run the executable's
// init_array or main.
using MainFn = int (*)(int, char **, char **);
using StartFn = int (*)(MainFn, int, char **, void (*)(), void (*)(), void (*)(), void *);
static MainFn real_main;

// Each launcher reads its maps at a different moment, so it is injected in a
// different phase:
//   ctor - this preload's constructor, run by the loader's _dl_init after
//          the dependency libraries' constructors (libBaseApp has built its maps
//          by then); the earliest a preload can act.
//   pre  - before the real __libc_start_main (before the executable's init_array).
//   post - in the wrapped main, after init_array. baker's exec map is built
//          in its init_array and read later in main, so baker injects here. The
//          host fixture carries its maps in the executable too, so it tests post.
// BREAD_MENUEXT_TIMING=ctor|pre|post forces one phase.
static const char *current_process() {
    static char exe[256];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[n > 0 ? n : 0] = 0;
    const char *slash = n > 0 ? strrchr(exe, '/') : nullptr;
    return slash ? slash + 1 : "";
}

static bool g_injected = false;
static void menuext_do(const char *process) {
    if (g_injected) return;
    g_injected = true;
    try { menuext::run(process); } catch (...) {}
    // Dry run for on-device testing: report injection, never run the program.
    if (const char *probe = getenv("BREAD_MENUEXT_PROBE_EXIT"); probe && !strcmp(probe, "1")) _exit(0);
}

static bool want_phase(const char *process, const char *phase) {
    const char *t = getenv("BREAD_MENUEXT_TIMING");
    if (t && *t) return !strcmp(t, phase);
    // auto: baker injects in the wrapped main; appmenu is handled by the
    // AppMenuConfig interposers below (so no phase fires for it on device).
    return !strcmp(process, "baker") && !strcmp(phase, "post");
}

static void inject_phase(const char *phase) {
    const char *process = current_process();
    if (strcmp(process, "baker") && strcmp(process, "appmenu")) return;
    if (want_phase(process, phase)) menuext_do(process);
}

// appmenu resolves its menu rows when its own code calls AppMenuConfig::parse().
// parse_product() (App::parse per row)
// and parse_apps() (AppConfig::parse per appsConfigs file) look each app_id up
// in libBaseApp's id->app_id maps by exact compare, so injecting first lets any
// app_id resolve. All three are interposed (each is called through the PLT);
// menuext_do injects once. They return bool, which the caller tests.
#define MENUEXT_PARSE_HOOK(symbol)                                                         \
    extern "C" __attribute__((visibility("default"))) bool symbol(void *self) {            \
        if (!strcmp(current_process(), "appmenu")) menuext_do("appmenu");                 \
        static bool (*real)(void *) = nullptr;                                             \
        if (!real) real = reinterpret_cast<bool (*)(void *)>(dlsym(RTLD_NEXT, #symbol));   \
        return real ? real(self) : false;                                                  \
    }
MENUEXT_PARSE_HOOK(_ZN13AppMenuConfig5parseEv)
MENUEXT_PARSE_HOOK(_ZN13AppMenuConfig13parse_productEv)
MENUEXT_PARSE_HOOK(_ZN13AppMenuConfig10parse_appsEv)

__attribute__((constructor)) static void menuext_ctor() { inject_phase("ctor"); }

// File manager. Every open-file action in the stock filemanager runs one handler
// (docs/research.md, "File manager"): getDefaultAppsConfigs() returns a
// std::map<std::string, AppConfig> by value, GetModelNameStringInternal() names
// the model, AppConfig::get_extensions() gives the editor, book reader and notes
// lists per model, and launchWithArgument(id, "content=" + path) starts the
// hardcoded activity 1, 3 or 29. Registry claims are appended to the book
// reader's lists so the handler accepts the file, and the launch is redirected
// by extension. Outside the file manager, and whenever setup failed, every hook
// only calls the real function.
namespace {
// Stands for the std::map<std::string, AppConfig> that getDefaultAppsConfigs
// returns by value. Its user-provided destructor makes callers pass a hidden
// result pointer (r0 on ARM, x8 on AArch64, rdi on x86-64) whatever the ABI,
// and C++17 guaranteed elision lets the real function construct the caller's
// map in that storage. Nothing here ever copies or destroys one.
struct Configs {
    explicit Configs(void (*build)(void *)) { build(this); }
    Configs(const Configs &) = delete;
    ~Configs() {}
};
using ConfigsFn = Configs (*)();
using ModelFn = std::string (*)(int model);
using ExtensionsFn = const void *(*)(const void *config);
using LaunchFn = uintptr_t (*)(void *self, const int *id, const std::string *argument, bool, bool);
#define CONFIGS_SYMBOL "_ZN18MainMenuAppsConfig21getDefaultAppsConfigsB5cxx11Ev"
#define MODEL_SYMBOL "_Z26GetModelNameStringInternalB5cxx119ModelType"
#define EXTENSIONS_SYMBOL "_ZNK9AppConfig14get_extensionsB5cxx11Ev"
#define LAUNCH_SYMBOL "_ZN8hwcommon21DBusActivityMngrProxy18launchWithArgumentERKiRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEbb"
ConfigsFn real_configs; ModelFn real_model; ExtensionsFn real_extensions; LaunchFn real_launch;

pthread_mutex_t fm_lock = PTHREAD_MUTEX_INITIALIZER;
// Constructed on first use (under fm_lock): a firmware library constructor may
// call a hook before this library's own static initializers have run.
struct FmState {
    bool tried = false, active = false, logged = false, have_model = false;
    menuext::Claims claims;
    menuext::FileTypes types;
    std::string model;
};
FmState &fm() { static FmState state; return state; }
const char *const stock_apps[] = {"com.humanware.editor", "com.humanware.book_reader", "com.humanware.notes"};
using StrMap = std::map<std::string, std::string>;
// Map nodes hold the links, then the key string, then the value (an opaque
// AppConfig in the configs map: node+40 on ARM).
constexpr size_t key_offset = sizeof(std::_Rb_tree_node_base), value_offset = key_offset + sizeof(std::string);
#if defined(__arm__) && !defined(__aarch64__)
static_assert(value_offset == 40, "AppConfig at node+40 on the reader");
#endif

bool is_filemanager() {
    static int cached = -1;
    if (cached < 0) cached = !strcmp(current_process(), "filemanager");
    return cached;
}

// In-order nodes of a std::map of any key/value type, after the same link
// checks validate() applies. node_size is the readable size each node needs.
bool tree_nodes(const Ranges &r, void *map, size_t node_size, std::vector<std::_Rb_tree_node_base *> &out) {
    auto *h = reinterpret_cast<std::_Rb_tree_node_base *>(static_cast<char *>(map) + header_offset());
    if (!r.ok(h, sizeof *h + sizeof(size_t))) return false;
    size_t count; memcpy(&count, reinterpret_cast<char *>(h) + sizeof *h, sizeof count);
    if (count > max_nodes) return false;
    if (!count) return !h->_M_parent;
    auto *root = h->_M_parent;
    if (!r.ok(root, node_size) || root->_M_parent != h) return false;
    std::vector<std::_Rb_tree_node_base *> stack;
    std::_Rb_tree_node_base *n = root;
    while (n || !stack.empty()) {
        while (n) {
            if (!r.ok(n, node_size) || stack.size() > 64) return false;
            if (n->_M_left && (!r.ok(n->_M_left, node_size) || n->_M_left->_M_parent != n)) return false;
            if (n->_M_right && (!r.ok(n->_M_right, node_size) || n->_M_right->_M_parent != n)) return false;
            stack.push_back(n); n = n->_M_left;
        }
        n = stack.back(); stack.pop_back();
        if (out.size() >= count) return false;
        out.push_back(n);
        n = n->_M_right;
    }
    return out.size() == count && out.front() == h->_M_left && out.back() == h->_M_right;
}

const std::string *node_string(std::_Rb_tree_node_base *n, size_t offset) {
    return reinterpret_cast<const std::string *>(reinterpret_cast<char *>(n) + offset);
}

// The extension map of one AppConfig, checked before it is used as a StrMap.
StrMap *extension_map(const Ranges &r, const void *config) {
    void *m = const_cast<void *>(real_extensions(config));
    std::vector<std::_Rb_tree_node_base *> nodes;
    if (!r.ok(m, sizeof(StrMap)) || !tree_nodes(r, m, value_offset + sizeof(std::string), nodes)) return nullptr;
    std::string text;
    for (auto *n : nodes)
        if (!sane_string(r, node_string(n, key_offset), text) || !sane_string(r, node_string(n, value_offset), text, 4096)) return nullptr;
    return static_cast<StrMap *>(m);
}

// Called with fm_lock held: load the claims and resolve the real functions once.
bool fm_ready() {
    FmState &s = fm();
    if (s.tried) return s.active;
    s.tried = true;
    try {
        s.claims = menuext::load_file_types();
        if (!s.claims.empty()) {
            s.active = next_symbol(real_configs, CONFIGS_SYMBOL) && next_symbol(real_model, MODEL_SYMBOL) &&
                       next_symbol(real_extensions, EXTENSIONS_SYMBOL) && next_symbol(real_launch, LAUNCH_SYMBOL);
            if (!s.active) note(LOG_ERR, "file manager functions not found; stock behaviour");
        }
    } catch (...) { s.active = false; }
    write_status("filemanager");
    return s.active;
}

bool fm_enabled() {
    if (!is_filemanager()) return false;
    pthread_mutex_lock(&fm_lock);
    bool active = fm_ready();
    pthread_mutex_unlock(&fm_lock);
    return active;
}

// Called with fm_lock held, on the caller's freshly returned configs map.
void fm_inject(void *configs) {
    Ranges r;
    std::vector<std::_Rb_tree_node_base *> nodes;
    if (!r.load() || !tree_nodes(r, configs, value_offset + sizeof(void *), nodes)) { note(LOG_ERR, "unexpected application configs; unchanged"); return; }
    StrMap *lists[3] = {};
    std::string key;
    for (auto *n : nodes) {
        if (!sane_string(r, node_string(n, key_offset), key)) { note(LOG_ERR, "unexpected application id; unchanged"); return; }
        for (int i = 0; i < 3; ++i)
            if (key == stock_apps[i] && !(lists[i] = extension_map(r, reinterpret_cast<char *>(n) + value_offset))) {
                note(LOG_ERR, "unexpected %s extensions; unchanged", stock_apps[i]); return;
            }
    }
    if (!lists[1]) { if (!fm().logged) note(LOG_ERR, "no book reader configuration; unchanged"); fm().logged = true; return; }
    std::map<std::string, menuext::ExtSet> stock;
    for (auto *l : lists)
        if (l) for (auto &kv : *l) { auto s = menuext::split_extensions(kv.second); stock[kv.first].insert(s.begin(), s.end()); }
    StrMap updated(lists[1]->begin(), lists[1]->end());
    menuext::apply_claims(fm().claims, stock, updated, fm().types);
    for (auto &kv : updated) {
        auto it = lists[1]->find(kv.first);
        if (it != lists[1]->end() && it->second != kv.second) it->second = kv.second;
    }
    if (!fm().logged) {
        fm().logged = true;
        for (auto &kv : *lists[1]) note(LOG_INFO, "book reader %s: %s", kv.first.c_str(), kv.second.c_str());
        write_status("filemanager");
    }
}
}  // namespace

extern "C" __attribute__((visibility("default"))) Configs menuext_configs() __asm__(CONFIGS_SYMBOL);
extern "C" __attribute__((visibility("default"))) std::string menuext_model(int model) __asm__(MODEL_SYMBOL);
extern "C" __attribute__((visibility("default")))
uintptr_t menuext_launch(void *self, const int *id, const std::string *argument, bool a, bool b) __asm__(LAUNCH_SYMBOL);

// result is the caller's storage for the returned map.
static void build_configs(void *result) {
    ConfigsFn real = next_symbol(real_configs, CONFIGS_SYMBOL);
    if (!real) { syslog(LOG_ERR, "bread-menuext: getDefaultAppsConfigs not found"); return; }
    new (result) Configs(real());
    if (fm_enabled()) {
        pthread_mutex_lock(&fm_lock);
        try { fm_inject(result); } catch (...) {}
        pthread_mutex_unlock(&fm_lock);
    }
}

Configs menuext_configs() { return Configs(build_configs); }

std::string menuext_model(int model) {
    ModelFn real = next_symbol(real_model, MODEL_SYMBOL);
    if (!real) { syslog(LOG_ERR, "bread-menuext: GetModelNameStringInternal not found"); return std::string(); }
    std::string name = real(model);
    if (fm_enabled()) {
        pthread_mutex_lock(&fm_lock);
        try { fm().model = name; fm().have_model = true; } catch (...) {}
        pthread_mutex_unlock(&fm_lock);
    }
    return name;
}

uintptr_t menuext_launch(void *self, const int *id, const std::string *argument, bool a, bool b) {
    LaunchFn real = next_symbol(real_launch, LAUNCH_SYMBOL);
    if (!real) { syslog(LOG_ERR, "bread-menuext: launchWithArgument not found"); return 0; }
    int target = *id;
    if (fm_enabled()) {
        pthread_mutex_lock(&fm_lock);
        try {
            target = menuext::launch_target(fm().types, fm().have_model ? &fm().model : nullptr, *id, *argument);
            if (target != *id) {
                note(LOG_INFO, "open %s: activity %d -> %d", argument->c_str(), *id, target);
                write_status("filemanager");
            }
        } catch (...) { target = *id; }
        pthread_mutex_unlock(&fm_lock);
    }
    return target == *id ? real(self, id, argument, a, b) : real(self, &target, argument, a, b);
}

static int hooked_main(int argc, char **argv, char **envp) {
    inject_phase("post");
    return real_main(argc, argv, envp);
}

extern "C" __attribute__((visibility("default"))) int
__libc_start_main(MainFn main, int argc, char **argv, void (*init)(), void (*fini)(), void (*rtld_fini)(), void *stack_end) {
    auto real = reinterpret_cast<StartFn>(dlsym(RTLD_NEXT, "__libc_start_main"));
    if (!real) _exit(127);
    real_main = main;
    scrub_preload();
    inject_phase("pre");
    fm_enabled();  // file manager: load claims and write status even if nothing is opened
    return real(hooked_main, argc, argv, init, fini, rtld_fini, stack_end);
}
