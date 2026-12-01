// bread-settings: the Settings host of bread-menuext.
//
// The boot hook preloads this library into the stock SystemSettings program when
// its executable is a pinned build. It is the only library that interposes the
// Settings toolkit calls, so that several packages can extend Settings:
//
//   - Toggle entries: one file per switch in settings.d (see docs/settings.md).
//     The host adds a row for each page those entries name to the Settings main
//     page, above its close row, builds the page from the toolkit's own toggle
//     prompts, and runs the entry's commands.
//   - Plugins: shared libraries named by a type=plugin entry. They receive the
//     toolkit events listed in bread-settings.h and build their own pages.
//
// Nothing runs unless the executable and its toolkit libraries match a pinned
// firmware. Firmware objects are never patched; the host only adds objects it
// creates through the toolkit's own constructors. Every failure leaves stock
// Settings behaviour in place.
#include "bread-settings.h"
#include "private-files.h"
#include "settings-hwlabel.h"
#include "sha256.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <cxxabi.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>

#if defined(__arm__) && defined(__GLIBC__)
// The reader's glibc 2.26 predates __libc_single_threaded; libstdc++ headers
// read it for shared_ptr reference counts. 0 keeps the atomic path.
extern "C" { __attribute__((visibility("hidden"))) char __libc_single_threaded = 0; }
// GCC 14 emits this EH helper; the reader's GCC 7 runtime predates its export.
extern "C" __attribute__((noreturn))
void __cxa_call_terminate(void *exception) noexcept {
    __cxxabiv1::__cxa_begin_catch(exception);
    std::terminate();
}
asm(".hidden __cxa_call_terminate");
namespace std {
__attribute__((noreturn)) void __throw_bad_array_new_length() {
    __cxxabiv1::__cxa_throw_bad_array_new_length();
}
}
asm(".hidden _ZSt28__throw_bad_array_new_lengthv");
#endif

// Firmware pins: SystemSettings, libBaseApp (stock or the earlier menu-patched
// build) and libhwcommon, per firmware. Overridable for the host tests.
#ifndef NLS_SETTINGS_EXECUTABLE_SHA256
#define NLS_SETTINGS_EXECUTABLE_SHA256 "c7301b9d81b2998a09199b25e184c7fb87c009701805e2311634b0c75e2cd675"
#endif
#ifndef NLS_SETTINGS_BASEAPP_SHA256
#define NLS_SETTINGS_BASEAPP_SHA256 "f1737d8912db4367c478fbb0eda4045f41b524323eade9c18f21dc1f83853bc0"
#endif
#ifndef NLS_SETTINGS_BASEAPP_MENUS_SHA256
#define NLS_SETTINGS_BASEAPP_MENUS_SHA256 "e4ed258f7be7d2753ed50a99827f7042c1f5e8bbcc1566c24a7c153c9fdd7a8e"
#endif
#ifndef NLS_SETTINGS_HWCOMMON_SHA256
#define NLS_SETTINGS_HWCOMMON_SHA256 "857d8bd56524b69944961d2e1722bc288fd7caf56a3c0b7c7986150dce570a1f"
#endif
#ifndef NLS31_SETTINGS_EXECUTABLE_SHA256
#define NLS31_SETTINGS_EXECUTABLE_SHA256 "7287b6d576609d171dc0bd334e4df6b49bac9a4c83ac7879db3f8b0937e26a0e"
#endif
#ifndef NLS31_SETTINGS_BASEAPP_SHA256
#define NLS31_SETTINGS_BASEAPP_SHA256 "fd34a7ccc11acac71ecfca48266ca39b1f6a008c7a9c575bd12986c743740e22"
#endif
#ifndef NLS31_SETTINGS_BASEAPP_MENUS_SHA256
#define NLS31_SETTINGS_BASEAPP_MENUS_SHA256 "2bf9889b13c798bdab92a2107a6789d7383eb990a83580820e8d8e7c93b14b2e"
#endif
#ifndef NLS31_SETTINGS_HWCOMMON_SHA256
#define NLS31_SETTINGS_HWCOMMON_SHA256 "367863df1b7c3a241006cbca92e0c2748d766a701891d1d7eb9c23ff2d176efb"
#endif
#ifndef BRAILLE_SETTINGS_EXECUTABLE_SHA256
#define BRAILLE_SETTINGS_EXECUTABLE_SHA256 "5e438bda7d1cf709e6d74d4a398a9b059bb9312bd5b30c47e82acc4a6cc3a21d"
#endif
#ifndef BRAILLE_SETTINGS_BASEAPP_SHA256
#define BRAILLE_SETTINGS_BASEAPP_SHA256 "6a4549e1891f451394d54c4c10383b311b6e253d77d7074f49e3443510b07f87"
#endif
#ifndef BRAILLE_SETTINGS_BASEAPP_MENUS_SHA256
#define BRAILLE_SETTINGS_BASEAPP_MENUS_SHA256 "f745bbb0760ea39a58e0e33a187be1b7a6a25189d4a402500f3a7834fe30c517"
#endif
#ifndef BRAILLE_SETTINGS_HWCOMMON_SHA256
#define BRAILLE_SETTINGS_HWCOMMON_SHA256 "ed2af3491191ae88fe818d0387c5c8f8a8072b7a66d751e971e889b8c83f20f7"
#endif

