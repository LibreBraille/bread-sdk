// bread-menuext: add extension applications to the firmware's compiled activity maps.
//
// Baker and appmenu bind menu rows to processes only through header-inline
// std::map<unsigned, std::string> tables from hwtools/libBaseApp/AppIds.h.
// See docs/research.md for the launch and map-resolution findings. This preload interposes
// __libc_start_main and injects at the right moment for each launcher (see
// inject_now / run_injection): appmenu before the executable's init_array
// (its menu resolver runs there over libBaseApp's maps), baker after it (its
// executable map is built there and read later in main). It finds the maps by content
// in writable segments. Every failure leaves the process untouched.
#include "menuext.h"
#include "sha256.h"

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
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
    // Exact outputs of the bundled boot-hook patch manifests. The preload runs
    // inside these copies, so checking only the stock hashes disables injection.
    {"1c6183bcd449bcdcdf075c592d04796fc348ab562d82312363c52235fe042755", "nls-3.0.1 patched appmenu"},
    {"24bc6c5dac9db7104b52bcd326c0ac16baea6e81545b4854400e0461aa7bb926", "nls-3.1.0 patched appmenu"},
    {"f4ed399de32d23206351365002a358efb20e6ca16748156803425b05c2485fc5", "commercial-2.6 patched appmenu"},
};

constexpr const char *default_dir = "/opt/etc/bread-menu/apps.d";
constexpr size_t max_entries = 1024, max_file = 4096, max_nodes = 4096;

bool debug_enabled;
std::string status_text;

void note(int priority, const char *format, ...) {
    char text[512];
    va_list args; va_start(args, format); vsnprintf(text, sizeof text, format, args); va_end(args);
    syslog(priority, "%s", text);
    if (debug_enabled) fprintf(stderr, "bread-menuext: %s\n", text);
    status_text += text; status_text += '\n';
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
    {"24bc6c5dac9db7104b52bcd326c0ac16baea6e81545b4854400e0461aa7bb926", "libBaseApp", appmenu_31_maps, 3},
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

bool sane_string(const Ranges &r, const std::string *s, std::string &out) {
    if (!r.ok(s, sizeof *s)) return false;
    // libstdc++ cxx11 layout: {char *p; size_t length; union{buf[16]; capacity}}.
    const char *p; size_t length;
    memcpy(&p, s, sizeof p); memcpy(&length, reinterpret_cast<const char *>(s) + sizeof p, sizeof length);
    if (length > 256 || !r.ok(p, length + 1) || p[length]) return false;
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
    for (unsigned char ch : s) if (!isalnum(ch) && !strchr(extra, ch)) return false;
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
    if (!why.empty()) return false;
    buf[n] = 0;
    std::string id;
    for (char *line = strtok(buf, "\n"); line; line = strtok(nullptr, "\n")) {
        if (!*line || *line == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) { why = "malformed line"; return false; }
        *eq = 0; std::string key = line, value = eq + 1;
        if (key == "id") id = value;
        else if (key == "app_id") e.app_id = value;
        else if (key == "name") e.name = value;
        else if (key == "exec") e.exec = value;
        else { why = "unknown key " + key; return false; }
    }
    return menuext::check_entry(id, e, why);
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
    bool good = write(fd, status_text.data(), status_text.size()) == (ssize_t)status_text.size();
    close(fd);
    if (!good || rename(tmp, path)) unlink(tmp);
}

}  // namespace

namespace menuext {

bool check_entry(const std::string &id, Entry &e, std::string &why) {
    unsigned long long v = 0;
    if (!parse_unsigned(id.data(), id.data() + id.size(), 10, max_id, v) || v < min_id) {
        why = "id must be " + std::to_string(min_id) + ".." + std::to_string(max_id); return false;
    }
    e.id = static_cast<unsigned>(v);
    if (e.app_id.size() < 3 || e.app_id.size() > 96 || !valid_chars(e.app_id, "._-") || e.app_id.rfind("com.humanware.", 0) == 0) { why = "bad app_id"; return false; }
    if (e.name.empty() || e.name.size() > 64 || !valid_chars(e.name, " ._-+()")) { why = "bad name"; return false; }
    // Baker runs "DAEMONIZE_APPS=1 " + exec + "&" through /bin/sh: allow no metacharacters.
    if (e.exec.empty() || e.exec.size() > 400 || e.exec[0] != '/' || !valid_chars(e.exec, " _./=:+,@%-")) { why = "bad exec"; return false; }
    if (e.exec.back() != ' ') e.exec += ' ';
    return true;
}

std::vector<Entry> load_registry(const char *dir) {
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
        bool dup = false;
        for (auto &o : out) if (o.id == e.id || o.app_id == e.app_id) dup = true;
        if (dup) { note(LOG_ERR, "rejected %s: duplicate id or app_id", n.c_str()); continue; }
        out.push_back(e);
    }
    closedir(d);
    return out;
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
                const std::string &v = f.kind == kExec ? e.exec : f.kind == kAppId ? e.app_id : e.name;
                f.map->emplace(e.id, v);
            }
            ++result.inserted;
        } catch (...) {
            note(LOG_ERR, "allocation failed at id %u", e.id); ++result.rejected; break;
        }
    }
    note(LOG_INFO, "inserted %zu entries into %zu maps, rejected %zu", result.inserted, result.maps, result.rejected);
    return result;
}

