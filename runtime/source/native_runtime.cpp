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
#include <link.h>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <deque>
#include <vector>
#include <pthread.h>
#include <fcntl.h>
#include <libintl.h>
#include <list>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <cerrno>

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
/* ref keeps the prompt alive independently of its Container (see BrtRuntime::retired). */
struct Action { void *prompt; uint32_t id; std::string text; Shared ref; };

/* The notification centre's system dialogs (com.humanware.app.notification, /notification,
 * hwcommon.notification) over libdbus, loaded at run time as translation.c does, on a private
 * system bus connection of the runtime's own. The runtime never blocks on the centre. The
 * firmware's Notifier waits for a dialog's answer, but the centre answers an input dialog's call
 * only once it is done with the dialog, so calls are sent without waiting, their replies (the
 * centre's ids) are collected later, and the answers arrive as signals. There are no libdbus
 * headers: its handles are opaque, and Iter is a buffer larger than DBusMessageIter. Opening
 * thread only. */
struct SystemBus {
    struct Iter { alignas(8) unsigned char bytes[160]; };
    using Bool = uint32_t;
    void *(*bus_get_private)(int, void*) = nullptr;
    void (*set_exit_on_disconnect)(void*, Bool) = nullptr;
    void (*add_match)(void*, const char*, void*) = nullptr;
    Bool (*add_filter)(void*, int(*)(void*, void*, void*), void*, void(*)(void*)) = nullptr;
    void *(*new_method_call)(const char*, const char*, const char*, const char*) = nullptr;
    void (*iter_init_append)(void*, Iter*) = nullptr;
    Bool (*append_basic)(Iter*, int, const void*) = nullptr;
    Bool (*open_container)(Iter*, int, const char*, Iter*) = nullptr;
    Bool (*close_container)(Iter*, Iter*) = nullptr;
    Bool (*send_with_reply)(void*, void*, void**, int) = nullptr;
    Bool (*send)(void*, void*, uint32_t*) = nullptr;
    void (*flush)(void*) = nullptr;
    Bool (*pending_completed)(void*) = nullptr;
    void *(*pending_steal_reply)(void*) = nullptr;
    void (*pending_unref)(void*) = nullptr;
    void (*message_unref)(void*) = nullptr;
    int (*message_type)(void*) = nullptr;
    const char *(*error_name)(void*) = nullptr;
    Bool (*iter_init)(void*, Iter*) = nullptr;
    int (*iter_get_arg_type)(Iter*) = nullptr;
    void (*iter_get_basic)(Iter*, void*) = nullptr;
    Bool (*iter_next)(Iter*) = nullptr;
    Bool (*read_write)(void*, int) = nullptr;
    int (*dispatch)(void*) = nullptr;
    Bool (*is_signal)(void*, const char*, const char*) = nullptr;
    void (*connection_close)(void*) = nullptr;
    void (*connection_unref)(void*) = nullptr;
    void *(*send_with_reply_and_block)(void*, void*, int, void*) = nullptr;
    Bool (*get_unix_fd)(void*, int*) = nullptr;     // optional: only for waiting on it
    void *connection = nullptr;
    static constexpr const char *interface = "hwcommon.notification";
    /* A call sent: its id (the runtime's), and the centre's once its reply is in. */
    struct Call { uint32_t id; void *pending; uint32_t uid = 0; bool close = false; };
    std::vector<Call> calls;
    /* What happened since the last look: a call's reply (uid, or failed), or an answer signal. */
    struct Answer { std::string app; bool yes; };
    std::vector<Answer> answers;
    std::vector<std::pair<uint32_t, std::string>> failed;   // id, why
    /* Baker's deviceDetect signals (a medium came or went) since the file picker last asked, once it
     * watches them. */
    unsigned device_signals = 0; bool watching_devices = false;
    void watch_devices() {
        if (watching_devices) return;
        if (!open()) throw std::runtime_error("storage media unavailable: no system bus");
        add_match(connection, "type='signal',path='/Hardware',interface='hwcommon.hardware',member='deviceDetect'", nullptr);
        watching_devices = true;
    }
    bool open() {
        if (connection) return true;
        void *lib = dlopen("libdbus-1.so.3", RTLD_NOW);
        if (!lib) return false;
        bool good = true;
        auto load = [&](auto &f, const char *name) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(lib, name)); good = good && f; };
        load(bus_get_private, "dbus_bus_get_private"); load(set_exit_on_disconnect, "dbus_connection_set_exit_on_disconnect");
        load(add_match, "dbus_bus_add_match"); load(add_filter, "dbus_connection_add_filter");
        load(new_method_call, "dbus_message_new_method_call"); load(iter_init_append, "dbus_message_iter_init_append");
        load(append_basic, "dbus_message_iter_append_basic"); load(open_container, "dbus_message_iter_open_container");
        load(close_container, "dbus_message_iter_close_container"); load(send_with_reply, "dbus_connection_send_with_reply");
        load(send, "dbus_connection_send"); load(flush, "dbus_connection_flush");
        load(pending_completed, "dbus_pending_call_get_completed"); load(pending_steal_reply, "dbus_pending_call_steal_reply");
        load(pending_unref, "dbus_pending_call_unref"); load(message_unref, "dbus_message_unref");
        load(message_type, "dbus_message_get_type"); load(error_name, "dbus_message_get_error_name");
        load(iter_init, "dbus_message_iter_init"); load(iter_get_arg_type, "dbus_message_iter_get_arg_type");
        load(iter_get_basic, "dbus_message_iter_get_basic"); load(iter_next, "dbus_message_iter_next");
        load(read_write, "dbus_connection_read_write"); load(dispatch, "dbus_connection_dispatch");
        load(is_signal, "dbus_message_is_signal"); load(connection_close, "dbus_connection_close");
        load(connection_unref, "dbus_connection_unref");
        load(send_with_reply_and_block, "dbus_connection_send_with_reply_and_block");
        get_unix_fd = reinterpret_cast<decltype(get_unix_fd)>(dlsym(lib, "dbus_connection_get_unix_fd"));
        if (!good) return false;
        connection = bus_get_private(1 /* DBUS_BUS_SYSTEM */, nullptr);
        if (!connection) return false;
        set_exit_on_disconnect(connection, 0);
        add_filter(connection, filter, this, nullptr);
        add_match(connection, "type='signal',sender='com.humanware.app.notification',path='/notification',"
                              "interface='hwcommon.notification'", nullptr);
        return true;
    }
    ~SystemBus() {
        for (auto &c : calls) if (c.pending) pending_unref(c.pending);
        if (connection) { connection_close(connection); connection_unref(connection); }
    }
    /* The answer signals, as dispatch hands each message over. */
    static int filter(void *, void *message, void *self) {
        auto bus = static_cast<SystemBus*>(self);
        Iter it{};
        if (bus->is_signal(message, "hwcommon.hardware", "deviceDetect")) { ++bus->device_signals; return 1; }
        if (!bus->is_signal(message, interface, "modalDialogAnswer") || !bus->iter_init(message, &it))
            return 1;                                                      // DBUS_HANDLER_RESULT_NOT_YET_HANDLED
        Answer a{{}, false};
        const char *text = nullptr; Bool b = 0;
        if (bus->iter_get_arg_type(&it) == 's') { bus->iter_get_basic(&it, &text); a.app = text ? text : ""; }
        if (bus->iter_next(&it) && bus->iter_get_arg_type(&it) == 'b') { bus->iter_get_basic(&it, &b); a.yes = b; }
        bus->answers.push_back(a);
        return 0;                                                          // DBUS_HANDLER_RESULT_HANDLED
    }
    /* The argument types of a call. 's' is text, 'M' a message (a label on 3.1, LABELS: one
     * segment of literal text, as the runtime's own labels; plain text on 2.6), 'b' a flag, 'i' a
     * number, 'u' an unsigned number. */
    struct Arg { char type; std::string text; int number; };
    void *message(const char *method, const std::vector<Arg> &args, bool labels) {
        if (!open()) throw std::runtime_error("notification centre unavailable: no system bus");
        void *m = new_method_call("com.humanware.app.notification", "/notification", interface, method);
        if (!m) throw std::runtime_error("notification centre call failed");
        Iter top{}; iter_init_append(m, &top);
        bool good = true;
        for (const auto &a : args) {
            const char *text = a.text.c_str();
            if (a.type == 's' || (a.type == 'M' && !labels)) good = good && append_basic(&top, 's', &text);
            else if (a.type == 'M') {
                Iter array{}, segment{}; int zero = 0; uint32_t none = 0;
                good = good && open_container(&top, 'a', "(siu)", &array) && open_container(&array, 'r', nullptr, &segment) &&
                       append_basic(&segment, 's', &text) && append_basic(&segment, 'i', &zero) &&
                       append_basic(&segment, 'u', &none) && close_container(&array, &segment) && close_container(&top, &array);
            } else if (a.type == 'b') { Bool b = a.number != 0; good = good && append_basic(&top, 'b', &b); }
            else if (a.type == 'u') { uint32_t u = static_cast<uint32_t>(a.number); good = good && append_basic(&top, 'u', &u); }
            else { int32_t i = a.number; good = good && append_basic(&top, 'i', &i); }
        }
        if (!good) { message_unref(m); throw std::runtime_error("notification centre call failed"); }
        return m;
    }
    /* Send METHOD for dialog ID; its reply (the centre's id) is collected by poll. */
    void call(uint32_t id, const char *method, const std::vector<Arg> &args, bool labels) {
        void *m = message(method, args, labels), *pending = nullptr;
        bool sent = send_with_reply(connection, m, &pending, 0x7fffffff /* DBUS_TIMEOUT_INFINITE */) && pending;
        message_unref(m);
        if (!sent) throw std::runtime_error("notification centre call failed");
        flush(connection);
        calls.push_back({id, pending});
    }
    void close_now(uint32_t uid) {
        void *m = message("closeNotification", {{'u', {}, static_cast<int>(uid)}}, false);
        send(connection, m, nullptr); message_unref(m); flush(connection);
    }
    /* Close dialog ID: now if the centre has given its id, else once it does. */
    bool close(uint32_t id) {
        for (auto &c : calls) if (c.id == id) {
            if (c.uid) close_now(c.uid); else c.close = true;
            return true;
        }
        return false;
    }
    /* The storage media Baker has mounted, as its XML (com.humanware.service.baker, /Hardware,
     * hwcommon.hardware getDevices), for the file picker. Waits up to a second for Baker. */
    std::string devices() {
        if (!open()) throw std::runtime_error("storage media unavailable: no system bus");
        void *m = new_method_call("com.humanware.service.baker", "/Hardware", "hwcommon.hardware", "getDevices");
        if (!m) throw std::runtime_error("getDevices failed");
        void *reply = send_with_reply_and_block(connection, m, 1000, nullptr);
        message_unref(m);
        if (!reply) throw std::runtime_error("getDevices: no reply");
        Iter it{}; const char *text = nullptr;
        if (message_type(reply) != 3 /* DBUS_MESSAGE_TYPE_ERROR */ && iter_init(reply, &it) && iter_get_arg_type(&it) == 's')
            iter_get_basic(&it, &text);
        std::string result = text ? text : "";
        message_unref(reply);
        if (!text) throw std::runtime_error("getDevices failed");
        return result;
    }
    /* Its socket, to wait on for replies and answers; -1 when it is not open. */
    int fd() {
        int fd = -1;
        return connection && get_unix_fd && get_unix_fd(connection, &fd) ? fd : -1;
    }
    /* Read what arrived: replies to calls (their ids, or failures) and answer signals. */
    void poll() {
        if (!connection) return;
        read_write(connection, 0);
        while (dispatch(connection) == 0 /* DBUS_DISPATCH_DATA_REMAINS */) {}
        for (auto &c : calls) {
            if (!c.pending || !pending_completed(c.pending)) continue;
            void *reply = pending_steal_reply(c.pending);
            pending_unref(c.pending); c.pending = nullptr;
            if (!reply) { failed.push_back({c.id, "no reply"}); continue; }
            Iter it{};
            if (message_type(reply) == 3 /* DBUS_MESSAGE_TYPE_ERROR */) failed.push_back({c.id, error_name(reply) ? error_name(reply) : "error"});
            else if (iter_init(reply, &it) && iter_get_arg_type(&it) == 'u') iter_get_basic(&it, &c.uid);
            message_unref(reply);
            if (c.uid && c.close) close_now(c.uid);
        }
        /* Calls done with: replied, and old enough that no close can come for them in turn. */
        while (calls.size() > 64 && !calls.front().pending) calls.erase(calls.begin());
    }
};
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
    std::array<void*,100> edit_table{};     // >= profile->edit_words (93 / 96)
    std::array<void*,32> choice_table{};    // >= profile->choice_words (29 / 30)
    /* Prompt::onFocus (word 12 of every Prompt vtable) as each copied class has it. */
    void (*action_focus)(void*) = nullptr;
    void (*toggle_focus)(void*) = nullptr;
    void (*edit_focus)(void*) = nullptr;
    /* Text fields come from EditPromptBuilder, whose class depends on the device (EditPrompt,
     * ForcedBrailleEditPrompt, ArrowInputEditPrompt, MultitapEditPrompt): a copy of each class's
     * vtable, made when first seen, with its onFocus routed through prompt_focus. */
    struct TextClass { void **original; std::vector<void*> table; size_t offset; void (*focus)(void*); };
    std::vector<std::unique_ptr<TextClass>> text_classes;
    void (*choice_focus)(void*) = nullptr;
    std::array<void*,30> status_table{};    // >= profile->status_words (26 / 27)
    std::array<void*,30> diff_table{};      // >= profile->diff_words (3.1: 27)
    std::array<void*,56> document_table{};  // >= profile->document_words (53)
    std::array<void*,50> doc_table{};       // >= profile->doc_words (48): SpeakableDocument's, focus and key hooked
    bool (*original_doc_key)(void*,const void*) = nullptr;
    void (*original_doc_focus)(void*) = nullptr;
    void (*status_focus)(void*) = nullptr;
    void (*diff_focus)(void*) = nullptr;
    bool (*original_document_key)(void*,const void*) = nullptr;
    void (*original_document_focus)(void*) = nullptr;
    std::array<void*,46> wait_table{};      // >= profile->wait_words (44)
    std::array<void*,46> form_table{};      // FormDialog's (44 words) with root_table's hooks
    void (*original_form_validate)(void*,void*,const std::wstring*) = nullptr;
    std::array<void*,112> editor_table{};   // >= profile->multiline_words (110 / 107), with the editor key hook
    bool (*original_editor_key)(void*,const void*) = nullptr;
    bool (*original_wait_key)(void*,const void*) = nullptr;
    void *last_focus = nullptr;             // the prompt last reported as focused
    std::array<void*,44> root_table{};
    std::array<void*,5> key_table{};
    std::array<void*,6> focus_table{};
    std::array<void*,53> primary_table{};  // >= 2 + profile->primary_slots (44/50/51)
    struct Toggle { void *prompt; uint32_t id; Shared ref; };
    /* value is the last committed text (Enter in edit mode, moving off the field while editing,
     * or brt_set_text), not keystrokes. */
    struct Text { void *prompt; uint32_t id; std::string value; Shared ref; };
    struct Choice { void *prompt; uint32_t id; size_t index; Shared ref; };
    struct Progress { void *prompt; uint32_t id; Shared ref; };
    /* A status row: a plain Prompt (or DiffPrompt), shown and spoken, never activated. */
    struct Status { void *prompt; uint32_t id; bool diff; Shared ref; };
    using Clock = std::chrono::steady_clock;
    /* Containers, as the firmware has them. nodes[0] is the root (id 0, serial 1), created with
     * the app and never destroyed. The app creates more, each optionally with a parent, and makes
     * one current (brt_show_container). Kinds, after the firmware's:
     *   List      a Container of rows and widgets
     *   Message   showMessage's MessageDialog (rebuilt; its constructor is not exported): one row
     *             of text that any key but panning dismisses, or a timeout
     *   AskChoice askChoice's dialog: a Container whose rows each answer and close it
     *   Question  the firmware's QuestionDialog (the question, a confirm row and a cancel row)
     *   Document  the firmware's DocumentReaderContainer: long read-only text to read through
     *   Wait      the firmware's PleaseWaitContainer: a message and progress while the app works
     *   Value     the firmware's EnterValueContainer: one text field, a confirm row and a cancel row
     *   Editor    the firmware's MultilineEditPrompt full-screen: free multi-line text editing
     *   Form      the firmware's FormDialog: the app's rows and widgets, then confirm and cancel rows
     *   Surface   an empty Container whose keys and display the app takes while it is current
     *   Doc       the firmware's SpeakableDocument (the stock editors' document view): the app's text,
     *             edited by the user with the firmware's own keys; Exit is always the app's (EXIT)
     * Closing returns to the parent, as Container::close() does. The firmware does that itself on
     * Exit for a Container with a parent; the runtime does it when a dialog is answered or
     * dismissed. Closing does not destroy; the app does (brt_destroy_container). List, Surface,
     * Message, AskChoice and Editor are plain Containers sharing root_table, so keys, focus and
     * text-field commits reach the same hooks (the editor's MultilineEditPrompt has editor_table).
     * Document, Wait and Doc have copies of their firmware vtables with the runtime's key hook
     * (and, for Document and Doc, focus hooks, for Document paragraph hooks too); Form has
     * FormDialog's with root_table's hooks. Question and Value keep the firmware's vtables. serial
     * names one instance (applications may reuse ids). */
    enum class ContainerKind { List, Message, AskChoice, Question, Document, Wait, Value, Form, Editor, Surface, Doc };
    struct Container {
        uint64_t serial = 0; uint32_t id = 0; ContainerKind kind = ContainerKind::List;
        std::shared_ptr<Container> parent;
        Shared native;          // the firmware Container (or QuestionDialog)
        std::vector<Action> actions;
        std::vector<Toggle> toggles;
        std::vector<Text> texts;
        std::vector<Choice> choices;
        std::vector<Status> statuses;
        std::vector<Progress> progresses;   // standalone LoadingPrompt rows
        std::vector<void*> order;       // every row's prompt (actions and widgets), as displayed
        unsigned timeout_ms = 0;        // message: dismissed this long after it is shown (0: never)
        int feedback = 0;               // message/question: FeedbackType sound played when shown
        Clock::time_point deadline{};   // message timeout once shown; the epoch means none
        std::string answer;             // value dialog, editor: the text last confirmed
        void *editor = nullptr;         // editor: its MultilineEditPrompt (kept alive by editor_ref)
        Shared editor_ref;
        uint64_t closed_key = UINT64_MAX;   // the key during which the runtime closed it (key_serial)
        bool can_back = false;          // a parentless (root) list that handles Exit itself (reports
                                        // BACK and stays open) instead of letting the app close
        unsigned surface_flags = 0;     // a Surface: its BrtSurfaceFlags (it draws and keys like the
                                        // root in surface mode while it is current)
        void *edit_on_focus = nullptr;  // brt_edit_field: a text field to start editing when shown
        std::vector<uint32_t> keys;     // brt_set_keys: key codes taken before the firmware
        unsigned key_flags = 0;         // brt_set_keys: BrtKeyFlags
        /* A Doc: its MultilineEditPrompt (the SpeakableDocument owns it), its BrtDocFlags, and the
         * key during which its Exit was last reported (key_serial), so a key that reaches both the
         * runtime's Exit check and the firmware's exit function is reported once. */
        void *doc_prompt = nullptr;
        size_t doc_offset = 0;          // a Doc: the content index of its text's first character (doc_calibrate)
        unsigned doc_flags = 0;
        unsigned doc_filter = 0;        // brt_doc_filter: typed cells with any of these dots go to the app
        uint64_t exit_key = UINT64_MAX;
        /* The cursor last reported (or set by the app), and whether the unsaved callback is muted
         * (while the app replaces the whole text, which clears the changed state unreported). */
        size_t last_cursor = 0;
        bool doc_mute = false;
    };
    /* shared_ptr(new ...) not make_shared: the fused make_shared control block pulls in
     * std::_Sp_make_shared_tag::_S_eq@GLIBCXX_3.4.26, a symbol the device's libstdc++ 6.0.24 lacks
     * (check-target-abi caps GLIBCXX at 3.4.21). A separate control block keeps the ABI in range. */
    std::vector<std::shared_ptr<Container>> nodes{std::shared_ptr<Container>(new Container())};
    BrtRuntime() { nodes.front()->serial = 1; }
    /* Live updates. Mutations are queued and applied on the opening thread whenever no native
     * callback is in flight (flush). Prompts and containers removed stay alive here for a grace
     * period, because a vendor thread may still be finishing work on one (e.g. an activation that
     * began before a rebuild). Operations name their container by serial and are dropped if it
     * has been destroyed by the time they apply. */
    std::vector<std::pair<Shared, Clock::time_point>> retired;
    struct Pending { uint64_t node; bool widget; std::function<void()> op; };
    std::vector<Pending> pending;
    /* What the queue will produce, so requests can be validated when they are made: each list
     * container's rows (action rows and widgets) in display order. Widget ids are unique within
     * a container. */
    enum class Kind { Action, Toggle, Text, Choice, Status, Progress };
    struct Projected { Kind kind; uint32_t id; size_t count; };
    struct ProjectedContainer { uint64_t serial; uint32_t id; ContainerKind kind; uint32_t parent;
                                std::vector<Projected> items; };
    std::vector<ProjectedContainer> projected_containers{{1, 0, ContainerKind::List, BRT_NO_PARENT, {}}};
    uint64_t next_serial = 2;
    ProjectedContainer *find_projected_container(uint32_t id) {
        for (auto &node : projected_containers) if (node.id == id) return &node;
        return nullptr;
    }
    ProjectedContainer &projected_list(uint32_t id) {
        auto node = find_projected_container(id);
        if (!node) throw std::runtime_error("unknown container id");
        if (node->kind != ContainerKind::List && node->kind != ContainerKind::Form)
            throw std::runtime_error("only list containers and forms hold rows and widgets");
        return *node;
    }
    bool projected(uint32_t container, Kind kind, uint32_t id) { return find_projected(container, kind, id) != nullptr; }
    const Projected *find_projected(uint32_t container, Kind kind, uint32_t id) {
        for (const auto &w : projected_list(container).items) if (w.kind == kind && w.id == id) return &w;
        return nullptr;
    }
    void project(uint32_t container, Kind kind, uint32_t id, size_t count = 0) {
        auto &node = projected_list(container);
        for (const auto &w : node.items)
            if (w.kind != Kind::Action && w.id == id) throw std::runtime_error("duplicate widget id");
        node.items.push_back({kind, id, count});
    }
    uint64_t project_container(uint32_t id, ContainerKind kind, uint32_t parent) {
        if (id == BRT_NO_PARENT) throw std::runtime_error("invalid container id");
        if (find_projected_container(id)) throw std::runtime_error("duplicate container id");
        if (parent != BRT_NO_PARENT && !find_projected_container(parent)) throw std::runtime_error("unknown parent container");
        if (kind != ContainerKind::List && parent == BRT_NO_PARENT)
            throw std::runtime_error("a dialog needs a parent to return to");
        uint64_t serial = next_serial++;
        projected_containers.push_back({serial, id, kind, parent, {}});
        return serial;
    }
    std::string apply_error;
    bool toggle_ready = false;
    void (*toggle_content)(void*) = nullptr;
    void (*toggle_audio_timer)(void*) = nullptr;
    void (*toggle_refresh)(void*) = nullptr;
    std::vector<BrtEvent> events;
    size_t events_dropped = 0;  // since the queue was last empty (activated_mutex)
    void *current = nullptr;    // BaseApp's current Container, as of the last native callback or switch
    uint64_t show = 0;          // container to make current once the queue is applied (serial)
    std::vector<BrtInput> inputs;
    std::vector<uint64_t> input_frames;  // display_serial when each of inputs was pressed
    bool input_overflow = false;
    uint64_t display_serial = 0;    // frames brt_surface_write has written (ui_mutex)
    uint64_t input_frame = 0;       // display_serial of the input brt_poll_input returned last
    uint64_t inputs_lost = 0, overflows = 0;  // ui_mutex; see brt_lost
    uint64_t events_lost = 0;       // widget events dropped by report() (activated_mutex)
    /* Discard the unread surface inputs, counting them. Caller holds ui_mutex. */
    void drop_inputs() { inputs_lost += inputs.size(); inputs.clear(); input_frames.clear(); }
    bool surface = false;
    unsigned surface_flags = 0;
    uint64_t surface_epoch = 0;
    std::mutex activated_mutex;
    std::recursive_mutex ui_mutex;
    /* The document gate. The firmware's document content takes no locks, so the key thread holds
     * this for the whole of each key (key(), the outermost frame of every key, routing and panning
     * included), and the opening thread for each brt_doc_* call, which waits for it at most
     * DOC_WAIT and then fails with "document busy". It is never waited for without a bound: a key
     * handler may itself wait on the bus that only the opening thread dispatches. Lock order: the
     * gate before ui_mutex; the document's callbacks never take it. */
    std::recursive_mutex doc_gate;
    /* Six-key (Perkins) entry on a QWERTY keyboard: what the app asked for (brt_perkins) and what
     * the activity manager was last told (ui_mutex). */
    bool perkins_asked = false, perkins_on = false;
    /* The firmware's Bookmark (libBaseApp), built on first use: it holds only the BaseApp, through
     * which it shows its own messages; the bookmarks themselves are the class's, one list for the
     * process (opening thread, under the document gate). */
    alignas(8) unsigned char bookmark_object[16]{};
    bool bookmark_made = false;
    static constexpr std::chrono::milliseconds DOC_WAIT{250};
    pthread_t creator_thread = pthread_self();
    bool running = false, async = false, closing = false, focused = false, root_current = false;
    bool surface_current = false;   // the current container is a surface (the root in surface mode, or a Surface)
    unsigned native_depth = 0, focus_transition = 0;
    uint64_t focus_epoch = 0;
    uint64_t key_serial = 0;    // counts the keys the runtime's container hooks handle
    /* Text fields onDiscard left during the key root_key hands the firmware (keys_held), with what
     * was typed: keep_typed keeps it or puts the committed value back once the key is done. */
    struct Left { void *prompt; std::string typed; };
    std::vector<Left> left_fields;
    unsigned keys_held = 0;
    uint64_t focus_serial = 0;
    /* Baker's launch argument, parsed by the firmware, for the resume whose
     * focus_serial is argument_serial. Like native onFocusGetWithArgument it is
     * delivered once: it belongs to argument_epoch, the focus_epoch at the end
     * of that resume when one of the app's own screens is current (the root, or
     * a list, dialog or surface it pushed), or, if a firmware screen that is not
     * the app's was current then (argument_pending), the focus_epoch when the
     * app's screens are current again. Any later refocus (returning to the root
     * included) advances focus_epoch and reports no argument. resume_serial is
     * the serial of the innermost resume in progress, so an outer resume's older
     * arguments cannot replace a nested resume's. */
    Arguments arguments;
    uint64_t argument_serial = 0, argument_epoch = 0, resume_serial = 0;
    bool argument_pending = false;
    int display_fd = -1;
    /* Written whenever the app has something to take or the runtime has work that waited on a
     * firmware callback: an event or input queued, a callback finished. A poll waits on it, and
     * on the buses, until something happens. */
    int wake_fd = -1;
    /* sdbus::IConnection::PollData, as Connection::getEventLoopPollData returns it (by hidden
     * pointer; the same layout on both firmwares' libsdbus-c++ 1.2.0): the bus descriptor, its
     * poll events, and when sd-bus next needs a pass (absolute CLOCK_MONOTONIC microseconds,
     * UINT64_MAX for none). */
    struct PollData { int fd; short events; uint64_t timeout_usec; };
    void (*poll_data)(PollData*, const void*) = nullptr;
    uint64_t generation = 0;
    const uint32_t *translation_revision = nullptr;
    uint32_t pumped_revision = 0;    // the revision the last pump saw (see pump)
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
    bool (*original_focus_get)(void*) = nullptr;
    int (*command)(void*,const void*,const char*,char*,size_t) = bread_native_command;
    void (*combination_ctor)(void*,const void*) = nullptr;
    void (*combination_destroy)(void*) = nullptr;
    static BrtRuntime *instance;
    void check() { if (!pthread_equal(creator_thread, pthread_self())) throw std::runtime_error("runtime called from another thread"); }
    bool lease_current(uint64_t lease) const {
        /* The root or a pushed surface is current. */
        return !closing && focused && (root_current || surface_current) && !native_depth && !focus_transition && generation==lease;
    }
    /* Whether CONTAINER is one of the app's surfaces (the root in surface mode, or a Surface
     * container) and, if so, its flags. Caller holds ui_mutex. */
    bool surface_native(void *container, unsigned *flags = nullptr) {
        if (!container) return false;
        if (container == root.get()) { if (flags) *flags = surface_flags; return surface; }
        auto node = node_of_native(container);
        if (!node || node->kind != ContainerKind::Surface) return false;
        if (flags) *flags = node->surface_flags;
        return true;
    }
    void note_current(void *now) {   // caller holds ui_mutex
        current = now; root_current = now && now == root.get(); surface_current = surface_native(now); ++generation;
    }
    void finish_native(bool focus_call = false) {
        /* This trivial native getter still stays outside the SDK lock. */
        void *now = current_container ? current_container(app) : nullptr;
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        --native_depth;
        if (focus_call) --focus_transition;
        note_current(now);
        deliver_argument();
        if (!native_depth && !focus_transition) wake();   // the outermost callback: settled
    }
    void wake() noexcept {
        if (wake_fd < 0) return;
        uint64_t one = 1;
        ssize_t written = ::write(wake_fd, &one, sizeof one);
        (void)written;     // EAGAIN: it is already set
    }
    void take_wake() noexcept {
        uint64_t count;
        if (wake_fd >= 0) while (::read(wake_fd, &count, sizeof count) > 0) {}
    }
    /* What a poll waits on: the wake-up descriptor, the app's bus, the system bus (once a system
     * dialog opened it), and the time the runtime next has work due without being woken: a
     * message's timeout, retired objects to free, sd-bus's own timeout. -1: none. App-thread. */
    size_t wait_set(pollfd *fds, size_t cap, int *timeout_ms) {
        size_t n = 0;
        auto add = [&](int fd, short events) { if (fd >= 0 && n < cap) fds[n++] = {fd, events, 0}; };
        add(wake_fd, POLLIN);
        auto now = Clock::now();
        Clock::time_point due = Clock::time_point::max();
        if (poll_data && connection) {
            PollData data{-1, 0, UINT64_MAX};
            try { poll_data(&data, connection.get()); } catch (...) { data = {-1, 0, 0}; }   // a failing bus: look again soon
            add(data.fd, data.events);
            if (data.timeout_usec != UINT64_MAX) {
                auto at = Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::microseconds(data.timeout_usec)));
                due = std::min(due, at);
            }
        }
        add(system_bus.fd(), POLLIN);
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            /* Work held for a firmware callback or a focus change is woken by finish_native. */
            if (!native_depth && !focus_transition) {
                if (!pending.empty() || show) due = now;
                for (const auto &node : nodes)
                    if (node->kind == ContainerKind::Message && node->deadline != Clock::time_point{}) due = std::min(due, node->deadline);
                /* Freed only while one of the app's own screens is current (a change of focus
                 * wakes), and a second late, so those retired together are freed in one turn. */
                if (!retired.empty() && (!running || current_is_ours()))
                    due = std::min(due, retired.front().second + std::chrono::seconds(11));
            }
        }
        if (due == Clock::time_point::max()) *timeout_ms = -1;
        else if (due <= now) *timeout_ms = 0;
        else {
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(due - now + std::chrono::microseconds(999)).count();
            *timeout_ms = static_cast<int>(std::min<long long>(ms, INT32_MAX));
        }
        return n;
    }
    /* Wait up to MILLISECONDS (-1: until something happens) for the app's turn. App-thread. */
    void wait(int milliseconds) {
        if (!milliseconds) return;
        pollfd fds[3]; int due;
        size_t n = wait_set(fds, 3, &due);
        int timeout = milliseconds < 0 ? due : due < 0 ? milliseconds : std::min(due, milliseconds);
        if (::poll(fds, n, timeout) < 0 && errno != EINTR) throw std::runtime_error("poll failed");
    }
    /* One pass: the app's bus, queued updates, timeouts, system dialog answers. App-thread. */
    void pump() {
        for (unsigned i = 0; i < 64 && dispatch(connection.get()); ++i) {}
        drain();
        pump_system();
        /* A translation change the firmware handled meanwhile is a state change the app may have
         * opted into (bread_app_translation_revision): end the wait so it hears of it. */
        if (translation_revision) {
            uint32_t revision = __atomic_load_n(translation_revision, __ATOMIC_RELAXED);
            if (revision != pumped_revision) { pumped_revision = revision; wake(); }
        }
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        if (input_overflow) throw std::runtime_error("native input queue overflow; restart application");
    }
    /* The app's own screen is current: the root, or any container it made. Caller holds ui_mutex. */
    bool app_current() { return root_current || current_is_ours(); }
    /* A launch argument held while a firmware screen was current belongs to the focus in which
     * the app's own screens are current again, whichever of them it is. Caller holds ui_mutex. */
    void deliver_argument() {
        if (argument_pending && !closing && focused && argument_serial == focus_serial && app_current()) {
            argument_epoch = focus_epoch; argument_pending = false;
        }
    }
    bool surface_key(const void *event, unsigned flags) {
        if (!event) return false;
        uint64_t epoch;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing || !focused || focus_transition) return false;
            epoch = surface_epoch;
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
                /* BRT_EDIT_KEYS: any other EditPrompt binding (a word or paragraph move, a
                 * selection) outranks the list bindings below, and the key stays RAW. */
                const bool edit_owned=(flags & BRT_EDITING) && (flags & BRT_EDIT_KEYS) && *edit;
                struct Mapping { const char *context,*native; BrtCommand command; };
                const Mapping mapping[]={{"Container","PrevLine",BRT_COMMAND_PREVIOUS},
                    {"Container","NextLine",BRT_COMMAND_NEXT},{"Container","MoveFirst",BRT_COMMAND_FIRST},
                    {"Container","MoveLast",BRT_COMMAND_LAST},{"Prompt","PanLeft",BRT_COMMAND_PAN_LEFT},
                    {"Prompt","PanRight",BRT_COMMAND_PAN_RIGHT},{"BasicAction","Enter",BRT_COMMAND_SELECT}};
                for (const auto &m : mapping) {
                    if (input.kind!=BRT_INPUT_RAW || edit_owned) break;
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
        if (epoch != surface_epoch) ++inputs_lost;   // pressed before a focus, screen or surface change
        if (closing || !focused || focus_transition || epoch != surface_epoch) return false;
        /* Losing even one character can turn a terminal command into another
         * command. Latch the fault until this runtime is destroyed; consuming
         * subsequent keys also prevents native fallback from acting on them.
         * BRT_RECOVER_OVERFLOW instead empties the queue, counts it and starts
         * a new surface epoch, which the SDK reports as a state change. */
        if (input_overflow) { ++inputs_lost; return true; }
        /* The key, a recovered overflow (a state change) or a fatal one (the next poll fails) is
         * the app's to see now; inside a firmware callback, finish_native wakes it instead. */
        if (!native_depth && !focus_transition) wake();
        if (inputs.size() == 128) {
            drop_inputs(); ++inputs_lost;
            if (flags & BRT_RECOVER_OVERFLOW) { ++overflows; ++surface_epoch; ++generation; }
            else input_overflow = true;
            return true;
        }
        input.focus_epoch=focus_epoch;inputs.push_back(input);input_frames.push_back(display_serial); return true;
    }
    static void key(void *observer, const void *event) {
        auto self = instance; if (!self) return;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->closing) return;
            ++self->native_depth; ++self->generation;
        }
        /* In flight (native_depth) while it waits for the gate, so a close is deferred meanwhile. */
        try { std::lock_guard<std::recursive_mutex> gate(self->doc_gate); self->original_key(observer, event); }
        catch (...) { self->finish_native(); throw; }
        self->finish_native();
    }
    /* Every runtime Container's key handler (the root and created containers share root_table).
     * A surface (the root in surface mode, or a Surface container) takes its keys as inputs.
     * Otherwise keys go to the firmware, which closes a Container with a parent on Exit
     * (Container::close): that is reported as CLOSED. Exit left unhandled, in a Container without
     * a parent, is reported as EXIT for the app to decide. */
    static bool root_key(void *container, const void *event) {
        auto self = instance; if (!self) return false;
        bool use_surface; unsigned flags = 0; std::shared_ptr<Container> node;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->closing) return false;
            ++self->native_depth; ++self->generation;
            use_surface = self->surface_native(container, &flags);
            ++self->key_serial;
            node = self->node_of_native(container);
        }
        bool handled = false;
        try {
            if (use_surface) {
                handled = self->surface_key(event, flags);
                /* A pushed surface leaves what it does not take (Exit without BRT_CAN_BACK, system
                 * keys) to the firmware, which closes it to its parent on Exit (reported CLOSED).
                 * The root surface keeps those keys from its native list. */
                if (!handled && node && node->parent) {
                    handled = self->original_root_key(container, event);
                    self->after_native_key(node, container, handled, event);
                }
            } else {
                handled = node && self->app_key(node, event, false);
                if (!handled) try { handled = node && self->message_key(node, event); } catch (...) { handled = false; }
                if (!handled) {
                    void *editing = node ? self->editing_text(*node) : nullptr;
                    { std::lock_guard<std::recursive_mutex> lock(self->ui_mutex); ++self->keys_held; }
                    try { handled = self->original_root_key(container, event); }
                    catch (...) { self->keep_typed(node, editing); throw; }
                    self->keep_typed(node, editing);
                    if (node) self->after_native_key(node, container, handled, event);
                    if (!handled && node) handled = self->menu_key(node, event);
                    if (!handled && node) handled = self->app_key(node, event, true);
                    /* A can_back root keeps its own Exit (reported as BACK by after_native_key): mark
                     * it handled so the firmware does not close the app to the device menu. */
                    if (!handled && node && !node->parent && node->can_back && self->is_exit(event))
                        handled = true;
                }
            }
        }
        catch (...) { self->finish_native(); throw; }
        self->finish_native(); return handled;
    }
    /* A document's Container::moveNext / movePrevious (vtable words 16 / 17), which
     * DocumentReaderPrompt's paragraph moves (and so the paragraph keys and the Next / Previous
     * thumb keys) call. A plain DocumentReaderContainer leaves them as stubs; the firmware's book
     * reader overrides them to page through a book. Here the whole text is loaded, so move with
     * the editor's own EditPrompt::moveNextParagraph / movePreviousParagraph (which
     * DocumentReaderPrompt overrides to come here) and speak the paragraph reached where the
     * editor does not. On the key thread. */
    static bool document_next(void *container, bool) { return document_step(container, 1); }
    static bool document_previous(void *container, bool) { return document_step(container, -1); }
    static bool document_step(void *container, int direction) {
        auto self = instance; if (!self) return true;
        try {
            void *prompt = self->document_prompt(container);
            if (!prompt) return true;
            auto cursor = symbol<int(*)(void*)>(self->libraries[0], "_ZN10EditPrompt9getCursorEv");
            int before = cursor(prompt);
            symbol<bool(*)(void*)>(self->libraries[0], direction > 0
                ? "_ZN10EditPrompt17moveNextParagraphEv" : "_ZN10EditPrompt21movePreviousParagraphEv")(prompt);
            if (cursor(prompt) != before && !self->echoes_paragraphs()) self->speak_paragraph(prompt);
        } catch (...) {}
        return true;
    }
    /* A document's Container::onFocus (word 30): shown, or back from a child, it speaks the
     * paragraph at the cursor, as a list speaks its current row. */
    static void document_focus(void *container) {
        auto self = instance; if (!self) return;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            ++self->native_depth; ++self->generation; ++self->focus_epoch;
            self->drop_inputs(); ++self->surface_epoch;
        }
        try {
            self->original_document_focus(container);
            if (void *prompt = self->document_prompt(container)) self->speak_paragraph(prompt);
        }
        catch (...) { self->finish_native(); throw; }
        self->finish_native();
    }
    /* The document's DocumentReaderPrompt (an EditPrompt), or null while closing. */
    void *document_prompt(void *container) {
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing) return nullptr;
        }
        return symbol<void*(*)(void*)>(libraries[0], "_ZN9Container16getCurrentPromptEv")(container);
    }
    /* The editor speaks its own paragraph moves only on product type 1 (the APH Chameleon 20):
     * EditPrompt::moveNextParagraph checks Capabilities::hasType(1). */
    bool echoes_paragraphs() {
        return symbol<bool(*)(int)>(libraries[2], "_ZN12Capabilities7hasTypeE11ProductType")(1);
    }
    /* EditPrompt::performNavigationEcho(paragraph = 3, true): that speech, from the paragraph at
     * the cursor. */
    void speak_paragraph(void *prompt) {
        symbol<void(*)(void*,int,bool)>(libraries[0], "_ZN10EditPrompt21performNavigationEchoENS_18navigationEchoTypeEb")
            (prompt, 3, true);
    }
    /* The key handlers of documents (SpeakableDocument::onKey) and wait screens (Container::onKey,
     * vtable word 33): the firmware handles the key, and when it closes the container to its
     * parent (on Exit) that is reported as CLOSED. */
    static bool document_key(void *container, const void *event) {
        auto self = instance; return self && self->chain_key(container, event, self->original_document_key);
    }
    static bool wait_key(void *container, const void *event) {
        auto self = instance; return self && self->chain_key(container, event, self->original_wait_key);
    }
    bool chain_key(void *container, const void *event, bool (*original)(void*,const void*)) {
        std::shared_ptr<Container> node;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing) return false;
            ++native_depth; ++generation; ++key_serial;
            node = node_of_native(container);
        }
        bool handled = node && app_key(node, event, false);
        try {
            if (!handled) {
                handled = original(container, event);
                if (node) after_native_key(node, container, handled, event);
                if (!handled && node) handled = app_key(node, event, true);
            }
        }
        catch (...) { finish_native(); throw; }
        finish_native(); return handled;
    }
    /* A Doc's key handler (SpeakableDocument::onKey, vtable word 33), on the key thread. Keys the
     * app takes (brt_set_keys) go to it first. Exit and the context-menu key are the app's (see
     * doc_command); everything else is the firmware's: moves, selection, typing, find and replace,
     * routing and panning. Keys the firmware leaves go to the app with BRT_KEYS_UNHANDLED. Should
     * the firmware close the document to its parent anyway (Container::close), it is put back and
     * that is reported as Exit: the app alone closes a document. */
    static bool doc_key(void *container, const void *event) {
        auto self = instance; if (!self) return false;
        std::shared_ptr<Container> node;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->closing) return false;
            ++self->native_depth; ++self->generation; ++self->key_serial;
            node = self->node_of_native(container);
        }
        bool handled = false;
        try {
            handled = node && (self->app_key(node, event, false) || self->doc_command(node, event));
            if (!handled) {
                handled = self->original_doc_key(container, event);
                if (node) { self->doc_reopen(node, container); self->doc_moved(*node); }
                if (!handled && node) handled = self->app_key(node, event, true);
            }
        }
        catch (...) { self->finish_native(); throw; }
        self->finish_native(); return handled;
    }
    /* Exit and the context-menu key in a Doc, before the firmware sees them. While the user edits,
     * a key that the editing keymap (EditPrompt or MultilineEditPrompt) binds is the editor's,
     * since an editing key can share its combination with Container's Exit (Dot 7 is BackSpace
     * there); the editor's own Exit then reaches the exit function (doc_exited) through
     * MultilineEditPrompt::performExit and Document::onDiscard. Otherwise Container's Exit would
     * close the document (Container::close), so it is reported as EXIT here and goes no further.
     * The context-menu key (as menu_key resolves it) is MENU, row 0, with the cursor as value. */
    bool doc_command(const std::shared_ptr<Container> &node, const void *event) noexcept {
        try {
            if (!event) return false;
            std::array<uint32_t,5> raw{}; std::memcpy(raw.data(), event, 20);
            if ((raw[0] != 1 && raw[0] != 2) || (raw[1] != 1 && raw[1] != 255)) return false;
            void *prompt; unsigned flags, filter;
            {
                std::lock_guard<std::recursive_mutex> lock(ui_mutex);
                if (closing || !(prompt = node->doc_prompt)) return false;
                flags = node->doc_flags; filter = node->doc_filter;
            }
            if (raw[0] == 1) {
                /* The app's key filter (brt_doc_filter): a typed cell with any of its dots is the
                 * app's, as KEY with the cell, and is not typed. Only reported here: the app
                 * decides on its own thread (it may insert the cell itself). */
                uint32_t typed = raw[3] & ~0x10000u;
                if (typed >= 0x2800 && typed <= 0x28ff && (typed & filter & 0xff)) {
                    report({BRT_EVENT_KEY, node->id, 0, static_cast<int32_t>(typed)});
                    return true;
                }
                return false;
            }
            bool editing = static_cast<unsigned char*>(prompt)[profile->edit_mode];
            for (const char *context : {"MultilineEditPrompt", "EditPrompt"}) {
                char name[96]{};
                int bound = resolve(event, context, name, sizeof name);
                /* The keymap's ReadingMode (Document::toggleReadMode) would let the user edit a
                 * read-only document: held. */
                if (bound > 0 && (flags & BRT_DOC_READ_ONLY) && !std::strcmp(name, "ReadingMode")) return true;
                if (editing && bound != 0) return false;   // bound, or unknown: the editor's
            }
            if (is_exit(event)) { doc_exited(node); return true; }
            char name[96]{};
            if (resolve(event, "BaseBookshelf", name, sizeof name) < 0 ||
                (std::strcmp(name, "ContextualMenu") && std::strcmp(name, "ContextMenu"))) return false;
            int32_t cursor = doc_cursor(node->native.get());
            report({BRT_EVENT_MENU, node->id, 0, cursor});
            return true;
        } catch (...) { return false; }
    }
    /* Document::getCursorPos, a code point index, saturated for an event's value. */
    int32_t doc_cursor(void *doc) {
        int at = symbol<int(*)(void*)>(libraries[0], "_ZN8Document12getCursorPosEv")(doc);
        return at < 0 ? 0 : at;
    }
    /* Exit in a Doc, from doc_command or from the firmware's exit function (Document::onDiscard
     * calls it instead of closing): reported as EXIT once per key. Key thread; never throws. */
    void doc_exited(const std::shared_ptr<Container> &node) noexcept {
        try {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing || node->exit_key == key_serial) return;
            node->exit_key = key_serial;
            report({BRT_EVENT_EXIT, node->id, 0, 0});
        } catch (...) {}
    }
    /* After the firmware's key handler: if it closed the document to its parent, show the
     * document again and report the Exit. */
    void doc_reopen(const std::shared_ptr<Container> &node, void *container) noexcept {
        try {
            void *now = current_container ? current_container(app) : nullptr;
            {
                std::lock_guard<std::recursive_mutex> lock(ui_mutex);
                if (closing || !node->parent || now != node->parent->native.get() || now == container) return;
            }
            doc_exited(node);
            set_current(*node);
        } catch (...) {}
    }
    /* A Doc's Container::onFocus (word 30): shown, uncovered or refocused, it puts its editor back
     * into edit mode (enable_editor), as the stock editors keep it. */
    static void doc_focus(void *container) {
        auto self = instance; if (!self) return;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            ++self->native_depth; ++self->generation; ++self->focus_epoch;
            self->drop_inputs(); ++self->surface_epoch;
        }
        try { self->original_doc_focus(container); self->enable_editor(container); }
        catch (...) { self->finish_native(); throw; }
        self->finish_native();
    }
    /* The editor's MultilineEditPrompt::handleKeyCombination (vtable word 17), which receives the
     * key as a KeyCombinationEvent (what getCommand resolves). The editor is a full-screen text
     * editor that swallows every key and has no key of its own that leaves. Exit (Space+E), which
     * the firmware editor ignores, is therefore taken here to finish. The text is read and the
     * container is closed to its parent (CLOSED), as a document reader's Exit does. Other keys go
     * to the firmware editor. On the key thread. */
    static bool editor_key(void *prompt, const void *combo) {
        auto self = instance; if (!self) return false;
        std::shared_ptr<Container> node;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->closing) return self->original_editor_key(prompt, combo);
            for (const auto &candidate : self->nodes)
                if (candidate->kind == ContainerKind::Editor && candidate->editor == prompt) { node = candidate; break; }
        }
        if (node) {
            char name[96]{};
            if (self->command && self->command(self->app, combo, "Container", name, sizeof name) >= 0 && !std::strcmp(name, "Exit")) {
                try {
                    std::string value = self->editor_value(prompt);
                    { std::lock_guard<std::recursive_mutex> lock(self->ui_mutex); node->answer = value; node->closed_key = self->key_serial; }
                    self->close_to_parent(node, {BRT_EVENT_CLOSED, node->id, 0, BRT_CLOSED_BY_USER});
                } catch (...) {}
                return true;
            }
        }
        return self->original_editor_key(prompt, combo);
    }
    /* MultilineEditPrompt inherits EditPrompt::getValue (its primary base). */
    std::string editor_value(void *prompt) {
        return symbol<std::string(*)(void*)>(libraries[0], "_ZN10EditPrompt8getValueB5cxx11Ev")(prompt);
    }
    void after_native_key(const std::shared_ptr<Container> &node, void *container, bool handled, const void *event) noexcept {
        try {
            void *now = current_container ? current_container(app) : nullptr;
            {   /* closed by the runtime during this key (an answer): already reported */
                std::lock_guard<std::recursive_mutex> lock(ui_mutex);
                if (node->closed_key == key_serial) return;
            }
            if (handled && node->parent && now == node->parent->native.get() && now != container) {
                if (node->kind == ContainerKind::Form) form_cancelled(node);
                else report({BRT_EVENT_CLOSED, node->id, 0, BRT_CLOSED_BY_USER});
            } else if (!handled && !node->parent && is_exit(event)) {
                /* Always the app's to handle (SDK maps EXIT -> BREAD_EVENT_BACK). A can_back root
                 * then keeps the app open (root_key marks it handled); otherwise the app closes. */
                report({BRT_EVENT_EXIT, node->id, 0, 0});
            }
        } catch (...) {}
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
            self->drop_inputs(); ++self->surface_epoch;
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
            /* With a firmware screen current that is not the app's, the app sees this focus only
             * when that screen returns to one of the app's; deliver the argument then. */
            if (self->app_current()) self->argument_epoch = self->focus_epoch;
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
            self->drop_inputs(); ++self->surface_epoch;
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
            self->drop_inputs(); ++self->surface_epoch;
        }
        self->restore_uncommitted(container);
        try {self->original_root_focus(container); self->enable_editor(container);}
        catch (...) {self->finish_native();throw;}
        self->finish_native();
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        self->deliver_argument();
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
    /* An editor container or a Doc, when it gets focus, puts its MultilineEditPrompt into edit mode
     * (the firmware's own editors do this on open), so it is ready to type into; it stays editing
     * until closed. Idempotent: skipped when already editing. A text field brt_edit_field named
     * while its container was not showing starts editing the same way. */
    void enable_editor(void *container) {
        void *prompt = nullptr;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing) return;
            auto node = node_of_native(container);
            if (node && node->edit_on_focus) {      // brt_edit_field while it was not showing
                prompt = node->edit_on_focus; node->edit_on_focus = nullptr;
                if (static_cast<unsigned char*>(prompt)[profile->edit_mode]) return;
            } else {
                if (!node) return;
                prompt = node->kind == ContainerKind::Editor ? node->editor : node->kind == ContainerKind::Doc ? node->doc_prompt : nullptr;
                if (!prompt || static_cast<unsigned char*>(prompt)[profile->edit_mode]) return;   // already editing
            }
        }
        symbol<void(*)(void*)>(libraries[0], "_ZN10EditPrompt14enableEditModeEv")(prompt);
    }
    /* 3.1's EditPrompt::onContainerFocusLost leaves edit mode without committing (e.g. when a
     * firmware message or another app takes the node mid-edit), leaving typed text displayed
     * that was never committed. When a node regains focus, put the committed value back into
     * any of its fields that is not editing but shows something else. */
    void restore_uncommitted(void *container) noexcept {
        std::vector<std::pair<void*,std::string>> fields;
        try {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing) return;
            auto node = node_of_native(container);
            if (!node) return;
            for (const auto &text : node->texts) fields.emplace_back(text.prompt, text.value);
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
        /* Slots 0/1 (words 2/3): IEditPromptValidator::onValidate(EditPrompt*, wstring) and
         * onDiscard(EditPrompt*). An EditPrompt built with the plain constructor uses its parent
         * Container as validator: Enter while editing calls onValidate with the value, Exit while
         * editing calls onDiscard; the stock bodies leave edit mode. */
        original_validate = reinterpret_cast<void(*)(void*,void*,const std::wstring*)>(root_table[2]);
        original_discard = reinterpret_cast<void(*)(void*,void*)>(root_table[3]);
        if (!original_key || !original_resume || !original_pause || !original_root_key || !original_root_focus ||
            !original_validate || !original_discard || !original_focus_get)
            throw std::runtime_error("native observer/root callback absent");
        key_table[4] = reinterpret_cast<void*>(key);
        focus_table[4] = reinterpret_cast<void*>(resume); focus_table[5] = reinterpret_cast<void*>(pause);
        root_table[33] = reinterpret_cast<void*>(root_key);
        root_table[30] = reinterpret_cast<void*>(root_focus);
        root_table[2] = reinterpret_cast<void*>(root_validate);
        root_table[3] = reinterpret_cast<void*>(root_discard);
        primary_table[profile->focus_args_slot + 2] = reinterpret_cast<void*>(focus_arguments);
        *key_vptr = key_table.data() + 2; *focus_vptr = focus_table.data() + 2;
        *root_vptr = root_table.data() + 2; *app_vptr = primary_table.data() + 2;
    }
    Container &root_node() { return *nodes.front(); }
    std::shared_ptr<Container> node_of_native(void *container) {   // caller holds ui_mutex
        for (const auto &node : nodes) if (node->native.get() == container) return node;
        return nullptr;
    }
    std::shared_ptr<Container> node_by_serial(uint64_t serial) {
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        for (const auto &node : nodes) if (node->serial == serial) return node;
        return nullptr;
    }
    bool current_is_ours() {   // caller holds ui_mutex
        for (const auto &node : nodes) if (node->native.get() == current) return true;
        return false;
    }
    /* Queue EVENT for brt_poll_event. A cursor move (a row's FOCUSED, a document's CURSOR) replaces
     * the one of its kind still queued for the same container. Past 256 queued, the oldest
     * superseded cursor move, else the oldest key, else this event if it is a key, is dropped (and
     * counted and logged); anything else is kept, up to a hard 4096. */
    static bool moves(const BrtEvent &event) { return event.kind == BRT_EVENT_FOCUSED || event.kind == BRT_EVENT_CURSOR; }
    void report(const BrtEvent &event) {
        /* Reported inside a firmware callback, the app is woken when the callback finishes
         * (finish_native): until then the firmware refuses its speech and sounds. */
        bool in_callback;
        { std::lock_guard<std::recursive_mutex> lock(ui_mutex); in_callback = native_depth || focus_transition; }
        std::lock_guard<std::mutex> lock(activated_mutex);
        if (moves(event) && !events.empty() && events.back().kind == event.kind &&
            events.back().container == event.container) { events.back() = event; return; }
        if (events.size() >= 256) {
            auto stale = [&](std::vector<BrtEvent>::iterator at) {
                if (!moves(*at)) return false;
                if (event.kind == at->kind && event.container == at->container) return true;
                return std::any_of(at + 1, events.end(), [&](const BrtEvent &later) {
                    return later.kind == at->kind && later.container == at->container; });
            };
            auto old = events.end();
            for (auto at = events.begin(); at != events.end() && old == events.end(); ++at) if (stale(at)) old = at;
            if (old == events.end())
                old = std::find_if(events.begin(), events.end(), [](const BrtEvent &e) { return e.kind == BRT_EVENT_KEY; });
            bool drop = old != events.end() || event.kind == BRT_EVENT_KEY || events.size() >= 4096;
            if (drop) ++events_lost;
            if (drop && !events_dropped++)
                std::fputs("native host: event queue full; dropping cursor moves and keys\n", stderr);
            if (old != events.end()) events.erase(old);
            else if (drop) return;
        }
        events.push_back(event);
        if (!in_callback) wake();
    }
    /* An action row (any container). On a list or a form it is reported (a form stays open, so its
     * fields keep what the user set); choosing a row of an askChoice dialog answers and closes it;
     * Enter on a message dismisses it like any other key. */
    static bool activate(void *prompt) noexcept {
        auto self = instance;
        if (!self) return false;
        std::shared_ptr<Container> node; uint32_t id = 0; size_t index = 0;
        {
            std::lock_guard<std::recursive_mutex> ui_lock(self->ui_mutex);
            if (self->closing) return false;
            for (const auto &candidate : self->nodes) {
                for (size_t i = 0; i < candidate->actions.size(); ++i)
                    if (candidate->actions[i].prompt == prompt) { node = candidate; id = candidate->actions[i].id; index = i; break; }
                if (node) break;
            }
            if (!node) return false;
            if (node->kind == ContainerKind::List || node->kind == ContainerKind::Form) {
                try { self->report({BRT_EVENT_ACTIVATED, node->id, id, 0}); return true; }
                catch (...) { return false; }
            }
        }
        try {
            BrtEvent event = node->kind == ContainerKind::AskChoice
                ? BrtEvent{BRT_EVENT_ANSWERED, node->id, id, static_cast<int32_t>(index)}
                : BrtEvent{BRT_EVENT_CLOSED, node->id, 0, BRT_CLOSED_BY_USER};
            self->close_to_parent(node, event);
        } catch (...) {}
        return true;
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
        {
            std::lock_guard<std::recursive_mutex> ui_lock(self->ui_mutex);
            if (self->closing) return false;
            const Container *owner = nullptr; uint32_t id = 0;
            for (const auto &node : self->nodes) {
                for (const auto &toggle : node->toggles) if (toggle.prompt == prompt) { owner = node.get(); id = toggle.id; break; }
                if (owner) break;
            }
            if (!owner) return false;
            auto state = static_cast<unsigned char*>(prompt) + self->profile->toggle_value;
            *state = *state ? 0 : 1;
            try { self->report({BRT_EVENT_ACTIVATED, owner->id, id, 0}); } catch (...) { return false; }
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
    /* Enter on a text field in edit mode (key thread): record the committed value, report the row,
     * then run the stock body, which leaves edit mode. The value argument is by-value in the
     * signature, so it arrives as a pointer to the caller's copy, which the caller destroys. */
    static void root_validate(void *container, void *prompt, const std::wstring *value) noexcept {
        auto self = instance;
        if (self) self->validate(container, prompt, value, self->original_validate);
    }
    /* FormDialog::onValidate: Container's, then on to the next field (or confirming the form). */
    static void form_validate(void *container, void *prompt, const std::wstring *value) noexcept {
        auto self = instance;
        if (self) self->validate(container, prompt, value, self->original_form_validate);
    }
    void validate(void *container, void *prompt, const std::wstring *value,
                  void (*original)(void*,void*,const std::wstring*)) noexcept {
        auto self = this;
        bool counted = false;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            bool done = self->closing;
            /* Updates the app makes on hearing the commit wait until the stock body has left
             * edit mode (and a form moved on), as for a key. */
            if (!done) { ++native_depth; ++generation; counted = true; }
            for (const auto &node : self->nodes) {
                if (done) break;
                for (auto &text : node->texts) if (text.prompt == prompt) {
                    try { if (value) text.value = utf8(*value); self->report({BRT_EVENT_ACTIVATED, node->id, text.id, 0}); }
                    catch (...) {}
                    done = true; break;
                }
            }
        }
        try { original(container, prompt, value); } catch (...) {}
        if (counted) finish_native();
    }
    /* Exit while editing cancels: after the stock body leaves edit mode, put back the last
     * committed value, so the display and brt_text_value agree. Not reported. The firmware also
     * leaves editing this way when the cursor moves off the field; during a key root_key hands the
     * firmware, which of the two it was is known only after the key, so keep_typed decides. */
    static void root_discard(void *container, void *prompt) noexcept {
        auto self = instance;
        if (!self) return;
        std::string typed; bool held = false;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            held = self->keys_held && self->text_of(prompt);
        }
        if (held) try { typed = self->editor_value(prompt); } catch (...) { held = false; }
        try { self->original_discard(container, prompt); } catch (...) {}
        std::string value; bool found = false;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (self->closing) return;
            if (held) try { self->left_fields.push_back({prompt, std::move(typed)}); return; } catch (...) {}
            if (auto text = self->text_of(prompt)) { found = true; value = text->value; }
        }
        if (!found) return;
        try { self->text_set_value(prompt, value); self->refresh(prompt); } catch (...) {}
    }
    /* The runtime's text field whose prompt is PROMPT, or null. Under ui_mutex. */
    Text *text_of(const void *prompt) {
        for (const auto &node : nodes) for (auto &text : node->texts) if (text.prompt == prompt) return &text;
        return nullptr;
    }
    /* NODE's text field being edited, or null. */
    void *editing_text(const Container &node) {
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        for (const auto &text : node.texts) if (static_cast<unsigned char*>(text.prompt)[profile->edit_mode]) return text.prompt;
        return nullptr;
    }
    /* After a key root_key handed the firmware. A field that stopped editing with the cursor moved
     * off it (onDiscard or not) keeps what was typed as its value, as a form does; one still under
     * the cursor was cancelled (Exit), and the committed value goes back. Not reported: the field
     * was not confirmed. EDITING is NODE's field that was being edited before the key. */
    void keep_typed(const std::shared_ptr<Container> &node, void *editing) noexcept {
        std::vector<Left> left;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            --keys_held; left.swap(left_fields);
            if (closing) return;
        }
        void *focus = nullptr; bool known = false;
        if (node) try { focus = focused_prompt(*node); known = true; } catch (...) {}
        auto moved_off = [&](void *prompt) {   /* one of NODE's fields, the cursor elsewhere */
            if (!known || prompt == focus) return false;
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            return std::any_of(node->texts.begin(), node->texts.end(), [&](const Text &t) { return t.prompt == prompt; }) &&
                   !static_cast<unsigned char*>(prompt)[profile->edit_mode];
        };
        for (auto &l : left) {
            std::string value; bool keep = moved_off(l.prompt), found = false;
            {
                std::lock_guard<std::recursive_mutex> lock(ui_mutex);
                if (auto text = text_of(l.prompt)) { found = true; if (keep) text->value = l.typed; else value = text->value; }
            }
            if (found && !keep) try { text_set_value(l.prompt, value); refresh(l.prompt); } catch (...) {}
            if (l.prompt == editing) editing = nullptr;
        }
        /* Left without onDiscard: what it shows is what was typed. */
        if (editing && moved_off(editing)) try {
            std::string typed = editor_value(editing);
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (auto text = text_of(editing)) text->value = typed;
        } catch (...) {}
    }
    /* A choice's value-changed std::function (key thread, from MultipleValuePrompt::onChangeValue
     * after it stored the new selection). The std::any is the one given to addValue: the index. */
    void choice_changed(const std::weak_ptr<Container> &owner, uint32_t id, const std::any &value) noexcept {
        auto index = std::any_cast<int>(&value);
        if (!index || *index < 0) return;
        auto node = owner.lock();
        if (!node) return;
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        if (closing) return;
        for (auto &choice : node->choices) if (choice.id == id) {
            choice.index = static_cast<size_t>(*index);
            try { report({BRT_EVENT_ACTIVATED, node->id, id, 0}); } catch (...) {}
            return;
        }
    }
    /* A standalone progress row's LoadingPrompt animates on a std::thread it starts when focused
     * (LoadingPrompt::onFocus). It has no destructor that joins the thread (the wait screen's
     * PleaseWaitContainer stops it in its own destructor instead), so the runtime must call
     * stopAnimation (which joins the thread) before the prompt or its Container is destroyed.
     * Otherwise the still-joinable std::thread calls std::terminate at teardown. The call must run
     * while the Container is still alive, because the animation reaches the display through it.
     * stopAnimation guards on the prompt's own "animating" flag, so it is safe on a row that never
     * got focus. */
    void stop_progress(void *loading) {
        symbol<void(*)(void*)>(libraries[0], "_ZN13LoadingPrompt13stopAnimationEv")(loading);
    }
    void retire_widgets(Container &node) {   // caller holds ui_mutex
        auto now = Clock::now();
        for (auto &action : node.actions) retired.emplace_back(std::move(action.ref), now);
        for (auto &toggle : node.toggles) retired.emplace_back(std::move(toggle.ref), now);
        for (auto &text : node.texts) retired.emplace_back(std::move(text.ref), now);
        for (auto &choice : node.choices) retired.emplace_back(std::move(choice.ref), now);
        for (auto &status : node.statuses) retired.emplace_back(std::move(status.ref), now);
        for (auto &pr : node.progresses) { stop_progress(pr.prompt); retired.emplace_back(std::move(pr.ref), now); }
        node.actions.clear(); node.toggles.clear(); node.texts.clear(); node.choices.clear(); node.statuses.clear();
        node.progresses.clear();
        for (void *prompt : node.order) if (prompt == last_focus) last_focus = nullptr;
        node.order.clear();
    }
    /* Prompt::onFocus, for every row the runtime makes (vtable word 12): the firmware calls it on
     * the row it displays as focused (moves, first-letter navigation, a container becoming
     * current). The class's own onFocus runs first; the row is then reported as FOCUSED, once per
     * change of focused row. */
    static void prompt_focus(void *prompt) {
        auto self = instance;
        if (!self) return;
        void **vptr = *static_cast<void***>(prompt);
        void (*original)(void*) = vptr == self->action_table.data() + 2 ? self->action_focus
            : vptr == self->toggle_table.data() + 2 ? self->toggle_focus
            : vptr == self->edit_table.data() + 2 ? self->edit_focus
            : vptr == self->choice_table.data() + 2 ? self->choice_focus
            : vptr == self->status_table.data() + 2 ? self->status_focus
            : vptr == self->diff_table.data() + 2 ? self->diff_focus : nullptr;
        for (const auto &c : self->text_classes) if (vptr == c->table.data() + c->offset) original = c->focus;
        if (original) original(prompt);
        self->report_focus(prompt);
    }
    /* The id of the row (an action row or a widget) whose prompt is PROMPT. Under ui_mutex. */
    static bool row_of(const Container &node, const void *prompt, uint32_t &id) {
        for (const auto &a : node.actions) if (a.prompt == prompt) { id = a.id; return true; }
        for (const auto &t : node.toggles) if (t.prompt == prompt) { id = t.id; return true; }
        for (const auto &t : node.texts) if (t.prompt == prompt) { id = t.id; return true; }
        for (const auto &c : node.choices) if (c.prompt == prompt) { id = c.id; return true; }
        for (const auto &t : node.statuses) if (t.prompt == prompt) { id = t.id; return true; }
        for (const auto &pr : node.progresses) if (pr.prompt == prompt) { id = pr.id; return true; }
        return false;
    }
    /* The device's context-menu key, which neither the list nor its row handled, on the key thread.
     * The firmware's own apps bind it in their own keymap contexts; the toolkit's keymap binds it
     * for every model in its BaseBookshelf context ("ContextualMenu": Space+M on braille keyboards,
     * Space+H on the NLS eReader, where Space+M is the main menu, and Ctrl+M on the Mantis), so
     * that is where it is looked up. Reported as MENU with the focused row, for the app to answer
     * with a menu of its own; not while a text field is being edited. */
    bool menu_key(const std::shared_ptr<Container> &node, const void *event) noexcept {
        try {
            if ((node->kind != ContainerKind::List && node->kind != ContainerKind::Form) || !event) return false;
            std::array<uint32_t,5> raw{}; std::memcpy(raw.data(), event, 20);
            if (raw[0] != 2 || (raw[1] != 1 && raw[1] != 255)) return false;
            char name[96]{};
            if (resolve(event, "BaseBookshelf", name, sizeof name) < 0 ||
                (std::strcmp(name, "ContextualMenu") && std::strcmp(name, "ContextMenu"))) return false;
            void *focus = focused_prompt(*node);
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (const auto &text : node->texts)
                if (text.prompt == focus && static_cast<unsigned char*>(focus)[profile->edit_mode]) return false;
            uint32_t id = 0; int32_t index = -1;
            if (focus && row_of(*node, focus, id)) {
                auto at = std::find(node->order.begin(), node->order.end(), focus);
                index = static_cast<int32_t>(at - node->order.begin());
            }
            report({BRT_EVENT_MENU, node->id, id, index});
            return true;
        } catch (...) { return false; }
    }
    /* A key the app takes (brt_set_keys), on the key thread: a key press (a typed character or a
     * combination) whose code NODE lists, before the firmware sees it (UNHANDLED false); or, with
     * BRT_KEYS_UNHANDLED, one that nothing in the firmware handled (UNHANDLED true): not the
     * container's own keys, not Exit, and not bound in the firmware's global contexts, which act
     * on keys the container leaves (Enter+T shows the time, Space+M opens the main menu). Reported
     * as KEY with the focused row; not while a text field is being edited, whose keys are typing. */
    bool app_key(const std::shared_ptr<Container> &node, const void *event, bool unhandled) noexcept {
        try {
            if (!event) return false;
            std::array<uint32_t,5> raw{}; std::memcpy(raw.data(), event, 20);
            if ((raw[0] != 1 && raw[0] != 2) || (raw[1] != 1 && raw[1] != 255)) return false;
            uint32_t code = raw[3];
            {
                std::lock_guard<std::recursive_mutex> lock(ui_mutex);
                if (closing) return false;
                if (unhandled ? !(node->key_flags & BRT_KEYS_UNHANDLED)
                              : std::find(node->keys.begin(), node->keys.end(), code) == node->keys.end()) return false;
            }
            if (unhandled) {    // keymap lookups are vendor calls: outside ui_mutex
                char name[96]{};
                if (raw[0] == 2 && is_exit(event)) return false;
                for (const char *context : {"PlatformBaseApp", "BaseApp", "baker"})
                    if (resolve(event, context, name, sizeof name) != 0) return false;   // bound, or unknown: theirs
            }
            void *focus = node->kind == ContainerKind::List || node->kind == ContainerKind::Form ? focused_prompt(*node) : nullptr;
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (const auto &text : node->texts)
                if (text.prompt == focus && static_cast<unsigned char*>(focus)[profile->edit_mode]) return false;
            uint32_t id = 0;
            if (focus) row_of(*node, focus, id);
            report({BRT_EVENT_KEY, node->id, id, static_cast<int32_t>(code)});
            return true;
        } catch (...) { return false; }
    }
    void report_focus(void *prompt) noexcept {
        try {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing || prompt == last_focus) return;
            for (const auto &node : nodes) {
                auto at = std::find(node->order.begin(), node->order.end(), prompt);
                if (at == node->order.end()) continue;
                uint32_t id = 0;
                if (!row_of(*node, prompt, id)) return;
                last_focus = prompt;
                report({BRT_EVENT_FOCUSED, node->id, id, static_cast<int32_t>(at - node->order.begin())});
                return;
            }
        } catch (...) {}
    }
    /* Copy a widget class's live vtable (WORDS from the start of _ZTV) into TABLE and route its
     * onFocus through prompt_focus, keeping the class's own as ORIGINAL. */
    template <size_t N> void copy_table(std::array<void*,N> &table, const char *name, int words, void (*&original)(void*)) {
        if (!words || static_cast<size_t>(words) > N) throw std::runtime_error("widget vtable unavailable for this firmware profile");
        if (table[2]) return;
        auto source = symbol<void**>(libraries[0], name);
        std::copy(source, source + words, table.begin());
        original = reinterpret_cast<void(*)(void*)>(table[12]);
        table[12] = reinterpret_cast<void*>(prompt_focus);
    }
    /* Make NODE BaseApp's current Container. setCurrentContainer(c, display, arg) closes the old
     * one, calls c's onFocus, and draws c only if display is set, so a node switched while the app
     * is in the background is not drawn over the foreground app (resume draws it). */
    void set_current(Container &node) {
        bool show;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (!running || closing) return;
            show = focused && !focus_transition;
        }
        symbol<void(*)(void*,void*,bool,bool)>(libraries[0], "_ZN7BaseApp19setCurrentContainerEP9Containerbb")
            (app, node.native.get(), show, true);
        void *now = current_container ? current_container(app) : nullptr;
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        note_current(now);
        deliver_argument();
    }
    /* What Container::close() does: make the parent current (the container stays, for the app to
     * show again or destroy), and report EVENT. The firmware does this itself on Exit in a
     * Container with a parent; the runtime does it when a dialog is answered, dismissed or times
     * out. Runs on the key thread or the opening thread, without ui_mutex. */
    void close_to_parent(const std::shared_ptr<Container> &node, const BrtEvent &event) {
        std::shared_ptr<Container> parent; bool showing;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing || std::find(nodes.begin(), nodes.end(), node) == nodes.end()) return;
            node->deadline = Clock::time_point{};
            parent = node->parent;
            showing = current == node->native.get();
            node->closed_key = key_serial;
            report(event);
        }
        if (parent && showing) set_current(*parent);
    }
    /* Remove a container (not the root): its Container and prompts stay alive for the grace
     * period. The projection was already withdrawn when it was requested. If it is showing,
     * another container must have been shown since: that switch happens first (rather than at the
     * next poll). A pending show of this container is dropped. */
    void destroy_node(const std::shared_ptr<Container> &node) {
        std::shared_ptr<Container> next;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            auto it = std::find(nodes.begin(), nodes.end(), node);
            if (closing || it == nodes.end() || it == nodes.begin()) return;
            if (show == node->serial) show = 0;
            if (current == node->native.get()) {
                for (const auto &candidate : nodes) if (candidate->serial == show) next = candidate;
                if (!next) throw std::runtime_error("container is showing; show another first");
                show = 0;
            }
        }
        if (next) { set_current(*next); shown(*next); }
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        auto it = std::find(nodes.begin(), nodes.end(), node);
        if (it == nodes.end()) return;
        nodes.erase(it);
        retire_widgets(*node);
        retired.emplace_back(node->native, Clock::now());
        node->parent.reset();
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
    void *make_hwlabel(const char *text, bool words = false) {
        void *p = ::operator new(48);
        std::memset(p, 0, 48);
        std::vector<std::tuple<std::string,int,unsigned>> segments;
        std::string all(text ? text : "");
        if (!words) segments.emplace_back(all, 0, 0u);
        else    /* one segment per word: the firmware joins segments with a space */
            for (size_t at = all.find_first_not_of(' '); at != std::string::npos; at = all.find_first_not_of(' ', at)) {
                size_t end = all.find(' ', at);
                if (end == std::string::npos) end = all.size();
                segments.emplace_back(all.substr(at, end - at), 0, 0u);
                at = end;
            }
        if (segments.empty()) segments.emplace_back(std::string(), 0, 0u);
        symbol<void*(*)(void*,const void*)>(libraries[0],
            "_ZN7HWLabelC1ERKSt6vectorIN5sdbus6StructIJNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEijEEESaIS9_EE")(p, &segments);
        return p;
    }
    /* Clone the live, relocated ToggleValuePrompt vtable and override its activatePrompt slot
     * (profile->activate_slot) with toggle_activate, as brt_open does for action rows with
     * BasicAction's vtable (action_table).
     * Keep the class's own destructor slots so dispose(_,2) runs its real sized delete. Built once,
     * lazily, so apps that use no toggles never require the symbol. */
    void ensure_toggle() {
        if (toggle_ready) return;
        if (!profile->toggle_bytes) throw std::runtime_error("toggle widget unavailable for this firmware profile");
        auto table = symbol<void**>(libraries[0], "_ZTV17ToggleValuePrompt");
        std::copy(table, table + profile->toggle_words, toggle_table.begin());
        toggle_table[profile->activate_slot] = reinterpret_cast<void*>(toggle_activate);
        toggle_focus = reinterpret_cast<void(*)(void*)>(toggle_table[12]);
        toggle_table[12] = reinterpret_cast<void*>(prompt_focus);
        toggle_content = symbol<void(*)(void*)>(libraries[0], "_ZN17ToggleValuePrompt11initContentEv");
        toggle_audio_timer = symbol<void(*)(void*)>(libraries[0], "_ZN6Prompt26resetAudioRefreshRateTimerEv");
        toggle_refresh = symbol<void(*)(void*)>(libraries[0], "_ZN6Prompt14refreshDisplayEv");
        toggle_ready = true;
    }
    bool visible(const Container &node) {
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        return running && focused && !closing && current == node.native.get();
    }
    /* Prompt::refreshDisplay() == refreshDisplay(true); it draws only if the prompt hasFocus(). */
    void refresh(void *prompt) {
        symbol<void(*)(void*)>(libraries[0], "_ZN6Prompt14refreshDisplayEv")(prompt);
    }
    /* addPrompt. A node that is showing with no rows yet shows its new first row, unless the
     * caller draws the node itself afterwards (a row rebuild), which would say it twice. RECORD
     * adds the prompt to the node's own list (under ui_mutex, with the display order) before
     * anything can draw it, because a row drawn as focused must already be known to report_focus. */
    void add_prompt(Container &node, const Shared &prompt, const std::function<void()> &record,
                    bool show_first = true, size_t index = SIZE_MAX) {
        bool first = show_first && row_count(node) == 0;
        /* A widget added to a form goes before its confirm and cancel rows, so a cursor on one of
         * them stays there. (Before its first widget, index 0 is where the form opens.) */
        Spot spot;
        if (node.kind == ContainerKind::Form && row_count(node) > 0) spot = cursor_spot(node);
        spot.focus = nullptr;
        if (node.kind == ContainerKind::Form && index >= row_count(node))    /* before its confirm and cancel rows */
            symbol<Shared(*)(void*,Shared)>(libraries[0], "_ZN10FormDialog9addPromptESt10shared_ptrI6PromptE")
                (node.native.get(), prompt);
        else if (index == SIZE_MAX)
            symbol<Shared(*)(void*,Shared)>(libraries[0], "_ZN9Container9addPromptESt10shared_ptrI6PromptE")
                (node.native.get(), prompt);
        else    /* addPrompt(prompt, index) inserts at index (0 <= index <= size). */
            symbol<Shared(*)(void*,Shared,int)>(libraries[0], "_ZN9Container9addPromptESt10shared_ptrI6PromptEi")
                (node.native.get(), prompt, static_cast<int>(index));
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (index >= node.order.size()) node.order.push_back(prompt.get());
            else node.order.insert(node.order.begin() + static_cast<long>(index), prompt.get());
            record();
        }
        keep_focus(node, spot);
        if (first && visible(node))
            symbol<void(*)(void*,bool)>(libraries[0], "_ZN9Container18displayCurrentItemEb")(node.native.get(), true);
    }
    void append_action(Container &node, uint32_t id, const std::string &text, bool show_first = true,
                       size_t index = SIZE_MAX) {
        void *p = ::operator new(profile->prompt_bytes);
        try {
            if (profile->hwlabel) {
                void *lbl = make_hwlabel(text.c_str());
                symbol<void*(*)(void*,const void*,void*)>(libraries[0], "_ZN11BasicActionC1ERK7HWLabelP9Container")
                    (p, lbl, node.native.get());
            } else {
                symbol<void*(*)(void*,Shared,void*)>(libraries[0], "_ZN11BasicActionC1ESt10shared_ptrI5LabelEP9Container")
                    (p, label(text.c_str()), node.native.get());
            }
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = action_table.data() + 2;
        Shared prompt(p, [](void *v){ dispose(v, 2); });
        add_prompt(node, prompt, [&] { node.actions.push_back({p, id, text, prompt}); }, show_first, index);
    }
    /* Container::clear and addPrompt take the Container's own mutex, which key navigation also
     * holds, so a key landing mid-rebuild sees a consistent (possibly shorter) list. */
    void rebuild_rows(Container &node, const std::vector<std::pair<uint32_t,std::string>> &rows) {
        int index = 0;
        if (running) index = symbol<int(*)(const void*)>(libraries[0], "_ZNK9Container15getCurrentIndexEv")(node.native.get());
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            retire_widgets(node);
        }
        symbol<void(*)(void*)>(libraries[0], "_ZN9Container5clearEv")(node.native.get());
        for (const auto &row : rows) append_action(node, row.first, row.second, false);
        if (running && !rows.empty()) {
            index = std::max(0, std::min(index, static_cast<int>(rows.size()) - 1));
            symbol<void(*)(void*,int)>(libraries[0], "_ZN9Container8setIndexEi")(node.native.get(), index);
            if (visible(node))
                symbol<void(*)(void*,bool)>(libraries[0], "_ZN9Container18displayCurrentItemEb")(node.native.get(), true);
        }
    }
    /* setLabel(..., false) stays inside the Prompt's mutex (drops the cached content, stores the
     * label) and makes no Container call; the redraw is a separate, focus-gated call. */
    void set_label_now(Container &node, size_t row, const std::string &text) {
        void *p; Shared keep;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (row >= node.order.size()) throw std::runtime_error("invalid row label");
            p = nullptr;
            for (const auto &action : node.actions) if (action.prompt == node.order[row]) {
                if (action.text == text) return;
                p = action.prompt; keep = action.ref;
            }
            if (!p) throw std::runtime_error("not an action row");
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
            for (auto &action : node.actions) if (action.prompt == p) action.text = text;
        }
        if (visible(node)) refresh(p);
    }
    void add_toggle_now(Container &node, uint32_t id, const std::string &label_text, const std::string &on_label,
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
                    (p, lbl, node.native.get(), on, off, initial, empty_fn, empty_fn, trailing);
            } else {
                std::string trailing;
                symbol<void*(*)(void*,Shared,void*,const std::string&,const std::string&,bool,const void*,const void*,const std::string&)>(
                    libraries[0],
                    "_ZN17ToggleValuePromptC1ESt10shared_ptrI5LabelEP9ContainerRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEESC_bRKSt8functionIFvbEERKSD_IFbbEESC_")
                    (p, label(label_text.c_str()), node.native.get(), on_label, off_label, initial, empty_fn, empty_fn, trailing);
            }
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = toggle_table.data() + 2;
        Shared prompt(p, [](void *v){ dispose(v, 2); });
        add_prompt(node, prompt, [&] { node.toggles.push_back({p, id, prompt}); });
    }
    /* An application-initiated state change: same content rebuild as toggle_activate, but it is
     * not reported (the application already knows). */
    void set_toggle_now(Container &node, uint32_t id, bool state) {
        void *p = nullptr; Shared keep;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (const auto &toggle : node.toggles) if (toggle.id == id) { p = toggle.prompt; keep = toggle.ref; break; }
            if (!p) throw std::runtime_error("unknown toggle id");
            auto value = static_cast<unsigned char*>(p) + profile->toggle_value;
            if ((*value != 0) == state) return;
            *value = state ? 1 : 0;
        }
        toggle_content(p);
        if (visible(node)) refresh(p);
    }
    /* The vtable copy for OBJECT's class (see TextClass), its slot for the object's vptr. The class
     * is found from the vptr: the _ZTV symbol it points into, and that symbol's size. */
    void **text_table(void *object) {
        void **vptr = *static_cast<void***>(object);
        for (const auto &c : text_classes) if (c->original == vptr) return c->table.data() + c->offset;
        Dl_info info{}; void *entry = nullptr;
        bool found = dladdr1(vptr, &info, &entry, RTLD_DL_SYMENT);
        auto sym = static_cast<const ElfW(Sym)*>(entry);
        if (!found || !sym || !info.dli_sname ||
            std::strncmp(info.dli_sname, "_ZTV", 4) || sym->st_size % sizeof(void*))
            throw std::runtime_error("text field vtable unavailable for this firmware profile");
        auto start = static_cast<void**>(info.dli_saddr);
        auto c = std::make_unique<TextClass>();
        c->original = vptr; c->offset = static_cast<size_t>(vptr - start);
        c->table.assign(start, start + sym->st_size / sizeof(void*));
        if (c->offset + 10 >= c->table.size()) throw std::runtime_error("text field vtable unavailable for this firmware profile");
        c->focus = reinterpret_cast<void(*)(void*)>(c->table[c->offset + 10]);   // Prompt::onFocus, word 12
        c->table[c->offset + 10] = reinterpret_cast<void*>(prompt_focus);
        text_classes.push_back(std::move(c));
        return text_classes.back()->table.data() + text_classes.back()->offset;
    }
    /* std::optional<ForcedBrailleInfo> for FLAGS: { BrailleGrade, bool, engaged }; the grade is
     * forced while the field is edited (0 computer braille, 1 uncontracted, 2 contracted). */
    static void forced_braille(unsigned flags, unsigned char (&out)[12]) {
        std::memset(out, 0, sizeof out);
        int grade = (flags & BRT_TEXT_COMPUTER_BRAILLE) ? 0 : (flags & BRT_TEXT_UNCONTRACTED) ? 1
                  : (flags & BRT_TEXT_CONTRACTED) ? 2 : -1;
        if (grade < 0) return;
        std::memcpy(out, &grade, sizeof grade); out[8] = 1;
    }
    /* EditPromptBuilder::createEditPrompt(container, label, value, forced braille, numeric, ?,
     * silent, ?, int, string, ?, select on edit: EditPrompt byte +170), as EnterValueContainer
     * builds its field. It makes the device's own text input (the plain EditPrompt with a braille
     * or QWERTY keyboard, arrow-key wheels or multitap without one), forcing a braille grade while
     * editing if asked. Its plain EditPrompt is EditPrompt(label, value, 0, length, container,
     * silent, numeric, false).
     *
     * The plain constructor is EditPrompt(label, string initial, Container*, bool silent, bool
     * numbersOnly, bool clearOnFocus). Label and string are by value, so passed by invisible
     * reference; the caller (here) destroys them. The firmware's own vtable is kept, and commit and
     * cancel arrive at root_validate / root_discard, because the plain constructor makes the parent
     * Container (a node, sharing root_table) the validator. silent suppresses speech echo of the
     * field (not the braille display); numbersOnly makes the firmware reject a commit containing
     * anything but 0-9 with its own message. */
    void add_text_now(Container &node, uint32_t id, const std::string &label_text, const std::string &initial, unsigned flags) {
        if (!profile->edit_bytes) throw std::runtime_error("text field unavailable for this firmware profile");
        bool silent = flags & BRT_TEXT_SILENT, numeric = flags & BRT_TEXT_NUMERIC;
        alignas(4) unsigned char forced[12];
        forced_braille(flags, forced);
        Shared prompt = profile->hwlabel
            ? symbol<Shared(*)(void*,const void*,const std::string&,const void*,bool,bool,bool,bool,int,const std::string&,bool,bool)>(libraries[0],
                "_ZN17EditPromptBuilder16createEditPromptEP9Container7HWLabelRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEESt8optionalI17ForcedBrailleInfoEbbbbiSA_bb")
                (node.native.get(), make_hwlabel(label_text.c_str()), initial, forced, numeric, false, silent, false, 0, std::string(), false, true)
            : symbol<Shared(*)(void*,Shared,const std::string&,const void*,bool,bool,bool,bool,int,const std::string&,bool,bool)>(libraries[0],
                "_ZN17EditPromptBuilder16createEditPromptEP9ContainerSt10shared_ptrI5LabelERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEESt8optionalI17ForcedBrailleInfoEbbbbiSA_bb")
                (node.native.get(), label(label_text.c_str()), initial, forced, numeric, false, silent, false, 0, std::string(), false, true);
        if (!prompt) throw std::runtime_error("text field could not be built");
        void *p = prompt.get();
        *static_cast<void***>(p) = text_table(p);   // the primary vptr; its secondary base's stays
        add_prompt(node, prompt, [&] { node.texts.push_back({p, id, initial, prompt}); });
    }
    /* EditPrompt::setValue(const string&, bool followCursor) -> EditableContent::setValue: converts
     * to wide text, puts the cursor at 0 and clears the changed flag. It takes no lock, so it is
     * only called by the key thread itself (root_discard) or, from the app, outside edit mode. */
    void text_set_value(void *prompt, const std::string &value) {
        symbol<void(*)(void*,const std::string&,bool)>(libraries[0],
            "_ZN10EditPrompt8setValueERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEb")(prompt, value, true);
    }
    void set_text_now(Container &node, uint32_t id, const std::string &value) {
        void *p = nullptr; Shared keep; bool editing;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (const auto &text : node.texts) if (text.id == id) { p = text.prompt; keep = text.ref; break; }
            if (!p) throw std::runtime_error("unknown text field id");
            /* Being edited: the edit buffer is the key thread's, so it is replaced only while it
             * still holds the committed value (the field just landed on, as a form does when it
             * becomes current; the firmware's changed flag stays set from earlier edits).
             * Otherwise the value is held as the committed one: Exit puts it back (root_discard),
             * and Enter commits what was typed, reported as usual. */
            editing = static_cast<unsigned char*>(p)[profile->edit_mode];
            if (editing) {
                auto &text = *std::find_if(node.texts.begin(), node.texts.end(), [&](const Text &t) { return t.prompt == p; });
                auto shown = symbol<std::string(*)(void*)>(libraries[0], "_ZN10EditPrompt8getValueB5cxx11Ev")(p);
                if (shown != text.value) { text.value = value; return; }
            }
        }
        text_set_value(p, value);
        if (editing) {   /* selected whole, as the field is when editing opens */
            size_t length = 0;
            for (unsigned char c : value) length += (c & 0xC0) != 0x80;
            symbol<void(*)(void*,unsigned,unsigned)>(libraries[0], "_ZN10EditPrompt12setSelectionEjj")(p, 0, static_cast<unsigned>(length));
        }
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (auto &text : node.texts) if (text.prompt == p) { text.value = value; break; }
        }
        if (visible(node)) refresh(p);
    }
    /* MultipleValuePrompt(label, Container*, std::function<void(std::any)> changed), then
     * addValue(label, std::any) per option with the option's index as the value, and
     * setSelection(initial). Enter opens the firmware's own selection list (a sub-Container it
     * makes current); choosing an entry stores the selection, calls changed, and closes the list.
     * Its other two std::functions stay empty, which it checks before calling. */
    void add_choice_now(const std::shared_ptr<Container> &node, uint32_t id, const std::string &label_text,
                        const std::vector<std::string> &options, size_t initial) {
        if (!profile->choice_bytes) throw std::runtime_error("choice row unavailable for this firmware profile");
        copy_table(choice_table, "_ZTV19MultipleValuePrompt", profile->choice_words, choice_focus);
        std::weak_ptr<Container> owner = node;
        std::function<void(std::any)> changed = [this, owner, id](std::any value) { choice_changed(owner, id, value); };
        void *p = ::operator new(profile->choice_bytes);
        try {
            if (profile->hwlabel) {
                void *lbl = make_hwlabel(label_text.c_str());
                symbol<void*(*)(void*,const void*,void*,std::function<void(std::any)>)>(libraries[0],
                    "_ZN19MultipleValuePromptC1E7HWLabelP9ContainerSt8functionIFvSt3anyEE")(p, lbl, node->native.get(), changed);
            } else {
                symbol<void*(*)(void*,Shared,void*,std::function<void(std::any)>)>(libraries[0],
                    "_ZN19MultipleValuePromptC1ESt10shared_ptrI5LabelEP9ContainerSt8functionIFvSt3anyEE")
                    (p, label(label_text.c_str()), node->native.get(), changed);
            }
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = choice_table.data() + 2;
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
        add_prompt(*node, prompt, [&] { node->choices.push_back({p, id, initial, prompt}); });
    }
    /* setSelection only stores the index; initContent rebuilds the "label: value" text. */
    void set_choice_now(Container &node, uint32_t id, size_t index) {
        void *p = nullptr; Shared keep;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (const auto &choice : node.choices) if (choice.id == id) { p = choice.prompt; keep = choice.ref; break; }
            if (!p) throw std::runtime_error("unknown choice id");
        }
        symbol<void(*)(void*,int)>(libraries[0], "_ZN19MultipleValuePrompt12setSelectionEi")(p, static_cast<int>(index));
        symbol<void(*)(void*)>(libraries[0], "_ZN19MultipleValuePrompt11initContentEv")(p);
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (auto &choice : node.choices) if (choice.prompt == p) { choice.index = index; break; }
        }
        if (visible(node)) refresh(p);
    }
    /* A status row. The plain kind is Prompt(label, Container*), a row that shows and speaks its
     * label and does nothing on Enter. With DIFF (3.1) it is a DiffPrompt, whose label updates
     * speak, and show, only the part from the first changed label segment on (until the row is
     * next focused). Its labels are built with one segment per word, so that is from the first
     * changed word. Its diff mode starts once its completed-callback thread has run, so it gets a
     * no-op callback (an empty one would throw on that thread); its destructor joins the thread. */
    void add_status_now(Container &node, uint32_t id, const std::string &text, bool diff) {
        if (diff && !profile->diff_bytes) throw std::runtime_error("diff status rows unavailable for this firmware profile");
        if (!profile->status_bytes) throw std::runtime_error("status rows unavailable for this firmware profile");
        void *p = ::operator new(diff ? profile->diff_bytes : profile->status_bytes);
        try {
            if (diff) {
                copy_table(diff_table, "_ZTV10DiffPrompt", profile->diff_words, diff_focus);
                symbol<void*(*)(void*,const void*,void*)>(libraries[0], "_ZN10DiffPromptC1ERK7HWLabelP9Container")
                    (p, make_hwlabel(text.c_str(), true), node.native.get());
            } else {
                copy_table(status_table, "_ZTV6Prompt", profile->status_words, status_focus);
                if (profile->hwlabel)
                    symbol<void*(*)(void*,const void*,void*)>(libraries[0], "_ZN6PromptC1E7HWLabelP9Container")
                        (p, make_hwlabel(text.c_str()), node.native.get());
                else
                    symbol<void*(*)(void*,Shared,void*)>(libraries[0], "_ZN6PromptC1ESt10shared_ptrI5LabelEP9Container")
                        (p, label(text.c_str()), node.native.get());
            }
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = (diff ? diff_table : status_table).data() + 2;
        Shared prompt(p, [](void *v){ dispose(v, 2); });
        if (diff) {
            symbol<void(*)(void*,std::function<void()>)>(libraries[0], "_ZN10DiffPrompt22setOnCompletedCallbackESt8functionIFvvEE")
                (p, [] {});
            /* A new DiffPrompt shows and says nothing when first focused until its label has been
             * set once (as its firmware user always does before relying on it). */
            symbol<bool(*)(void*,const void*,bool)>(libraries[0], "_ZN10DiffPrompt8setLabelE7HWLabelb")
                (p, make_hwlabel(text.c_str(), true), false);
        }
        add_prompt(node, prompt, [&] { node.statuses.push_back({p, id, diff, prompt}); });
    }
    /* setLabel(label, announce): with announce, the row redraws and speaks now if it is focused.
     * Prompt speaks a focused row at most once per 5 s (shouldRefreshAudioDisplay); like the
     * firmware's own download status, reset that first so every announced update is spoken.
     * Without announce, a focused row is redrawn silently (refreshDisplay(false)). */
    void set_status_now(Container &node, uint32_t id, const std::string &text, bool announce) {
        void *p = nullptr; bool diff = false; Shared keep;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (const auto &status : node.statuses) if (status.id == id) { p = status.prompt; diff = status.diff; keep = status.ref; }
            if (!p) throw std::runtime_error("unknown status row id");
        }
        if (announce) symbol<void(*)(void*)>(libraries[0], "_ZN6Prompt26resetAudioRefreshRateTimerEv")(p);
        if (diff)
            symbol<bool(*)(void*,const void*,bool)>(libraries[0], "_ZN10DiffPrompt8setLabelE7HWLabelb")(p, make_hwlabel(text.c_str(), true), announce);
        else if (profile->hwlabel)
            symbol<bool(*)(void*,const void*,bool)>(libraries[0], "_ZN6Prompt8setLabelE7HWLabelb")(p, make_hwlabel(text.c_str()), announce);
        else
            symbol<bool(*)(void*,Shared,bool)>(libraries[0], "_ZN6Prompt8setLabelESt10shared_ptrI5LabelEb")(p, label(text.c_str()), announce);
        if (!announce && visible(node)) symbol<void(*)(void*,bool)>(libraries[0], "_ZN6Prompt14refreshDisplayEb")(p, false);
    }
    /* Rows in a node's Container: action rows and widgets, in display order. */
    size_t row_count(const Container &node) {
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        return node.order.size();
    }
    /* The prompt the firmware's cursor is on, or null. */
    void *focused_prompt(Container &node) {
        if (!running) return nullptr;
        int index = symbol<int(*)(const void*)>(libraries[0], "_ZNK9Container15getCurrentIndexEv")(node.native.get());
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        return index >= 0 && static_cast<size_t>(index) < node.order.size() ? node.order[index] : nullptr;
    }
    /* Where the firmware's cursor is: on one of the node's rows (FOCUS), or on a form's confirm
     * or cancel row (TAIL 0 or 1), which follow its widgets and are not in node.order. */
    struct Spot { void *focus = nullptr; int tail = -1; };
    Spot cursor_spot(Container &node) {
        Spot spot;
        if (!running) return spot;
        int index = symbol<int(*)(const void*)>(libraries[0], "_ZNK9Container15getCurrentIndexEv")(node.native.get());
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        if (index >= 0 && static_cast<size_t>(index) < node.order.size()) spot.focus = node.order[index];
        else if (node.kind == ContainerKind::Form && index >= 0) spot.tail = index - static_cast<int>(node.order.size());
        return spot;
    }
    /* addPrompt(prompt, index) and removePrompt leave the cursor's index where it was, so a row
     * inserted or removed above it would silently change the current row. Put the cursor back on
     * the row it was on (setIndex does not redraw), drawn again silently; if that row was removed,
     * show the row that took its place. A form's confirm or cancel row moves with the widgets'
     * count, and still shows itself. */
    void keep_focus(Container &node, const Spot &spot) {
        if (!running || (!spot.focus && spot.tail < 0)) return;
        auto set_index = symbol<void(*)(void*,int)>(libraries[0], "_ZN9Container8setIndexEi");
        int now = symbol<int(*)(const void*)>(libraries[0], "_ZNK9Container15getCurrentIndexEv")(node.native.get());
        int position = -1, size;
        void *focus = spot.focus;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            auto at = std::find(node.order.begin(), node.order.end(), focus);
            if (focus && at != node.order.end()) position = static_cast<int>(at - node.order.begin());
            size = static_cast<int>(node.order.size());
        }
        if (!focus) {
            if (now != size + spot.tail) {
                set_index(node.native.get(), size + spot.tail);
                if (visible(node))
                    symbol<void(*)(void*,bool)>(libraries[0], "_ZN9Container18displayCurrentItemEb")(node.native.get(), false);
            }
        } else if (position >= 0) {
            if (position != now) {
                set_index(node.native.get(), position);
                /* addPrompt at or above the cursor can draw the row that took the index meanwhile;
                 * draw FOCUS again, without speaking it. */
                if (visible(node)) symbol<void(*)(void*,bool)>(libraries[0], "_ZN6Prompt14refreshDisplayEb")(focus, false);
            }
        } else if (size) {
            int index = std::max(0, std::min(now, size - 1));
            if (index != now) set_index(node.native.get(), index);
            if (visible(node))
                symbol<void(*)(void*,bool)>(libraries[0], "_ZN9Container18displayCurrentItemEb")(node.native.get(), true);
        }
    }
    void insert_row_now(Container &node, size_t index, uint32_t id, const std::string &text) {
        Spot spot = cursor_spot(node);
        append_action(node, id, text, true, index);
        keep_focus(node, spot);
    }
    /* Container::removePrompt takes the Container's mutex. The prompt is kept for the grace
     * period. */
    void remove_row_now(Container &node, size_t index) {
        void *p;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (index >= node.order.size()) throw std::runtime_error("invalid row");
            p = node.order[index];
        }
        {   /* stop a progress row's animation thread while its Container is still alive */
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (auto &pr : node.progresses) if (pr.prompt == p) { stop_progress(p); break; }
        }
        Spot spot = cursor_spot(node);
        symbol<void(*)(void*,void*)>(libraries[0], "_ZN9Container12removePromptEP6Prompt")(node.native.get(), p);
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            auto now = Clock::now();
            auto take = [&](auto &rows) {
                for (auto it = rows.begin(); it != rows.end(); ++it) if (it->prompt == p) {
                    retired.emplace_back(std::move(it->ref), now); rows.erase(it); return;
                }
            };
            take(node.actions); take(node.toggles); take(node.texts); take(node.choices); take(node.statuses);
            take(node.progresses);
            node.order.erase(std::remove(node.order.begin(), node.order.end(), p), node.order.end());
            if (last_focus == p) last_focus = nullptr;
        }
        keep_focus(node, spot);
    }
    /* brt_edit_field: the cursor on text field ID, editing it now if its container is showing, else
     * when it is next shown (enable_editor). */
    void edit_field_now(Container &node, uint32_t id) {
        void *prompt = nullptr; size_t index = 0;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (const auto &text : node.texts) if (text.id == id) prompt = text.prompt;
            if (!prompt) throw std::runtime_error("unknown text field id");
            auto at = std::find(node.order.begin(), node.order.end(), prompt);
            if (at == node.order.end()) throw std::runtime_error("unknown text field id");
            index = static_cast<size_t>(at - node.order.begin());
        }
        set_cursor_now(node, index);
        if (!visible(node)) { std::lock_guard<std::recursive_mutex> lock(ui_mutex); node.edit_on_focus = prompt; return; }
        node.edit_on_focus = nullptr;
        if (!static_cast<unsigned char*>(prompt)[profile->edit_mode])
            symbol<void(*)(void*)>(libraries[0], "_ZN10EditPrompt14enableEditModeEv")(prompt);
    }
    /* removePrompt, then Container::addPrompt(prompt, TO) with the same prompt: on a form too,
     * where TO stays before its confirm and cancel rows. The cursor stays on its row. */
    void move_row_now(Container &node, size_t from, size_t to) {
        void *p; Shared keep;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (from >= node.order.size() || to >= node.order.size()) throw std::runtime_error("invalid row");
            p = node.order[from];
            auto find = [&](const auto &rows) { for (const auto &row : rows) if (row.prompt == p) keep = row.ref; };
            find(node.actions); find(node.toggles); find(node.texts); find(node.choices); find(node.statuses);
            find(node.progresses);
            if (!keep) throw std::runtime_error("invalid row");
        }
        if (from == to) return;
        Spot spot = cursor_spot(node);
        symbol<void(*)(void*,void*)>(libraries[0], "_ZN9Container12removePromptEP6Prompt")(node.native.get(), p);
        symbol<Shared(*)(void*,Shared,int)>(libraries[0], "_ZN9Container9addPromptESt10shared_ptrI6PromptEi")
            (node.native.get(), keep, static_cast<int>(to));
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            node.order.erase(node.order.begin() + static_cast<long>(from));
            node.order.insert(node.order.begin() + static_cast<long>(to), p);
        }
        keep_focus(node, spot);
    }
    /* A form's confirm and cancel rows follow its widgets. */
    void set_cursor_now(Container &node, size_t index) {
        if (index >= row_count(node) + (node.kind == ContainerKind::Form ? 2 : 0)) throw std::runtime_error("invalid cursor row");
        symbol<void(*)(void*,int)>(libraries[0], "_ZN9Container8setIndexEi")(node.native.get(), static_cast<int>(index));
        if (visible(node))
            symbol<void(*)(void*,bool)>(libraries[0], "_ZN9Container18displayCurrentItemEb")(node.native.get(), true);
    }
    /* A Container built like the root, with PARENT (or none), and given root_table, so its keys,
     * focus and text-field commits reach the runtime's hooks. The trailing label stays empty: with
     * a parent, a non-empty one would add the firmware's own close row. */
    Shared make_container(const std::string &name, void *parent) {
        void *memory = ::operator new(profile->container_bytes);
        try {
            if (profile->hwlabel) {
                void *name_label = make_hwlabel(name.c_str());
                void *empty_label = make_hwlabel("");
                symbol<void*(*)(void*,const void*,void*,void*,const void*)>(libraries[0],
                    "_ZN9ContainerC1ERK7HWLabelP7BaseAppPS_S0_")(memory, name_label, app, parent, empty_label);
            } else {
                symbol<void*(*)(void*,const std::string&,void*,void*,Shared)>(libraries[0], container_ctor)
                    (memory, name, app, parent, Shared{});
            }
        }
        catch (...) { ::operator delete(memory); throw; }
        auto destroy = symbol<void(*)(void*)>(libraries[0], "_ZN9ContainerD0Ev");
        Shared container(memory, [destroy](void *v){ destroy(v); });
        *static_cast<void***>(memory) = root_table.data() + 2;
        return container;
    }
    std::shared_ptr<Container> new_node(uint64_t serial, uint32_t id, ContainerKind kind, uint32_t parent_id) {
        auto node = std::shared_ptr<Container>(new Container());   /* not make_shared: see nodes{} init */
        node->serial = serial; node->id = id; node->kind = kind;
        if (parent_id != BRT_NO_PARENT) {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            for (const auto &candidate : nodes) if (candidate->id == parent_id) node->parent = candidate;
            if (!node->parent) throw std::runtime_error("unknown parent container");
        }
        return node;
    }
    void add_node(const std::shared_ptr<Container> &node) {
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        if (!closing) nodes.push_back(node);
    }
    void *parent_native(const Container &node) { return node.parent ? node.parent->native.get() : nullptr; }
    void create_list_now(uint64_t serial, uint32_t id, uint32_t parent, const std::string &name) {
        auto node = new_node(serial, id, ContainerKind::List, parent);
        node->native = make_container(name, parent_native(*node));
        add_node(node);
    }
    /* A Surface: an empty Container whose keys and display the app takes while it is current. */
    void create_surface_now(uint64_t serial, uint32_t id, uint32_t parent, unsigned flags) {
        auto node = new_node(serial, id, ContainerKind::Surface, parent);
        node->surface_flags = flags;
        node->native = make_container("", parent_native(*node));
        add_node(node);
    }
    /* The firmware's feedback sound (error beep, ...), as showMessage and ask play it:
     * BaseProcess::getDbusNotifier()->doFeedback(type). Best effort: a missing notification
     * service must not stop the dialog from showing. */
    void feedback(int type) noexcept {
        if (!type) return;
        try {
            auto notifier = symbol<void*(*)(void*)>(RTLD_DEFAULT, "_ZN8hwcommon11BaseProcess15getDbusNotifierEv")(app);
            if (!notifier) return;
            symbol<void(*)(void*,int)>(RTLD_DEFAULT, profile->hwlabel
                ? "_ZNK13Notifications8Notifier10doFeedbackE12FeedbackType"
                : "_ZN13Notifications8Notifier10doFeedbackE12FeedbackType")(notifier, type);
        } catch (...) {}
    }
    void create_message_now(uint64_t serial, uint32_t id, uint32_t parent, const std::string &text,
                            unsigned timeout_ms, int sound) {
        auto node = new_node(serial, id, ContainerKind::Message, parent);
        node->native = make_container("", parent_native(*node));
        append_action(*node, 0, text);
        node->timeout_ms = timeout_ms; node->feedback = sound;
        add_node(node);
    }
    /* QuestionDialog(question, BaseApp*, Container* parent, bool waitForSpeech, confirm, cancel):
     * a Container whose rows are the question, a confirm row and a cancel row; Enter on the
     * confirm row calls onConfirm, Enter on the cancel row or Exit calls onCancel, and each calls
     * its std::function. Without wait for speech, as filemanager uses it. The functions answer and
     * return to the parent, as the firmware's own non-blocking users do in theirs; the dialog reads
     * `this` after they return, which is fine since closing does not destroy. Its vtable is kept. */
    void create_question_now(uint64_t serial, uint32_t id, uint32_t parent, const std::string &question,
                             const std::string &confirm, const std::string &cancel, int sound) {
        if (!profile->question_bytes) throw std::runtime_error("question dialog unavailable for this firmware profile");
        auto node = new_node(serial, id, ContainerKind::Question, parent);
        void *p = ::operator new(profile->question_bytes);
        try {
            if (profile->hwlabel) {
                void *text = make_hwlabel(question.c_str());
                void *yes = make_hwlabel(confirm.c_str());
                void *no = make_hwlabel(cancel.c_str());
                symbol<void*(*)(void*,const void*,void*,void*,bool,const void*,const void*)>(libraries[0],
                    "_ZN14QuestionDialogC1E7HWLabelP7BaseAppP9ContainerbS0_S0_")
                    (p, text, app, parent_native(*node), false, yes, no);
            } else {
                symbol<void*(*)(void*,Shared,void*,void*,bool,Shared,Shared)>(libraries[0],
                    "_ZN14QuestionDialogC1ESt10shared_ptrI5LabelEP7BaseAppP9ContainerbS2_S2_")
                    (p, label(question.c_str()), app, parent_native(*node), false, label(confirm.c_str()), label(cancel.c_str()));
            }
        }
        catch (...) { ::operator delete(p); throw; }
        node->native = Shared(p, [](void *v){ dispose(v, 4); });
        std::weak_ptr<Container> owner = node;
        auto functions = reinterpret_cast<std::function<void()>*>(static_cast<char*>(p) + profile->question_confirm);
        functions[0] = [this, owner] { answer(owner, 1); };
        functions[1] = [this, owner] { answer(owner, 0); };
        node->feedback = sound;
        add_node(node);
    }
    /* A question's confirm (1) or cancel (0), on the key thread. */
    void answer(const std::weak_ptr<Container> &owner, int32_t value) noexcept {
        auto node = owner.lock();
        if (!node) return;
        try { close_to_parent(node, {BRT_EVENT_ANSWERED, node->id, 0, value}); } catch (...) {}
    }
    /* askChoice's dialog, non-blocking: a Container (with a parent, so the firmware closes it on
     * Exit) whose rows each answer and close it. */
    void create_ask_choice_now(uint64_t serial, uint32_t id, uint32_t parent, const std::string &name,
                               const std::vector<std::pair<uint32_t,std::string>> &rows, size_t initial) {
        auto node = new_node(serial, id, ContainerKind::AskChoice, parent);
        node->native = make_container(name, parent_native(*node));
        for (const auto &row : rows) append_action(*node, row.first, row.second);
        symbol<void(*)(void*,int)>(libraries[0], "_ZN9Container8setIndexEi")(node->native.get(), static_cast<int>(initial));
        add_node(node);
    }
    /* A full-screen multi-line text editor: a Container (sharing root_table, so its keys and focus
     * reach the runtime's hooks) holding one MultilineEditPrompt, which is put into edit mode when
     * the container is focused. The prompt's key handler is replaced with editor_key so that Exit
     * finishes. LABEL is the editor's heading; INITIAL is the text it opens with. Exit reads the
     * text (brt_editor_text) and closes to the parent. */
    void create_editor_now(uint64_t serial, uint32_t id, uint32_t parent, const std::string &label_text, const std::string &initial) {
        if (!profile->multiline_bytes) throw std::runtime_error("editor unavailable for this firmware profile");
        auto node = new_node(serial, id, ContainerKind::Editor, parent);
        node->native = make_container(label_text, parent_native(*node));
        if (!editor_table[2]) {
            /* Copy the whole vtable, secondary vtables included, and no word past it. */
            if (profile->multiline_words < 20 || static_cast<size_t>(profile->multiline_words) > editor_table.size())
                throw std::runtime_error("editor unavailable for this firmware profile");
            auto source = symbol<void**>(libraries[0], "_ZTV19MultilineEditPrompt");
            std::copy(source, source + profile->multiline_words, editor_table.begin());
            original_editor_key = reinterpret_cast<bool(*)(void*,const void*)>(editor_table[17]);
            editor_table[17] = reinterpret_cast<void*>(editor_key);
        }
        void *p = ::operator new(profile->multiline_bytes);
        try {
            if (profile->hwlabel)
                symbol<void*(*)(void*,const void*,const std::string&,void*)>(libraries[0],
                    "_ZN19MultilineEditPromptC1E7HWLabelRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP9Container")
                    (p, make_hwlabel(label_text.c_str()), initial, node->native.get());
            else
                symbol<void*(*)(void*,Shared,const std::string&,void*)>(libraries[0],
                    "_ZN19MultilineEditPromptC1ERKSt10shared_ptrI5LabelERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP9Container")
                    (p, label(label_text.c_str()), initial, node->native.get());
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = editor_table.data() + 2;
        node->editor_ref = Shared(p, [](void *v){ dispose(v, 2); });
        node->editor = p; node->answer = initial;
        add_prompt(*node, node->editor_ref, []{});   // the sole row; nothing else recorded
        add_node(node);
    }
    /* SpeakableDocument(label, parent), the stock editors' document view, as their file managers
     * build it: Document(label, "", 0, 0, parent) builds the Container with the parent's BaseApp and
     * a MultilineEditPrompt, its only row, and puts it in edit mode. The label is empty: a label and
     * the edit bracket are part of the content's coordinates, as Keypad has them. Its vtable copy
     * hooks onFocus and onKey. Exit is always the app's: its exit std::function, which
     * Document::onDiscard calls instead of closing, reports it. The SpeakableDocument owns the
     * prompt; its deleting destructor (word 6) frees both. */
    void create_doc_now(uint64_t serial, uint32_t id, uint32_t parent, unsigned flags) {
        if (!profile->doc_bytes) throw std::runtime_error("document unavailable for this firmware profile");
        auto node = new_node(serial, id, ContainerKind::Doc, parent);
        if (!doc_table[2]) {
            if (profile->doc_words < 34 || static_cast<size_t>(profile->doc_words) > doc_table.size())
                throw std::runtime_error("document unavailable for this firmware profile");
            auto source = symbol<void**>(libraries[0], "_ZTV17SpeakableDocument");
            std::copy(source, source + profile->doc_words, doc_table.begin());
            original_doc_key = reinterpret_cast<bool(*)(void*,const void*)>(doc_table[33]);
            doc_table[33] = reinterpret_cast<void*>(doc_key);
            original_doc_focus = reinterpret_cast<void(*)(void*)>(doc_table[30]);
            doc_table[30] = reinterpret_cast<void*>(doc_focus);
        }
        void *p = ::operator new(profile->doc_bytes);
        try {
            symbol<void*(*)(void*,const std::string&,void*)>(libraries[0],
                "_ZN17SpeakableDocumentC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP9Container")
                (p, std::string(), parent_native(*node));
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = doc_table.data() + 2;
        node->native = Shared(p, [](void *v){ dispose(v, 4); });
        auto base = static_cast<char*>(p);
        node->doc_prompt = *reinterpret_cast<void**>(base + profile->doc_prompt);
        if (!node->doc_prompt) throw std::runtime_error("document has no editor");
        std::weak_ptr<Container> owner = node;
        *reinterpret_cast<std::function<void()>*>(base + profile->doc_exit) =
            [this, owner] { if (auto doc = owner.lock()) doc_exited(doc); };
        doc_callback(node);
        {
            DocMute mute(*this, *node);
            doc_apply(*node, flags, (doc_known & ~BRT_DOC_COMPUTER) | (flags & BRT_DOC_COMPUTER));   // a new content has no override
        }
        doc_settle(*node);
        add_node(node);
    }
    /* Strict UTF-8 (no overlong forms, surrogates, code points past U+10FFFF or NUL) as wide text,
     * one wchar_t per code point, as the firmware's content holds it. False if TEXT is not that. */
    static bool wide(const char *text, size_t size, std::wstring &out) {
        out.clear(); out.reserve(size);
        auto bytes = reinterpret_cast<const unsigned char*>(text);
        for (size_t i = 0; i < size;) {
            unsigned c = bytes[i], n = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : 4;
            if (n == 4 || !c || size - i <= n) return false;
            uint32_t value = n ? c & (0x3f >> n) : c;
            for (unsigned k = 1; k <= n; ++k) {
                if ((bytes[i + k] & 0xc0) != 0x80) return false;
                value = value << 6 | (bytes[i + k] & 0x3f);
            }
            static const uint32_t least[] = {0, 0x80, 0x800, 0x10000};
            if (value < least[n] || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) return false;
            out += static_cast<wchar_t>(value); i += n + 1;
        }
        return true;
    }
    /* Document::getDocumentContent: the whole text, one wchar_t per code point (about 8 ms per MB). */
    std::wstring doc_content(void *doc) {
        return symbol<std::wstring(*)(void*)>(libraries[0], "_ZN8Document18getDocumentContentB5cxx11Ev")(doc);
    }
    /* Document::setDocumentContent(utf8): EditPrompt::setValue, the cursor at 0 and the changed flag
     * cleared (about 0.9 s per MB). Then the cursor at CURSOR and the display at DISPLAY, or at the
     * cursor's line for SIZE_MAX, both clamped to LENGTH, the text's code points. */
    void doc_set_text(void *doc, const std::string &text, size_t length, size_t cursor, size_t display) {
        symbol<bool(*)(void*,const std::string&)>(libraries[0],
            "_ZN8Document18setDocumentContentERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE")(doc, text);
        if (!cursor && display == SIZE_MAX) return;     // where setDocumentContent leaves them
        doc_position(doc, std::min(cursor, length), display == SIZE_MAX ? SIZE_MAX : std::min(display, length));
    }
    /* Document::setDisplayPos(display, cursor), code point indices; SIZE_MAX (UINT_MAX to the
     * firmware) leaves either as it is. The firmware clamps the cursor to the text, makes it an
     * empty selection, and moves the display window to DISPLAY or around the cursor. */
    void doc_position(void *doc, size_t cursor, size_t display) {
        auto at = [](size_t v) { return v == SIZE_MAX ? UINT_MAX : static_cast<unsigned>(std::min<size_t>(v, UINT_MAX - 1)); };
        symbol<void(*)(void*,unsigned,unsigned)>(libraries[0], "_ZN8Document13setDisplayPosEjj")(doc, at(display), at(cursor));
    }
    /* EditPrompt::getContent: the prompt's EditableContent (libBrailleDisplay), which holds the
     * selection. */
    void *doc_editable(void *prompt) {
        return symbol<void*(*)(void*)>(libraries[0], "_ZN10EditPrompt10getContentEv")(prompt);
    }
    /* EditPrompt::setSelection(start, end), code point indices; the cursor goes to END. */
    void doc_select(void *prompt, size_t start, size_t end) {
        auto at = [](size_t v) { return static_cast<unsigned>(std::min<size_t>(v, UINT_MAX - 1)); };
        symbol<void(*)(void*,unsigned,unsigned)>(libraries[0], "_ZN10EditPrompt12setSelectionEjj")(prompt, at(start), at(end));
    }
    /* The cursor and the selection, in code points. EditableContent::getSelStart / getSelEnd count
     * content indices, which the label and the edit bracket shift by the node's doc_offset; with no
     * selection both are the cursor. */
    struct DocSpan { size_t start, end, cursor; };
    DocSpan doc_span(const Container &node) {
        size_t cursor = static_cast<size_t>(doc_cursor(node.native.get()));
        void *content = doc_editable(node.doc_prompt);
        if (!symbol<bool(*)(void*)>(RTLD_DEFAULT, "_ZN15EditableContent12hasSelectionEv")(content)) return {cursor, cursor, cursor};
        auto value = [&](unsigned at) { return at > node.doc_offset ? at - node.doc_offset : 0; };
        size_t start = value(symbol<unsigned(*)(void*)>(RTLD_DEFAULT, "_ZN15EditableContent11getSelStartEv")(content));
        size_t end = value(symbol<unsigned(*)(void*)>(RTLD_DEFAULT, "_ZN15EditableContent9getSelEndEv")(content));
        if (start > end) std::swap(start, end);
        return {start, end, cursor};
    }
    /* Document::setUnsavedDocumentCallback: the firmware's unsaved-document flag, which its
     * EditableContent sets on each edit and calls back only when the flag changes, on the thread
     * that changed it (the key thread for typing, the opening thread for the app's calls), is
     * reported as CHANGED. It only reports: it never calls the app or waits, and takes no gate. */
    void doc_callback(const std::shared_ptr<Container> &node) {
        std::weak_ptr<Container> owner = node;
        symbol<void(*)(void*,const std::function<void(bool)>&)>(libraries[0], "_ZN8Document26setUnsavedDocumentCallbackERKSt8functionIFvbEE")
            (node->native.get(), std::function<void(bool)>([this, owner](bool changed) { doc_changed(owner, changed); }));
    }
    void doc_changed(const std::weak_ptr<Container> &owner, bool changed) noexcept {
        try {
            auto node = owner.lock();
            if (!node) return;
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing || node->doc_mute) return;
            report({BRT_EVENT_CHANGED, node->id, 0, changed ? 1 : 0});
        } catch (...) {}
    }
    /* The unsaved callback muted for a scope. */
    struct DocMute {
        BrtRuntime &self; Container &node;
        DocMute(BrtRuntime &s, Container &n) : self(s), node(n) { std::lock_guard<std::recursive_mutex> lock(self.ui_mutex); node.doc_mute = true; }
        ~DocMute() { std::lock_guard<std::recursive_mutex> lock(self.ui_mutex); node.doc_mute = false; }
    };
    /* After a key (on the key thread, once the firmware has handled it): the cursor, if it moved, is
     * reported as CURSOR (saturated at INT32_MAX), one queued per document. */
    void doc_moved(Container &node) noexcept {
        try {
            int32_t at = doc_cursor(node.native.get());
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing || static_cast<size_t>(at) == node.last_cursor) return;
            node.last_cursor = static_cast<size_t>(at);
            report({BRT_EVENT_CURSOR, node.id, 0, at});
        } catch (...) {}
    }
    /* After an app call that moved the cursor: noted, not reported (the app knows). */
    void doc_settle(Container &node) {
        int32_t at = doc_cursor(node.native.get());
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        node.last_cursor = static_cast<size_t>(at);
    }
    /* Measure doc_offset: select the first character of a text and read where the content puts
     * it (1 with the empty label: the edit bracket). An empty document is given "ab" for it and
     * emptied again; otherwise the cursor and the selection WAS (read before whatever moved the
     * offset) and the display are put back. */
    void doc_calibrate(Container &node, const DocSpan &was) {
        void *doc = node.native.get();
        auto start = [&] { return symbol<unsigned(*)(void*)>(RTLD_DEFAULT, "_ZN15EditableContent11getSelStartEv")(doc_editable(node.doc_prompt)); };
        if (doc_content(doc).empty()) {
            doc_set_text(doc, "ab", 2, 0, SIZE_MAX);
            doc_select(node.doc_prompt, 0, 1);
            node.doc_offset = start();
            doc_set_text(doc, std::string(), 0, 0, SIZE_MAX);
            return;
        }
        size_t display = symbol<unsigned(*)(void*)>(libraries[0], "_ZN8Document18getDisplayStartPosEv")(doc);
        doc_select(node.doc_prompt, 0, 1);
        node.doc_offset = start();
        if (was.start != was.end) { doc_select(node.doc_prompt, was.start, was.end); doc_position(doc, SIZE_MAX, display); return; }
        symbol<void(*)(void*)>(libraries[0], "_ZN8Document15cancelSelectionEv")(doc);
        doc_position(doc, was.cursor, display);
    }
    /* Document::setIsChanged: the firmware's unsaved-document flag (its callback fires on a change). */
    void doc_set_changed(void *doc, bool changed) {
        symbol<void(*)(void*,bool)>(libraries[0], "_ZN8Document12setIsChangedEb")(doc, changed);
    }
    /* EditPrompt::replaceSelectionWithText(text, false): TEXT replaces the selection, or goes in at
     * the cursor, and the cursor is left at its start. The firmware refuses it in read-only mode,
     * which binds the user and not the app, so the byte is cleared for the call. It sets changed. */
    void doc_replace(Container &node, const std::wstring &text) {
        auto prompt = static_cast<unsigned char*>(node.doc_prompt);
        /* The firmware's bookmarks in the replaced text go first, silently (Bookmark::removeBookmark).
         * Left to the document, MultilineEditPrompt::onRemove would remove them itself and say so
         * with BaseApp::showMessage, which waits about 5 s on this thread; on 2.6 the edit then
         * throws (std::string::replace, from the message's text) though the text was replaced. */
        DocSpan span = doc_span(node);
        if (span.start != span.end) {
            struct Entry { int number, position; };
            auto list = reinterpret_cast<std::list<Entry>(*)()>(dlsym(libraries[0], "_ZN8Bookmark12getBookmarksB5cxx11Ev"));
            auto remove = reinterpret_cast<bool(*)(int)>(dlsym(libraries[0], "_ZN8Bookmark14removeBookmarkEi"));
            if (list && remove)
                for (const auto &entry : list())
                    if (entry.position >= 0 && static_cast<size_t>(entry.position) >= span.start &&
                        static_cast<size_t>(entry.position) < span.end) remove(entry.number);
        }
        unsigned char held = prompt[profile->edit_readonly];
        prompt[profile->edit_readonly] = 0;
        try {
            symbol<void(*)(void*,std::wstring,bool)>(libraries[0],
                "_ZN10EditPrompt24replaceSelectionWithTextENSt7__cxx1112basic_stringIwSt11char_traitsIwESaIwEEEb")(prompt, text, false);
        } catch (...) { prompt[profile->edit_readonly] = held; throw; }
        prompt[profile->edit_readonly] = held;
        doc_set_changed(node.native.get(), true);
    }
    /* The BrtDocFlags this runtime knows. */
    static constexpr unsigned doc_known = BRT_DOC_READ_ONLY | BRT_DOC_BRAILLE | BRT_DOC_COMPUTER | BRT_DOC_CONFIRM_DELETE |
        BRT_DOC_BRACKETS;
    /* A six-dot document's text: C0 controls (line breaks, form feeds) and cells U+2800..U+283F. */
    static bool six_dot(const std::wstring &text) {
        for (wchar_t c : text) if (static_cast<uint32_t>(c) >= 0x20 && (c < 0x2800 || c > 0x283F)) return false;
        return true;
    }
    /* hwcommon::DBusActivityMngrProxy::forcePerkinsEmulation on the app's ActivityManager proxy
     * (+0x100, as brt_start uses it), the call the stock editor's IPerkinsEmulationHandler makes:
     * as the app asked (brt_perkins), and off at close (OFF). The runtime's PlatformBaseApp is not
     * such a handler, so EditPrompt's own changePerkinsMode does nothing for it. Without the
     * symbol, nothing. */
    void sync_perkins(bool off) noexcept {
        bool want;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            want = !off && perkins_asked;
            if (want == perkins_on) return;
            perkins_on = want;
        }
        try {
            void *proxy = nullptr;
            if (app) std::memcpy(&proxy, static_cast<char*>(app) + 0x100, sizeof proxy);
            auto force = reinterpret_cast<void(*)(void*,const bool&)>(dlsym(libraries[2],
                "_ZN8hwcommon21DBusActivityMngrProxy21forcePerkinsEmulationERKb"));
            if (proxy && force) force(proxy, want);
        } catch (...) {}
    }
    /* Set the FLAGS bits that MASK names. READ_ONLY: Document::setReadMode (the document's flag and
     * the prompt's read-only byte). CONFIRM_DELETE: the prompt's delete-confirmation byte.
     * BRACKETS: MultilineEditPrompt::setDisplayBeginEndBrackets, which moves the content's
     * coordinates, so the selection offset is measured again. */
    void doc_apply(Container &node, unsigned flags, unsigned mask) {
        void *doc = node.native.get();
        auto prompt = static_cast<unsigned char*>(node.doc_prompt);
        if (mask & BRT_DOC_READ_ONLY)
            symbol<void(*)(void*,bool)>(libraries[0], "_ZN8Document11setReadModeEb")(doc, flags & BRT_DOC_READ_ONLY);
        if (mask & BRT_DOC_CONFIRM_DELETE) prompt[profile->multiline_confirm] = (flags & BRT_DOC_CONFIRM_DELETE) ? 1 : 0;
        /* Six-dot braille: the content shows code points as raw cells, untranslated
         * (EditPrompt::setUseBrailleTable(false), as the stock braille editor sets it). */
        if (mask & BRT_DOC_BRAILLE)
            symbol<void(*)(void*,bool)>(libraries[0], "_ZN10EditPrompt18setUseBrailleTableEb")(prompt, !(flags & BRT_DOC_BRAILLE));
        /* Computer braille instead of the user's grade: BaseContent::setBrailleGradeOverride(0) on the
         * prompt's EditableContent (BaseContent is its first base), which every later text keeps, or
         * resetBrailleGradeOverride; then refreshEditableContent lays the shown text out again. */
        if (mask & BRT_DOC_COMPUTER) {
            void *content = doc_editable(prompt);
            if (flags & BRT_DOC_COMPUTER)
                symbol<void(*)(void*,int)>(RTLD_DEFAULT, "_ZN11BaseContent23setBrailleGradeOverrideE12BrailleGrade")(content, 0);
            else symbol<void(*)(void*)>(RTLD_DEFAULT, "_ZN11BaseContent25resetBrailleGradeOverrideEv")(content);
            symbol<void(*)(void*)>(RTLD_DEFAULT, "_ZN15EditableContent22refreshEditableContentEv")(content);
        }
        if (mask & BRT_DOC_BRACKETS) {
            DocSpan was = doc_span(node);
            DocMute mute(*this, node);
            symbol<void(*)(void*,bool)>(libraries[0], "_ZN19MultilineEditPrompt26setDisplayBeginEndBracketsEb")
                (prompt, flags & BRT_DOC_BRACKETS);
            doc_calibrate(node, was);
        }
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        node.doc_flags = (node.doc_flags & ~mask) | (flags & mask);
    }
    /* EnterValueContainer(parent, app, label, initial, confirm, cancel, forced braille, the
     * EditPromptBuilder's options...). A Container whose rows are the field (built by
     * EditPromptBuilder, so the device's own text input), a confirm row and a cancel row. Confirming
     * (the confirm row, or committing the field) calls its confirm std::function with the value;
     * cancelling (the cancel row, Exit, Exit while editing) calls its cancel one. Neither closes
     * the dialog by itself (Exit while editing only leaves edit mode), so both functions answer and
     * return to the parent, as for questions. It opens with the field in edit mode, its value
     * selected. Its vtable is kept. */
    /* EnterValueContainer::setValue(const string&, bool): const on 2.6 and 3.1, non-const on 3.0.1,
     * with the same calling convention. Null if LIBRARY has neither. */
    using ValueSetter = void(*)(const void*,const std::string&,bool);
    static ValueSetter value_setter(void *library) {
        auto set = reinterpret_cast<ValueSetter>(dlsym(library,
            "_ZNK19EnterValueContainer8setValueERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEb"));
        if (!set) set = reinterpret_cast<ValueSetter>(dlsym(library,
            "_ZN19EnterValueContainer8setValueERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEb"));
        return set;
    }
    /* A value dialog's confirm and cancel std::functions. Both run inside the firmware's dialog
     * code on the key thread, so nothing but thread cancellation may escape them, and both answer.
     * Confirming keeps VALUE (a value that cannot be kept answers as a cancel). Cancelling puts the
     * last confirmed value back in the field, which keeps what was typed, as text fields do. */
    void value_confirmed(const std::weak_ptr<Container> &owner, const std::string &value) {
        int32_t confirmed = 1;
        try {
            auto node = owner.lock();
            if (!node) return;
            std::lock_guard<std::recursive_mutex> lock(ui_mutex); node->answer = value;
        } catch (abi::__forced_unwind &) { throw; }
        catch (...) { std::fputs("native host: value dialog answer lost\n", stderr); confirmed = 0; }
        answer(owner, confirmed);
    }
    void value_cancelled(const std::weak_ptr<Container> &owner) {
        try {
            if (auto node = owner.lock()) {
                std::string value;
                { std::lock_guard<std::recursive_mutex> lock(ui_mutex); value = node->answer; }
                if (auto set = value_setter(libraries[0])) set(node->native.get(), value, true);
            }
        } catch (abi::__forced_unwind &) { throw; }
        catch (...) { std::fputs("native host: value dialog field not restored\n", stderr); }
        answer(owner, 0);
    }
    void create_value_now(uint64_t serial, uint32_t id, uint32_t parent, const std::string &label_text,
                          const std::string &initial, const std::string &confirm, const std::string &cancel, unsigned flags) {
        if (!profile->value_bytes) throw std::runtime_error("value dialog unavailable for this firmware profile");
        auto node = new_node(serial, id, ContainerKind::Value, parent);
        bool numeric = flags & BRT_TEXT_NUMERIC, silent = flags & BRT_TEXT_SILENT;
        alignas(4) unsigned char forced[12];
        forced_braille(flags, forced);
        void *p = ::operator new(profile->value_bytes);
        try {
            if (profile->hwlabel)
                symbol<void*(*)(void*,void*,void*,const void*,const std::string&,const void*,const void*,const void*,
                                bool,bool,bool,bool,int,std::string,bool,bool)>(libraries[0],
                    "_ZN19EnterValueContainerC1EP9ContainerP7BaseApp7HWLabelRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEES4_S4_St8optionalI17ForcedBrailleInfoEbbbbiSA_bb")
                    (p, parent_native(*node), app, make_hwlabel(label_text.c_str()), initial, make_hwlabel(confirm.c_str()),
                     make_hwlabel(cancel.c_str()), forced, numeric, false, silent, false, 0, std::string(), false, false);
            else
                symbol<void*(*)(void*,void*,void*,Shared,const std::string&,Shared,Shared,const void*,
                                bool,bool,bool,bool,int,std::string,bool,bool)>(libraries[0],
                    "_ZN19EnterValueContainerC1EP9ContainerP7BaseAppSt10shared_ptrI5LabelERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEES6_S6_St8optionalI17ForcedBrailleInfoEbbbbiSC_bb")
                    (p, parent_native(*node), app, label(label_text.c_str()), initial, label(confirm.c_str()),
                     label(cancel.c_str()), forced, numeric, false, silent, false, 0, std::string(), false, false);
        }
        catch (...) { ::operator delete(p); throw; }
        node->native = Shared(p, [](void *v){ dispose(v, 4); });
        std::weak_ptr<Container> owner = node;
        auto base = static_cast<char*>(p);
        *reinterpret_cast<std::function<void(const std::string&)>*>(base + profile->value_confirm) =
            [this, owner](const std::string &value) { value_confirmed(owner, value); };
        *reinterpret_cast<std::function<void()>*>(base + profile->value_cancel) = [this, owner] { value_cancelled(owner); };
        node->answer = initial;
        add_node(node);
    }
    /* FormDialog(title, parent, app, confirm, cancel): a Container for the app's rows and widgets,
     * which FormDialog::addPrompt puts before its confirm and cancel rows. Confirming calls its
     * confirm std::function (no setter; it answers and returns to the parent here, as for
     * questions); cancelling (the cancel row, Exit) closes it to the parent. Its vtable is copied
     * with root_table's hooks, text commits chaining to FormDialog::onValidate. */
    void create_form_now(uint64_t serial, uint32_t id, uint32_t parent, const std::string &title,
                         const std::string &confirm, const std::string &cancel) {
        if (!profile->form_bytes) throw std::runtime_error("form unavailable for this firmware profile");
        auto node = new_node(serial, id, ContainerKind::Form, parent);
        if (!form_table[2]) {
            auto source = symbol<void**>(libraries[0], "_ZTV10FormDialog");
            std::copy(source, source + 44, form_table.begin());
            original_form_validate = reinterpret_cast<void(*)(void*,void*,const std::wstring*)>(form_table[2]);
            form_table[2] = reinterpret_cast<void*>(form_validate);
            form_table[3] = root_table[3];      // root_discard (FormDialog keeps Container's)
            form_table[30] = root_table[30];    // root_focus
            form_table[33] = root_table[33];    // root_key
        }
        void *p = ::operator new(profile->form_bytes);
        try {
            if (profile->hwlabel)
                symbol<void*(*)(void*,const void*,void*,void*,const void*,const void*)>(libraries[0],
                    "_ZN10FormDialogC1ERK7HWLabelP9ContainerP7BaseAppS2_S2_")
                    (p, make_hwlabel(title.c_str()), parent_native(*node), app, make_hwlabel(confirm.c_str()), make_hwlabel(cancel.c_str()));
            else
                symbol<void*(*)(void*,const std::string&,void*,void*,Shared,Shared)>(libraries[0],
                    "_ZN10FormDialogC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP9ContainerP7BaseAppSt10shared_ptrI5LabelESE_")
                    (p, title, parent_native(*node), app, label(confirm.c_str()), label(cancel.c_str()));
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = form_table.data() + 2;
        node->native = Shared(p, [](void *v){ dispose(v, 4); });
        std::weak_ptr<Container> owner = node;
        *reinterpret_cast<std::function<void()>*>(static_cast<char*>(p) + profile->form_confirm) =
            [this, owner] { answer(owner, 1); };
        add_node(node);
    }
    /* A form cancelled by the user (key thread): answered 0. */
    void form_cancelled(const std::shared_ptr<Container> &node) {
        report({BRT_EVENT_ANSWERED, node->id, 0, 0});
    }
    /* DocumentReaderContainer(name, parent): the name is only a (silent) label; the BaseApp comes
     * from the parent. The whole text is loaded into its DocumentReaderPrompt, a read-only
     * EditPrompt, so the keymap's cursor moves (character, word, paragraph, top and bottom) work
     * across it; Exit closes it to the parent (Document::onDiscard -> close). Its content setters
     * take no lock, so the text is set before it is shown. */
    void create_document_now(uint64_t serial, uint32_t id, uint32_t parent, const std::string &name, const std::string &text) {
        if (!profile->document_bytes) throw std::runtime_error("document reader unavailable for this firmware profile");
        auto node = new_node(serial, id, ContainerKind::Document, parent);
        if (!document_table[2]) {
            auto source = symbol<void**>(libraries[0], "_ZTV23DocumentReaderContainer");
            if (static_cast<size_t>(profile->document_words) > document_table.size()) throw std::runtime_error("document vtable too large");
            std::copy(source, source + profile->document_words, document_table.begin());
            original_document_key = reinterpret_cast<bool(*)(void*,const void*)>(document_table[33]);
            document_table[33] = reinterpret_cast<void*>(document_key);
            original_document_focus = reinterpret_cast<void(*)(void*)>(document_table[30]);
            document_table[30] = reinterpret_cast<void*>(document_focus);
            document_table[16] = reinterpret_cast<void*>(document_next);
            document_table[17] = reinterpret_cast<void*>(document_previous);
        }
        void *p = ::operator new(profile->document_bytes);
        try {
            symbol<void*(*)(void*,const std::string&,void*)>(libraries[0],
                "_ZN23DocumentReaderContainerC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP9Container")
                (p, name, parent_native(*node));
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = document_table.data() + 2;
        node->native = Shared(p, [](void *v){ dispose(v, 4); });
        set_document_content(p, document_text(text), 0);
        add_node(node);
    }
    /* DocumentReaderContainer::setDocumentContent(text, toTop, chunkId). */
    void set_document_content(void *document, const std::string &text, int id) {
        symbol<void(*)(void*,const std::string&,bool,int)>(libraries[0],
            "_ZN23DocumentReaderContainer18setDocumentContentERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEbi")
            (document, text, true, id);
    }
    /* The firmware's editor moves by paragraph between line breaks: each line of the text is a
     * paragraph, and blank lines only separate them. */
    static std::string document_text(const std::string &text) {
        std::string out;
        for (size_t at = 0; at <= text.size();) {
            size_t end = text.find('\n', at);
            if (end == std::string::npos) end = text.size();
            std::string line = text.substr(at, end - at);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.find_first_not_of(" \t") != std::string::npos) {
                if (!out.empty()) out += '\n';
                out += line;
            }
            at = end + 1;
        }
        return out;
    }
    void set_document_now(Container &node, const std::string &text) {
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (current == node.native.get() || show == node.serial)
                throw std::runtime_error("document is showing; set its text before it is shown");
        }
        set_document_content(node.native.get(), document_text(text), 0);
    }
    /* PleaseWaitContainer(parent, message): a Container whose one row is a LoadingPrompt showing the
     * message, with a waiting animation and, once the app reports work, progress. The firmware's
     * own users show it while they work and close it with closeNormally; Exit closes it to the
     * parent (its onClose then calls a cancel std::function, which stays empty here). */
    void create_wait_now(uint64_t serial, uint32_t id, uint32_t parent, const std::string &message, unsigned flags) {
        if (!profile->wait_bytes) throw std::runtime_error("wait screen unavailable for this firmware profile");
        auto node = new_node(serial, id, ContainerKind::Wait, parent);
        if (!wait_table[2]) {
            auto source = symbol<void**>(libraries[0], "_ZTV19PleaseWaitContainer");
            if (static_cast<size_t>(profile->wait_words) > wait_table.size()) throw std::runtime_error("wait vtable too large");
            std::copy(source, source + profile->wait_words, wait_table.begin());
            original_wait_key = reinterpret_cast<bool(*)(void*,const void*)>(wait_table[33]);
            wait_table[33] = reinterpret_cast<void*>(wait_key);
        }
        void *p = ::operator new(profile->wait_bytes);
        try {
            bool percent = flags & BRT_WAIT_PERCENT, steps = flags & BRT_WAIT_STEP;
            if (profile->hwlabel)
                symbol<void*(*)(void*,void*,int,bool,bool,const void*)>(libraries[0], "_ZN19PleaseWaitContainerC1EP9ContaineribbRK7HWLabel")
                    (p, parent_native(*node), 0, percent, steps, make_hwlabel(message.c_str()));
            else
                symbol<void*(*)(void*,void*,int,bool,bool,Shared)>(libraries[0], "_ZN19PleaseWaitContainerC1EP9ContaineribbSt10shared_ptrI5LabelE")
                    (p, parent_native(*node), 0, percent, steps, label(message.c_str()));
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = wait_table.data() + 2;
        node->native = Shared(p, [](void *v){ dispose(v, 4); });
        /* 2.6's LoadingPrompt leaves its work counts uninitialized (and divides by the work to
         * do unguarded, so a stray 0 would raise SIGFPE in its animation thread): start both
         * firmwares at none of 1 done. */
        if (flags & BRT_WAIT_PERCENT) set_progress_now(*node, 0, 1);
        add_node(node);
    }
    /* PleaseWaitContainer::setMessage(label): LoadingPrompt::setWaitMsg. */
    void set_wait_now(Container &node, const std::string &message) {
        if (profile->hwlabel)
            symbol<void(*)(void*,const void*)>(libraries[0], "_ZN19PleaseWaitContainer10setMessageE7HWLabel")
                (node.native.get(), make_hwlabel(message.c_str()));
        else
            symbol<void(*)(void*,Shared)>(libraries[0], "_ZN19PleaseWaitContainer10setMessageESt10shared_ptrI5LabelE")
                (node.native.get(), label(message.c_str()));
    }
    /* Its LoadingPrompt's work to do and work done (setTotalWorkToDo / setTotalWorkDone), as
     * SystemSettings reports a download's progress. */
    void set_progress_now(Container &node, int done, int total) { loading_progress(progress_row(node), done, total); }
    void loading_progress(void *prompt, int done, int total) {
        symbol<void(*)(void*,int)>(libraries[0], "_ZN13LoadingPrompt16setTotalWorkToDoEi")(prompt, total);
        symbol<void(*)(void*,int)>(libraries[0], "_ZN13LoadingPrompt16setTotalWorkDoneEi")(prompt, done);
    }
    /* A LoadingPrompt's current step (setCurrentStepLabel). */
    void set_step_now(Container &node, const std::string &text) { loading_step(progress_row(node), text); }
    void loading_step(void *prompt, const std::string &text) {
        if (profile->hwlabel)
            symbol<void(*)(void*,const void*)>(libraries[0], "_ZN13LoadingPrompt19setCurrentStepLabelERK7HWLabel")(prompt, make_hwlabel(text.c_str()));
        else    /* 2.6 joins the step to the message as is; 3.1 joins label segments with a space */
            symbol<void(*)(void*,const std::string&)>(libraries[0],
                "_ZN13LoadingPrompt19setCurrentStepLabelERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE")
                (prompt, text.empty() || text.back() == ' ' ? text : text + ' ');
    }
    /* A standalone LoadingPrompt row in a list (not the wait screen's), for a background task's
     * progress. Built like the wait screen's, added like a status row; updated by its id. */
    void add_progress_now(Container &node, uint32_t id, const std::string &label_text, unsigned flags) {
        if (!profile->loading_bytes) throw std::runtime_error("progress row unavailable for this firmware profile");
        bool percent = flags & BRT_WAIT_PERCENT, steps = flags & BRT_WAIT_STEP;
        void *p = ::operator new(profile->loading_bytes);
        try {
            if (profile->hwlabel)
                symbol<void*(*)(void*,void*,const void*,int,bool,bool)>(libraries[0], "_ZN13LoadingPromptC1EP9ContainerRK7HWLabelibb")
                    (p, node.native.get(), make_hwlabel(label_text.c_str()), 0, percent, steps);
            else
                symbol<void*(*)(void*,void*,Shared,int,bool,bool)>(libraries[0], "_ZN13LoadingPromptC1EP9ContainerSt10shared_ptrI5LabelEibb")
                    (p, node.native.get(), label(label_text.c_str()), 0, percent, steps);
        }
        catch (...) { ::operator delete(p); throw; }
        *static_cast<void***>(p) = text_table(p);   // onFocus hook, like any field; its deleting dtor is word 4
        Shared prompt(p, [](void *v){ dispose(v, 2); });
        if (flags & BRT_WAIT_PERCENT) loading_progress(p, 0, 1);   // none done = 1%, as the wait screen
        add_prompt(node, prompt, [&] { node.progresses.push_back({p, id, prompt}); });
    }
    void *progress_prompt(Container &node, uint32_t id) {
        for (const auto &pr : node.progresses) if (pr.id == id) return pr.prompt;
        throw std::runtime_error("unknown progress row id");
    }
    void *progress_row(Container &node) {
        void *prompt = *reinterpret_cast<void**>(static_cast<char*>(node.native.get()) + profile->wait_progress);
        if (!prompt) throw std::runtime_error("wait screen has no progress row");
        return prompt;
    }
    /* Container::close() for the app: its parent becomes current if it is showing, and a pending
     * show of it is dropped. Nothing is reported: the app closed it. */
    void close_container_now(const std::shared_ptr<Container> &node) {
        std::shared_ptr<Container> parent; bool showing;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing || std::find(nodes.begin(), nodes.end(), node) == nodes.end()) return;
            if (!node->parent) throw std::runtime_error("container has no parent to return to");
            if (show == node->serial) show = 0;
            node->deadline = Clock::time_point{};
            parent = node->parent;
            showing = current == node->native.get();
        }
        if (showing) set_current(*parent);
    }
    /* System dialogs (brt_system_dialog): the bus, the dialogs waiting for an answer in the order
     * asked (the centre's answer signals name the app, not the dialog, and it shows them in turn).
     * Opening thread only. */
    SystemBus system_bus;
    uint32_t next_system = 0;
    std::deque<uint32_t> waiting;
    /* The name the firmware gives the notification centre for this app, as its toasts do: the
     * Notifier's (BaseProcess::getDbusNotifier()), a std::string at +4 on both profiles. */
    std::string notifier_name() {
        auto notifier = symbol<void*(*)(void*)>(RTLD_DEFAULT, "_ZN8hwcommon11BaseProcess15getDbusNotifierEv")(app);
        if (!notifier) throw std::runtime_error("notification centre unavailable");
        return *reinterpret_cast<const std::string*>(static_cast<char*>(notifier) + 4);
    }
    /* Answers to the app's system dialogs, reported as SYSTEM events. */
    void pump_system() {
        if (!system_bus.connection) return;
        system_bus.poll();
        for (auto &[id, why] : system_bus.failed) {     // the centre refused it: no answer is coming
            waiting.erase(std::remove(waiting.begin(), waiting.end(), id), waiting.end());
            report({BRT_EVENT_SYSTEM, BRT_NO_PARENT, id, -1});
        }
        system_bus.failed.clear();
        std::string name;
        auto answers = std::move(system_bus.answers); system_bus.answers.clear();
        for (auto &answer : answers) {
            if (name.empty()) name = notifier_name();
            if (answer.app != name) continue;
            if (waiting.empty()) continue;
            uint32_t uid = waiting.front(); waiting.pop_front();
            report({BRT_EVENT_SYSTEM, BRT_NO_PARENT, uid, answer.yes ? 1 : 0});
        }
    }
    /* BaseApp::displayToast(label, feedback, queue, logging): the firmware's notification centre
     * (com.humanware.app.notification) shows it over whatever is current, for this app. */
    void toast_now(const std::string &text, int sound, int queue, int logging) {
        if (profile->hwlabel)
            symbol<void(*)(void*,const void*,int,int,int)>(libraries[0],
                "_ZN7BaseApp12displayToastERK7HWLabel12FeedbackTypeN13Notifications5QueueENS4_7LoggingE")
                (app, make_hwlabel(text.c_str()), sound, queue, logging);
        else {
            Shared message = label(text.c_str());
            symbol<void(*)(void*,const Shared*,int,int,int)>(libraries[0],
                "_ZN7BaseApp12displayToastERKSt10shared_ptrI5LabelE12FeedbackTypeN13Notifications5QueueENS6_7LoggingE")
                (app, &message, sound, queue, logging);
        }
    }
    /* ID resolved as the firmware resolves a label for braille (HWLabel / Label::getBrailleString,
     * from the "br" catalog) or for speech (getTTSString, which prefers "br_tts", the spoken
     * wording: "U S B" rather than "usb"), in the device's language. Text that is not a message id
     * comes back as it is. */
    std::string translate_now(const std::string &id, bool speech) {
        if (profile->hwlabel) {
            void *l = make_hwlabel(id.c_str());
            struct Free { void *p; ~Free() { dispose(p, 1); } } free_label{l};   // its deleting destructor
            return symbol<std::string(*)(const void*)>(libraries[2], speech
                ? "_ZNK7HWLabel12getTTSStringB5cxx11Ev" : "_ZNK7HWLabel16getBrailleStringB5cxx11Ev")(l);
        }
        Shared l = label(id.c_str());
        if (speech)     /* true would append a speech-engine pause tag ("\\pau=300\\") */
            return symbol<std::string(*)(const void*,bool)>(libraries[2], "_ZNK5Label12getTTSStringB5cxx11Eb")(l.get(), false);
        return symbol<std::string(*)(const void*)>(libraries[2], "_ZNK5Label16getBrailleStringB5cxx11Ev")(l.get());
    }
    /* Make a container current (at the next poll, see flush). A message's timeout starts and a
     * dialog's sound plays when it is shown, as with the firmware's own. */
    void show_now(const std::shared_ptr<Container> &node) {
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        show = node->serial;
    }
    void shown(Container &node) {
        int sound;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (node.kind == ContainerKind::Message && node.timeout_ms)
                node.deadline = Clock::now() + std::chrono::milliseconds(node.timeout_ms);
            sound = node.feedback;
        }
        feedback(sound);
    }
    /* A message is dismissed by any key but panning (as a non-blocking MessageDialog is), on the
     * key thread. Releases and the duplicate raw type-0 reports pass through. */
    bool message_key(const std::shared_ptr<Container> &node, const void *event) {
        if (!event || node->kind != ContainerKind::Message) return false;
        std::array<uint32_t,5> raw{}; std::memcpy(raw.data(), event, 20);
        if ((raw[0] != 1 && raw[0] != 2) || (raw[1] != 1 && raw[1] != 255)) return false;
        if (raw[0] == 2) {
            char prompt_command[96]{};
            if (resolve(event, "Prompt", prompt_command, sizeof prompt_command) < 0) return false;
            if (!std::strcmp(prompt_command, "PanLeft") || !std::strcmp(prompt_command, "PanRight")) return false;
        }
        close_to_parent(node, {BRT_EVENT_CLOSED, node->id, 0, BRT_CLOSED_BY_USER});
        return true;
    }
    /* The keymap command a key event resolves to in CONTEXT, or -1. */
    int resolve(const void *event, const char *context, char *out, size_t size) {
        if (!combination_ctor || !combination_destroy || !command) return -1;
        alignas(4) unsigned char combo[24]{};
        combination_ctor(combo, event);
        struct Cleanup { void *p; void(*destroy)(void*); ~Cleanup(){destroy(p);} } cleanup{combo,combination_destroy};
        return command(app, combo, context, out, size);
    }
    bool is_exit(const void *event) {
        if (!event) return false;
        std::array<uint32_t,5> raw{}; std::memcpy(raw.data(), event, 20);
        if (raw[0] != 2 || (raw[1] != 1 && raw[1] != 255)) return false;
        char name[96]{};
        return resolve(event, "Container", name, sizeof name) >= 0 && !std::strcmp(name, "Exit");
    }
    /* Messages past their timeout close to their parent (reported as closed by timeout). */
    void expire_messages() {
        std::vector<std::shared_ptr<Container>> due;
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (closing || native_depth || focus_transition) return;
            auto now = Clock::now();
            for (const auto &node : nodes)
                if (node->kind == ContainerKind::Message && node->deadline != Clock::time_point{} && node->deadline <= now)
                    due.push_back(node);
        }
        for (const auto &node : due) close_to_parent(node, {BRT_EVENT_CLOSED, node->id, 0, BRT_CLOSED_BY_TIMEOUT});
    }
    /* Apply queued updates while no native callback is in flight. Vendor hooks never wait on
     * this, so it cannot deadlock against a vendor thread; a key dispatch that starts mid-update
     * is serialized by the toolkit's own Container/Prompt mutexes. Returns true when the queue is
     * empty. Expired retired objects are destroyed here, outside ui_mutex, and only while one of
     * the runtime's own nodes is current: a choice's selection list (a firmware sub-Container)
     * holds a raw pointer back to its prompt until it closes. Once the queue is empty, a container
     * shown meanwhile is made current, when MAKE_CURRENT is set. The polls do this, not each
     * request, so rows and widgets an app adds in the same turn are in place before it is first
     * drawn and spoken. */
    bool flush(bool make_current = true) {
        expire_messages();
        for (;;) {
            std::function<void()> op;
            std::vector<Shared> expired;
            std::shared_ptr<Container> showing;
            {
                std::lock_guard<std::recursive_mutex> lock(ui_mutex);
                if (closing) { pending.clear(); return true; }
                if (native_depth || focus_transition) return pending.empty();
                auto cutoff = Clock::now() - std::chrono::seconds(10);
                while ((!running || current_is_ours()) && !retired.empty() && retired.front().second < cutoff) {
                    expired.push_back(std::move(retired.front().first));
                    retired.erase(retired.begin());
                }
                if (pending.empty()) {
                    if (!show || !running || !make_current) return true;
                    for (const auto &node : nodes) if (node->serial == show) showing = node;
                    show = 0;
                    if (!showing || showing->native.get() == current) return true;
                } else {
                    op = std::move(pending.front().op);
                    pending.erase(pending.begin());
                }
            }
            expired.clear();
            if (showing) {
                try { set_current(*showing); shown(*showing); }
                catch (const std::exception &e) {
                    std::lock_guard<std::recursive_mutex> lock(ui_mutex);
                    if (apply_error.empty()) apply_error = e.what();
                }
                return true;
            }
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
    bool drain(bool make_current = true) {
        bool done = flush(make_current);
        std::lock_guard<std::recursive_mutex> lock(ui_mutex);
        if (!apply_error.empty()) {
            std::string message = std::move(apply_error); apply_error.clear();
            throw std::runtime_error("live update failed: " + message);
        }
        return done;
    }
    /* 0 applied, 1 queued (a later brt_poll applies it), -1 if applying it failed. */
    int enqueue(std::function<void()> op, uint64_t node = 0, bool widget = false) {
        {
            std::lock_guard<std::recursive_mutex> lock(ui_mutex);
            if (pending.size() >= 256) throw std::runtime_error("live update queue full");
            pending.push_back({node, widget, std::move(op)});
        }
        return drain(false) ? 0 : 1;
    }
    /* A widget operation on the node with SERIAL; dropped if that node has closed meanwhile. */
    int enqueue_on(uint64_t serial, std::function<void(const std::shared_ptr<Container>&)> op) {
        return enqueue([this, serial, op = std::move(op)] {
            if (auto node = node_by_serial(serial)) op(node);
        }, serial, true);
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
        sync_perkins(true);
        if (app) symbol<void(*)(void*)>(libraries[0], "_ZN7BaseApp21unsetCurrentContainerEv")(app);
        /* Drop the SDK's own prompt references before the root, so live prompts are destroyed by
         * their Container and retired ones here, both while Container and app are alive. */
        pending.clear();
        for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
            auto &node = **it;
            node.actions.clear(); node.toggles.clear(); node.texts.clear(); node.choices.clear(); node.statuses.clear();
            for (auto &pr : node.progresses) stop_progress(pr.prompt);
            node.progresses.clear();
        }
        retired.clear();
        while (nodes.size() > 1) nodes.pop_back();   // created Containers, newest first
        nodes.clear();
        root.reset();
        if (app) dispose(app, 5);
        app = nullptr;
        connection.reset();
        if (display_fd >= 0) close(display_fd);
        if (wake_fd >= 0) close(wake_fd);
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
        self->poll_data = symbol<void(*)(BrtRuntime::PollData*, const void*)>(self->libraries[3],
            "_ZNK5sdbus8internal10Connection20getEventLoopPollDataEv");
        self->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (self->wake_fd < 0) throw std::runtime_error("eventfd failed");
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
        self->nodes.front()->native = self->root;
        auto table = symbol<void**>(self->libraries[0], "_ZTV11BasicAction");
        std::copy(table, table + self->profile->action_words, self->action_table.begin());
        self->action_table[3] = symbol<void*>(self->libraries[0], "_ZN6PromptD1Ev");
        self->action_table[4] = symbol<void*>(self->libraries[0], "_ZN6PromptD0Ev");
        self->action_table[self->profile->activate_slot] = reinterpret_cast<void*>(BrtRuntime::activate);
        self->action_focus = reinterpret_cast<void(*)(void*)>(self->action_table[12]);
        self->action_table[12] = reinterpret_cast<void*>(BrtRuntime::prompt_focus);
        self->current_container = symbol<void*(*)(void*)>(self->libraries[0], "_ZN7BaseApp19getCurrentContainerEv");
        self->translation_revision = symbol<const uint32_t*>(self->libraries[0], "_ZN9Container17lazyInvalidateInxE");
        self->pumped_revision = __atomic_load_n(self->translation_revision, __ATOMIC_RELAXED);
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
using Container = BrtRuntime::Container;
using ContainerKind = BrtRuntime::ContainerKind;
using Kind = BrtRuntime::Kind;
/* A list container as applied (for value queries). */
static std::shared_ptr<Container> applied_list(BrtRuntime *self, uint32_t id) {
    std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
    for (const auto &node : self->nodes) if (node->id == id) {
        if (node->kind != ContainerKind::List && node->kind != ContainerKind::Form)
            throw std::runtime_error("only list containers and forms hold rows and widgets");
        return node;
    }
    throw std::runtime_error("unknown container id");
}
/* Validate a widget request against CONTAINER's projection (under ui_mutex) and return its serial. */
template <typename F> static uint64_t on_list(BrtRuntime *self, uint32_t container, F check) {
    std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
    auto &node = self->projected_list(container);
    check(node);
    return node.serial;
}
/* A safety ceiling against a corrupt request, not a firmware limit: the Container is a dynamic list
 * (the firmware's own file manager and menus hold large lists) and first-letter navigation is an
 * O(1) cursor move over the existing rows, so a full package list (a few thousand) navigates fine.
 * Only building the list pays a per-row cost, once on entry. Kept well above any real repo set. */
static constexpr size_t MAX_ROWS = 16384;
static std::vector<std::pair<uint32_t,std::string>> copy_rows(const BrtRow *rows, size_t count) {
    if ((!rows && count) || count > MAX_ROWS) throw std::runtime_error("invalid rows");
    std::vector<std::pair<uint32_t,std::string>> copy; copy.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        if (!rows[i].label) throw std::runtime_error("missing row label");
        copy.emplace_back(rows[i].id, rows[i].label);
    }
    return copy;
}
extern "C" int brt_set_rows(BrtRuntime *self, uint32_t container, const BrtRow *rows, size_t count) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid rows");
        auto copy = copy_rows(rows, count);
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &node) {
            if (node.kind == ContainerKind::Form) throw std::runtime_error("a form's rows are inserted one at a time");
            /* A new row set clears the container's widgets too, so it supersedes its queued widget
             * updates. */
            self->pending.erase(std::remove_if(self->pending.begin(), self->pending.end(),
                [&](const BrtRuntime::Pending &op) { return op.widget && op.node == node.serial; }), self->pending.end());
            node.items.clear();
            for (const auto &row : copy) node.items.push_back({Kind::Action, row.first, 0});
        });
        return self->enqueue_on(serial, [self, copy = std::move(copy)](const std::shared_ptr<Container> &node) {
            self->rebuild_rows(*node, copy);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_label(BrtRuntime *self, uint32_t container, size_t row, const char *text) {
    try {
        error.clear(); if (!self || !text) throw std::runtime_error("invalid row label");
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &node) {
            if (row >= node.items.size()) throw std::runtime_error("invalid row label");
            if (node.items[row].kind != Kind::Action) throw std::runtime_error("not an action row");
        });
        return self->enqueue_on(serial, [self, row, value = std::string(text)](const std::shared_ptr<Container> &node) {
            self->set_label_now(*node, row, value);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_add_toggle(BrtRuntime *self, uint32_t container, uint32_t id, const char *label,
                              const char *on_label, const char *off_label, int initial) {
    try {
        error.clear();
        if (!self || !label || !on_label || !off_label) throw std::runtime_error("invalid toggle row");
        self->check();
        if (!self->profile->toggle_bytes) throw std::runtime_error("toggle widget unavailable for this firmware profile");
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &) {
            self->project(container, Kind::Toggle, id);
        });
        return self->enqueue_on(serial, [self, id, text = std::string(label), on = std::string(on_label),
                                         off = std::string(off_label), first = initial != 0](const std::shared_ptr<Container> &node) {
            self->add_toggle_now(*node, id, text, on, off, first);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_toggle(BrtRuntime *self, uint32_t container, uint32_t id, int state) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid toggle update");
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &) {
            if (!self->projected(container, Kind::Toggle, id)) throw std::runtime_error("unknown toggle id");
        });
        return self->enqueue_on(serial, [self, id, on = state != 0](const std::shared_ptr<Container> &node) {
            self->set_toggle_now(*node, id, on);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* Whether this list, when it is the root (parentless), handles Exit itself. Exit is then reported
 * as BRT_EVENT_EXIT (-> BREAD_EVENT_BACK) while the app stays open, instead of the firmware closing
 * the app to the device menu. An app that renders its own pages on the root list sets this on the pages
 * it can go back from, and clears it on its top page (where Exit should leave the app). */
extern "C" int brt_set_can_back(BrtRuntime *self, uint32_t container, int can_back) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid container");
        self->check();
        uint64_t serial = on_list(self, container, [](BrtRuntime::ProjectedContainer &) {});
        return self->enqueue_on(serial, [self, on = can_back != 0](const std::shared_ptr<Container> &node) {
            node->can_back = on;
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_keys(BrtRuntime *self, uint32_t container, const uint32_t *codes, size_t count, unsigned flags) {
    try {
        error.clear(); if (!self || (!codes && count) || count > 1024 || (flags & ~1u)) throw std::runtime_error("invalid keys");
        self->check();
        std::vector<uint32_t> keys(codes, codes + count);
        uint64_t serial;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            auto node = self->find_projected_container(container);
            if (!node) throw std::runtime_error("unknown container id");
            using Kind = BrtRuntime::ContainerKind;
            if (node->kind == Kind::Surface || node->kind == Kind::Editor || node->kind == Kind::Value)
                throw std::runtime_error("a surface, editor or value dialog takes no keys");
            serial = node->serial;
        }
        return self->enqueue_on(serial, [keys = std::move(keys), flags](const std::shared_ptr<Container> &node) {
            node->keys = keys; node->key_flags = flags;
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_key_command(BrtRuntime *self, uint32_t code, const char *context, char *out, size_t size) {
    try {
        error.clear(); if (!self || !context || !*context || !out || !size) throw std::runtime_error("invalid key lookup");
        self->check();
        *out = 0;
        /* A Keys::Event as the input service sends it: a braille character (U+28xx, the 0x10000 bit
         * as the firmware sets it) is a character press, anything else a combination. */
        uint32_t type = (code & ~0x100ffu) == 0x2800 ? 1 : 2;
        uint32_t event[5] = {type, type == 1 ? 1u : 255u, 0, code, 1};
        int result = self->resolve(event, context, out, size);
        if (result < 0) throw std::runtime_error("key lookup unavailable");
        return result;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_input_command(BrtRuntime *self, const BrtInput *input, const char *context, char *out, size_t size) {
    try {
        error.clear(); if (!self || !input || !context || !*context || !out || !size) throw std::runtime_error("invalid key lookup");
        self->check();
        *out = 0;
        if ((input->kind != BRT_INPUT_COMMAND && input->kind != BRT_INPUT_RAW) || (input->type != 1 && input->type != 2))
            throw std::runtime_error("not a key input");
        /* The Keys::Event as it arrived (its words 2 and 4 as BrtInput keeps them). */
        uint32_t event[5] = {input->type, input->state, input->aux, input->value, input->source};
        int result = self->resolve(event, context, out, size);
        if (result < 0) throw std::runtime_error("key lookup unavailable");
        return result;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_cursor(BrtRuntime *self, uint32_t container, size_t index) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid cursor row");
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &node) {
            if (index >= node.items.size() + (node.kind == ContainerKind::Form ? 2 : 0))
                throw std::runtime_error("invalid cursor row");
        });
        return self->enqueue_on(serial, [self, index](const std::shared_ptr<Container> &node) {
            self->set_cursor_now(*node, index);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_insert_row(BrtRuntime *self, uint32_t container, size_t index, uint32_t id, const char *label) {
    try {
        error.clear(); if (!self || !label) throw std::runtime_error("invalid row");
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &node) {
            /* A form's action rows go among its widgets, before its confirm and cancel rows. */
            if (index > node.items.size() || node.items.size() >= MAX_ROWS) throw std::runtime_error("invalid row");
            node.items.insert(node.items.begin() + static_cast<long>(index), {Kind::Action, id, 0});
        });
        return self->enqueue_on(serial, [self, index, id, text = std::string(label)](const std::shared_ptr<Container> &node) {
            self->insert_row_now(*node, index, id, text);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_remove_row(BrtRuntime *self, uint32_t container, size_t index) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid row");
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &node) {
            if (index >= node.items.size()) throw std::runtime_error("invalid row");
            node.items.erase(node.items.begin() + static_cast<long>(index));
        });
        return self->enqueue_on(serial, [self, index](const std::shared_ptr<Container> &node) {
            self->remove_row_now(*node, index);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_move_row(BrtRuntime *self, uint32_t container, size_t from, size_t to) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid row");
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &node) {
            if (from >= node.items.size() || to >= node.items.size()) throw std::runtime_error("invalid row");
            auto item = node.items[from];
            node.items.erase(node.items.begin() + static_cast<long>(from));
            node.items.insert(node.items.begin() + static_cast<long>(to), item);
        });
        return self->enqueue_on(serial, [self, from, to](const std::shared_ptr<Container> &node) {
            self->move_row_now(*node, from, to);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_toggle_state(BrtRuntime *self, uint32_t container, uint32_t id) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid toggle query");
        self->check();
        auto node = applied_list(self, container);
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        for (const auto &toggle : node->toggles) if (toggle.id == id)
            return *(static_cast<unsigned char*>(toggle.prompt) + self->profile->toggle_value) ? 1 : 0;
        throw std::runtime_error("unknown toggle id");
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* Known text flags, with at most one forced braille grade. */
static bool text_flags_valid(unsigned flags) {
    unsigned grades = flags & (BRT_TEXT_COMPUTER_BRAILLE | BRT_TEXT_UNCONTRACTED | BRT_TEXT_CONTRACTED);
    return !(flags & ~(BRT_TEXT_SILENT | BRT_TEXT_NUMERIC | grades)) && !(grades & (grades - 1));
}
extern "C" int brt_add_text(BrtRuntime *self, uint32_t container, uint32_t id, const char *label, const char *initial,
                            unsigned flags) {
    try {
        error.clear();
        if (!self || !label || !initial || !text_flags_valid(flags))
            throw std::runtime_error("invalid text field");
        self->check();
        if (!self->profile->edit_bytes) throw std::runtime_error("text field unavailable for this firmware profile");
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &) {
            self->project(container, Kind::Text, id);
        });
        return self->enqueue_on(serial, [self, id, text = std::string(label), value = std::string(initial), flags]
                                (const std::shared_ptr<Container> &node) {
            self->add_text_now(*node, id, text, value, flags);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_text(BrtRuntime *self, uint32_t container, uint32_t id, const char *value) {
    try {
        error.clear(); if (!self || !value) throw std::runtime_error("invalid text update");
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &) {
            if (!self->projected(container, Kind::Text, id)) throw std::runtime_error("unknown text field id");
        });
        return self->enqueue_on(serial, [self, id, text = std::string(value)](const std::shared_ptr<Container> &node) {
            self->set_text_now(*node, id, text);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_text_value(BrtRuntime *self, uint32_t container, uint32_t id, char *buffer, size_t size) {
    try {
        error.clear(); if (!self || (!buffer && size)) throw std::runtime_error("invalid text query");
        self->check();
        auto node = applied_list(self, container);
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        for (const auto &text : node->texts) if (text.id == id) {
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
extern "C" int brt_add_choice(BrtRuntime *self, uint32_t container, uint32_t id, const char *label,
                              const char *const *options, size_t count, size_t initial) {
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
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &) {
            self->project(container, Kind::Choice, id, count);
        });
        return self->enqueue_on(serial, [self, id, text = std::string(label), values = std::move(values), initial]
                                (const std::shared_ptr<Container> &node) {
            self->add_choice_now(node, id, text, values, initial);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_choice(BrtRuntime *self, uint32_t container, uint32_t id, size_t index) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid choice update");
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &) {
            auto choice = self->find_projected(container, Kind::Choice, id);
            if (!choice) throw std::runtime_error("unknown choice id");
            if (index >= choice->count) throw std::runtime_error("invalid choice index");
        });
        return self->enqueue_on(serial, [self, id, index](const std::shared_ptr<Container> &node) {
            self->set_choice_now(*node, id, index);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_choice_value(BrtRuntime *self, uint32_t container, uint32_t id) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid choice query");
        self->check();
        auto node = applied_list(self, container);
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        for (const auto &choice : node->choices) if (choice.id == id) return static_cast<int>(choice.index);
        throw std::runtime_error("unknown choice id");
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* Project a new container (validated now), then queue its construction. On a failed build the
 * projection is withdrawn so later requests are not validated against one that never was. */
static int create_container(BrtRuntime *self, uint32_t id, ContainerKind kind, uint32_t parent,
                            std::function<void(uint64_t)> build) {
    uint64_t serial;
    {
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        serial = self->project_container(id, kind, parent);
    }
    return self->enqueue([self, serial, build = std::move(build)] {
        try { build(serial); }
        catch (...) {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            auto &list = self->projected_containers;
            list.erase(std::remove_if(list.begin(), list.end(),
                [&](const BrtRuntime::ProjectedContainer &p) { return p.serial == serial; }), list.end());
            throw;
        }
    }, serial);
}
extern "C" int brt_create_container(BrtRuntime *self, uint32_t id, uint32_t parent, const char *name) {
    try {
        error.clear(); if (!self || !name) throw std::runtime_error("invalid container");
        self->check();
        return create_container(self, id, ContainerKind::List, parent, [self, id, parent, text = std::string(name)](uint64_t serial) {
            self->create_list_now(serial, id, parent, text);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_create_surface(BrtRuntime *self, uint32_t id, uint32_t parent, unsigned flags) {
    try {
        error.clear(); if (!self || (flags & ~127u)) throw std::runtime_error("invalid surface");
        self->check();
        return create_container(self, id, ContainerKind::Surface, parent, [self, id, parent, flags](uint64_t serial) {
            self->create_surface_now(serial, id, parent, flags);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_create_message(BrtRuntime *self, uint32_t id, uint32_t parent, const char *text,
                                  unsigned timeout_ms, int feedback) {
    try {
        error.clear(); if (!self || !text || feedback < 0) throw std::runtime_error("invalid message");
        self->check();
        return create_container(self, id, ContainerKind::Message, parent,
                                [self, id, parent, message = std::string(text), timeout_ms, feedback](uint64_t serial) {
            self->create_message_now(serial, id, parent, message, timeout_ms, feedback);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_create_question(BrtRuntime *self, uint32_t id, uint32_t parent, const char *question,
                                   const char *confirm, const char *cancel, int feedback) {
    try {
        error.clear();
        if (!self || !question || !confirm || !cancel || !*confirm || !*cancel || feedback < 0)
            throw std::runtime_error("invalid question");
        self->check();
        if (!self->profile->question_bytes) throw std::runtime_error("question dialog unavailable for this firmware profile");
        return create_container(self, id, ContainerKind::Question, parent,
                                [self, id, parent, text = std::string(question), yes = std::string(confirm),
                                 no = std::string(cancel), feedback](uint64_t serial) {
            self->create_question_now(serial, id, parent, text, yes, no, feedback);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_create_ask_choice(BrtRuntime *self, uint32_t id, uint32_t parent, const char *name,
                                     const BrtRow *rows, size_t count, size_t initial) {
    try {
        error.clear();
        if (!self || !name || !count || initial >= count) throw std::runtime_error("invalid choice dialog");
        auto copy = copy_rows(rows, count);
        self->check();
        return create_container(self, id, ContainerKind::AskChoice, parent,
                                [self, id, parent, text = std::string(name), copy = std::move(copy), initial](uint64_t serial) {
            self->create_ask_choice_now(serial, id, parent, text, copy, initial);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_add_progress(BrtRuntime *self, uint32_t container, uint32_t id, const char *label, unsigned flags) {
    try {
        error.clear();
        if (!self || !label || (flags & ~unsigned(BRT_WAIT_PERCENT | BRT_WAIT_STEP))) throw std::runtime_error("invalid progress row");
        self->check();
        if (!self->profile->loading_bytes) throw std::runtime_error("progress row unavailable for this firmware profile");
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &) { self->project(container, Kind::Progress, id); });
        return self->enqueue_on(serial, [self, id, text = std::string(label), flags](const std::shared_ptr<Container> &node) {
            self->add_progress_now(*node, id, text, flags);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* Update a progress row's work (DONE of TOTAL, shown as a percentage) and, when STEP is not null,
 * its current step. */
extern "C" int brt_update_progress(BrtRuntime *self, uint32_t container, uint32_t id, unsigned done, unsigned total, const char *step) {
    try {
        error.clear();
        if (!self || !total || done > total || total > INT32_MAX) throw std::runtime_error("invalid progress");
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &) {
            if (!self->projected(container, Kind::Progress, id)) throw std::runtime_error("unknown progress row id");
        });
        return self->enqueue_on(serial, [self, id, done, total, step = step ? std::string(step) : std::string(), set = step != nullptr]
                                (const std::shared_ptr<Container> &node) {
            void *p = self->progress_prompt(*node, id);
            self->loading_progress(p, static_cast<int>(done), static_cast<int>(total));
            if (set) self->loading_step(p, step);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_add_status(BrtRuntime *self, uint32_t container, uint32_t id, const char *text, unsigned flags) {
    try {
        error.clear(); if (!self || !text || (flags & ~unsigned(BRT_STATUS_DIFF))) throw std::runtime_error("invalid status row");
        self->check();
        bool diff = flags & BRT_STATUS_DIFF;
        if (diff ? !self->profile->diff_bytes : !self->profile->status_bytes)
            throw std::runtime_error(diff ? "diff status rows unavailable for this firmware profile"
                                          : "status rows unavailable for this firmware profile");
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &) {
            self->project(container, Kind::Status, id);
        });
        return self->enqueue_on(serial, [self, id, label = std::string(text), diff](const std::shared_ptr<Container> &node) {
            self->add_status_now(*node, id, label, diff);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_status(BrtRuntime *self, uint32_t container, uint32_t id, const char *text, int announce) {
    try {
        error.clear(); if (!self || !text) throw std::runtime_error("invalid status update");
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &) {
            if (!self->projected(container, Kind::Status, id)) throw std::runtime_error("unknown status row id");
        });
        return self->enqueue_on(serial, [self, id, label = std::string(text), on = announce != 0](const std::shared_ptr<Container> &node) {
            self->set_status_now(*node, id, label, on);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_create_document(BrtRuntime *self, uint32_t id, uint32_t parent, const char *name, const char *text) {
    try {
        error.clear(); if (!self || !name || !text) throw std::runtime_error("invalid document");
        self->check();
        if (!self->profile->document_bytes) throw std::runtime_error("document reader unavailable for this firmware profile");
        return create_container(self, id, ContainerKind::Document, parent,
                                [self, id, parent, label = std::string(name), content = std::string(text)](uint64_t serial) {
            self->create_document_now(serial, id, parent, label, content);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_document(BrtRuntime *self, uint32_t id, const char *text) {
    try {
        error.clear(); if (!self || !text) throw std::runtime_error("invalid document");
        self->check();
        uint64_t serial;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            auto node = self->find_projected_container(id);
            if (!node) throw std::runtime_error("unknown container id");
            if (node->kind != ContainerKind::Document) throw std::runtime_error("not a document");
            serial = node->serial;
        }
        return self->enqueue_on(serial, [self, content = std::string(text)](const std::shared_ptr<Container> &node) {
            self->set_document_now(*node, content);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_create_wait(BrtRuntime *self, uint32_t id, uint32_t parent, const char *message, unsigned flags) {
    try {
        error.clear();
        if (!self || !message || (flags & ~unsigned(BRT_WAIT_PERCENT | BRT_WAIT_STEP))) throw std::runtime_error("invalid wait screen");
        self->check();
        if (!self->profile->wait_bytes) throw std::runtime_error("wait screen unavailable for this firmware profile");
        return create_container(self, id, ContainerKind::Wait, parent, [self, id, parent, text = std::string(message), flags](uint64_t serial) {
            self->create_wait_now(serial, id, parent, text, flags);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* The serial of container ID, which must be of KIND (WHAT names it in the error). */
static uint64_t projected_of(BrtRuntime *self, uint32_t id, ContainerKind kind, const char *what) {
    std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
    auto node = self->find_projected_container(id);
    if (!node) throw std::runtime_error("unknown container id");
    if (node->kind != kind) throw std::runtime_error(what);
    return node->serial;
}
extern "C" int brt_set_wait(BrtRuntime *self, uint32_t id, const char *message) {
    try {
        error.clear(); if (!self || !message) throw std::runtime_error("invalid wait screen");
        self->check();
        uint64_t serial = projected_of(self, id, ContainerKind::Wait, "not a wait screen");
        return self->enqueue_on(serial, [self, text = std::string(message)](const std::shared_ptr<Container> &node) {
            self->set_wait_now(*node, text);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_progress(BrtRuntime *self, uint32_t id, unsigned done, unsigned total) {
    try {
        error.clear();
        if (!self || !total || done > total || total > INT32_MAX) throw std::runtime_error("invalid progress");
        self->check();
        uint64_t serial = projected_of(self, id, ContainerKind::Wait, "not a wait screen");
        return self->enqueue_on(serial, [self, done, total](const std::shared_ptr<Container> &node) {
            self->set_progress_now(*node, static_cast<int>(done), static_cast<int>(total));
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_step(BrtRuntime *self, uint32_t id, const char *text) {
    try {
        error.clear(); if (!self || !text) throw std::runtime_error("invalid step");
        self->check();
        uint64_t serial = projected_of(self, id, ContainerKind::Wait, "not a wait screen");
        return self->enqueue_on(serial, [self, step = std::string(text)](const std::shared_ptr<Container> &node) {
            self->set_step_now(*node, step);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_close_container(BrtRuntime *self, uint32_t id) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid container");
        self->check();
        uint64_t serial;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            auto node = self->find_projected_container(id);
            if (!node) throw std::runtime_error("unknown container id");
            if (node->parent == BRT_NO_PARENT) throw std::runtime_error("container has no parent to return to");
            serial = node->serial;
        }
        return self->enqueue([self, serial] {
            if (auto node = self->node_by_serial(serial)) self->close_container_now(node);
        }, serial);
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_translate(BrtRuntime *self, const char *id, int speech, char *buffer, size_t size) {
    try {
        error.clear(); if (!self || !id || (!buffer && size)) throw std::runtime_error("invalid translation");
        self->check();
        std::string text = self->translate_now(id, speech != 0);
        if (text.size() > INT32_MAX) throw std::runtime_error("translation too long");
        if (size) {
            size_t n = std::min(text.size(), size - 1);
            std::memcpy(buffer, text.data(), n); buffer[n] = 0;
        }
        return static_cast<int>(text.size());
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_toast(BrtRuntime *self, const char *text, int feedback, unsigned flags) {
    try {
        error.clear();
        if (!self || !text || feedback < 0 || (flags & ~unsigned(BRT_TOAST_FLUSH | BRT_TOAST_LOG)))
            throw std::runtime_error("invalid toast");
        self->check();
        self->toast_now(text, feedback, (flags & BRT_TOAST_FLUSH) ? 1 : 0, (flags & BRT_TOAST_LOG) ? 1 : 0);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* hwcommon::DBusActivityMngrProxy::forcePerkinsEmulation(on), on the app's ActivityManager proxy:
 * the activity manager's forcePerkinsEmulation D-Bus method, which the stock editors call through
 * their IPerkinsEmulationHandler. Turned off again when the runtime closes. */
extern "C" int brt_perkins(BrtRuntime *self, int on) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid Perkins request");
        self->check();
        void *proxy = nullptr;
        if (self->app) std::memcpy(&proxy, static_cast<char*>(self->app) + 0x100, sizeof proxy);
        if (!proxy || !dlsym(self->libraries[2], "_ZN8hwcommon21DBusActivityMngrProxy21forcePerkinsEmulationERKb"))
            throw std::runtime_error("Perkins emulation unavailable");
        { std::lock_guard<std::recursive_mutex> lock(self->ui_mutex); self->perkins_asked = on != 0; }
        self->sync_perkins(false);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_system_dialog(BrtRuntime *self, int kind, const BrtSystemDialog *d, uint32_t *uid) {
    try {
        error.clear();
        // Priority 2 is the centre's fatal level: never refocusing the app once answered.
        if (!self || !d || !d->text || d->feedback < 0 || d->priority < 0 || d->priority > 1 || (d->flags & ~7u) ||
            (kind != BRT_SYSTEM_MESSAGE && kind != BRT_SYSTEM_QUESTION) ||
            (!d->option1 != !d->option2) || (!d->title != !d->extra))
            throw std::runtime_error("invalid system dialog");
        if (kind != BRT_SYSTEM_QUESTION && (d->option1 || d->title)) throw std::runtime_error("only a question has options or a title");
        self->check();
        using Arg = SystemBus::Arg;
        std::string name = self->notifier_name();
        bool flush = d->flags & BRT_SYSTEM_FLUSH, log = d->flags & BRT_SYSTEM_LOG, forced = d->flags & BRT_SYSTEM_FORCED;
        int priority = d->priority, sound = d->feedback;
        uint32_t id = ++self->next_system;
        auto call = [&](const char *method, std::vector<Arg> args) { self->system_bus.call(id, method, args, self->profile->hwlabel); };
        switch (kind) {
        case BRT_SYSTEM_MESSAGE:
            call("createSystemMessage", {{'s', name, 0}, {'M', d->text, 0}, {'i', {}, priority}, {'b', {}, flush}, {'b', {}, log}, {'i', {}, sound}});
            break;
        case BRT_SYSTEM_QUESTION: {
            std::vector<Arg> args{{'s', name, 0}, {'M', d->text, 0}};
            const char *method = "createSystemQuestion";
            if (d->title) { args.push_back({'M', d->title, 0}); args.push_back({'M', d->extra, 0}); method = "createSystemQuestionWithExtraMess"; }
            if (d->option1) { args.push_back({'M', d->option1, 0}); args.push_back({'M', d->option2, 0}); if (!d->title) method = "createSystemQuestionWithOptionName"; }
            else if (d->title) { args.push_back({'M', "Mess_Yes", 0}); args.push_back({'M', "Mess_No", 0}); }
            for (Arg a : {Arg{'b', {}, flush}, Arg{'b', {}, log}, Arg{'i', {}, priority}, Arg{'i', {}, sound}, Arg{'b', {}, forced}}) args.push_back(a);
            call(method, args);
            self->waiting.push_back(id);
            break;
        }
        }
        if (uid) *uid = id;
        return 1;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_system_close(BrtRuntime *self, uint32_t uid) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid system dialog");
        self->check();
        /* The centre answers a closed dialog that is showing with "no", in its turn, so its place
         * in the order of dialogs waiting stays. One still waiting behind another is not taken
         * away; it shows in its turn. */
        if (!self->system_bus.close(uid)) throw std::runtime_error("unknown system dialog");
        return 1;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_create_editor(BrtRuntime *self, uint32_t id, uint32_t parent, const char *label, const char *initial) {
    try {
        error.clear();
        if (!self || !label || !initial) throw std::runtime_error("invalid editor");
        self->check();
        if (!self->profile->multiline_bytes) throw std::runtime_error("editor unavailable for this firmware profile");
        return create_container(self, id, ContainerKind::Editor, parent,
                                [self, id, parent, l = std::string(label), v = std::string(initial)](uint64_t serial) {
            self->create_editor_now(serial, id, parent, l, v);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* The editor's text as of when it was last left (INITIAL before that), into BUFFER like snprintf. */
extern "C" int brt_editor_text(BrtRuntime *self, uint32_t id, char *buffer, size_t size) {
    try {
        error.clear(); if (!self || (!buffer && size)) throw std::runtime_error("invalid editor query");
        self->check();
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        for (const auto &node : self->nodes) if (node->id == id) {
            if (node->kind != ContainerKind::Editor) throw std::runtime_error("not an editor");
            if (node->answer.size() > INT32_MAX) throw std::runtime_error("editor text too long");
            if (size) { size_t n = std::min(node->answer.size(), size - 1); std::memcpy(buffer, node->answer.data(), n); buffer[n] = 0; }
            return static_cast<int>(node->answer.size());
        }
        throw std::runtime_error("unknown container id");
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_create_doc(BrtRuntime *self, uint32_t id, uint32_t parent, unsigned flags) {
    try {
        error.clear(); if (!self || (flags & ~BrtRuntime::doc_known)) throw std::runtime_error("invalid document flags");
        self->check();
        if (!self->profile->doc_bytes) throw std::runtime_error("document unavailable for this firmware profile");
        return create_container(self, id, ContainerKind::Doc, parent, [self, id, parent, flags](uint64_t serial) {
            self->create_doc_now(serial, id, parent, flags);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* A document call (brt_doc_*): the applied Doc ID, kept alive for the call, and the document gate,
 * held for it. Queued updates are applied first, so a document created in the same turn is there
 * once no native callback is in flight; until then, and while a key is being handled for longer
 * than BrtRuntime::DOC_WAIT, the call fails with "document busy", to retry after the next poll. The
 * gate is tried, not waited for, so a key handler that waits on the bus cannot deadlock it. */
struct DocCall {
    std::unique_lock<std::recursive_mutex> gate;
    std::shared_ptr<Container> node;
    void *doc = nullptr, *prompt = nullptr;
};
static DocCall doc_call(BrtRuntime *self, uint32_t id) {
    self->flush(false);
    DocCall call{std::unique_lock<std::recursive_mutex>(self->doc_gate, std::defer_lock), nullptr};
    for (auto until = BrtRuntime::Clock::now() + BrtRuntime::DOC_WAIT; !call.gate.try_lock();) {
        if (BrtRuntime::Clock::now() >= until) throw std::runtime_error("document busy");
        usleep(1000);
    }
    std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
    if (self->closing) throw std::runtime_error("runtime is closing");
    auto projected = self->find_projected_container(id);
    if (!projected) throw std::runtime_error("unknown container id");
    if (projected->kind != ContainerKind::Doc) throw std::runtime_error("not a document");
    for (const auto &node : self->nodes)
        if (node->serial == projected->serial) {
            call.node = node; call.doc = node->native.get(); call.prompt = node->doc_prompt;
            return call;
        }
    throw std::runtime_error("document busy");
}
/* A six-dot document takes only cells and line breaks. */
static void doc_check(BrtRuntime *self, const Container &node, const std::wstring &text) {
    unsigned flags;
    { std::lock_guard<std::recursive_mutex> lock(self->ui_mutex); flags = node.doc_flags; }
    if ((flags & BRT_DOC_BRAILLE) && !BrtRuntime::six_dot(text))
        throw std::runtime_error("a braille document takes only six-dot cells (U+2800..U+283F) and control characters");
}
extern "C" int brt_doc_set_text(BrtRuntime *self, uint32_t id, const char *text, size_t size, size_t cursor, size_t display) {
    try {
        error.clear(); if (!self || (!text && size)) throw std::runtime_error("invalid document text");
        if (size > INT32_MAX) throw std::runtime_error("document text too long");
        std::wstring checked;
        if (!BrtRuntime::wide(text, size, checked)) throw std::runtime_error("document text is not valid UTF-8");
        self->check();
        auto call = doc_call(self, id);
        doc_check(self, *call.node, checked);
        {
            BrtRuntime::DocMute mute(*self, *call.node);
            self->doc_set_text(call.doc, std::string(text, size), checked.size(), cursor, display);
        }
        self->doc_settle(*call.node);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" char *brt_doc_text(BrtRuntime *self, uint32_t id, size_t *size) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid document request");
        self->check();
        auto call = doc_call(self, id);
        std::string text = BrtRuntime::utf8(self->doc_content(call.doc));
        auto out = static_cast<char*>(std::malloc(text.size() + 1));
        if (!out) throw std::runtime_error("out of memory");
        std::memcpy(out, text.data(), text.size()); out[text.size()] = 0;
        if (size) *size = text.size();
        return out;
    } catch (const std::exception &e) { error = e.what(); return nullptr; }
}
extern "C" int brt_doc_state(BrtRuntime *self, uint32_t id, BrtDocState *state) {
    try {
        error.clear(); if (!self || !state || state->size < sizeof(size_t)) throw std::runtime_error("invalid document state request");
        self->check();
        auto call = doc_call(self, id);
        BrtDocState now{};
        now.size = state->size;
        now.length = self->doc_content(call.doc).size();
        auto span = self->doc_span(*call.node);
        now.cursor = span.cursor; now.selection_start = span.start; now.selection_end = span.end;
        auto lib = self->libraries[0];
        now.display_start = symbol<unsigned(*)(void*)>(lib, "_ZN8Document18getDisplayStartPosEv")(call.doc);
        now.display_end = symbol<unsigned(*)(void*)>(lib, "_ZN8Document16getDisplayEndPosEv")(call.doc);
        now.changed = symbol<bool(*)(void*)>(lib, "_ZN8Document17isChangedDocumentEv")(call.doc) ? 1 : 0;
        now.read_only = static_cast<unsigned char*>(call.prompt)[self->profile->edit_readonly] ? 1 : 0;
        now.crlf = symbol<bool(*)(void*)>(lib, "_ZN8Document21hadWindowsLineEndingsEv")(call.doc) ? 1 : 0;
        std::memcpy(state, &now, std::min(state->size, sizeof now));
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_set_cursor(BrtRuntime *self, uint32_t id, size_t cursor, size_t display) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid document cursor");
        self->check();
        auto call = doc_call(self, id);
        if (cursor != SIZE_MAX || display != SIZE_MAX) self->doc_position(call.doc, cursor, display);
        self->doc_settle(*call.node);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_select(BrtRuntime *self, uint32_t id, size_t start, size_t end) {
    try {
        error.clear(); if (!self || start > end) throw std::runtime_error("invalid document selection");
        self->check();
        auto call = doc_call(self, id);
        if (end > self->doc_content(call.doc).size()) throw std::runtime_error("selection out of range");
        if (start == end) {
            symbol<void(*)(void*)>(self->libraries[0], "_ZN8Document15cancelSelectionEv")(call.doc);
            self->doc_position(call.doc, start, SIZE_MAX);
        } else self->doc_select(call.prompt, start, end);
        self->doc_settle(*call.node);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_replace(BrtRuntime *self, uint32_t id, const char *text, size_t size) {
    try {
        error.clear(); if (!self || (!text && size)) throw std::runtime_error("invalid document text");
        if (size > INT32_MAX) throw std::runtime_error("document text too long");
        std::wstring checked;
        if (!BrtRuntime::wide(text, size, checked)) throw std::runtime_error("document text is not valid UTF-8");
        self->check();
        auto call = doc_call(self, id);
        doc_check(self, *call.node, checked);
        self->doc_replace(*call.node, checked);
        self->doc_settle(*call.node);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_set_changed(BrtRuntime *self, uint32_t id, int changed) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid document request");
        self->check();
        auto call = doc_call(self, id);
        self->doc_set_changed(call.doc, changed != 0);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_set_flags(BrtRuntime *self, uint32_t id, unsigned flags, unsigned mask) {
    try {
        error.clear(); if (!self || ((flags | mask) & ~BrtRuntime::doc_known)) throw std::runtime_error("invalid document flags");
        self->check();
        auto call = doc_call(self, id);
        unsigned now;
        { std::lock_guard<std::recursive_mutex> lock(self->ui_mutex); now = call.node->doc_flags; }
        if (unsigned changing = mask & (flags ^ now)) self->doc_apply(*call.node, flags, changing);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_brf(BrtRuntime *self, uint32_t id, int cells, int lines) {
    try {
        error.clear();
        bool off = !cells && !lines;
        if (!self || (!off && (cells < 10 || cells > 42 || lines < 4 || lines > 30))) throw std::runtime_error("invalid BRF page layout");
        self->check();
        auto call = doc_call(self, id);
        auto lib = self->libraries[0];
        symbol<void(*)(void*,bool)>(lib, "_ZN10EditPrompt16setBrfFormattingEb")(call.prompt, !off);
        if (!off) symbol<void(*)(void*,int,int)>(lib, "_ZN10EditPrompt18setBrfFormatLimitsEii")(call.prompt, cells, lines);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_paginate(BrtRuntime *self, uint32_t id, int paginate) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid document request");
        self->check();
        auto call = doc_call(self, id);
        {
            BrtRuntime::DocMute mute(*self, *call.node);
            if (paginate) symbol<void(*)(void*,bool)>(self->libraries[0], "_ZN10EditPrompt9formatBrfEb")(call.prompt, true);
            else symbol<void(*)(void*)>(self->libraries[0], "_ZN10EditPrompt16cancelFormattingEv")(call.prompt);
        }
        self->doc_settle(*call.node);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* EditableContent::whereAmI: the words the firmware speaks for "where am I", eleven of them in a
 * six-dot document with a BRF page layout (a page label, " ", the page, ", ", a line label, " ",
 * the line, ", ", a column label, " ", the column), one message otherwise. */
extern "C" int brt_doc_position(BrtRuntime *self, uint32_t id, int *page, int *line, int *column) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid document request");
        self->check();
        auto call = doc_call(self, id);
        auto words = symbol<std::vector<std::string>(*)(void*)>(RTLD_DEFAULT, "_ZN15EditableContent8whereAmIB5cxx11Ev")
            (self->doc_editable(call.prompt));
        if (words.size() != 11) throw std::runtime_error("no BRF page layout");
        int at[3];
        for (int i = 0; i < 3; ++i) {
            const std::string &word = words[2 + 4 * i];
            long long value = 0;
            for (char c : word) {
                if (c < '0' || c > '9' || value > INT32_MAX) { value = -1; break; }
                value = value * 10 + (c - '0');
            }
            if (word.empty() || value < 1 || value > INT32_MAX) throw std::runtime_error("unexpected position from the firmware");
            at[i] = static_cast<int>(value);
        }
        if (page) *page = at[0];
        if (line) *line = at[1];
        if (column) *column = at[2];
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_filter(BrtRuntime *self, uint32_t id, unsigned dots) {
    try {
        error.clear(); if (!self || dots > 0xff) throw std::runtime_error("invalid document key filter");
        self->check();
        auto call = doc_call(self, id);
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        call.node->doc_filter = dots;
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* BOOKMARKS: the firmware's Bookmark class (libBaseApp), as the stock editors use it. Its list of
 * {number, position} is the class's own, one for the process; the document's MultilineEditPrompt
 * moves the positions as text is inserted and removed (onInsert / onRemove), and removes a bookmark
 * whose text is removed. The calls that show a message on an error (insertBookmark, goToBookmark,
 * deleteBookmark) are only made once the error is ruled out, with the class's own checks. */
struct BookmarkEntry { int number, position; };
static void *bookmark(BrtRuntime *self) {
    if (!self->bookmark_made) {
        symbol<void(*)(void*,void*)>(self->libraries[0], "_ZN8BookmarkC1EP7BaseApp")(self->bookmark_object, self->app);
        self->bookmark_made = true;
    }
    return self->bookmark_object;
}
static bool bookmark_free(BrtRuntime *self, int number) {
    return symbol<bool(*)(void*,const int&)>(self->libraries[0], "_ZNK8Bookmark25isBookmarkNumberAvailableERKi")(bookmark(self), number);
}
static std::list<BookmarkEntry> bookmark_list(BrtRuntime *self) {
    return symbol<std::list<BookmarkEntry>(*)()>(self->libraries[0], "_ZN8Bookmark12getBookmarksB5cxx11Ev")();
}
/* Numbers 1..98, as the class takes them (99 is its own "last position"). */
static constexpr int BOOKMARK_LAST = 98;
extern "C" int brt_doc_bookmark(BrtRuntime *self, uint32_t id, int number, size_t position) {
    try {
        error.clear(); if (!self || number < 0 || number > BOOKMARK_LAST) throw std::runtime_error("invalid bookmark number");
        self->check();
        auto call = doc_call(self, id);
        auto lib = self->libraries[0];
        if (position == SIZE_MAX) position = symbol<unsigned(*)(void*)>(lib, "_ZN8Document23getWordStartForBookmarkEv")(call.doc);
        else if (position > self->doc_content(call.doc).size()) throw std::runtime_error("bookmark position out of range");
        if (position > INT32_MAX) throw std::runtime_error("bookmark position out of range");
        if (!number) number = symbol<int(*)()>(lib, "_ZN8Bookmark30getNextAvailableBookmarkNumberEv")();
        if (number < 1 || number > BOOKMARK_LAST) throw std::runtime_error("no bookmark number free");
        if (!bookmark_free(self, number)) throw std::runtime_error("bookmark number in use");
        int at = static_cast<int>(position);
        if (!symbol<bool(*)(void*,const int&)>(lib, "_ZNK8Bookmark22isBookmarkPosAvailableERKi")(bookmark(self), at))
            throw std::runtime_error("a bookmark is already at that position");
        BookmarkEntry made = symbol<BookmarkEntry(*)(void*,int,int)>(lib, "_ZN8Bookmark14insertBookmarkEii")(bookmark(self), number, at);
        if (made.number != number) throw std::runtime_error("bookmark not inserted");
        return number;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_bookmark_go(BrtRuntime *self, uint32_t id, int number) {
    try {
        error.clear(); if (!self || number < 1 || number > BOOKMARK_LAST) throw std::runtime_error("invalid bookmark number");
        self->check();
        auto call = doc_call(self, id);
        int at = symbol<int(*)(void*,int)>(self->libraries[0], "_ZN8Bookmark20getBookmarkCursorPosEi")(bookmark(self), number);
        if (at < 0) throw std::runtime_error("no such bookmark");
        self->doc_position(call.doc, static_cast<size_t>(at), SIZE_MAX);
        self->doc_settle(*call.node);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_bookmark_remove(BrtRuntime *self, uint32_t id, int number) {
    try {
        error.clear(); if (!self || number < 1 || number > BOOKMARK_LAST) throw std::runtime_error("invalid bookmark number");
        self->check();
        auto call = doc_call(self, id);
        if (!symbol<bool(*)(int)>(self->libraries[0], "_ZN8Bookmark14removeBookmarkEi")(number)) throw std::runtime_error("no such bookmark");
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_bookmarks(BrtRuntime *self, uint32_t id, BrtBookmark *out, size_t capacity) {
    try {
        error.clear(); if (!self || (!out && capacity)) throw std::runtime_error("invalid bookmark request");
        self->check();
        auto call = doc_call(self, id);
        size_t n = 0;
        for (const auto &entry : bookmark_list(self)) {
            if (n < capacity) out[n] = {entry.number, static_cast<size_t>(entry.position < 0 ? 0 : entry.position)};
            ++n;
        }
        return static_cast<int>(n);
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_doc_set_bookmarks(BrtRuntime *self, uint32_t id, const BrtBookmark *list, size_t count) {
    try {
        error.clear(); if (!self || (!list && count) || count > BOOKMARK_LAST) throw std::runtime_error("invalid bookmark list");
        self->check();
        auto call = doc_call(self, id);
        size_t length = self->doc_content(call.doc).size();
        for (size_t i = 0; i < count; ++i) {
            if (list[i].number < 1 || list[i].number > BOOKMARK_LAST) throw std::runtime_error("invalid bookmark number");
            if (list[i].position > length || list[i].position > INT32_MAX) throw std::runtime_error("bookmark position out of range");
            for (size_t k = 0; k < i; ++k)
                if (list[k].number == list[i].number || list[k].position == list[i].position)
                    throw std::runtime_error("bookmarks repeat a number or a position");
        }
        auto lib = self->libraries[0];
        symbol<void(*)()>(lib, "_ZN8Bookmark18removeAllBookmarksEv")();
        auto add = symbol<void(*)(void*,BookmarkEntry,bool)>(lib, "_ZN8Bookmark11addBookmarkE13BookmarkEntryb");
        for (size_t i = 0; i < count; ++i) add(bookmark(self), {list[i].number, static_cast<int>(list[i].position)}, true);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* The Document calls the stock editors' menus make, by BrtDocCommand. */
static const char *const doc_commands[] = {nullptr, "_ZN8Document11performFindEv", "_ZN8Document15performFindNextEv",
    "_ZN8Document19performFindPreviousEv", "_ZN8Document14performReplaceEv", "_ZN8Document11performCopyEv",
    "_ZN8Document10performCutEv", "_ZN8Document12performPasteEv", "_ZN8Document16performSelectAllEv",
    "_ZN8Document15handleSelectionEv", "_ZN8Document15cancelSelectionEv", "_ZN8Document17performInsertDateEv",
    "_ZN8Document17performInsertTimeEv"};
extern "C" int brt_doc_command(BrtRuntime *self, uint32_t id, int command) {
    try {
        error.clear();
        if (!self || command < BRT_DOC_FIND || command > BRT_DOC_INSERT_TIME) throw std::runtime_error("invalid document command");
        self->check();
        auto call = doc_call(self, id);
        /* Find and replace open the firmware's dialog over the document. */
        if ((command == BRT_DOC_FIND || command == BRT_DOC_REPLACE) && !self->visible(*call.node))
            throw std::runtime_error("document is not showing");
        if (command == BRT_DOC_COPY || command == BRT_DOC_CUT || command == BRT_DOC_PASTE) {
            /* MultilineEditPrompt::performCopy / performCut / performPaste (what the Document's
             * calls reach) run EditPrompt's and then say so with BaseApp::showMessage, which waits
             * on the calling thread until the message closes, about 5 s. This runs EditPrompt's
             * and shows the same message as a toast, so neither the app thread nor the keys wait. */
            static const char *const edits[][2] = {{"_ZN10EditPrompt11performCopyEv", "Mess_Copied"},
                {"_ZN10EditPrompt10performCutEv", "Mess_Cut"}, {"_ZN10EditPrompt12performPasteEv", "Mess_Pasted"}};
            auto edit = edits[command - BRT_DOC_COPY];
            if (symbol<bool(*)(void*)>(self->libraries[0], edit[0])(call.prompt))
                try { self->toast_now(edit[1], 0, 1, 0); } catch (...) {}
        } else symbol<void(*)(void*)>(self->libraries[0], doc_commands[command])(call.doc);
        self->doc_settle(*call.node);
        void *now = self->current_container ? self->current_container(self->app) : nullptr;
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        self->note_current(now);
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_create_value(BrtRuntime *self, uint32_t id, uint32_t parent, const char *label, const char *initial,
                                const char *confirm, const char *cancel, unsigned flags) {
    try {
        error.clear();
        if (!self || !label || !initial || !confirm || !cancel || !*confirm || !*cancel ||
            !text_flags_valid(flags)) throw std::runtime_error("invalid value dialog");
        self->check();
        if (!self->profile->value_bytes) throw std::runtime_error("value dialog unavailable for this firmware profile");
        return create_container(self, id, ContainerKind::Value, parent,
                                [self, id, parent, l = std::string(label), v = std::string(initial), y = std::string(confirm),
                                 n = std::string(cancel), flags](uint64_t serial) {
            self->create_value_now(serial, id, parent, l, v, y, n, flags);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_create_form(BrtRuntime *self, uint32_t id, uint32_t parent, const char *title,
                               const char *confirm, const char *cancel) {
    try {
        error.clear();
        if (!self || !title || !confirm || !cancel || !*confirm || !*cancel) throw std::runtime_error("invalid form");
        self->check();
        if (!self->profile->form_bytes) throw std::runtime_error("form unavailable for this firmware profile");
        return create_container(self, id, ContainerKind::Form, parent,
                                [self, id, parent, t = std::string(title), y = std::string(confirm), n = std::string(cancel)](uint64_t serial) {
            self->create_form_now(serial, id, parent, t, y, n);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_value_text(BrtRuntime *self, uint32_t id, char *buffer, size_t size) {
    try {
        error.clear(); if (!self || (!buffer && size)) throw std::runtime_error("invalid value query");
        self->check();
        std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        for (const auto &node : self->nodes) if (node->id == id) {
            if (node->kind != ContainerKind::Value) throw std::runtime_error("not a value dialog");
            if (node->answer.size() > INT32_MAX) throw std::runtime_error("value too long");
            if (size) {
                size_t n = std::min(node->answer.size(), size - 1);
                std::memcpy(buffer, node->answer.data(), n); buffer[n] = 0;
            }
            return static_cast<int>(node->answer.size());
        }
        throw std::runtime_error("unknown container id");
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_show_container(BrtRuntime *self, uint32_t id) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid container");
        self->check();
        uint64_t serial;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            auto node = self->find_projected_container(id);
            if (!node) throw std::runtime_error("unknown container id");
            serial = node->serial;
        }
        return self->enqueue([self, serial] {
            if (auto node = self->node_by_serial(serial)) self->show_now(node);
        }, serial);
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_destroy_container(BrtRuntime *self, uint32_t id) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid container");
        self->check();
        uint64_t serial;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (!id) throw std::runtime_error("the root container cannot be destroyed");
            auto &list = self->projected_containers;
            auto it = std::find_if(list.begin(), list.end(), [&](const BrtRuntime::ProjectedContainer &p) { return p.id == id; });
            if (it == list.end()) throw std::runtime_error("unknown container id");
            for (const auto &other : list)
                if (other.parent == id) throw std::runtime_error("container has children; destroy them first");
            serial = it->serial;
            list.erase(it);
        }
        return self->enqueue([self, serial] {
            if (auto node = self->node_by_serial(serial)) self->destroy_node(node);
        }, serial);
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_state(BrtRuntime *self, BrtState *state) {
    try {
        error.clear(); if (!self || !state) throw std::runtime_error("invalid state request");
        self->check(); std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        auto current = self->node_of_native(self->current);
        *state = {self->generation, self->focused ? 1 : 0, self->root_current ? 1 : 0,
            self->native_depth, self->focus_transition, self->focus_epoch,
            self->surface_current ? 1 : 0, current ? current->id : BRT_NO_PARENT};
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
        void *top;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            top = self->root.get();
            for (const auto &node : self->nodes) if (node->serial == self->show) top = node->native.get();
            self->show = 0;
        }
        symbol<void(*)(void*,void*,bool,bool)>(self->libraries[0], "_ZN7BaseApp19setCurrentContainerEP9Containerbb")
            (self->app, top, false, false);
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
            self->note_current(top);
            self->running = true;
        }
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* Each poll takes the wake-up first, so anything queued after its pass wakes the wait. It makes a
 * pass, and if that finds nothing, waits (MILLISECONDS, or -1 until something happens) and makes
 * one more. */
extern "C" int brt_poll(BrtRuntime *self, int milliseconds, uint32_t *row) {
    try {
        error.clear(); if (!self || !self->running || !row || milliseconds < -1)
            throw std::runtime_error("invalid poll");
        self->check();
        self->take_wake();
        for (int pass = 0; pass < 2; ++pass) {
            if (pass) self->wait(milliseconds);
            self->pump();
            std::lock_guard<std::mutex> lock(self->activated_mutex);
            auto &events = self->events;
            while (!events.empty()) {
                BrtEvent event = events.front(); events.erase(events.begin());
                if (event.kind == BRT_EVENT_ACTIVATED) { *row = event.row; return 1; }
            }
            if (!milliseconds) break;
        }
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_poll_event(BrtRuntime *self, int milliseconds, BrtEvent *event) {
    try {
        error.clear(); if (!self || !self->running || !event || milliseconds < -1)
            throw std::runtime_error("invalid poll");
        self->check();
        self->take_wake();
        for (int pass = 0; pass < 2; ++pass) {
            if (pass) self->wait(milliseconds);
            self->pump();
            std::lock_guard<std::mutex> lock(self->activated_mutex);
            if (!self->events.empty()) {
                *event = self->events.front(); self->events.erase(self->events.begin()); return 1;
            }
            if (self->events_dropped) {
                std::fprintf(stderr, "native host: %zu events dropped\n", self->events_dropped);
                self->events_dropped = 0;
            }
            if (!milliseconds) break;
        }
        return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_poll_fds(BrtRuntime *self, struct pollfd *fds, size_t cap, int *timeout_ms) {
    try {
        error.clear(); if (!self || !self->running || (!fds && cap) || !timeout_ms) throw std::runtime_error("invalid poll descriptors");
        self->check();
        size_t n = self->wait_set(fds, cap, timeout_ms);
        /* Already there to take: no wait. Inside a firmware callback, finish_native wakes instead. */
        bool settled;
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            settled = !self->native_depth && !self->focus_transition;
            if (settled && (!self->inputs.empty() || self->input_overflow)) *timeout_ms = 0;
        }
        if (settled) {
            std::lock_guard<std::mutex> lock(self->activated_mutex);
            if (!self->events.empty()) *timeout_ms = 0;
        }
        return static_cast<int>(n);
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_set_surface(BrtRuntime *self, const BrtSurfaceOptions *options) {
    try {
        error.clear(); if (!self || !options || (options->flags & ~127u)) throw std::runtime_error("invalid surface options");
        self->check(); std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        self->surface=true; self->surface_flags=options->flags;
        self->surface_current=self->surface_native(self->current);
        self->drop_inputs(); ++self->surface_epoch; ++self->generation;
        return 0;
    } catch (const std::exception &e) { error=e.what(); return -1; }
}
extern "C" int brt_poll_input(BrtRuntime *self, int milliseconds, BrtInput *input) {
    try {
        error.clear(); if (!self || !self->running || !input || milliseconds < -1)
            throw std::runtime_error("invalid input poll");
        self->check();
        self->take_wake();
        for (int pass = 0; pass < 2; ++pass) {
            if (pass) self->wait(milliseconds);
            self->pump();
            {
                std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
                if (!self->inputs.empty() && !self->native_depth && !self->focus_transition) {
                    *input=self->inputs.front(); self->inputs.erase(self->inputs.begin());
                    self->input_frame=self->input_frames.front(); self->input_frames.erase(self->input_frames.begin());
                    input->generation=self->generation; return 1;
                }
            }
            if (!milliseconds) break;
            /* An event is the caller's to take (bread_app_poll gathers them next). */
            std::lock_guard<std::mutex> lock(self->activated_mutex);
            if (!self->events.empty()) break;
        }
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
        if (written!=static_cast<ssize_t>(width)) return 0;
        ++self->display_serial; return 1;
    } catch (const std::exception &e) { error=e.what(); return -1; }
}
extern "C" int brt_frame_serial(BrtRuntime *self, uint64_t *frame) {
    try {
        error.clear(); if (!self || !frame) throw std::runtime_error("invalid frame serial");
        self->check(); std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        *frame=self->display_serial; return 0;
    } catch (const std::exception &e) { error=e.what(); return -1; }
}
extern "C" int brt_input_frame(BrtRuntime *self, uint64_t *frame) {
    try {
        error.clear(); if (!self || !frame) throw std::runtime_error("invalid frame serial");
        self->check(); std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
        *frame=self->input_frame; return 0;
    } catch (const std::exception &e) { error=e.what(); return -1; }
}
extern "C" int brt_lost(BrtRuntime *self, uint64_t *lost, uint64_t *overflows) {
    try {
        error.clear(); if (!self || !lost) throw std::runtime_error("invalid loss count");
        self->check();
        uint64_t inputs, events;
        { std::lock_guard<std::recursive_mutex> lock(self->ui_mutex); inputs=self->inputs_lost; if (overflows) *overflows=self->overflows; }
        { std::lock_guard<std::mutex> lock(self->activated_mutex); events=self->events_lost; }
        *lost=inputs+events; return 0;
    } catch (const std::exception &e) { error=e.what(); return -1; }
}
/* Speak TEXT with the firmware's own speech, interrupting what it is saying (INTERRUPT) or after it,
 * if GATE (checked under ui_mutex, and again right before speaking) holds. Returns 1 if spoken, 0
 * if not. On the opening thread. */
static int speak_if(BrtRuntime *self, const char *text, const std::function<bool()> &gate, bool interrupt = true) {
    try {
        error.clear(); if (!self || !text) throw std::runtime_error("invalid native speech");
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (!gate()) return 0;
        }
        std::string phrase(text), language;
        auto instance=symbol<void*(*)()>(RTLD_DEFAULT,"_ZN9Displayer11getInstanceEv")();
        /* 2.6 speaks a phrase with speakPhrase; 3.1 has no speakPhrase and speaks labels with
         * playAudioLabel(const HWLabel&, bool), as Prompt::refreshDisplay does. Either way the
         * firmware stays silent on a model without text-to-speech (the NLS eReader). The flag is the
         * audio server's interrupt (playTTS / playMixed's boolean). The firmware's own phrases that
         * follow another pass false, as DateTimeValuePrompt::announceContent does for its second
         * phrase, and a row's hint after its label (SelectableActionPrompt::onRefreshed). */
        if (self->profile->hwlabel) {
            auto play=symbol<void(*)(void*,const void*,bool)>(RTLD_DEFAULT,"_ZN9Displayer14playAudioLabelERK7HWLabelb");
            void *label=self->make_hwlabel(phrase.c_str());
            {
                std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
                if (!gate()) return 0;
            }
            play(instance,label,interrupt); return 1;
        }
        auto speak=symbol<void(*)(void*,const std::string&,bool,bool,const std::string&,unsigned)>(RTLD_DEFAULT,
            "_ZN9Displayer11speakPhraseERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEbbS7_j");
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (!gate()) return 0;
        }
        speak(instance,phrase,true,interrupt,language,0); return 1;
    } catch (const std::exception &e) { error=e.what(); return -1; }
}
extern "C" int brt_speak(BrtRuntime *self, uint64_t lease, const char *text) {
    return speak_if(self, text, [self, lease] { return self->lease_current(lease); });
}
/* Not tied to a surface frame: while any of the app's containers is current in the foreground. */
static bool app_current(BrtRuntime *self) {
    return self->running && !self->closing && self->focused && !self->native_depth &&
           !self->focus_transition && self->current_is_ours();
}
extern "C" int brt_say(BrtRuntime *self, const char *text) {
    return speak_if(self, text, [self] { return app_current(self); });
}
extern "C" int brt_say_after(BrtRuntime *self, const char *text) {
    return speak_if(self, text, [self] { return app_current(self); }, false);
}
extern "C" int brt_feedback(BrtRuntime *self, int feedback) {
    try {
        error.clear(); if (!self || feedback < 0 || feedback > 255) throw std::runtime_error("invalid feedback");
        self->check();
        {
            std::lock_guard<std::recursive_mutex> lock(self->ui_mutex);
            if (!app_current(self)) return 0;
        }
        self->feedback(feedback); return 1;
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
            self->drop_inputs(); ++self->surface_epoch;
            if (self->native_depth || self->focus_transition) {
                error = "native callbacks active; close deferred"; return 1;
            }
        }
        delete self; return 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" void brt_close(BrtRuntime *self) { (void)brt_try_close(self); }
/* FILE HELPERS for the SDK's file picker: the firmware's own rules and services, looked up when
 * first used. Each answers -1 when this firmware lacks them, and picker.c falls back on its own. */
namespace {
constexpr const char *string_t = "NSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE";
std::string mangled(const char *prefix, const char *suffix) { return std::string(prefix) + string_t + suffix; }
/* ExcludedCharacters, which has no exported constructor: its illegal characters at +0 and its
 * illegal words at +0x18, two std::strings, in at least 0x30 bytes (LOADXML fills both). */
struct ExcludedCharacters { std::string characters, words; char spare[64]{}; };
}
extern "C" int brt_file_name_check(BrtRuntime *self, const char *name) {
    try {
        error.clear(); if (!self || !name) throw std::runtime_error("invalid file name");
        self->check();
        void *library = self->libraries[2];
        auto legal = reinterpret_cast<bool(*)(const std::string&, const void*)>(
            dlsym(library, mangled("_ZN8hwcommon8fileUtil15isLegalFileNameERK", "RK18ExcludedCharacters").c_str()));
        auto remove = reinterpret_cast<std::string(*)(std::string, const void*)>(
            dlsym(library, mangled("_ZN8hwcommon8fileUtil18removeIllegalCharsE", "RK18ExcludedCharacters").c_str()));
        if (!legal || !remove) return -1;
        /* Keypad's own defaults (keypad/ExcludedCharacters.cpp), unless the settings file loads. */
        static ExcludedCharacters *table = nullptr;
        if (!table) {
            auto made = std::make_unique<ExcludedCharacters>();
            made->characters = ":/\\|?*<>\"";
            made->words = "CON,PRN,AUX,NUL,COM1,COM2,COM3,COM4,COM5,COM6,COM7,COM8,COM9,"
                          "LPT1,LPT2,LPT3,LPT4,LPT5,LPT6,LPT7,LPT8,LPT9";
            auto load = reinterpret_cast<int(*)(void*, std::string)>(
                dlsym(library, mangled("_ZN18ExcludedCharacters7LOADXMLE", "").c_str()));
            auto directory = reinterpret_cast<std::string(*)(bool, bool, bool)>(
                dlsym(library, "_Z18GetConfigDirectoryB5cxx11bbb"));
            if (load && directory) {
                ExcludedCharacters loaded;
                loaded.characters = made->characters; loaded.words = made->words;
                if (load(&loaded, directory(true, false, false) + "ExcludedCharacters.xml") == 1) {
                    made->characters = loaded.characters; made->words = loaded.words;
                }
            }
            table = made.release();
        }
        std::string text(name);
        if (text.find_first_not_of(" \t\n\r\v\f") == std::string::npos) return 1;
        if (text.find('/') != std::string::npos || remove(text, table) != text) return 2;
        return legal(text, table) ? 0 : 3;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_file_devices(BrtRuntime *self, char *xml, size_t size) {
    try {
        error.clear(); if (!self || (!xml && size)) throw std::runtime_error("invalid device query");
        self->check();
        std::string text = self->system_bus.devices();
        if (text.size() > INT32_MAX) throw std::runtime_error("device list too long");
        if (size) { size_t n = std::min(text.size(), size - 1); std::memcpy(xml, text.data(), n); xml[n] = 0; }
        return static_cast<int>(text.size());
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_file_devices_changed(BrtRuntime *self) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid device query");
        self->check();
        self->system_bus.watch_devices();
        self->system_bus.poll();
        bool changed = self->system_bus.device_signals != 0;
        self->system_bus.device_signals = 0;
        return changed ? 1 : 0;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* ID's plural form for N, as dngettext("br", ID, ID, N) gives it (the firmware's plural ids have
 * msgid == msgid_plural); when the catalog has none, ID as brt_translate shows it. */
extern "C" int brt_translate_plural(BrtRuntime *self, const char *id, unsigned long n, char *buffer, size_t size) {
    try {
        error.clear(); if (!self || !id || (!buffer && size)) throw std::runtime_error("invalid translation");
        self->check();
        const char *plural = dngettext("br", id, id, n);
        std::string text = plural && std::strcmp(plural, id) ? std::string(plural) : self->translate_now(id, false);
        if (text.size() > INT32_MAX) throw std::runtime_error("translation too long");
        if (size) { size_t k = std::min(text.size(), size - 1); std::memcpy(buffer, text.data(), k); buffer[k] = 0; }
        return static_cast<int>(text.size());
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* T in the user's date and time formats, as the stock editors' info screen shows it:
 * TimeManager::getDateString(T, false) + " " + getTimeString(T, false, true): the last flag gives
 * the seconds ("01/02/20 03:04:05 am" on Braille Reader 2.6). */
extern "C" int brt_file_date_time(BrtRuntime *self, int64_t t, char *buffer, size_t size) {
    try {
        error.clear(); if (!self || (!buffer && size)) throw std::runtime_error("invalid date query");
        self->check();
        void *library = self->libraries[2];
        auto instance = reinterpret_cast<void*(*)()>(dlsym(library, "_ZN11TimeManager11getInstanceEv"));
        auto date = reinterpret_cast<std::string(*)(void*, long, bool)>(dlsym(library, "_ZN11TimeManager13getDateStringB5cxx11Elb"));
        auto clock = reinterpret_cast<std::string(*)(void*, long, bool, bool)>(dlsym(library, "_ZN11TimeManager13getTimeStringB5cxx11Elbb"));
        if (!instance || !date || !clock) return -1;
        void *manager = instance();
        if (!manager) return -1;
        std::string text = date(manager, static_cast<long>(t), false) + " " + clock(manager, static_cast<long>(t), false, true);
        if (size) { size_t k = std::min(text.size(), size - 1); std::memcpy(buffer, text.data(), k); buffer[k] = 0; }
        return static_cast<int>(text.size());
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* The firmware's text encodings, or its braille ones: Encodings::getEncodingsMap and
 * getBrfEncodingsMap return a copy of a static std::map<std::string, std::string> (64-byte nodes,
 * key at +0x10 and value at +0x28: the encoding's name, such as "UTF-8", and its message id,
 * "Mess_UTF-8"), filled for the system language the first time. Entry INDEX in key order, the
 * order the stock editors list them (Braille Reader 2.6 in English: UTF-16, UTF-8, Windows-1252;
 * braille ISO-8859-15, then UTF-8 as Mess_DefaultBrfEncoding). */
extern "C" int brt_file_encodings(BrtRuntime *self, int braille, size_t index, char *id, size_t id_size, char *name, size_t name_size) {
    try {
        error.clear(); if (!self || (!id && id_size) || (!name && name_size)) throw std::runtime_error("invalid encoding query");
        self->check();
        using Map = std::map<std::string, std::string>;
        auto get = reinterpret_cast<Map(*)()>(dlsym(self->libraries[2], braille
            ? "_ZN9Encodings18getBrfEncodingsMapB5cxx11Ev" : "_ZN9Encodings15getEncodingsMapB5cxx11Ev"));
        if (!get) return -1;
        Map map = get();
        if (index >= map.size()) return 0;
        auto at = std::next(map.begin(), static_cast<long>(index));
        auto copy = [](const std::string &text, char *out, size_t size) {
            if (!size) return;
            size_t k = std::min(text.size(), size - 1); std::memcpy(out, text.data(), k); out[k] = 0;
        };
        copy(at->second, id, id_size); copy(at->first, name, name_size);
        return 1;
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_edit_field(BrtRuntime *self, uint32_t container, uint32_t id) {
    try {
        error.clear(); if (!self) throw std::runtime_error("invalid text field");
        self->check();
        uint64_t serial = on_list(self, container, [&](BrtRuntime::ProjectedContainer &) {
            if (!self->projected(container, BrtRuntime::Kind::Text, id)) throw std::runtime_error("unknown text field id");
        });
        return self->enqueue_on(serial, [self, id](const std::shared_ptr<BrtRuntime::Container> &node) {
            self->edit_field_now(*node, id);
        });
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
/* DEVICE FACTS. PlatformBaseApp::getSysLang and getModelNameInternal are const getters that return a
 * reference to a std::string member (each is "add r0, r0, #offset; bx lr" on Braille Reader 2.6
 * and NLS eReader 3.1). */
static int app_string(BrtRuntime *self, const char *name, char *buffer, size_t size) {
    try {
        error.clear(); if (!self || (!buffer && size)) throw std::runtime_error("invalid device query");
        self->check();
        auto getter = reinterpret_cast<const std::string &(*)(const void *)>(dlsym(self->libraries[1], name));
        if (!getter || !self->app) return -1;
        const std::string &text = getter(self->app);
        if (text.size() > INT32_MAX) throw std::runtime_error("device text too long");
        if (size) { size_t k = std::min(text.size(), size - 1); std::memcpy(buffer, text.data(), k); buffer[k] = 0; }
        return static_cast<int>(text.size());
    } catch (const std::exception &e) { error = e.what(); return -1; }
}
extern "C" int brt_system_language(BrtRuntime *self, char *buffer, size_t size) {
    return app_string(self, "_ZNK15PlatformBaseApp10getSysLangB5cxx11Ev", buffer, size);
}
extern "C" int brt_model_name(BrtRuntime *self, char *buffer, size_t size) {
    return app_string(self, "_ZNK15PlatformBaseApp20getModelNameInternalB5cxx11Ev", buffer, size);
}