// Registration directories; the /etc one (written by the unlock) shadows /opt.
#ifndef BREAD_SETTINGS_ETC_DIR
#define BREAD_SETTINGS_ETC_DIR "/etc/bread-menu/settings.d"
#endif
#ifndef BREAD_SETTINGS_OPT_DIR
#define BREAD_SETTINGS_OPT_DIR "/opt/etc/bread-menu/settings.d"
#endif
// Plugin libraries live under /opt/lib/ or this second directory.
#ifndef BREAD_SETTINGS_PLUGIN_PREFIX
#define BREAD_SETTINGS_PLUGIN_PREFIX "/usr/lib/"
#endif
// How long an entry's commands may take to report status and to make a change.
#ifndef BREAD_SETTINGS_STATUS_SECONDS
#define BREAD_SETTINGS_STATUS_SECONDS 5
#endif
#ifndef BREAD_SETTINGS_CHANGE_SECONDS
#define BREAD_SETTINGS_CHANGE_SECONDS 20
#endif
// Debug trace: written while the marker exists (see docs/settings.md).
#ifndef BREAD_SETTINGS_DEBUG_MARKER
#define BREAD_SETTINGS_DEBUG_MARKER "/opt/etc/bread-menu/settings-debug"
#endif
#ifndef BREAD_SETTINGS_TRACE
#define BREAD_SETTINGS_TRACE "/run/bread-menuext/settings.trace"
#endif

#define EXPORT __attribute__((visibility("default")))

namespace {
using private_files::FileInfo;
using private_files::info_fd;
using private_files::info_path;
using private_files::private_directory;
using private_files::private_file;
using private_files::secure;
using Shared = std::shared_ptr<void>;

constexpr const char *ctor1 = "_ZN9ContainerC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP7BaseAppPS_St10shared_ptrI5LabelE";
constexpr const char *ctor2 = "_ZN9ContainerC2ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP7BaseAppPS_St10shared_ptrI5LabelE";
constexpr const char *ctor31_1 = "_ZN9ContainerC1ERK7HWLabelP7BaseAppPS_S0_";
constexpr const char *ctor31_2 = "_ZN9ContainerC2ERK7HWLabelP7BaseAppPS_S0_";
constexpr const char *label_ctor = "_ZN5LabelC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE";
constexpr const char *raw_add = "_ZN9Container9addPromptEP6Prompt";
constexpr const char *shared_add = "_ZN9Container9addPromptESt10shared_ptrI6PromptE";
constexpr const char *index_add = "_ZN9Container9addPromptESt10shared_ptrI6PromptEi";
constexpr const char *prompt_count = "_ZN9Container18getNumberOfPromptsEv";
constexpr const char *prompt_list = "_ZN9Container10getPromptsEv";
constexpr const char *find_prompt = "_ZN9Container16getPromptByLabelERKSt10shared_ptrI5LabelE";
constexpr const char *find_prompt31 = "_ZN9Container16getPromptByLabelERK7HWLabel";
constexpr const char *clear_page = "_ZN9Container5clearEv";
constexpr const char *dtor1 = "_ZN9ContainerD1Ev";
constexpr const char *dtor2 = "_ZN9ContainerD2Ev";
constexpr const char *dtor0 = "_ZN9ContainerD0Ev";
constexpr const char *current_raw = "_ZN7BaseApp19setCurrentContainerEP9Containerbb";
constexpr const char *current_shared = "_ZN7BaseApp19setCurrentContainerESt10shared_ptrI9ContainerEb";
constexpr const char *toggle_ctor = "_ZN17ToggleValuePromptC1ESt10shared_ptrI5LabelEP9ContainerRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEESC_bRKSt8functionIFvbEERKSD_IFbbEESC_";
constexpr const char *toggle31 = "_ZN17ToggleValuePromptC1ERK7HWLabelP9ContainerS0_S0_bRKSt8functionIFvbEERKS5_IFbbEES0_";
constexpr const char *toggle_set = "_ZN17ToggleValuePrompt21setFirstElementActiveEb";
constexpr const char *refresh = "_ZN6Prompt14refreshDisplayEb";
constexpr const char *action_ctor = "_ZN11BasicActionC1ESt10shared_ptrI5LabelEP9Container";
constexpr const char *action31 = "_ZN11BasicActionC1ERK7HWLabelP9Container";
constexpr const char *action_table = "_ZTV11BasicAction";
constexpr const char *prompt_d1 = "_ZN6PromptD1Ev";
constexpr const char *prompt_d0 = "_ZN6PromptD0Ev";
constexpr const char *error_ctor = "_ZN7BaseApp9showErrorESt10shared_ptrI5LabelE12FeedbackType14MessageRefresh";
constexpr const char *error31 = "_ZN7BaseApp9showErrorERK7HWLabel12FeedbackType14MessageRefresh";
constexpr const char *tts_string = "_ZNK7HWLabel12getTTSStringB5cxx11Ev";

// Firmware message ids: the toolkit shows them in the reader's language.
constexpr const char *text_on = "Mess_On", *text_off = "Mess_Off", *text_back = "Mess_Back", *text_error = "Mess_Error",
                      *text_close = "Mess_Close";

constexpr std::size_t max_file = 4096, max_entries = 64, max_label = 64, max_args = 16, max_command = 400;

using Ctor = void *(*)(void *, const std::string &, void *, void *, Shared);
using Ctor31 = void *(*)(void *, const void *, void *, void *, void *);

void note(const char *what, const char *detail = "", const char *why = "") {
    syslog(LOG_WARNING, "bread-settings: %s%s%s%s", what, detail, *why ? ": " : "", why);
}

// ---------------------------------------------------------------- toolkit

// Toolkit symbols through explicit library handles, so a call the host or a
// plugin makes while handling an event never re-enters the host.
void *lookup(const char *name, bool common = false) {
    static void *base = dlopen("libBaseApp.so", RTLD_LAZY | RTLD_NOLOAD);
    static void *hw = dlopen("libhwcommon.so", RTLD_LAZY | RTLD_NOLOAD);
    void *handle = common ? hw : base;
    return handle ? dlsym(handle, name) : nullptr;
}
// For the host's own calls: a missing symbol fails the operation, not the program.
template <class T> T native(const char *name, bool common = false) {
    auto result = reinterpret_cast<T>(lookup(name, common));
    if (!result) throw std::runtime_error("missing Settings toolkit symbol");
    return result;
}
// For the interposers: the firmware's own definition, found through the
// library handle or, failing that, as the next definition after this library.
template <class T> T forward(const char *name) {
    void *f = lookup(name);
    if (!f) f = dlsym(RTLD_NEXT, name);
    if (!f) abort();  // the firmware called a symbol that exists nowhere
    return reinterpret_cast<T>(f);
}

// ---------------------------------------------------------------- profile

std::string file_sha256(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return std::string();
    Sha256 hash;
    unsigned char bytes[4096];
    ssize_t n;
    do {
        n = read(fd, bytes, sizeof bytes);
        for (ssize_t i = 0; i < n; ++i) hash.put(bytes[i]);
    } while (n > 0 || (n < 0 && errno == EINTR));
    close(fd);
    return n == 0 ? hash.finish() : std::string();
}
std::string library_sha256(const char *symbol, bool common) {
    Dl_info info{};
    void *address = lookup(symbol, common);
    return address && dladdr(address, &info) && info.dli_fname ? file_sha256(info.dli_fname) : std::string();
}

extern "C" char *program_invocation_short_name;
int detect() {
    const char *name = program_invocation_short_name;
    if (!name || std::strcmp(name, "SystemSettings")) return 0;
    struct Pin { int profile; const char *exe, *base, *menus, *hwcommon, *base_symbol, *common_symbol; };
    static const Pin pins[] = {
        {BREAD_SETTINGS_NLS, NLS_SETTINGS_EXECUTABLE_SHA256, NLS_SETTINGS_BASEAPP_SHA256,
         NLS_SETTINGS_BASEAPP_MENUS_SHA256, NLS_SETTINGS_HWCOMMON_SHA256, ctor1, label_ctor},
        {BREAD_SETTINGS_NLS31, NLS31_SETTINGS_EXECUTABLE_SHA256, NLS31_SETTINGS_BASEAPP_SHA256,
         NLS31_SETTINGS_BASEAPP_MENUS_SHA256, NLS31_SETTINGS_HWCOMMON_SHA256, ctor31_1, settings_hwlabel::constructor},
        {BREAD_SETTINGS_BRAILLE, BRAILLE_SETTINGS_EXECUTABLE_SHA256, BRAILLE_SETTINGS_BASEAPP_SHA256,
         BRAILLE_SETTINGS_BASEAPP_MENUS_SHA256, BRAILLE_SETTINGS_HWCOMMON_SHA256, ctor1, label_ctor},
    };
    const std::string exe = file_sha256("/proc/self/exe");
    for (const Pin &p : pins) {
        if (exe != p.exe) continue;
        const std::string base = library_sha256(p.base_symbol, false);
        if ((base == p.base || base == p.menus) && library_sha256(p.common_symbol, true) == p.hwcommon) return p.profile;
    }
    return 0;
}
int profile() {
    static const int checked = detect();
    return checked;
}
bool modern() { return profile() == BREAD_SETTINGS_NLS31; }

std::recursive_mutex &mutex() { static auto *m = new std::recursive_mutex; return *m; }

// ---------------------------------------------------------------- debug trace

bool debugging() {
    static const bool on = access(BREAD_SETTINGS_DEBUG_MARKER, F_OK) == 0;
    return on;
}
void trace(const char *format, ...) __attribute__((format(printf, 1, 2)));
void trace(const char *format, ...) {
    if (!debugging()) return;
    int fd = open(BREAD_SETTINGS_TRACE, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return;
    char line[512];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(line, sizeof line - 1, format, args);
    va_end(args);
    if (n > 0 && private_file(fd)) {
        std::size_t size = std::min(static_cast<std::size_t>(n), sizeof line - 2);
        line[size] = '\n';
        (void)!write(fd, line, size + 1);
    }
    close(fd);
}

// ---------------------------------------------------------------- registry

using Fields = std::map<std::string, std::string>;
struct Entry { std::string name; Fields fields; };

bool parse(const std::string &text, Fields &out, std::string &why) {
    out.clear();
    if (text.find('\0') != std::string::npos) { why = "NUL byte"; return false; }
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::size_t equals = line.find('=');
        if (equals == 0 || equals == std::string::npos) { why = "line without key=value"; return false; }
        if (!out.emplace(line.substr(0, equals), line.substr(equals + 1)).second) { why = "key given twice"; return false; }
    }
    if (out.empty()) { why = "empty"; return false; }
    return true;
}

bool entry_name(const char *name) {
    std::size_t n = std::strlen(name);
    if (n < 6 || n > 64 || std::strcmp(name + n - 5, ".conf")) return false;
    if (!((name[0] >= 'a' && name[0] <= 'z') || (name[0] >= '0' && name[0] <= '9'))) return false;
    for (std::size_t i = 0; i < n - 5; ++i) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) return false;
    }
    return true;
}