void run(const char *process) {
    debug_enabled = getenv("BREAD_MENUEXT_DEBUG") != nullptr;
    openlog("bread-menuext", LOG_PID, LOG_USER);
    const char *dir = getenv("BREAD_MENUEXT_DIR");
    if (!dir || !*dir) dir = default_dir;
    std::string base = dir;
    std::string parent = base.substr(0, base.find_last_of('/'));
    if (exists(parent + "/disable")) { note(LOG_WARNING, "disabled by %s/disable", parent.c_str()); write_status(process); return; }
    Sha256 hash; unsigned char bytes[4096]; ssize_t n;
    int fd = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
    if (fd < 0) { note(LOG_ERR, "cannot read executable"); write_status(process); return; }
    while ((n = read(fd, bytes, sizeof bytes)) > 0 || (n < 0 && errno == EINTR)) for (ssize_t i = 0; i < n; ++i) hash.put(bytes[i]);
    close(fd);
    std::string digest = hash.finish();
    const char *label = nullptr;
    for (auto &p : pins) if (digest == p.sha256) label = p.label;
    if (!label && !exists(parent + "/allow-unpinned")) {
        note(LOG_WARNING, "unrecognized %s %s; inert", process, digest.c_str()); write_status(process); return;
    }
    note(LOG_INFO, "%s (%s)", process, label ? label : "unpinned, allowed");
    if (!start_guard(parent, process)) { write_status(process); return; }
    auto entries = load_registry(dir);
    // Firmware-installed applications keep their records on the system
    // partition, independently of the Entware storage mount in recovery.
    const char *system = getenv("BREAD_MENUEXT_SYSTEM_DIR");
    if (!system && base == default_dir) system = "/etc/bread-menu/apps.d";
    if (system && *system) {
        for (const auto &entry : load_registry(system)) {
            bool collision = false;
            for (const auto &other : entries)
                if (other.id == entry.id || other.app_id == entry.app_id) collision = true;
            if (collision) { note(LOG_ERR, "duplicate system activity %u; registry rejected", entry.id); write_status(process); return; }
            entries.push_back(entry);
        }
    }
    inject(entries, process, digest);
    write_status(process);
}

}  // namespace menuext

// Interpose __libc_start_main and inject BEFORE calling the real one. Timing:
// the dynamic loader's _dl_init has already run every shared library's
// constructors (libBaseApp builds the AppIds maps there), but the real
// __libc_start_main has not yet run the EXECUTABLE's init_array. appmenu
// resolves the menu rows' app_ids (findValPos over the appId map) inside that
// init_array, so injecting here — before real() — gets our entries into the
// maps first. Injecting in the wrapped main (after init_array) was too late:
// the resolver saw only the 35 vendor entries and logged every row "not found".
using MainFn = int (*)(int, char **, char **);
using StartFn = int (*)(MainFn, int, char **, void (*)(), void (*)(), void (*)(), void *);
static MainFn real_main;

// Each launcher reads its maps at a different moment, so it is injected in a
// different phase:
//   ctor - this preload's constructor, run by the loader's _dl_init after
//          the dependency libraries' constructors (libBaseApp has built its maps
//          by then). This is the earliest a preload can act, and appmenu
//          resolves its menu rows (findValPos over libBaseApp's appId map) from
//          a static constructor during _dl_init, so appmenu must inject here.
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
    // parse_apps interposer below (so no phase fires for it on device).
    return !strcmp(process, "baker") && !strcmp(phase, "post");
}

static void inject_phase(const char *phase) {
    const char *process = current_process();
    if (strcmp(process, "baker") && strcmp(process, "appmenu")) return;
    if (want_phase(process, phase)) menuext_do(process);
}

// appmenu resolves the menu rows from AppMenuConfig::parse_apps(), which runs in
// a static constructor during _dl_init — before any preload hook (even this preload's
// constructor) can act. But symbol interposition is bound at load time, so
// overriding parse_apps catches that call wherever it happens: inject first,
// then run the real one, so the maps carry our entries before it resolves them.
extern "C" __attribute__((visibility("default"))) void _ZN13AppMenuConfig10parse_appsEv(void *self) {
    if (!strcmp(current_process(), "appmenu")) menuext_do("appmenu");
    static void (*real)(void *) = nullptr;
    if (!real) real = reinterpret_cast<void (*)(void *)>(dlsym(RTLD_NEXT, "_ZN13AppMenuConfig10parse_appsEv"));
    if (real) real(self);
}

__attribute__((constructor)) static void menuext_ctor() { inject_phase("ctor"); }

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
    return real(hooked_main, argc, argv, init, fini, rtld_fini, stack_end);
}
