#define _GNU_SOURCE 1
#include "native_runtime.h"
#include "sha256.h"
#include "native_keys.h"
#include "native_profiles.h"
#include "activation.h"
#include <algorithm>
#include <array>
#include <cxxabi.h>
#include <cstring>
#include <dlfcn.h>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <tuple>
#include <vector>
#include <pthread.h>
#include <fcntl.h>

#if defined(__arm__) && defined(__GLIBC__)
extern "C" { __attribute__((visibility("hidden"))) char __libc_single_threaded = 0; }
extern "C" __attribute__((noreturn)) void __cxa_call_terminate(void *exception) noexcept {
    __cxxabiv1::__cxa_begin_catch(exception); std::terminate();
}
asm(".hidden __cxa_call_terminate");
namespace std { __attribute__((noreturn)) void __throw_bad_array_new_length() {
    __cxxabiv1::__cxa_throw_bad_array_new_length();
} }
asm(".hidden _ZSt28__throw_bad_array_new_lengthv");
#endif

namespace {
using bread_native::files;
using bread_native::Profile;
using bread_native::profiles;
thread_local std::string error;
using Shared = std::shared_ptr<void>;
/* Firmware Args is this map (cxx11 ABI, 64-byte nodes, value at +40). */
using Arguments = std::map<std::string, std::string>;
constexpr const char *label_ctor = "_ZN5LabelC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE";
constexpr const char *app_ctor = "_ZN15PlatformBaseAppC1ERN5sdbus11IConnectionEPKcibN8hwcommon24ActivityManagerEventTypeE";
constexpr const char *container_ctor = "_ZN9ContainerC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP7BaseAppPS_St10shared_ptrI5LabelE";
const Profile *identify(const char *directory) {
    if (!directory || !*directory) throw std::runtime_error("missing library directory");
    for (const auto &profile : profiles) {
        bool match = true;
        for (unsigned i = 0; i < 4 && match; ++i)
            match = fingerprint((std::string(directory) + "/" + files[i]).c_str(), profile.hash[i]);
        if (match) match = fingerprint((std::string(directory) + "/" + bread_native::input_file).c_str(), profile.input);
        if (match) return &profile;
    }
    throw std::runtime_error("unrecognized native library profile");
}
template<class T> T symbol(void *library, const char *name) {
    auto value = reinterpret_cast<T>(dlsym(library, name));
    if (!value) throw std::runtime_error(std::string("missing native symbol: ") + name);
    return value;
}
void initialize_native_process(void *library, const char *name) {
    symbol<void(*)(const char*,const char*,const char*)>(library, "_ZN11LogAppender4initEPKcS1_S1_")
        (name, "/mnt/profile/log4cplus/", "/tmp/");
    /* Stock clock additionally calls hwcommon::initSignals from main. In both
     * pinned profiles that function only installs process signal actions:
     * SEGV/ABRT/ILL/FPE, PIPE, TERM/QUIT/INT (NLS646b8, Braille Reader 2.6 9db94).
     * It initializes no framework state. A shared runtime must preserve its
     * application's termination, child-management, and pipe policies, so omit it. */
}
void dispose(void *object, unsigned slot) {
    if (object) reinterpret_cast<void(*)(void*)>((*static_cast<void***>(object))[slot])(object);
}
struct NativeConnection;
struct ConnectionDelete { void operator()(NativeConnection *p) const { dispose(p, 1); } };
using Connection = std::unique_ptr<NativeConnection, ConnectionDelete>;
struct Action { void *prompt; uint32_t id; std::string text; };
}