// Entries of one directory, in name order. An entry that cannot be used is
// kept without fields: it still hides an /opt entry of the same name.
void read_dir(const char *path, std::map<std::string, Entry> &entries) {
    int dfd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dfd < 0) return;
    if (!private_directory(dfd)) { note("directory not private to root, ignored: ", path); close(dfd); return; }
    DIR *dir = fdopendir(dfd);
    if (!dir) { close(dfd); return; }
    std::vector<std::string> names;
    while (dirent *d = readdir(dir))
        if (entry_name(d->d_name)) names.push_back(d->d_name);
    std::sort(names.begin(), names.end());
    for (const auto &name : names) {
        if (entries.count(name)) continue;
        if (entries.size() >= max_entries) { note("too many entries, rest ignored: ", path); break; }
        Entry e{name, {}};
        std::string why;
        // O_NONBLOCK: a FIFO must not stall Settings; regular files ignore it.
        int fd = openat(dirfd(dir), name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        char buf[max_file + 1];
        ssize_t n = -1;
        if (fd < 0) why = errno == ELOOP ? "symbolic link" : "cannot open";
        else if (!private_file(fd)) why = "not a private regular file";
        else if ((n = read(fd, buf, sizeof buf)) < 0 || static_cast<std::size_t>(n) > max_file) why = "unreadable or larger than 4 KB";
        if (fd >= 0) close(fd);
        if (why.empty()) parse(std::string(buf, static_cast<std::size_t>(n)), e.fields, why);
        if (!why.empty()) { e.fields.clear(); note("ignored entry ", name.c_str(), why.c_str()); }
        entries[name] = std::move(e);
    }
    closedir(dir);
}

