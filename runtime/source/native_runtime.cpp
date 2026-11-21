#define _GNU_SOURCE 1
#include "native_runtime.h"
#include "sha256.h"
#include "native_keys.h"
#include "native_profiles.h"
#include "activation.h"
#include <algorithm>
#include <any>
#include <array>
#include <chrono>
#include <cxxabi.h>
#include <cstring>
#include <dlfcn.h>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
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
/* ref keeps the prompt alive independently of its Container (see BrtRuntime::retired). */
struct Action { void *prompt; uint32_t id; std::string text; Shared ref; };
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
    std::array<void*,30> toggle_table{};    // >= profile->toggle_words (28 classic / 29 on 3.1)
    std::array<void*,44> root_table{};
    std::array<void*,5> key_table{};
    std::array<void*,6> focus_table{};
    std::vector<Action> actions;
    struct Toggle { void *prompt; uint32_t id; Shared ref; };
    std::vector<Toggle> toggles;
    /* value is the last committed text (Enter in edit mode, or brt_set_text), not keystrokes. */
    struct Text { void *prompt; uint32_t id; std::string value; Shared ref; };
    std::vector<Text> texts;
    struct Choice { void *prompt; uint32_t id; size_t index; Shared ref; };
    std::vector<Choice> choices;
    /* Live updates. Widget mutations are queued and applied on the opening thread whenever no
     * native callback is in flight (flush). Prompts removed by a row rebuild stay alive here for
     * a grace period, because a vendor thread may still be finishing work on one (e.g. an
     * activation that began before the rebuild). projected_* is the row/toggle set the queue will
     * produce, so requests can be validated when they are made. */
    using Clock = std::chrono::steady_clock;
    std::vector<std::pair<Shared, Clock::time_point>> retired;
    std::vector<std::function<void()>> pending;
    size_t projected_rows = 0;
    /* Widgets appended after the action rows, in display order. Ids are unique among them. */
    enum class Kind { Toggle, Text, Choice };
    struct Projected { Kind kind; uint32_t id; size_t count; };
    std::vector<Projected> projected_widgets;
    bool projected(Kind kind, uint32_t id) const {
        return find_projected(kind, id) != nullptr;
    }
    const Projected *find_projected(Kind kind, uint32_t id) const {
        for (const auto &w : projected_widgets) if (w.kind == kind && w.id == id) return &w;
        return nullptr;
    }
    void project(Kind kind, uint32_t id, size_t count = 0) {
        for (const auto &w : projected_widgets)
            if (w.id == id) throw std::runtime_error("duplicate widget id");
        projected_widgets.push_back({kind, id, count});
    }
    std::string apply_error;
    bool toggle_ready = false;
    void (*toggle_content)(void*) = nullptr;
    void (*toggle_audio_timer)(void*) = nullptr;
    void (*toggle_refresh)(void*) = nullptr;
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
    void (*original_validate)(void*,void*,const std::wstring*) = nullptr;
    void (*original_discard)(void*,void*) = nullptr;
    void (*original_pause)(void*,const int&) = nullptr;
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
        uint64_t serial;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            self->focused = false; ++self->native_depth;
            ++self->focus_transition; ++self->generation;
            ++self->focus_epoch;
            serial = ++self->focus_serial;
            self->inputs.clear(); ++self->surface_epoch;
        }
        try { self->original_resume(observer, argument); }
        catch (...) { self->finish_native(true); throw; }
        self->finish_native(true);
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        /* A synchronous native call can dispatch a newer pause reentrantly.
         * Completing the older resume must not restore stale SDK focus. */
        if (!self->closing && serial == self->focus_serial) self->focused = true;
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
        self->restore_uncommitted();
        try {self->original_root_focus(container);}
        catch (...) {self->finish_native();throw;}
        self->finish_native();
    }
    /* 3.1's EditPrompt::onContainerFocusLost leaves edit mode without committing (e.g. when a
     * firmware message or another app takes the screen mid-edit), leaving typed text displayed
     * that was never committed. When the root regains focus, put the committed value back into
     * any field that is no longer editing but shows something else. */
    void restore_uncommitted() noexcept {
        std::vector<std::pair<void*,std::string>> fields;
        try {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing) return;
            for (const auto &text : texts) fields.emplace_back(text.prompt, text.value);
        } catch (...) { return; }
        for (const auto &field : fields) {
            try {
                if (static_cast<unsigned char*>(field.first)[profile->edit_mode]) continue;
                auto shown = symbol<std::string(*)(void*)>(libraries[0], "_ZN10EditPrompt8getValueB5cxx11Ev")(field.first);
                if (shown != field.second) text_set_value(field.first, field.second);
            } catch (...) {}
        }
    }
    void install_guards() {
        auto key_vptr = reinterpret_cast<void***>(static_cast<char*>(app) + 176);
        auto focus_vptr = reinterpret_cast<void***>(static_cast<char*>(app) + 184);
        auto root_vptr = static_cast<void***>(root.get());
        if (reinterpret_cast<intptr_t>((*key_vptr)[-2]) != -176 ||
            reinterpret_cast<intptr_t>((*focus_vptr)[-2]) != -184 || (*root_vptr)[-2])
            throw std::runtime_error("native observer/root metadata mismatch");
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
        /* Slots 0/1 (words 2/3): IEditPromptValidator::onValidate(EditPrompt*, wstring) and
         * onDiscard(EditPrompt*). An EditPrompt built with the plain constructor uses its parent
         * Container as validator: Enter while editing calls onValidate with the value, Exit while
         * editing calls onDiscard; the stock bodies leave edit mode. */
        original_validate = reinterpret_cast<void(*)(void*,void*,const std::wstring*)>(root_table[2]);
        original_discard = reinterpret_cast<void(*)(void*,void*)>(root_table[3]);
        if (!original_key || !original_resume || !original_pause || !original_root_key || !original_root_focus ||
            !original_validate || !original_discard)
            throw std::runtime_error("native observer/root callback absent");
        key_table[4] = reinterpret_cast<void*>(key);
        focus_table[4] = reinterpret_cast<void*>(resume); focus_table[5] = reinterpret_cast<void*>(pause);
        root_table[33] = reinterpret_cast<void*>(root_key);
        root_table[30] = reinterpret_cast<void*>(root_focus);
        root_table[2] = reinterpret_cast<void*>(root_validate);
        root_table[3] = reinterpret_cast<void*>(root_discard);
        *key_vptr = key_table.data() + 2; *focus_vptr = focus_table.data() + 2;
        *root_vptr = root_table.data() + 2;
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
    /* ToggleValuePrompt's activatePrompt override (same vtable slot as BasicAction::activate).
     * The stock method flips the state byte, then calls the two std::functions, which are empty
     * here (we never provide behavior through them) and would throw std::bad_function_call. So we
     * reimplement its safe effects in its order: flip the state byte, rebuild the "label: value"
     * content (initContent; without it the display keeps the old value text), reset the audio
     * refresh timer and refresh the base Prompt display, then report the row like an action. The
     * toolkit calls run after ui_mutex is released (they re-enter native code), matching the rule
     * that no vendor call runs under it. */
    static bool toggle_activate(void *prompt) noexcept {
        auto self = instance;
        if (!self) return false;
        bool found = false; uint32_t id = 0;
        {
            std::lock_guard<std::recursive_mutex> ui_lock(self->ui_mutex);
            if (self->closing) return false;
            for (const auto &toggle : self->toggles) if (toggle.prompt == prompt) { found = true; id = toggle.id; break; }
            if (!found) return false;
            auto state = static_cast<unsigned char*>(prompt) + self->profile->toggle_value;
            *state = *state ? 0 : 1;
            try {
                std::lock_guard<std::mutex> lock(self->activated_mutex);
                if (self->activated.size() < 64) self->activated.push_back(id);
            } catch (...) { return false; }
        }
        try {
            self->toggle_content(prompt);
            self->toggle_audio_timer(prompt);
            self->toggle_refresh(prompt);
        } catch (...) {}
        return true;
    }
    static std::string utf8(const std::wstring &text) {
        std::string out;
        for (wchar_t wc : text) {
            auto c = static_cast<uint32_t>(wc);
            if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) c = 0xFFFD;
            if (c < 0x80) out += static_cast<char>(c);
            else if (c < 0x800) { out += static_cast<char>(0xC0 | c >> 6); out += static_cast<char>(0x80 | (c & 0x3F)); }
            else if (c < 0x10000) { out += static_cast<char>(0xE0 | c >> 12); out += static_cast<char>(0x80 | (c >> 6 & 0x3F));
                out += static_cast<char>(0x80 | (c & 0x3F)); }
            else { out += static_cast<char>(0xF0 | c >> 18); out += static_cast<char>(0x80 | (c >> 12 & 0x3F));
                out += static_cast<char>(0x80 | (c >> 6 & 0x3F)); out += static_cast<char>(0x80 | (c & 0x3F)); }
        }
        return out;
    }
    void report(uint32_t id) {
        std::lock_guard<std::mutex> lock(activated_mutex);
        if (activated.size() < 64) activated.push_back(id);
    }
    /* Enter on a text field in edit mode (key thread): record the committed value, report the row,
     * then run the stock body, which leaves edit mode. The value argument is by-value in the
     * signature, so it arrives as a pointer to the caller's copy, which the caller destroys. */
    static void root_validate(void *container, void *prompt, const std::wstring *value) noexcept {
        auto self = instance;
        if (!self) return;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (!self->closing) for (auto &text : self->texts) if (text.prompt == prompt) {
                try { if (value) text.value = utf8(*value); self->report(text.id); } catch (...) {}
                break;
            }
        }
        try { self->original_validate(container, prompt, value); } catch (...) {}
    }
    /* Exit while editing cancels: after the stock body leaves edit mode, put back the last
     * committed value, so the display and brt_text_value agree. Not reported. */
    static void root_discard(void *container, void *prompt) noexcept {
        auto self = instance;
        if (!self) return;
        try { self->original_discard(container, prompt); } catch (...) {}
        std::string value; bool found = false;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->closing) return;
            for (const auto &text : self->texts) if (text.prompt == prompt) { found = true; value = text.value; break; }
        }
        if (!found) return;
        try { self->text_set_value(prompt, value); self->refresh(prompt); } catch (...) {}
    }
    /* A choice's value-changed std::function (key thread, from MultipleValuePrompt::onChangeValue
     * after it stored the new selection). The std::any is the one given to addValue: the index. */
    void choice_changed(uint32_t id, const std::any &value) noexcept {
        auto index = std::any_cast<int>(&value);
        if (!index || *index < 0) return;
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        if (closing) return;
        for (auto &choice : choices) if (choice.id == id) {
            choice.index = static_cast<size_t>(*index);
            try { report(id); } catch (...) {}
            return;
        }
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
    /* Clone the live, relocated ToggleValuePrompt vtable and override its activatePrompt slot
     * (profile->activate_slot) with toggle_activate, the same technique install over BasicAction.
     * Keep the class's own destructor slots so dispose(_,2) runs its real sized delete. Built once,
     * lazily, so apps that use no toggles never require the symbol. */
    void ensure_toggle() {
        if (toggle_ready) return;
        if (!profile->toggle_bytes) throw std::runtime_error("toggle widget unavailable for this firmware profile");
        auto table = symbol<void**>(libraries[0], "_ZTV17ToggleValuePrompt");
        std::copy(table, table + profile->toggle_words, toggle_table.begin());
        toggle_table[profile->activate_slot] = reinterpret_cast<void*>(toggle_activate);
        toggle_content = symbol<void(*)(void*)>(libraries[0], "_ZN17ToggleValuePrompt11initContentEv");
        toggle_audio_timer = symbol<void(*)(void*)>(libraries[0], "_ZN6Prompt26resetAudioRefreshRateTimerEv");
        toggle_refresh = symbol<void(*)(void*)>(libraries[0], "_ZN6Prompt14refreshDisplayEv");
        toggle_ready = true;
    }
    bool visible() {
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        return running && focused && root_current && !closing;
    }
    /* Prompt::refreshDisplay() == refreshDisplay(true); it draws only if the prompt hasFocus(). */
    void refresh(void *prompt) {
        symbol<void(*)(void*)>(libraries[0], "_ZN6Prompt14refreshDisplayEv")(prompt);
    }
    void append_action(uint32_t id, const std::string &text) {
        void *p = ::operator new(profile->prompt_bytes);
        try {
            if (profile->hwlabel) {
                void *lbl = make_hwlabel(text.c_str());
                symbol<void*(*)(void*,const void*,void*)>(libraries[0], "_ZN11BasicActionC1ERK7HWLabelP9Container")
                    (p, lbl, root.get());
            } else {
                symbol<void*(*)(void*,Shared,void*)>(libraries[0], "_ZN11BasicActionC1ESt10shared_ptrI5LabelEP9Container")
                    (p, label(text.c_str()), root.get());
            }
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = action_table.data() + 2;
        Shared prompt(p, [](void *v){ dispose(v, 2); });
        symbol<Shared(*)(void*,Shared)>(libraries[0], "_ZN9Container9addPromptESt10shared_ptrI6PromptE")
            (root.get(), prompt);
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        actions.push_back({p, id, text, prompt});
    }
    /* Container::clear and addPrompt take the Container's own mutex, which key navigation also
     * holds, so a key landing mid-rebuild sees a consistent (possibly shorter) list. */
    void rebuild_rows(const std::vector<std::pair<uint32_t,std::string>> &rows) {
        int index = 0;
        if (running) index = symbol<int(*)(const void*)>(libraries[0], "_ZNK9Container15getCurrentIndexEv")(root.get());
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            auto now = Clock::now();
            for (auto &action : actions) retired.emplace_back(std::move(action.ref), now);
            for (auto &toggle : toggles) retired.emplace_back(std::move(toggle.ref), now);
            for (auto &text : texts) retired.emplace_back(std::move(text.ref), now);
            for (auto &choice : choices) retired.emplace_back(std::move(choice.ref), now);
            actions.clear(); toggles.clear(); texts.clear(); choices.clear();
        }
        symbol<void(*)(void*)>(libraries[0], "_ZN9Container5clearEv")(root.get());
        for (const auto &row : rows) append_action(row.first, row.second);
        if (running && !rows.empty()) {
            index = std::max(0, std::min(index, static_cast<int>(rows.size()) - 1));
            symbol<void(*)(void*,int)>(libraries[0], "_ZN9Container8setIndexEi")(root.get(), index);
            if (visible())
                symbol<void(*)(void*,bool)>(libraries[0], "_ZN9Container18displayCurrentItemEb")(root.get(), true);
        }
    }
    /* setLabel(..., false) stays inside the Prompt's mutex (drops the cached content, stores the
     * label) and makes no Container call; the redraw is a separate, focus-gated call. */
    void set_label_now(size_t row, const std::string &text) {
        void *p; Shared keep;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (row >= actions.size()) throw std::runtime_error("invalid row label");
            if (actions[row].text == text) return;
            p = actions[row].prompt; keep = actions[row].ref;
        }
        if (profile->hwlabel) {
            void *lbl = make_hwlabel(text.c_str());
            symbol<bool(*)(void*,const void*,bool)>(libraries[0], "_ZN6Prompt8setLabelE7HWLabelb")(p, lbl, false);
        } else {
            symbol<bool(*)(void*,Shared,bool)>(libraries[0], "_ZN6Prompt8setLabelESt10shared_ptrI5LabelEb")
                (p, label(text.c_str()), false);
        }
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (row < actions.size() && actions[row].prompt == p) actions[row].text = text;
        }
        if (visible()) refresh(p);
    }
    void add_toggle_now(uint32_t id, const std::string &label_text, const std::string &on_label,
                        const std::string &off_label, bool initial) {
        ensure_toggle();
        /* Two empty std::functions (manager pointer null): the stock constructor copies them into
         * the prompt and never calls them, because toggle_activate replaces activatePrompt. 16 bytes
         * is the pinned 32-bit layout (_Any_data 8 + _M_manager 4 + _M_invoker 4); brt_open already
         * asserts sizeof(void*)==4 on target, and the host-compiled tests never reach the real ctor.
         * The copy only reads the (zero) manager pointer, so a larger host std::function stays in bounds. */
        alignas(8) unsigned char empty_fn[32] = {0};
        void *p = ::operator new(profile->toggle_bytes);
        try {
            if (profile->hwlabel) {
                void *lbl = make_hwlabel(label_text.c_str());
                void *on = make_hwlabel(on_label.c_str());
                void *off = make_hwlabel(off_label.c_str());
                void *trailing = make_hwlabel("");
                symbol<void*(*)(void*,const void*,void*,const void*,const void*,bool,const void*,const void*,const void*)>(
                    libraries[0],
                    "_ZN17ToggleValuePromptC1ERK7HWLabelP9ContainerS0_S0_bRKSt8functionIFvbEERKS5_IFbbEES0_")
                    (p, lbl, root.get(), on, off, initial, empty_fn, empty_fn, trailing);
            } else {
                std::string trailing;
                symbol<void*(*)(void*,Shared,void*,const std::string&,const std::string&,bool,const void*,const void*,const std::string&)>(
                    libraries[0],
                    "_ZN17ToggleValuePromptC1ESt10shared_ptrI5LabelEP9ContainerRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEESC_bRKSt8functionIFvbEERKSD_IFbbEESC_")
                    (p, label(label_text.c_str()), root.get(), on_label, off_label, initial, empty_fn, empty_fn, trailing);
            }
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = toggle_table.data() + 2;
        Shared prompt(p, [](void *v){ dispose(v, 2); });
        symbol<Shared(*)(void*,Shared)>(libraries[0], "_ZN9Container9addPromptESt10shared_ptrI6PromptE")
            (root.get(), prompt);
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        toggles.push_back({p, id, prompt});
    }
    /* An application-initiated state change: same content rebuild as toggle_activate, but it is
     * not reported through brt_poll (the application already knows). */
    void set_toggle_now(uint32_t id, bool state) {
        void *p = nullptr; Shared keep;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (const auto &toggle : toggles) if (toggle.id == id) { p = toggle.prompt; keep = toggle.ref; break; }
            if (!p) throw std::runtime_error("unknown toggle id");
            auto value = static_cast<unsigned char*>(p) + profile->toggle_value;
            if ((*value != 0) == state) return;
            *value = state ? 1 : 0;
        }
        toggle_content(p);
        if (visible()) refresh(p);
    }
    Shared add_to_root(void *p) {
        Shared prompt(p, [](void *v){ dispose(v, 2); });
        symbol<Shared(*)(void*,Shared)>(libraries[0], "_ZN9Container9addPromptESt10shared_ptrI6PromptE")
            (root.get(), prompt);
        return prompt;
    }
    /* EditPrompt(label, string initial, Container*, bool silent, bool numbersOnly, bool clearOnFocus).
     * Label and string are by value, so passed by invisible reference; the caller (here) destroys
     * them. The firmware's own vtable is kept: commit/cancel arrive at root_validate/root_discard.
     * silent suppresses speech echo of the field (not the braille display); numbersOnly makes the
     * firmware reject a commit containing anything but 0-9 with its own message. */
    void add_text_now(uint32_t id, const std::string &label_text, const std::string &initial, unsigned flags) {
        if (!profile->edit_bytes) throw std::runtime_error("text field unavailable for this firmware profile");
        bool silent = flags & BRT_TEXT_SILENT, numeric = flags & BRT_TEXT_NUMERIC;
        void *p = ::operator new(profile->edit_bytes);
        try {
            if (profile->hwlabel) {
                void *lbl = make_hwlabel(label_text.c_str());
                symbol<void*(*)(void*,const void*,std::string,void*,bool,bool,bool)>(libraries[0],
                    "_ZN10EditPromptC1E7HWLabelNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP9Containerbbb")
                    (p, lbl, initial, root.get(), silent, numeric, false);
            } else {
                symbol<void*(*)(void*,Shared,std::string,void*,bool,bool,bool)>(libraries[0],
                    "_ZN10EditPromptC1ESt10shared_ptrI5LabelENSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP9Containerbbb")
                    (p, label(label_text.c_str()), initial, root.get(), silent, numeric, false);
            }
        }
        catch (...) { ::operator delete(p); throw; }
        Shared prompt = add_to_root(p);
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        texts.push_back({p, id, initial, prompt});
    }
    /* EditPrompt::setValue(const string&, bool followCursor) -> EditableContent::setValue: converts
     * to wide text, puts the cursor at 0 and clears the changed flag. It takes no lock, so it is
     * only called by the key thread itself (root_discard) or, from the app, outside edit mode. */
    void text_set_value(void *prompt, const std::string &value) {
        symbol<void(*)(void*,const std::string&,bool)>(libraries[0],
            "_ZN10EditPrompt8setValueERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEb")(prompt, value, true);
    }
    void set_text_now(uint32_t id, const std::string &value) {
        void *p = nullptr; Shared keep;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (const auto &text : texts) if (text.id == id) { p = text.prompt; keep = text.ref; break; }
            if (!p) throw std::runtime_error("unknown text field id");
            if (static_cast<unsigned char*>(p)[profile->edit_mode]) throw std::runtime_error("text field is being edited");
        }
        text_set_value(p, value);
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (auto &text : texts) if (text.prompt == p) { text.value = value; break; }
        }
        if (visible()) refresh(p);
    }
    /* MultipleValuePrompt(label, Container*, std::function<void(std::any)> changed), then
     * addValue(label, std::any) per option with the option's index as the value, and
     * setSelection(initial). Enter opens the firmware's own selection list (a sub-Container it
     * makes current); choosing an entry stores the selection, calls changed, and closes the list.
     * Its other two std::functions stay empty, which it checks before calling. */
    void add_choice_now(uint32_t id, const std::string &label_text, const std::vector<std::string> &options,
                        size_t initial) {
        if (!profile->choice_bytes) throw std::runtime_error("choice row unavailable for this firmware profile");
        std::function<void(std::any)> changed = [this, id](std::any value) { choice_changed(id, value); };
        void *p = ::operator new(profile->choice_bytes);
        try {
            if (profile->hwlabel) {
                void *lbl = make_hwlabel(label_text.c_str());
                symbol<void*(*)(void*,const void*,void*,std::function<void(std::any)>)>(libraries[0],
                    "_ZN19MultipleValuePromptC1E7HWLabelP9ContainerSt8functionIFvSt3anyEE")(p, lbl, root.get(), changed);
            } else {
                symbol<void*(*)(void*,Shared,void*,std::function<void(std::any)>)>(libraries[0],
                    "_ZN19MultipleValuePromptC1ESt10shared_ptrI5LabelEP9ContainerSt8functionIFvSt3anyEE")
                    (p, label(label_text.c_str()), root.get(), changed);
            }
        }
        catch (...) { ::operator delete(p); throw; }
        Shared prompt(p, [](void *v){ dispose(v, 2); });
        for (size_t i = 0; i < options.size(); ++i) {
            std::any value(static_cast<int>(i));
            if (profile->hwlabel)
                symbol<void(*)(void*,const void*,const std::any&)>(libraries[0],
                    "_ZN19MultipleValuePrompt8addValueERK7HWLabelRKSt3any")(p, make_hwlabel(options[i].c_str()), value);
            else
                symbol<void(*)(void*,const std::string&,const std::any&)>(libraries[0],
                    "_ZN19MultipleValuePrompt8addValueERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERKSt3any")
                    (p, options[i], value);
        }
        symbol<void(*)(void*,int)>(libraries[0], "_ZN19MultipleValuePrompt12setSelectionEi")(p, static_cast<int>(initial));
        symbol<void(*)(void*)>(libraries[0], "_ZN19MultipleValuePrompt11initContentEv")(p);
        symbol<Shared(*)(void*,Shared)>(libraries[0], "_ZN9Container9addPromptESt10shared_ptrI6PromptE")
            (root.get(), prompt);
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        choices.push_back({p, id, initial, prompt});
    }
    /* setSelection only stores the index; initContent rebuilds the "label: value" text. */
    void set_choice_now(uint32_t id, size_t index) {
        void *p = nullptr; Shared keep;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (const auto &choice : choices) if (choice.id == id) { p = choice.prompt; keep = choice.ref; break; }
            if (!p) throw std::runtime_error("unknown choice id");
        }
        symbol<void(*)(void*,int)>(libraries[0], "_ZN19MultipleValuePrompt12setSelectionEi")(p, static_cast<int>(index));
        symbol<void(*)(void*)>(libraries[0], "_ZN19MultipleValuePrompt11initContentEv")(p);
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (auto &choice : choices) if (choice.prompt == p) { choice.index = index; break; }
        }
        if (visible()) refresh(p);
    }
    /* Rows in the root Container: the actions, then appended widgets in the order added. */
    size_t row_count() {
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        return actions.size() + toggles.size() + texts.size() + choices.size();
    }
    void set_cursor_now(size_t index) {
        if (index >= row_count()) throw std::runtime_error("invalid cursor row");
        symbol<void(*)(void*,int)>(libraries[0], "_ZN9Container8setIndexEi")(root.get(), static_cast<int>(index));
        if (visible())
            symbol<void(*)(void*,bool)>(libraries[0], "_ZN9Container18displayCurrentItemEb")(root.get(), true);
    }
    /* Apply queued updates while no native callback is in flight. Vendor hooks never wait on
     * this, so it cannot deadlock against a vendor thread; a key dispatch that starts mid-update
     * is serialized by the toolkit's own Container/Prompt mutexes. Returns true when the queue is
     * empty. Expired retired prompts are destroyed here, outside ui_mutex. */
    bool flush() {
        for (;;) {
            std::function<void()> op;
            std::vector<Shared> expired;
            {
                std::lock_guard<std::recursive_mutex> lock(ui_mutex);
                if (closing) { pending.clear(); return true; }
                if (native_depth || focus_transition) return pending.empty();
                /* Only while the root is the current Container: a choice's selection list (a
                 * sub-Container) holds a raw pointer back to its prompt until it closes. */
                auto cutoff = Clock::now() - std::chrono::seconds(10);
                while ((root_current || !running) && !retired.empty() && retired.front().second < cutoff) {
                    expired.push_back(std::move(retired.front().first));
                    retired.erase(retired.begin());
                }
                if (pending.empty()) return true;
                op = std::move(pending.front());
                pending.erase(pending.begin());
            }
            expired.clear();
            try { op(); }
            catch (const std::exception &e) {
                std::lock_guard<std::recursive_mutex> lock(ui_mutex);
                if (apply_error.empty()) apply_error = e.what();
            }
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            ++generation;
        }
    }
    /* flush, then surface the first failure of an update applied by it. */
    bool drain() {
        bool done = flush();
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        if (!apply_error.empty()) {
            std::string message = std::move(apply_error); apply_error.clear();
            throw std::runtime_error("live update failed: " + message);
        }
        return done;
    }
    /* 0 applied, 1 queued (a later brt_poll applies it), -1 if applying it failed. */
    int enqueue(std::function<void()> op) {
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (pending.size() >= 256) throw std::runtime_error("live update queue full");
            pending.push_back(std::move(op));
        }
        return drain() ? 0 : 1;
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
        /* Drop the SDK's own prompt references before the root, so live prompts are destroyed by
         * their Container and retired ones here, both while Container and app are alive. */
        pending.clear(); actions.clear(); toggles.clear(); texts.clear(); choices.clear(); retired.clear();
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
        std::vector<std::pair<uint32_t,std::string>> copy; copy.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            if (!rows[i].label) throw std::runtime_error("missing row label");
            copy.emplace_back(rows[i].id, rows[i].label);
        }
        {
            /* A new row set clears toggles too, so it supersedes every queued update. */
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            self->pending.clear();
            self->projected_rows = count; self->projected_widgets.clear();
        }
        return self->enqueue([self, copy = std::move(copy)] { self->rebuild_rows(copy); });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_label(BrtRuntime *self, size_t row, const char *text) {
    try {
        error.clear(); if (!self || !text) throw std::runtime_error("invalid row label");
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (row >= self->projected_rows) throw std::runtime_error("invalid row label");
        }
        return self->enqueue([self, row, value = std::string(text)] { self->set_label_now(row, value); });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_add_toggle(BrtRuntime *self, uint32_t id, const char *label,
                              const char *on_label, const char *off_label, int initial) {
    try {
        error.clear();
        if (!self || !label || !on_label || !off_label) throw std::runtime_error("invalid toggle row");
        self->check();
        if (!self->profile->toggle_bytes) throw std::runtime_error("toggle widget unavailable for this firmware profile");
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            self->project(BrtRuntime::Kind::Toggle, id);
        }
        return self->enqueue([self, id, text = std::string(label), on = std::string(on_label),
                              off = std::string(off_label), first = initial != 0] {
            self->add_toggle_now(id, text, on, off, first);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_toggle(BrtRuntime *self, uint32_t id, int state) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid toggle update");
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (!self->projected(BrtRuntime::Kind::Toggle, id)) throw std::runtime_error("unknown toggle id");
        }
        return self->enqueue([self, id, on = state != 0] { self->set_toggle_now(id, on); });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_cursor(BrtRuntime *self, size_t index) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid cursor row");
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (index >= self->projected_rows + self->projected_widgets.size()) throw std::runtime_error("invalid cursor row");
        }
        return self->enqueue([self, index] { self->set_cursor_now(index); });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_toggle_state(BrtRuntime *self, uint32_t id) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid toggle query");
        self->check();
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        for (const auto &toggle : self->toggles) if (toggle.id == id)
            return *(static_cast<unsigned char*>(toggle.prompt) + self->profile->toggle_value) ? 1 : 0;
        throw std::runtime_error("unknown toggle id");
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_add_text(BrtRuntime *self, uint32_t id, const char *label, const char *initial,
                            unsigned flags) {
    try {
        error.clear();
        if (!self || !label || !initial || (flags & ~(BRT_TEXT_SILENT | BRT_TEXT_NUMERIC)))
            throw std::runtime_error("invalid text field");
        self->check();
        if (!self->profile->edit_bytes) throw std::runtime_error("text field unavailable for this firmware profile");
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            self->project(BrtRuntime::Kind::Text, id);
        }
        return self->enqueue([self, id, text = std::string(label), value = std::string(initial), flags] {
            self->add_text_now(id, text, value, flags);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_text(BrtRuntime *self, uint32_t id, const char *value) {
    try {
        error.clear(); if (!self || !value) throw std::runtime_error("invalid text update");
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (!self->projected(BrtRuntime::Kind::Text, id)) throw std::runtime_error("unknown text field id");
        }
        return self->enqueue([self, id, text = std::string(value)] { self->set_text_now(id, text); });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_text_value(BrtRuntime *self, uint32_t id, char *buffer, size_t size) {
    try {
        error.clear(); if (!self || (!buffer && size)) throw std::runtime_error("invalid text query");
        self->check();
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        for (const auto &text : self->texts) if (text.id == id) {
            if (text.value.size() > INT32_MAX) throw std::runtime_error("text value too long");
            if (size) {
                size_t n = std::min(text.value.size(), size - 1);
                std::memcpy(buffer, text.value.data(), n); buffer[n] = '\0';
            }
            return static_cast<int>(text.value.size());
        }
        throw std::runtime_error("unknown text field id");
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_add_choice(BrtRuntime *self, uint32_t id, const char *label, const char *const *options,
                              size_t count, size_t initial) {
    try {
        error.clear();
        if (!self || !label || !options || !count || count > INT32_MAX || initial >= count)
            throw std::runtime_error("invalid choice row");
        std::vector<std::string> values;
        for (size_t i = 0; i < count; ++i) {
            if (!options[i]) throw std::runtime_error("invalid choice row");
            values.emplace_back(options[i]);
        }
        self->check();
        if (!self->profile->choice_bytes) throw std::runtime_error("choice row unavailable for this firmware profile");
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            self->project(BrtRuntime::Kind::Choice, id, count);
        }
        return self->enqueue([self, id, text = std::string(label), values = std::move(values), initial] {
            self->add_choice_now(id, text, values, initial);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_choice(BrtRuntime *self, uint32_t id, size_t index) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid choice update");
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            auto choice = self->find_projected(BrtRuntime::Kind::Choice, id);
            if (!choice) throw std::runtime_error("unknown choice id");
            if (index >= choice->count) throw std::runtime_error("invalid choice index");
        }
        return self->enqueue([self, id, index] { self->set_choice_now(id, index); });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_choice_value(BrtRuntime *self, uint32_t id) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid choice query");
        self->check();
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        for (const auto &choice : self->choices) if (choice.id == id) return static_cast<int>(choice.index);
        throw std::runtime_error("unknown choice id");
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
        self->drain();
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
        self->drain();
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
/* Activity is a menu activity ID; the menu starts its application if needed. */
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