struct BrtRuntime {
    const Profile *profile = nullptr;
    void *libraries[4]{};
    Connection connection;
    void *app = nullptr;
    Shared root;
    std::string app_name;
    std::string service_name;
    int activity = 0;
    std::array<void*,30> action_table{};   // >= profile->action_words (28 classic / 29 on 3.1)
    std::array<void*,44> root_table{};
    std::array<void*,5> key_table{};
    std::array<void*,6> focus_table{};
    std::array<void*,53> primary_table{};  // >= 2 + profile->primary_slots (44/50/51)
    std::vector<Action> actions;
    std::vector<uint32_t> activated;
    std::vector<BrtInput> inputs;
    bool input_overflow = false;
    bool surface = false;
    unsigned surface_flags = 0;
    uint64_t surface_epoch = 0;
    std::mutex activated_mutex;
    std::recursive_mutex ui_mutex;
    pthread_t creator_thread = pthread_self();
    bool running = false, async = false, closing = false, focused = false, root_current = false;
    unsigned native_depth = 0, focus_transition = 0;
    uint64_t focus_epoch = 0;
    uint64_t focus_serial = 0;
    /* Baker's launch argument, parsed by the firmware, for the resume whose
     * focus_serial is argument_serial. Like native onFocusGetWithArgument it is
     * delivered once: it belongs to argument_epoch, the focus_epoch at the end
     * of that resume, or, if a native dialog was current then (argument_pending),
     * of the root refocus when that dialog returns. Any later root refocus
     * advances focus_epoch and reports no argument. resume_serial is the serial
     * of the innermost resume in progress, so an outer resume's older
     * arguments cannot replace a nested resume's. */
    Arguments arguments;
    uint64_t argument_serial = 0, argument_epoch = 0, resume_serial = 0;
    bool argument_pending = false;
    int display_fd = -1;
    uint64_t generation = 0;
    const uint32_t *translation_revision = nullptr;
    bool (*dispatch)(void*) = nullptr;
    void (*leave)(void*) = nullptr;
    void *(*current_container)(void*) = nullptr;
    void (*original_key)(void*,const void*) = nullptr;
    bool (*original_root_key)(void*,const void*) = nullptr;
    void (*original_root_focus)(void*) = nullptr;
    void (*original_resume)(void*,const std::string&) = nullptr;
    void (*original_pause)(void*,const int&) = nullptr;
    bool (*original_focus_get)(void*) = nullptr;
    int (*command)(void*,const void*,const char*,char*,size_t) = bread_native_command;
    void (*combination_ctor)(void*,const void*) = nullptr;
    void (*combination_destroy)(void*) = nullptr;
    static BrtRuntime *instance;
    void check() { if (!pthread_equal(creator_thread, pthread_self())) throw std::runtime_error("runtime called from another thread"); }
    bool lease_current(uint64_t lease) const {
        return !closing && focused && root_current && !native_depth && !focus_transition && generation==lease;
    }
    void finish_native(bool focus_call = false) {
        /* This trivial native getter still stays outside the SDK lock. */
        bool current = current_container && current_container(app) == root.get();
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        --native_depth;
        if (focus_call) --focus_transition;
        root_current = current; ++generation;
    }
    bool surface_key(const void *event) {
        if (!event) return false;
        unsigned flags; uint64_t epoch;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (!surface || closing || !focused || focus_transition) return false;
            flags = surface_flags; epoch = surface_epoch;
        }
        std::array<uint32_t,5> raw{}; std::memcpy(raw.data(), event, 20);
        /* Type0 is duplicate evdev input. Keys::State ordinary press is 1 or
         * wire255 (native -1); held/held-release remain native fallback events. */
        if ((raw[0]!=1 && raw[0]!=2) || (raw[1]!=1 && raw[1]!=255)) return false;
        BrtInput input{BRT_INPUT_RAW,BRT_COMMAND_NONE,static_cast<unsigned char>(raw[0]),
            static_cast<unsigned char>(raw[1]),static_cast<unsigned char>(raw[2]),
            static_cast<unsigned char>(raw[4]),raw[3],0,0};
        if (raw[0] == 2) {
            if (!combination_ctor || !combination_destroy || !command) return false;
            alignas(4) unsigned char combo[24]{};
            combination_ctor(combo, event);
            struct Cleanup { void *p; void(*destroy)(void*); ~Cleanup(){destroy(p);} } cleanup{combo,combination_destroy};
            char local[96]{},edit[96]{};
            if ((flags & BRT_EDITING) && command(app,combo,"EditPrompt",edit,sizeof edit)<0) return false;
            int resolved = command(app,combo,"Container",local,sizeof local);
            if (resolved < 0) return false;
            /* A specific editor binding outranks a conflicting list binding:
             * Dot7 is BackSpace in EditPrompt and may also be Container.Exit. */
            const char *back=(flags & BRT_EDITING) && *edit ? edit : local;
            if ((flags & BRT_CAN_BACK) && !std::strcmp(back,"Exit")) {
                input.kind=BRT_INPUT_COMMAND; input.command=BRT_COMMAND_BACK;
            } else {
                for (const char *context : {"PlatformBaseApp","BaseApp","baker"}) {
                    char global[96]{};
                    /* Unknown ABI/lookups fail closed: do not let a custom
                     * surface consume a potentially native system command. */
                    if (command(app,combo,context,global,sizeof global) != 0) return false;
                }
                /* Both pinned InputHandler profiles export these methods.
                 * routingIndex returns the encoded 1-based 7-bit cell. Native
                 * Prompt subtracts1 at NLS65f98 before calling onRouting. The
                 * SDK has no occupied-width policy; its consumer checks that. */
                using HasRoute=bool(*)(const void*);
                using RouteIndex=unsigned(*)(void*);
                static const auto has_route=reinterpret_cast<HasRoute>(dlsym(RTLD_DEFAULT,
                    "_ZNK19KeyCombinationEvent15hasRoutingIndexEv"));
                static const auto route_index=reinterpret_cast<RouteIndex>(dlsym(RTLD_DEFAULT,
                    "_ZN19KeyCombinationEvent12routingIndexEv"));
                if (has_route && has_route(combo)) {
                    if (!route_index) return false;
                    unsigned index=route_index(combo);
                    if (!index || index>127) return false;
                    input.kind=BRT_INPUT_ROUTE;input.value=index-1;
                } else if (flags & BRT_EDITING) {
                    const struct {const char *native;BrtCommand command;} editing[]={
                        {"BackSpace",BRT_COMMAND_BACKSPACE},{"DeleteChar",BRT_COMMAND_DELETE},
                        {"Tab",BRT_COMMAND_TAB},{"Enter",BRT_COMMAND_SELECT}};
                    for (const auto &m:editing) if (!std::strcmp(edit,m.native)) {
                        input.kind=BRT_INPUT_COMMAND;input.command=m.command;break;
                    }
                    if (!std::strcmp(edit,"BrailleSpace") || !std::strcmp(edit,"QwertySpace")) {
                        input.kind=BRT_INPUT_TEXT;input.value=' ';
                    }
                }
                struct Mapping { const char *context,*native; BrtCommand command; };
                const Mapping mapping[]={{"Container","PrevLine",BRT_COMMAND_PREVIOUS},
                    {"Container","NextLine",BRT_COMMAND_NEXT},{"Container","MoveFirst",BRT_COMMAND_FIRST},
                    {"Container","MoveLast",BRT_COMMAND_LAST},{"Prompt","PanLeft",BRT_COMMAND_PAN_LEFT},
                    {"Prompt","PanRight",BRT_COMMAND_PAN_RIGHT},{"BasicAction","Enter",BRT_COMMAND_SELECT}};
                for (const auto &m : mapping) {
                    if (input.kind!=BRT_INPUT_RAW) break;
                    char native[96]{};
                    int result=command(app,combo,m.context,native,sizeof native);
                    if (result < 0) return false;
                    if (!std::strcmp(native,m.native)) { input.kind=BRT_INPUT_COMMAND; input.command=m.command; break; }
                }
            }
        } else input.kind=BRT_INPUT_TEXT;
        if (input.kind == BRT_INPUT_TEXT && (flags & BRT_DISMISS_ANY)) {
            input.kind=BRT_INPUT_COMMAND; input.command=BRT_COMMAND_DISMISS;
        }
        if (input.kind == BRT_INPUT_RAW && !(flags & BRT_RAW_TERMINAL)) {
            if (!(flags & BRT_DISMISS_ANY)) return false;
            input.kind=BRT_INPUT_COMMAND; input.command=BRT_COMMAND_DISMISS;
        }
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        if (closing || !focused || focus_transition || epoch != surface_epoch) return false;
        /* Losing even one character can turn a terminal command into another
         * command. Latch the fault until this runtime is destroyed; consuming
         * subsequent keys also prevents native fallback from acting on them. */
        if (input_overflow) return true;
        if (inputs.size() == 128) {
            inputs.clear(); input_overflow = true; return true;
        }
        input.focus_epoch=focus_epoch;inputs.push_back(input); return true;
    }
    static void key(void *observer, const void *event) {
        auto self = instance; if (!self) return;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->closing) return;
            ++self->native_depth; ++self->generation;
        }
        try { self->original_key(observer, event); }
        catch (...) { self->finish_native(); throw; }
        self->finish_native();
    }
    static bool root_key(void *container, const void *event) {
        auto self = instance; if (!self) return false;
        bool use_surface;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->closing) return false;
            ++self->native_depth; ++self->generation;
            use_surface = self->surface;
        }
        bool handled;
        try { handled = use_surface ? self->surface_key(event) : self->original_root_key(container, event); }
        catch (...) { self->finish_native(); throw; }
        self->finish_native(); return handled;
    }
    static void resume(void *observer, const std::string &argument) {
        auto self = instance; if (!self) return;
        uint64_t serial, outer;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            self->focused = false; ++self->native_depth;
            ++self->focus_transition; ++self->generation;
            ++self->focus_epoch;
            serial = ++self->focus_serial;
            self->inputs.clear(); ++self->surface_epoch;
            /* An empty argument leaves this focus without arguments; a non-empty
             * one reaches focus_arguments through native onFocusGetWithArgument. */
            self->arguments.clear(); self->argument_serial = serial; self->argument_pending = false;
            outer = self->resume_serial; self->resume_serial = serial;
        }
        try { self->original_resume(observer, argument); }
        catch (...) {
            { std::lock_guard<std::recursive_mutex> lock(self->ui_mutex); self->resume_serial = outer; }
            self->finish_native(true); throw;
        }
        self->finish_native(true);
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        self->resume_serial = outer;
        /* A synchronous native call can dispatch a newer pause reentrantly.
         * Completing the older resume must not restore stale SDK focus. */
        if (!self->closing && serial == self->focus_serial) {
            self->focused = true;
            /* With a native dialog current, the app sees this focus only when
             * the dialog returns to the root; deliver the argument then. */
            if (self->root_current) self->argument_epoch = self->focus_epoch;
            else self->argument_pending = true;
        }
    }
    static void pause(void *observer, const int &activity) {
        auto self = instance; if (!self) return;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            self->focused = false; ++self->native_depth;
            ++self->focus_transition; ++self->generation;
            ++self->focus_epoch;
            ++self->focus_serial;
            self->inputs.clear(); ++self->surface_epoch;
        }
        /* Native pause resets the Condition used by modal waitForMessage.
         * Deliver it even during closing, without waiting for a key handler. */
        try { self->original_pause(observer, activity); }
        catch (...) { self->finish_native(true); throw; }
        self->finish_native(true);
    }
    static void root_focus(void *container) {
        auto self=instance; if (!self) return;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            ++self->native_depth; ++self->generation; ++self->focus_epoch;
            self->inputs.clear(); ++self->surface_epoch;
        }
        try {self->original_root_focus(container);}
        catch (...) {self->finish_native();throw;}
        self->finish_native();
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        if (self->argument_pending && !self->closing && self->root_current &&
            self->argument_serial == self->focus_serial) {
            self->argument_epoch = self->focus_epoch; self->argument_pending = false;
        }
    }
    /* Replaces primary onFocusGetWithArgument, which BaseApp::onResumeEvent calls
     * with ArgumentParser::parse(argument) for a non-empty argument. Stock apps
     * that take arguments override it; the BaseApp default would run bookshelf
     * logic. Record the pairs, then focus exactly like an empty argument.
     * No exception escapes except thread cancellation (abi::__forced_unwind),
     * which must keep unwinding. It is not noexcept: that would terminate. */
    static bool focus_arguments(void *app, Arguments &args) {
        auto self = instance; if (!self) return true;
        const char *problem = args.size() > 32 ? "more than 32 pairs" : nullptr;
        for (const auto &pair : args) {
            if (problem) break;
            if (pair.first.empty() || pair.first.size() > 64 || pair.first.find('\0') != std::string::npos) problem = "invalid key";
            else if (pair.second.size() > 4096 || pair.second.find('\0') != std::string::npos) problem = "invalid value";
        }
        try {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            /* Only the innermost resume in progress owns the arguments; a
             * reentrant pause or a completed nested resume superseded others. */
            if (!self->closing && self->resume_serial == self->focus_serial && self->argument_serial == self->focus_serial) {
                self->arguments.clear();
                if (!problem) self->arguments = args;
            }
        } catch (abi::__forced_unwind &) { throw; }
        catch (...) {
            problem = "copy failed";
            try { std::lock_guard<std::recursive_mutex> lock(self->ui_mutex); self->arguments.clear(); } catch (...) {}
        }
        if (problem) std::fprintf(stderr, "native host: focus arguments rejected: %s\n", problem);
        try { return self->original_focus_get(app); }
        catch (abi::__forced_unwind &) { throw; }
        catch (...) { std::fputs("native host: onFocusGet failed\n", stderr); return true; }
    }
    void install_guards() {
        auto key_vptr = reinterpret_cast<void***>(static_cast<char*>(app) + 176);
        auto focus_vptr = reinterpret_cast<void***>(static_cast<char*>(app) + 184);
        auto root_vptr = static_cast<void***>(root.get());
        auto app_vptr = static_cast<void***>(app);
        if (reinterpret_cast<intptr_t>((*key_vptr)[-2]) != -176 ||
            reinterpret_cast<intptr_t>((*focus_vptr)[-2]) != -184 || (*root_vptr)[-2] || (*app_vptr)[-2] ||
            profile->primary_slots + 2 > static_cast<int>(primary_table.size()) ||
            std::max(profile->focus_get_slot, profile->focus_args_slot) >= profile->primary_slots)
            throw std::runtime_error("native observer/root metadata mismatch");
        /* The primary slots must be BaseApp's own focus handlers; compare without
         * the Thumb bit, which relocated vtable words and dlsym both carry. */
        auto same = [](void *a, void *b) {
            return (reinterpret_cast<uintptr_t>(a) & ~uintptr_t(1)) == (reinterpret_cast<uintptr_t>(b) & ~uintptr_t(1));
        };
        if (!same((*app_vptr)[profile->focus_get_slot], symbol<void*>(libraries[0], "_ZN7BaseApp10onFocusGetEv")) ||
            !same((*app_vptr)[profile->focus_args_slot], symbol<void*>(libraries[0], "_ZN7BaseApp22onFocusGetWithArgumentER4Args")))
            throw std::runtime_error("native observer/root metadata mismatch");
        std::copy(*app_vptr - 2, *app_vptr + profile->primary_slots, primary_table.begin());
        original_focus_get = reinterpret_cast<bool(*)(void*)>(primary_table[profile->focus_get_slot + 2]);
        std::copy(*key_vptr - 2, *key_vptr + 3, key_table.begin());
        std::copy(*focus_vptr - 2, *focus_vptr + 4, focus_table.begin());
        std::copy(*root_vptr - 2, *root_vptr + 42, root_table.begin());
        original_key = reinterpret_cast<void(*)(void*,const void*)>(key_table[4]);
        original_resume = reinterpret_cast<void(*)(void*,const std::string&)>(focus_table[4]);
        original_pause = reinterpret_cast<void(*)(void*,const int&)>(focus_table[5]);
        original_root_key = reinterpret_cast<bool(*)(void*,const void*)>(root_table[33]);
        /* Both pinned Container tables: onFocus vptr slot28/table word30,
         * NLS relocation135bb8, Braille Reader 2.6 154708. Slot0 is onValidate. */
        original_root_focus = reinterpret_cast<void(*)(void*)>(root_table[30]);
        if (!original_key || !original_resume || !original_pause || !original_root_key || !original_root_focus || !original_focus_get)
            throw std::runtime_error("native observer/root callback absent");
        key_table[4] = reinterpret_cast<void*>(key);
        focus_table[4] = reinterpret_cast<void*>(resume); focus_table[5] = reinterpret_cast<void*>(pause);
        root_table[33] = reinterpret_cast<void*>(root_key);
        root_table[30] = reinterpret_cast<void*>(root_focus);
        primary_table[profile->focus_args_slot + 2] = reinterpret_cast<void*>(focus_arguments);
        *key_vptr = key_table.data() + 2; *focus_vptr = focus_table.data() + 2;
        *root_vptr = root_table.data() + 2; *app_vptr = primary_table.data() + 2;
    }
    static bool activate(void *prompt) noexcept {
        auto self = instance;
        if (!self) return false;
        std::lock_guard<std::recursive_mutex> ui_lock(self->ui_mutex);
        if (self->closing) return false;
        for (const auto &action : self->actions) if (action.prompt == prompt) {
            try {
                std::lock_guard<std::mutex> lock(self->activated_mutex);
                if (self->activated.size() < 64) self->activated.push_back(action.id);
                return true;
            } catch (...) { return false; }
        }
        return false;
    }
    Shared label(const char *text) {
        void *p = ::operator new(28);
        try { symbol<void*(*)(void*,const std::string&)>(libraries[2], label_ctor)(p, text); }
        catch (...) { ::operator delete(p); throw; }
        return Shared(p, [](void *v){ dispose(v, 1); });
    }
    /* 3.1 replaced the heap Label/shared_ptr<Label> UI type with a by-value
     * HWLabel built from a vector<sdbus::Struct<string,int,unsigned>> of text
     * segments. sdbus::Struct<Ts...> derives std::tuple<Ts...> with no extra
     * state, so std::tuple matches the firmware's libstdc++ layout. One plain
     * segment {text,0,0} is enough for a static label. The returned storage is
     * intentionally leaked: HWLabel exports no destructor (inlined), and the few
     * labels a hosted app builds do not warrant reconstructing it. Container /
     * Prompt copy or move from the object, so the live widget retains its content. */
    void *make_hwlabel(const char *text) {
        void *p = ::operator new(48);
        std::memset(p, 0, 48);
        std::vector<std::tuple<std::string,int,unsigned>> segments;
        segments.emplace_back(std::string(text ? text : ""), 0, 0u);
        symbol<void*(*)(void*,const void*)>(libraries[0],
            "_ZN7HWLabelC1ERKSt6vectorIN5sdbus6StructIJNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEijEEESaIS9_EE")(p, &segments);
        return p;
    }
    ~BrtRuntime() {
        /* Stop/join any constructor dispatch before releasing native observers. */
        if (async && connection && leave) leave(connection.get());
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            closing = true; focused = false;
            ++generation;
        }
        /* brt_try_close establishes no in-flight callback. Closing prevents
         * queued keys from entering native code. Container D1 reads its BaseApp
         * pointer, so destroy root while app is alive, without the SDK mutex. */
        if (app) symbol<void(*)(void*)>(libraries[0], "_ZN7BaseApp21unsetCurrentContainerEv")(app);
        root.reset();
        if (app) dispose(app, 5);
        app = nullptr;
        connection.reset();
        if (display_fd >= 0) close(display_fd);
        if (instance == this) instance = nullptr;
        /* Keep DSOs loaded: toolkit singleton callbacks can outlive the app. */
    }
};
BrtRuntime *BrtRuntime::instance;