std::vector<Entry> registry() {
    std::map<std::string, Entry> entries;
    read_dir(BREAD_SETTINGS_ETC_DIR, entries);
    read_dir(BREAD_SETTINGS_OPT_DIR, entries);
    std::vector<Entry> out;
    for (auto &item : entries) if (!item.second.fields.empty()) out.push_back(std::move(item.second));
    return out;
}

std::string field(const Fields &f, const char *key) {
    auto it = f.find(key);
    return it == f.end() ? std::string() : it->second;
}
bool only_keys(const Fields &f, std::initializer_list<const char *> keys, std::string &why) {
    for (const auto &kv : f) {
        bool known = false;
        for (const char *k : keys) known = known || kv.first == k;
        if (!known) { why = "unknown key " + kv.first; return false; }
    }
    return true;
}

// ---------------------------------------------------------------- plugins

// Every directory from the trusted top down to the library is private to
// root, and so is the library. Returns the library opened, or -1.
int open_plugin(const std::string &path, std::string &why) {
    char resolved[PATH_MAX], top[PATH_MAX];
    if (path.size() > 200 || path.size() < 4 || path.compare(path.size() - 3, 3, ".so")) { why = "not a .so path"; return -1; }
    if (!realpath(path.c_str(), resolved)) { why = "missing"; return -1; }
    std::string file = resolved;
    std::string start;
    for (const char *prefix : {"/opt/lib/", BREAD_SETTINGS_PLUGIN_PREFIX}) {
        if (path.rfind(prefix, 0) != 0 || !realpath(prefix, top)) continue;
        std::string dir = std::string(top) + "/";
        if (file.rfind(dir, 0) == 0) start = top;
    }
    if (start.empty()) { why = "outside /opt/lib and " BREAD_SETTINGS_PLUGIN_PREFIX; return -1; }
    for (std::size_t at = start.size(); at != std::string::npos; at = file.find('/', at + 1)) {
        FileInfo st;
        std::string dir = file.substr(0, at);
        if (!info_path(dir.c_str(), false, st) || !S_ISDIR(st.mode) || !secure(st)) { why = "directory not private: " + dir; return -1; }
    }
    int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0 || !private_file(fd)) { why = "not a private regular file"; if (fd >= 0) close(fd); return -1; }
    return fd;
}

std::vector<bread_settings_plugin> &plugins() {
    static auto *list = new std::vector<bread_settings_plugin>;
    return *list;
}

void load_plugins() {
    static bool loaded;
    if (loaded) return;
    loaded = true;
    for (const auto &e : registry()) {
        if (field(e.fields, "type") != "plugin") continue;
        std::string why;
        if (!only_keys(e.fields, {"type", "library"}, why)) { note("ignored plugin ", e.name.c_str(), why.c_str()); continue; }
        int fd = open_plugin(field(e.fields, "library"), why);
        if (fd < 0) { note("ignored plugin ", e.name.c_str(), why.c_str()); continue; }
        // Load the file that was checked, not whatever the name points at now.
        char self[32];
        std::snprintf(self, sizeof self, "/proc/self/fd/%d", fd);
        void *handle = dlopen(self, RTLD_NOW | RTLD_LOCAL);
        close(fd);
        if (!handle) { note("cannot load plugin ", e.name.c_str(), dlerror()); continue; }
        using Init = const bread_settings_plugin *(*)(unsigned, int);
        auto init = reinterpret_cast<Init>(dlsym(handle, "bread_settings_init"));
        const bread_settings_plugin *p = nullptr;
        if (!init) why = "no bread_settings_init";
        else {
            try { p = init(BREAD_SETTINGS_ABI, profile()); } catch (...) { why = "bread_settings_init threw"; }
            if (p && (p->abi != BREAD_SETTINGS_ABI || p->size < BREAD_SETTINGS_PLUGIN_SIZE_1)) { why = "ABI mismatch"; p = nullptr; }
        }
        if (!p) {
            if (!why.empty()) note("ignored plugin ", e.name.c_str(), why.c_str());
            dlclose(handle);
            continue;
        }
        // A newer plugin's table may be longer: take the fields this host knows.
        bread_settings_plugin copy{};
        std::memcpy(&copy, p, std::min<std::size_t>(p->size, sizeof copy));
        plugins().push_back(copy);
    }
}

// Profile check and plugin loading, once, on the first toolkit event.
bool active() {
    if (!profile()) return false;
    load_plugins();
    return true;
}

// ---------------------------------------------------------------- commands

bool command_text(const std::string &s) {
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::strchr(" _./=:+,@%-", c))) return false;
    return true;
}
// Split on single spaces; the program must be a private executable.
bool split_command(const std::string &text, std::vector<std::string> &argv, std::string &why) {
    argv.clear();
    if (text.empty() || text.size() > max_command || text[0] != '/' || !command_text(text)) { why = "bad command"; return false; }
    std::size_t at = 0;
    while (at <= text.size()) {
        std::size_t end = text.find(' ', at);
        if (end == std::string::npos) end = text.size();
        if (end == at) { why = "empty argument"; return false; }
        argv.push_back(text.substr(at, end - at));
        if (argv.size() > max_args) { why = "too many arguments"; return false; }
        at = end + 1;
    }
    FileInfo st;
    std::string dir = argv[0].substr(0, argv[0].rfind('/') + 1);
    if (!info_path(argv[0].c_str(), true, st) || !S_ISREG(st.mode) || !secure(st) || !(st.mode & 0100) ||
        !info_path(dir.c_str(), true, st) || !secure(st)) {
        why = "program is not a private executable: " + argv[0];
        return false;
    }
    return true;
}

bool printable(const std::string &s) {
    for (unsigned char c : s) if (c < 32 || c == 127) return false;
    return true;
}

// The first line of a command's error output, as label text: control
// characters dropped, at most max_label bytes, never cut inside a UTF-8 character.
std::string message_line(const std::string &raw) {
    std::string out;
    for (unsigned char c : raw.substr(0, raw.find('\n'))) if (c >= 32 && c != 127) out += static_cast<char>(c);
    if (out.size() > max_label) {
        std::size_t cut = max_label;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xc0) == 0x80) --cut;
        out.resize(cut);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// Move fd above the standard descriptors so dup2 onto 0-2 cannot close it.
int above_stdio(int fd) {
    while (fd >= 0 && fd <= 2) fd = dup(fd);
    return fd;
}

// Runs argv without a shell. Returns the exit status, or -1 when the command
// could not run, was killed, or ran past the deadline; then its process group
// is killed so a stuck helper cannot hold the Settings screen.
int run(const std::vector<std::string> &args, int seconds, std::string &errors) {
    errors.clear();
    std::vector<char *> argv;
    for (const auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    static char path[] = "PATH=/usr/sbin:/usr/bin:/sbin:/bin:/opt/sbin:/opt/bin";
    char *envp[] = {path, nullptr};
    int fds[2];
    if (pipe2(fds, O_CLOEXEC)) return -1;
    // Reap our own child even if Settings ignores SIGCHLD or reaps in a handler.
    struct sigaction standard{}, saved{};
    standard.sa_handler = SIG_DFL;
    sigemptyset(&standard.sa_mask);
    sigaction(SIGCHLD, &standard, &saved);
    const long open_max = std::min(sysconf(_SC_OPEN_MAX) > 0 ? sysconf(_SC_OPEN_MAX) : 1024L, 65536L);
    pid_t child = fork();
    if (child == 0) {
        setpgid(0, 0);
        sigaction(SIGPIPE, &standard, nullptr);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        int err = above_stdio(fds[1]), quiet = above_stdio(open("/dev/null", O_RDWR));
        if (err < 0 || quiet < 0 || dup2(quiet, 0) < 0 || dup2(quiet, 1) < 0 || dup2(err, 2) < 0) _exit(127);
        if (chdir("/") != 0) _exit(127);
        // Nothing of Settings' survives into the command or what it leaves running.
        for (long fd = 3; fd < open_max; ++fd) close(static_cast<int>(fd));
        execve(argv[0], argv.data(), envp);
        _exit(127);
    }
    close(fds[1]);
    if (child < 0) { close(fds[0]); sigaction(SIGCHLD, &saved, nullptr); return -1; }
    setpgid(child, child);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    bool eof = false, exited = false;
    int status = 0;
    for (;;) {
        if (!exited) {
            pid_t r = waitpid(child, &status, WNOHANG);
            if (r == child) exited = true;
            else if (r < 0 && errno != EINTR) { exited = true; status = -1; }
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            if (exited) break;  // stop draining output a left-behind process keeps writing
            kill(-child, SIGKILL);
            pid_t r;
            do r = waitpid(child, &status, 0); while (r < 0 && errno == EINTR);
            close(fds[0]);
            sigaction(SIGCHLD, &saved, nullptr);
            return -1;
        }
        if (eof) {
            if (exited) break;
            (void)poll(nullptr, 0, 50);
            continue;
        }
        // Read only when poll says the read will not block (no fcntl on glibc 2.26).
        pollfd p{fds[0], POLLIN, 0};
        int ready = poll(&p, 1, exited ? 0 : 50);
        if (ready > 0) {
            char data[256];
            ssize_t n = read(fds[0], data, sizeof data);
            if (n > 0) errors.append(data, static_cast<std::size_t>(n));
            else if (n == 0 || errno != EINTR) eof = true;
            if (errors.size() >= 1024) eof = true;  // enough for a message line
        } else if (exited) {
            // Done, and whatever it left running may hold the pipe: take what is there.
            break;
        }
    }
    close(fds[0]);
    sigaction(SIGCHLD, &saved, nullptr);
    if (status == -1 || !WIFEXITED(status)) return -1;
    return WEXITSTATUS(status);
}

// ---------------------------------------------------------------- toggle pages

struct Toggle {
    std::string label, on_label, off_label;
    std::vector<std::string> status, toggle, on, off;
    bool current = false;
    void *prompt = nullptr;
};
struct Page {
    std::string title;
    std::vector<Toggle> toggles;
    void *action = nullptr;  // its row on the main page, owned by that page
    Shared page;             // built on first open
};
struct Root {
    void *root = nullptr, *app = nullptr;
    bool appended = false;
    std::vector<Page> pages;
};
std::shared_ptr<Root> &context() { static auto *p = new std::shared_ptr<Root>; return *p; }

bool label_text(const std::string &s) { return !s.empty() && s.size() <= max_label && printable(s); }

bool make_toggle(const Entry &e, Toggle &t, std::string &why) {
    const Fields &f = e.fields;
    if (!only_keys(f, {"type", "page", "label", "status", "toggle", "on", "off", "on_label", "off_label"}, why)) return false;
    t.label = field(f, "label");
    t.on_label = f.count("on_label") ? field(f, "on_label") : text_on;
    t.off_label = f.count("off_label") ? field(f, "off_label") : text_off;
    if (!label_text(t.label) || !label_text(t.on_label) || !label_text(t.off_label)) { why = "bad label"; return false; }
    if (!split_command(field(f, "status"), t.status, why)) return false;
    if (f.count("toggle")) {
        if (f.count("on") || f.count("off")) { why = "toggle together with on/off"; return false; }
        return split_command(field(f, "toggle"), t.toggle, why);
    }
    if (!f.count("on") || !f.count("off")) { why = "needs toggle, or both on and off"; return false; }
    return split_command(field(f, "on"), t.on, why) && split_command(field(f, "off"), t.off, why);
}

std::vector<Page> load_pages() {
    std::vector<Page> pages;
    for (const auto &e : registry()) {
        const std::string type = field(e.fields, "type");
        if (type == "plugin") continue;
        std::string why = type == "toggle" ? "" : "unknown type " + type;
        Toggle t;
        const std::string title = field(e.fields, "page");
        if (why.empty() && !label_text(title)) why = "bad page";
        if (why.empty()) make_toggle(e, t, why);
        if (!why.empty()) { note("ignored entry ", e.name.c_str(), why.c_str()); continue; }
        auto page = std::find_if(pages.begin(), pages.end(), [&](const Page &p) { return p.title == title; });
        if (page == pages.end()) page = pages.insert(pages.end(), Page{title, {}, nullptr, {}});
        page->toggles.push_back(std::move(t));
    }
    return pages;
}

Shared label(const std::string &text) {
    void *p = ::operator new(28);
    try { native<void *(*)(void *, const std::string &)>(label_ctor, true)(p, text); }
    catch (...) { ::operator delete(p); throw; }
    return Shared(p, [](void *v) { auto table = *static_cast<void ***>(v); reinterpret_cast<void (*)(void *)>(table[1])(v); });
}
settings_hwlabel::Value hwlabel(const std::string &text) {
    return settings_hwlabel::Value(text, reinterpret_cast<void *>(native<void *(*)(void *, const void *)>(settings_hwlabel::constructor, true)));
}
std::string hwlabel_text(const void *title) {
    try { return native<std::string (*)(const void *)>(tts_string, true)(title); } catch (...) { return std::string(); }
}

// The firmware's error feedback: its sound and the message.
void show_error(void *app, const std::string &text) noexcept {
    try {
        if (modern()) {
            auto value = hwlabel(text);
            native<void (*)(void *, const void *, int, int)>(error31)(app, value.get(), 0, 0);
        } else {
            native<void (*)(void *, Shared, int, int)>(error_ctor)(app, label(text), 0, 0);
        }
    } catch (...) {}
}

// 1 on, 0 off, -1 unknown (the status contract: exit 0 on, 3 off).
int query(const Toggle &t, std::string &errors) {
    int code = run(t.status, BREAD_SETTINGS_STATUS_SECONDS, errors);
    return code == 0 ? 1 : code == 3 ? 0 : -1;
}

void synchronize(const Toggle &t) {
    if (t.prompt) native<void (*)(void *, bool)>(toggle_set)(t.prompt, t.current);
}

void commit(std::weak_ptr<Root> weak, std::size_t page, std::size_t row, bool wanted) noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex());
    auto r = weak.lock();
    if (!r || context() != r || page >= r->pages.size() || row >= r->pages[page].toggles.size()) return;
    Toggle &t = r->pages[page].toggles[row];
    std::string errors;
    try {
        bool ran = false;
        if (!t.toggle.empty()) {
            // toggle= flips whatever the state is now: only run it on a known state.
            int before = query(t, errors);
            if (before == (wanted ? 1 : 0)) ran = true;
            else if (before >= 0) ran = run(t.toggle, BREAD_SETTINGS_CHANGE_SECONDS, errors) == 0;
        } else {
            ran = run(wanted ? t.on : t.off, BREAD_SETTINGS_CHANGE_SECONDS, errors) == 0;
        }
        std::string ignored;
        int after = query(t, ran ? errors : ignored);
        t.current = after == 1;
        if (ran && after == (wanted ? 1 : 0)) return;
        synchronize(t);
        native<bool (*)(void *, bool)>(refresh)(t.prompt, true);
    } catch (...) {}
    std::string text = message_line(errors);
    show_error(r->app, text.empty() ? text_error : text);
}