extern "C" const char *brt_error(void) { return error.c_str(); }
extern "C" const char *brt_probe(const char *directory) {
    try { error.clear(); return identify(directory)->name; }
    catch (const std::exception &e) { error = e.what(); return nullptr; }
}
extern "C" BrtRuntime *brt_open(const char *directory, const char *name, int activity) {
    try {
        error.clear();
        if (!bread_activation_allowed()) throw std::runtime_error("native activation denied by boot coordinator");
        if (sizeof(void*) != 4 || sizeof(std::string) != 24 || sizeof(Shared) != 8)
            throw std::runtime_error("native construction requires the pinned ARM C++11 ABI");
        if (!name || !*name || activity <= 0 || BrtRuntime::instance)
            throw std::runtime_error("one named native runtime and positive activity required");
        auto self = std::make_unique<BrtRuntime>();
        self->profile = identify(directory); self->app_name = name; self->activity = activity;
        /* The matching dependency closure must also be selected before process start. */
        /* Load the framework root first. Its DT_NEEDED closure supplies cap_*
         * imports missing from libsdbus's DT_NEEDED list, as stock clock does. */
        for (int i : {1, 0, 2, 3}) {
            std::fprintf(stderr, "native host: load %s\n", files[i]);
            self->libraries[i] = dlopen((std::string(directory) + "/" + files[i]).c_str(), RTLD_NOW | RTLD_GLOBAL);
            if (!self->libraries[i]) throw std::runtime_error(dlerror());
        }
        /* Retain stock clock's required native logging bootstrap, while leaving
         * optional process-main signal installation to the application. */
        std::fputs("native host: initialize logging\n", stderr);
        initialize_native_process(self->libraries[2],self->app_name.c_str());
        std::fputs("native host: create system bus connection\n", stderr);
        auto factory = symbol<Connection(*)()>(self->libraries[3], "_ZN5sdbus25createSystemBusConnectionEv");
        self->connection = factory();
        self->dispatch = symbol<bool(*)(void*)>(self->libraries[3], "_ZN5sdbus8internal10Connection21processPendingRequestEv");
        self->leave = symbol<void(*)(void*)>(self->libraries[3], "_ZN5sdbus8internal10Connection14leaveEventLoopEv");
        symbol<void(*)(void*)>(self->libraries[3], "_ZN5sdbus8internal10Connection19enterEventLoopAsyncEv")(self->connection.get());
        self->async = true;
        std::fputs("native host: construct PlatformBaseApp\n", stderr);
        void *memory = ::operator new(self->profile->app_bytes);
        try { symbol<void*(*)(void*,void*,const char*,int,bool,int)>(self->libraries[1], app_ctor)
            (memory, self->connection.get(), self->app_name.c_str(), activity, false, 0); }
        catch (...) { ::operator delete(memory); throw; }
        self->app = memory;
        self->leave(self->connection.get()); self->async = false;
        std::fputs("native host: construct root Container\n", stderr);
        memory = ::operator new(self->profile->container_bytes);
        try {
            if (self->profile->hwlabel) {
                /* Container(const HWLabel&, BaseApp*, Container* parent, HWLabel). The
                 * trailing HWLabel is by value -> passed by invisible reference. */
                void *name_label = self->make_hwlabel(self->app_name.c_str());
                void *empty_label = self->make_hwlabel("");
                symbol<void*(*)(void*,const void*,void*,void*,const void*)>(self->libraries[0],
                    "_ZN9ContainerC1ERK7HWLabelP7BaseAppPS_S0_")
                    (memory, name_label, self->app, nullptr, empty_label);
            } else {
                symbol<void*(*)(void*,const std::string&,void*,void*,Shared)>(self->libraries[0], container_ctor)
                    (memory, self->app_name, self->app, nullptr, Shared{});
            }
        }
        catch (...) { ::operator delete(memory); throw; }
        auto destroy = symbol<void(*)(void*)>(self->libraries[0], "_ZN9ContainerD0Ev");
        self->root = Shared(memory, [destroy](void *v){ destroy(v); });
        auto table = symbol<void**>(self->libraries[0], "_ZTV11BasicAction");
        std::copy(table, table + self->profile->action_words, self->action_table.begin());
        self->action_table[3] = symbol<void*>(self->libraries[0], "_ZN6PromptD1Ev");
        self->action_table[4] = symbol<void*>(self->libraries[0], "_ZN6PromptD0Ev");
        self->action_table[self->profile->activate_slot] = reinterpret_cast<void*>(BrtRuntime::activate);
        self->current_container = symbol<void*(*)(void*)>(self->libraries[0], "_ZN7BaseApp19getCurrentContainerEv");
        self->translation_revision = symbol<const uint32_t*>(self->libraries[0], "_ZN9Container17lazyInvalidateInxE");
        self->combination_ctor = symbol<void(*)(void*,const void*)>(RTLD_DEFAULT,"_ZN19KeyCombinationEventC1ERKN4Keys5EventE");
        self->combination_destroy = symbol<void(*)(void*)>(RTLD_DEFAULT,"_ZN19KeyCombinationEventD1Ev");
        BrtRuntime::instance = self.get();
        self->install_guards();
        return self.release();
    } catch (const std::exception &e) { error = e.what(); return nullptr; }
}
extern "C" int brt_claim_name(BrtRuntime *self, const char *name) {
    try {
        error.clear();
        if (!self || !name || std::strncmp(name, "com.humanware.app.", 18) || std::strlen(name) > 255)
            throw std::runtime_error("stable app bus name required");
        bool first = true;
        for (const char *p = name; *p; ++p) {
            if (*p == '.') { if (first) throw std::runtime_error("invalid app bus name"); first = true; continue; }
            bool letter = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '_' || *p == '-';
            if (!letter && (first || *p < '0' || *p > '9')) throw std::runtime_error("invalid app bus name");
            first = false;
        }
        if (first) throw std::runtime_error("invalid app bus name");
        self->check();
        if (self->running || !self->connection || !self->service_name.empty()) throw std::runtime_error("claim app bus name before start");
        auto table = *reinterpret_cast<void***>(self->connection.get());
        reinterpret_cast<void(*)(void*,const std::string&)>(table[2])(self->connection.get(), name);
        self->service_name = name;
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_rows(BrtRuntime *self, const BrtRow *rows, size_t count) {
    try {
        error.clear(); if (!self || (!rows && count) || count > 512) throw std::runtime_error("invalid rows");
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->running || self->native_depth || self->focus_transition) return 1;
        }
        symbol<void(*)(void*)>(self->libraries[0], "_ZN9Container5clearEv")(self->root.get());
        self->actions.clear(); self->actions.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            if (!rows[i].label) throw std::runtime_error("missing row label");
            void *p = ::operator new(self->profile->prompt_bytes);
            try {
                if (self->profile->hwlabel) {
                    void *lbl = self->make_hwlabel(rows[i].label);
                    symbol<void*(*)(void*,const void*,void*)>(self->libraries[0], "_ZN11BasicActionC1ERK7HWLabelP9Container")
                        (p, lbl, self->root.get());
                } else {
                    symbol<void*(*)(void*,Shared,void*)>(self->libraries[0], "_ZN11BasicActionC1ESt10shared_ptrI5LabelEP9Container")
                        (p, self->label(rows[i].label), self->root.get());
                }
            }
            catch (...) { ::operator delete(p); throw; }
            *static_cast<void***>(p) = self->action_table.data() + 2;
            Shared prompt(p, [](void *v){ dispose(v, 2); });
            symbol<Shared(*)(void*,Shared)>(self->libraries[0], "_ZN9Container9addPromptESt10shared_ptrI6PromptE")
                (self->root.get(), prompt);
            self->actions.push_back({p, rows[i].id, rows[i].label});
        }
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_label(BrtRuntime *self, size_t row, const char *text) {
    try {
        error.clear(); if (!self || row >= self->actions.size() || !text) throw std::runtime_error("invalid row label");
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->running || self->native_depth || self->focus_transition) return 1;
        }
        if (self->actions[row].text == text) return 0;
        /* Keep the Container/row identity. Native setLabel invalidates its content;
         * pan restoration and an explicit visible refresh still need a live probe. */
        if (self->profile->hwlabel) {
            void *lbl = self->make_hwlabel(text);
            symbol<bool(*)(void*,const void*,bool)>(self->libraries[0], "_ZN6Prompt8setLabelE7HWLabelb")
                (self->actions[row].prompt, lbl, false);
        } else {
            symbol<bool(*)(void*,Shared,bool)>(self->libraries[0], "_ZN6Prompt8setLabelESt10shared_ptrI5LabelEb")
                (self->actions[row].prompt, self->label(text), false);
        }
        self->actions[row].text = text;
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_state(BrtRuntime *self, BrtState *state) {
    try {
        error.clear(); if (!self || !state) throw std::runtime_error("invalid state request");
        self->check(); std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        *state = {self->generation, self->focused ? 1 : 0, self->root_current ? 1 : 0,
            self->native_depth, self->focus_transition, self->focus_epoch};
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_focus_argument(BrtRuntime *self, const char *key, char *value, size_t capacity) {
    try {
        error.clear(); if (!self || !key || !value) throw std::runtime_error("invalid focus argument request");
        self->check(); std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        if (self->closing || !self->focused || self->focus_transition || self->argument_serial != self->focus_serial ||
            self->argument_epoch != self->focus_epoch) return 0;
        auto found = self->arguments.find(key);
        if (found == self->arguments.end()) return 0;
        size_t needed = found->second.size() + 1;
        if (capacity < needed) throw std::runtime_error("focus argument needs " + std::to_string(needed) + " bytes");
        std::memcpy(value, found->second.c_str(), needed); return 1;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_translation_revision(BrtRuntime *self, uint32_t *revision) {
    try {
        error.clear(); if (!self || !revision || !self->translation_revision) throw std::runtime_error("native cache revision unavailable");
        self->check(); *revision=__atomic_load_n(self->translation_revision,__ATOMIC_RELAXED);return 0;
    } catch (const std::exception &e) { error=e.what();return -1; }
}
extern "C" int brt_start(BrtRuntime *self) {
    try {
        error.clear(); if (!self || self->running || self->service_name.empty())
            throw std::runtime_error("claim a stable app bus name before registration");
        self->check();
        symbol<void(*)(void*,void*,bool,bool)>(self->libraries[0], "_ZN7BaseApp19setCurrentContainerEP9Containerbb")
            (self->app, self->root.get(), false, false);
        /* Native run only registers with its unique name. Baker retains service
         * aliases across process replacements, so register this SDK's application alias
         * through the app's genuine native ActivityManager proxy instead. Both
         * pinned BaseApp::registerApp implementations load that proxy at +0x100. */
        void *proxy = nullptr;
        std::memcpy(&proxy, static_cast<char*>(self->app) + 0x100, sizeof(proxy));
        if (!proxy) throw std::runtime_error("native ActivityManager proxy absent");
        int event_type = 0;
        symbol<void(*)(void*,const int&,const std::string&,const int&)>(self->libraries[2],
            "_ZN8hwcommon21DBusActivityMngrProxy19registerApplicationERKiRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEES2_")
            (proxy, self->activity, self->service_name, event_type);
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            self->root_current = true; self->running = true; ++self->generation;
        }
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_poll(BrtRuntime *self, int milliseconds, uint32_t *row) {
    try {
        error.clear(); if (!self || !self->running || !row || milliseconds < 0 || milliseconds > 1000)
            throw std::runtime_error("invalid poll");
        self->check();
        for (unsigned i = 0; i < 64 && self->dispatch(self->connection.get()); ++i) {}
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->input_overflow) throw std::runtime_error("native input queue overflow; restart application");
        }
        {
            std::lock_guard<std::mutex> lock(self->activated_mutex);
            if (!self->activated.empty()) {
                *row = self->activated.front(); self->activated.erase(self->activated.begin()); return 1;
            }
        }
        if (milliseconds) usleep(static_cast<useconds_t>(milliseconds) * 1000);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_surface(BrtRuntime *self, const BrtSurfaceOptions *options) {
    try {
        error.clear(); if (!self || !options || (options->flags & ~15u)) throw std::runtime_error("invalid surface options");
        self->check(); std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        self->surface=true; self->surface_flags=options->flags;
        self->inputs.clear(); ++self->surface_epoch; ++self->generation;
        return 0;
    } catch (const std::exception &e) { error=e.what(); return -1; }
}
extern "C" int brt_poll_input(BrtRuntime *self, int milliseconds, BrtInput *input) {
    try {
        error.clear(); if (!self || !self->running || !input || milliseconds < 0 || milliseconds > 1000)
            throw std::runtime_error("invalid input poll");
        self->check();
        for (unsigned i=0; i<64 && self->dispatch(self->connection.get()); ++i) {}
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->input_overflow) throw std::runtime_error("native input queue overflow; restart application");
            if (!self->inputs.empty() && !self->native_depth && !self->focus_transition) {
                *input=self->inputs.front(); self->inputs.erase(self->inputs.begin());
                input->generation=self->generation; return 1;
            }
        }
        if (milliseconds) usleep(static_cast<useconds_t>(milliseconds)*1000);
        return 0;
    } catch (const std::exception &e) { error=e.what(); return -1; }
}
extern "C" int brt_surface_write(BrtRuntime *self, uint64_t lease, const uint8_t *cells, size_t width) {
    try {
        error.clear(); if (!self || !cells || (width!=20 && width!=40)) throw std::runtime_error("invalid native surface frame");
        self->check();
        if (self->display_fd < 0) {
            self->display_fd=open("/dev/brailledisplay",O_WRONLY|O_NONBLOCK|O_CLOEXEC);
            if (self->display_fd<0) throw std::runtime_error("open native braille display failed");
        }
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        if (!self->lease_current(lease)) return 0;
        /* Exactly one nonblocking driver write. No RPC, native UI call, retry
         * loop, translation, or speech runs under the short snapshot lock. */
        ssize_t written=write(self->display_fd,cells,width);
        return written==static_cast<ssize_t>(width) ? 1 : 0;
    } catch (const std::exception &e) { error=e.what(); return -1; }
}
extern "C" int brt_speak(BrtRuntime *self, uint64_t lease, const char *text) {
    try {
        error.clear(); if (!self || !text) throw std::runtime_error("invalid native speech");
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (!self->lease_current(lease)) return 0;
        }
        std::string phrase(text), language;
        auto instance=symbol<void*(*)()>(RTLD_DEFAULT,"_ZN9Displayer11getInstanceEv")();
        auto speak=symbol<void(*)(void*,const std::string&,bool,bool,const std::string&,unsigned)>(RTLD_DEFAULT,
            "_ZN9Displayer11speakPhraseERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEbbS7_j");
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (!self->lease_current(lease)) return 0;
        }
        speak(instance,phrase,true,true,language,0); return 1;
    } catch (const std::exception &e) { error=e.what(); return -1; }
}
static int request_focus(BrtRuntime *self, int activity) {
    try {
        error.clear(); if (!self || activity < 0) throw std::runtime_error("invalid native focus request");
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->closing || !self->focused || self->focus_transition) return 0;
        }
        std::string argument;
        symbol<void(*)(void*,int,const std::string&)>(self->libraries[0],
            "_ZN7BaseApp18requestFocusChangeEiRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE")
            (self->app,activity,argument);
        /* requestFocusChange is asynchronous: baker drives the transition and
         * calls our native pause as it moves focus back to the menu. If the app
         * tears down before that pause is delivered, baker is left mid-transition
         * and the UI hangs (observed on 3.1). Pump the bus until baker has paused
         * us (focused cleared) so a following close cannot race the handoff.
         * Bounded (~2s) so a stuck bus still returns. The lock is released around
         * dispatch, which re-enters our pause handler on this thread. */
        for (int i = 0; self->dispatch && self->connection && i < 200; ++i) {
            { std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
              if (!self->focused || self->closing) break; }
            for (unsigned j = 0; j < 64 && self->dispatch(self->connection.get()); ++j) {}
            { std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
              if (!self->focused || self->closing) break; }
            usleep(10 * 1000);
        }
        return 1;
    } catch (const std::exception &e) { error=e.what(); return -1; }
}
extern "C" int brt_home(BrtRuntime *self) { return request_focus(self, 0); }
/* Focus a menu activity. The menu does not start an application that is not running. */
extern "C" int brt_focus(BrtRuntime *self, int activity) { return request_focus(self, activity); }
extern "C" int brt_try_close(BrtRuntime *self) {
    try {
        error.clear(); if (!self) return 0;
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            self->closing = true; self->focused = false; ++self->generation;
            self->inputs.clear(); ++self->surface_epoch;
            if (self->native_depth || self->focus_transition) {
                error = "native callbacks active; close deferred"; return 1;
            }
        }
        delete self; return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" void brt_close(BrtRuntime *self) { (void)brt_try_close(self); }