void *allocate(std::size_t size, const std::function<void(void *)> &init) {
    void *p = ::operator new(size);
    try { init(p); } catch (...) { ::operator delete(p); throw; }
    return p;
}

void build(const std::shared_ptr<Root> &r, std::size_t index) {
    Page &def = r->pages[index];
    const bool m = modern();
    auto add = native<void *(*)(void *, void *)>(raw_add);
    auto destroy = native<void *(*)(void *)>(dtor0);
    void *page = allocate(m ? 248 : 240, [&](void *p) {
        if (m) { auto title = hwlabel(def.title), back = hwlabel(text_back); native<Ctor31>(ctor31_1)(p, title.get(), r->app, r->root, back.get()); }
        else native<Ctor>(ctor1)(p, def.title, r->app, r->root, label(text_back));
    });
    def.page = Shared(page, [destroy](void *p) { destroy(p); });
    std::weak_ptr<Root> weak(r);
    for (std::size_t i = 0; i < def.toggles.size(); ++i) {
        Toggle &t = def.toggles[i];
        std::function<void(bool)> changed = [weak, index, i](bool v) { commit(weak, index, i, v); };
        std::function<bool(bool)> blocked;
        void *p = allocate(m ? 208 : 192, [&](void *v) {
            if (m) {
                auto title = hwlabel(t.label), on = hwlabel(t.on_label), off = hwlabel(t.off_label), suffix = hwlabel("");
                using Toggle31 = void *(*)(void *, const void *, void *, void *, void *, bool, const std::function<void(bool)> &, const std::function<bool(bool)> &, void *);
                native<Toggle31>(toggle31)(v, title.get(), page, on.get(), off.get(), t.current, changed, blocked, suffix.get());
            } else {
                using ToggleCtor = void *(*)(void *, Shared, void *, const std::string &, const std::string &, bool,
                                             const std::function<void(bool)> &, const std::function<bool(bool)> &, const std::string &);
                native<ToggleCtor>(toggle_ctor)(v, label(t.label), page, t.on_label, t.off_label, t.current, changed, blocked, "");
            }
        });
        add(page, p);  // the page owns the prompt from here
        t.prompt = p;
    }
}

bool activate(void *action) noexcept {
    std::lock_guard<std::recursive_mutex> lock(mutex());
    auto r = context();
    if (!r) return false;
    for (std::size_t i = 0; i < r->pages.size(); ++i) {
        Page &def = r->pages[i];
        if (def.action != action) continue;
        try {
            std::string ignored;
            for (auto &t : def.toggles) t.current = query(t, ignored) == 1;
            if (!def.page) build(r, i);
            else for (auto &t : def.toggles) synchronize(t);
            native<void (*)(void *, void *, bool, bool)>(current_raw)(r->app, def.page.get(), true, true);
        } catch (...) {
            def.page.reset();
            for (auto &t : def.toggles) t.prompt = nullptr;
            show_error(r->app, text_error);
        }
        return true;
    }
    return false;
}

// BasicAction rows whose activation opens a host page: a private copy of the
// BasicAction vtable with the activation slot replaced. Slots 3 and 4 (the
// complete and deleting destructors) are Prompt's, as the original Speech
// extension had them: the row is destroyed as the Prompt it was added as.
void **action_vtable() {
    static std::array<void *, 29> table;
    static bool ready;
    if (!ready) {
        const bool m = modern();
        std::memcpy(table.data(), native<void **>(action_table), (m ? 29 : 28) * sizeof(void *));
        table[3] = lookup(prompt_d1);
        table[4] = lookup(prompt_d0);
        table[m ? 27 : 26] = reinterpret_cast<void *>(activate);
        if (!table[3] || !table[4]) throw std::runtime_error("missing Prompt destructors");
        ready = true;
    }
    return table.data() + 2;
}

// Adds a row for each page to the main page, above its close row when it has
// one (the toolkit appends rows after it otherwise). Rows already added stay.
// Where the page's close row is, found by the toolkit's own label match; -1 when
// it has none. Settings adds close as an ordinary row (getClosePrompt stays null).
int close_row(void *root, bool m) {
    Shared found = m ? native<Shared (*)(void *, const void *)>(find_prompt31)(root, hwlabel(text_close).get())
                     : native<Shared (*)(void *, const Shared &)>(find_prompt)(root, label(text_close));
    if (!found) return -1;
    const auto &rows = *native<std::vector<Shared> *(*)(void *)>(prompt_list)(root);
    for (size_t i = 0; i < rows.size(); ++i) if (rows[i].get() == found.get()) return static_cast<int>(i);
    return -1;
}

void append(const std::shared_ptr<Root> &r) noexcept {
    if (r->appended) return;
    trace("append to %p", r->root);
    try {
        const bool m = modern();
        void **vtable = action_vtable();
        void *root = r->root;
        int at = close_row(root, m);
        trace("root %p: %d rows, close at %d", root, native<int (*)(void *)>(prompt_count)(root), at);
        for (auto &def : r->pages) {
            if (def.action) continue;
            void *p = ::operator new(m ? 120 : 112);
            try {
                if (m) { auto title = hwlabel(def.title); native<void *(*)(void *, const void *, void *)>(action31)(p, title.get(), root); }
                else native<void *(*)(void *, Shared, void *)>(action_ctor)(p, label(def.title), root);
            } catch (...) { ::operator delete(p); throw; }
            *static_cast<void ***>(p) = vtable;
            if (at >= 0) {
                // Owned as the toolkit owns its prompts: deleted through the deleting destructor.
                Shared row(p, [](void *v) { reinterpret_cast<void (*)(void *)>((*static_cast<void ***>(v))[2])(v); });
                native<Shared (*)(void *, Shared, int)>(index_add)(root, row, at++);
            } else {
                native<void *(*)(void *, void *)>(raw_add)(root, p);
            }
            def.action = p;
        }
        r->appended = true;
    } catch (...) {
        note("could not add Settings rows");
    }
}

void invalidate(void *page, bool destroyed) noexcept {
    auto r = context();
    if (!r || r->root != page) return;
    bool built = false;
    for (auto &def : r->pages) built = built || def.page;
    // The firmware is about to clear the main page; leave a host page first.
    if (!destroyed && built) {
        try { native<void (*)(void *, void *, bool, bool)>(current_raw)(r->app, r->root, false, false); } catch (...) {}
    }
    for (auto &def : r->pages) {
        def.action = nullptr;
        def.page.reset();
        for (auto &t : def.toggles) t.prompt = nullptr;
    }
    r->appended = false;
    if (destroyed) context().reset();
}

// ---------------------------------------------------------------- dispatch

void created(void *self, const std::string &title, void *app, void *parent) noexcept {
    try {
        std::lock_guard<std::recursive_mutex> lock(mutex());
        if (!active()) return;
        trace("page %p \"%s\" parent %p", self, title.c_str(), parent);
        if (!parent && title == "Setting container") {
            auto r = std::make_shared<Root>();
            r->root = self; r->app = app;
            r->pages = load_pages();
            context() = std::move(r);
        }
        for (const auto &p : plugins()) if (p.container_created) p.container_created(self, title.c_str(), app, parent);
    } catch (...) {}
}

void added(void *page) noexcept {
    try {
        std::lock_guard<std::recursive_mutex> lock(mutex());
        if (!active()) return;
        for (const auto &p : plugins()) if (p.prompt_added) p.prompt_added(page);
    } catch (...) {}
}

void cleared(void *page, bool destroyed) noexcept {
    try {
        std::lock_guard<std::recursive_mutex> lock(mutex());
        if (!active()) return;
        { auto r = context(); if (r && r->root == page) trace("root %p %s", page, destroyed ? "destroyed" : "cleared"); }
        invalidate(page, destroyed);
        for (const auto &p : plugins()) {
            auto event = destroyed ? p.container_destroyed : p.container_cleared;
            if (event) event(page);
        }
    } catch (...) {}
}

// True when a plugin showed something instead of page.
bool shown(void *app, void *page) noexcept {
    try {
        std::lock_guard<std::recursive_mutex> lock(mutex());
        if (!active()) return false;
        trace("show %p", page);
        auto r = context();
        if (r && r->app == app && r->root == page) append(r);
        for (const auto &p : plugins()) if (p.show && p.show(app, page)) return true;
    } catch (...) {}
    return false;
}

void *construct(const char *symbol, void *self, const std::string &title, void *app, void *parent, Shared close) {
    void *result = forward<Ctor>(symbol)(self, title, app, parent, std::move(close));
    int saved = errno;
    if (profile() == BREAD_SETTINGS_NLS || profile() == BREAD_SETTINGS_BRAILLE) created(self, title, app, parent);
    errno = saved;
    return result;
}
void *construct31(const char *symbol, void *self, const void *title, void *app, void *parent, void *close) {
    void *result = forward<Ctor31>(symbol)(self, title, app, parent, close);
    int saved = errno;
    if (profile() == BREAD_SETTINGS_NLS31) created(self, hwlabel_text(title), app, parent);
    errno = saved;
    return result;
}
}  // namespace

// ---------------------------------------------------------------- interposers

extern "C" EXPORT void *settings_ctor1(void *, const std::string &, void *, void *, Shared) asm("_ZN9ContainerC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP7BaseAppPS_St10shared_ptrI5LabelE");
extern "C" EXPORT void *settings_ctor1(void *p, const std::string &n, void *a, void *parent, Shared close) { return construct(ctor1, p, n, a, parent, std::move(close)); }
extern "C" EXPORT void *settings_ctor2(void *, const std::string &, void *, void *, Shared) asm("_ZN9ContainerC2ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP7BaseAppPS_St10shared_ptrI5LabelE");
extern "C" EXPORT void *settings_ctor2(void *p, const std::string &n, void *a, void *parent, Shared close) { return construct(ctor2, p, n, a, parent, std::move(close)); }
extern "C" EXPORT void *settings_ctor31_1(void *, const void *, void *, void *, void *) asm("_ZN9ContainerC1ERK7HWLabelP7BaseAppPS_S0_");
extern "C" EXPORT void *settings_ctor31_1(void *p, const void *n, void *a, void *parent, void *close) { return construct31(ctor31_1, p, n, a, parent, close); }
extern "C" EXPORT void *settings_ctor31_2(void *, const void *, void *, void *, void *) asm("_ZN9ContainerC2ERK7HWLabelP7BaseAppPS_S0_");
extern "C" EXPORT void *settings_ctor31_2(void *p, const void *n, void *a, void *parent, void *close) { return construct31(ctor31_2, p, n, a, parent, close); }

extern "C" EXPORT void *settings_add_raw(void *, void *) asm("_ZN9Container9addPromptEP6Prompt");
extern "C" EXPORT void *settings_add_raw(void *p, void *row) {
    void *result = forward<void *(*)(void *, void *)>(raw_add)(p, row);
    int saved = errno; added(p); errno = saved;
    return result;
}
extern "C" EXPORT Shared settings_add_shared(void *, Shared) asm("_ZN9Container9addPromptESt10shared_ptrI6PromptE");
extern "C" EXPORT Shared settings_add_shared(void *p, Shared row) {
    Shared result = forward<Shared (*)(void *, Shared)>(shared_add)(p, std::move(row));
    int saved = errno; added(p); errno = saved;
    return result;
}
extern "C" EXPORT Shared settings_add_index(void *, Shared, int) asm("_ZN9Container9addPromptESt10shared_ptrI6PromptEi");
extern "C" EXPORT Shared settings_add_index(void *p, Shared row, int i) {
    Shared result = forward<Shared (*)(void *, Shared, int)>(index_add)(p, std::move(row), i);
    int saved = errno; added(p); errno = saved;
    return result;
}
extern "C" EXPORT void settings_clear(void *) asm("_ZN9Container5clearEv");
extern "C" EXPORT void settings_clear(void *p) {
    int saved = errno; cleared(p, false); errno = saved;
    forward<void (*)(void *)>(clear_page)(p);
}
extern "C" EXPORT void *settings_dtor1(void *) asm("_ZN9ContainerD1Ev");
extern "C" EXPORT void *settings_dtor1(void *p) {
    int saved = errno; cleared(p, true); errno = saved;
    return forward<void *(*)(void *)>(dtor1)(p);
}
extern "C" EXPORT void *settings_dtor2(void *) asm("_ZN9ContainerD2Ev");
extern "C" EXPORT void *settings_dtor2(void *p) {
    int saved = errno; cleared(p, true); errno = saved;
    return forward<void *(*)(void *)>(dtor2)(p);
}
extern "C" EXPORT void settings_current(void *, void *, bool, bool) asm("_ZN7BaseApp19setCurrentContainerEP9Containerbb");
extern "C" EXPORT void settings_current(void *app, void *page, bool refresh_, bool focus) {
    int saved = errno;
    bool handled = shown(app, page);
    errno = saved;
    if (!handled) forward<void (*)(void *, void *, bool, bool)>(current_raw)(app, page, refresh_, focus);
}
extern "C" EXPORT void settings_current_shared(void *, Shared, bool) asm("_ZN7BaseApp19setCurrentContainerESt10shared_ptrI9ContainerEb");
extern "C" EXPORT void settings_current_shared(void *app, Shared page, bool refresh_) {
    int saved = errno;
    bool handled = shown(app, page.get());
    errno = saved;
    if (!handled) forward<void (*)(void *, Shared, bool)>(current_shared)(app, std::move(page), refresh_);
}
