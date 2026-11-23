/* Host fixture: native focus arguments without firmware libraries.
 *
 * The fake PlatformBaseApp object carries the three vtables the runtime hooks
 * (primary at +0, key observer at +176, focus observer at +184) and a root
 * Container table. Its resume entry reproduces BaseApp::onResumeEvent
 * (3.1 libBaseApp 0xbfe34): an empty argument calls primary onFocusGet; a
 * non-empty one is parsed into Args (std::map<string,string>; key=value items
 * separated by spaces outside double quotes, quotes stripped) and passed to
 * primary onFocusGetWithArgument. Only when that returns true does it call
 * the root Container's onResume (vptr slot 29) and displayCurrentContainer,
 * which calls Container::displayCurrentItem (slot 8). Neither runs Container
 * onFocus (slot 28); that comes from callOnFocus, e.g. a native dialog
 * returning. While `dialog` is set, the current container is a firmware one
 * that is not the app's; while `screen` is set (and no dialog), it is a
 * container the app pushed. */
#include "native_runtime.cpp"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

using Args = std::map<std::string, std::string>;
static int focus_get_calls, focus_args_calls, root_focus_calls, root_resume_calls, root_display_calls, failures;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

extern "C" bool fake_focus_get(void *) __asm__("_ZN7BaseApp10onFocusGetEv");
extern "C" bool fake_focus_args(void *, Args &) __asm__("_ZN7BaseApp22onFocusGetWithArgumentER4Args");
extern "C" void fake_unset_container(void *) __asm__("_ZN7BaseApp21unsetCurrentContainerEv");
extern "C" bool fake_focus_get(void *) { ++focus_get_calls; return true; }
extern "C" bool fake_focus_args(void *, Args &) { ++focus_args_calls; return true; }
extern "C" void fake_unset_container(void *) {}
/* BaseApp::setCurrentContainer: the container becomes current and gets onFocus (slot 28), as the
 * firmware's callOnFocus does. Defined after FakeApp. */
extern "C" void fake_set_current(void *, void *, bool, bool) __asm__("_ZN7BaseApp19setCurrentContainerEP9Containerbb");
extern "C" int app_argument(BrtRuntime *, const char *, char *, size_t);
extern "C" const char *app_error(void);
/* bread_app_poll on a BreadApp bound to runtime: -2 if it reported no
 * BRT_INPUT_STATE, else bread_app_argument's result for key. */
extern "C" int app_state_argument(BrtRuntime *, const char *, char *, size_t);
extern "C" void app_state_reset(void);

static void other_slot(void *) {}
static void fake_key(void *, const void *) {}
static bool fake_root_key(void *, const void *) { return false; }
static void fake_root_focus(void *) { ++root_focus_calls; }
static void fake_root_resume(void *) { ++root_resume_calls; }
static void fake_root_display(void *, bool) { ++root_display_calls; }
static bool no_dispatch(void *) { return false; }
static void fake_pause(void *, const int &) {}
static void fake_validate(void *, void *, const std::wstring *) {}
static void fake_discard(void *, void *) {}

struct FakeApp {
    alignas(8) unsigned char object[0x600]{};
    std::array<void*, 53> primary{};
    std::array<void*, 5> key{};
    std::array<void*, 6> focus{};
    std::array<void*, 44> root_table{};
    alignas(8) unsigned char root[256]{};
    alignas(8) unsigned char dialog_container[8]{};
    alignas(8) unsigned char screen_container[8]{};
    alignas(8) unsigned char plain_container[8]{};   // an app dialog on the firmware's own vtable
    bool dialog = false;
    void *screen = nullptr;
    std::string nested; // delivered reentrantly inside the next resume, before its focus call
    const Profile *profile;
    static FakeApp *current;
    static Args parse(const std::string &text) {
        Args args; std::string item; bool quoted = false;
        auto flush = [&] {
            size_t equals = item.find('=');
            if (equals != std::string::npos) args[item.substr(0, equals)] = item.substr(equals + 1);
            item.clear();
        };
        for (char c : text) {
            if (c == '"') quoted = !quoted;
            else if (c == ' ' && !quoted) flush();
            else item += c;
        }
        flush();
        return args;
    }
    static void resume(void *observer, const std::string &argument) {
        void *app = static_cast<char*>(observer) - 184;
        void **table = *static_cast<void***>(app);
        auto *self = current;
        if (!self->nested.empty()) { std::string inner; inner.swap(self->nested); self->deliver(inner); }
        bool redisplay;
        if (argument.empty()) redisplay = reinterpret_cast<bool(*)(void*)>(table[self->profile->focus_get_slot])(app);
        else {
            Args args = parse(argument);
            redisplay = reinterpret_cast<bool(*)(void*,Args&)>(table[self->profile->focus_args_slot])(app, args);
        }
        if (!redisplay) return;
        void **root_vptr = *reinterpret_cast<void***>(self->root);
        reinterpret_cast<void(*)(void*)>(root_vptr[29])(self->root); // Container onResume
        // displayCurrentContainer -> Container::displayCurrentItem(true)
        reinterpret_cast<void(*)(void*,bool)>(root_vptr[8])(self->root, true);
    }
    /* BaseApp::callOnFocus: root Container onFocus (slot 28), e.g. a dialog returning. */
    void refocus() {
        void **root_vptr; std::memcpy(&root_vptr, root, sizeof root_vptr);
        reinterpret_cast<void(*)(void*)>(root_vptr[28])(root);
    }
    explicit FakeApp(const Profile *p) : profile(p) {
        current = this;
        primary[0] = nullptr; primary[1] = reinterpret_cast<void*>(0x1234);
        for (int i = 0; i < p->primary_slots; ++i) primary[i + 2] = reinterpret_cast<void*>(other_slot);
        primary[p->focus_get_slot + 2] = reinterpret_cast<void*>(fake_focus_get);
        primary[p->focus_args_slot + 2] = reinterpret_cast<void*>(fake_focus_args);
        key[0] = reinterpret_cast<void*>(intptr_t(-176)); key[4] = reinterpret_cast<void*>(fake_key);
        focus[0] = reinterpret_cast<void*>(intptr_t(-184));
        focus[4] = reinterpret_cast<void*>(resume); focus[5] = reinterpret_cast<void*>(fake_pause);
        root_table[30] = reinterpret_cast<void*>(fake_root_focus); root_table[33] = reinterpret_cast<void*>(fake_root_key);
        root_table[31] = reinterpret_cast<void*>(fake_root_resume); root_table[10] = reinterpret_cast<void*>(fake_root_display);
        // Container slots 0/1 hold IEditPromptValidator onValidate/onDiscard, which text fields need.
        root_table[2] = reinterpret_cast<void*>(fake_validate); root_table[3] = reinterpret_cast<void*>(fake_discard);
        set(0, primary.data() + 2); set(176, key.data() + 2); set(184, focus.data() + 2);
        void **root_vptr = root_table.data() + 2; std::memcpy(root, &root_vptr, sizeof root_vptr);
    }
    void set(size_t offset, void **table) { std::memcpy(object + offset, &table, sizeof table); }
    void **at(size_t offset) { void **table; std::memcpy(&table, object + offset, sizeof table); return table; }
    void deliver(const std::string &argument) {
        void *observer = object + 184;
        reinterpret_cast<void(*)(void*,const std::string&)>(at(184)[2])(observer, argument);
    }
    void pause() {
        int activity = 0;
        reinterpret_cast<void(*)(void*,const int&)>(at(184)[3])(object + 184, activity);
    }
};
FakeApp *FakeApp::current;
extern "C" void fake_set_current(void *, void *container, bool, bool) {
    auto *fake = FakeApp::current;
    fake->screen = container == fake->root ? nullptr : container;
    void **vptr; std::memcpy(&vptr, container, sizeof vptr);
    reinterpret_cast<void(*)(void*)>(vptr[28])(container);
}

static BrtRuntime *open_fixture(FakeApp &fake, const Profile *profile) {
    auto *runtime = new BrtRuntime;
    runtime->profile = profile;
    runtime->libraries[0] = dlopen(nullptr, RTLD_NOW);
    runtime->app = fake.object;
    runtime->root = Shared(fake.root, [](void *) {});
    BrtRuntime::instance = runtime;
    runtime->install_guards();
    runtime->current_container = [](void *) -> void * {
        auto *fake = FakeApp::current;
        return fake->dialog ? fake->dialog_container : fake->screen ? fake->screen : fake->root;
    };
    runtime->dispatch = no_dispatch;
    runtime->running = true;
    app_state_reset();
    return runtime;
}
static void close_fixture(BrtRuntime *runtime) {
    runtime->app = nullptr; runtime->root.reset();
    delete runtime;
}
static std::string get(BrtRuntime *runtime, const char *key, int expected) {
    char value[4200] = "unchanged";
    int result = brt_focus_argument(runtime, key, value, sizeof value);
    CHECK(result == expected);
    if (result != 1) CHECK(!std::strcmp(value, "unchanged")); // 0/-1 leave the buffer alone
    return result == 1 ? std::string(value) : std::string();
}

static void focus(const Profile *profile) {
    const char *path = "/mnt/user/userdata//books/alpha.zzz";
    FakeApp fake(profile);
    BrtRuntime *runtime = open_fixture(fake, profile);
    CHECK(fake.at(0) != fake.primary.data() + 2); // primary vptr moved to the runtime copy
    CHECK(fake.at(0)[-1] == reinterpret_cast<void*>(0x1234)); // RTTI word retained
    CHECK(fake.at(0)[profile->focus_get_slot] == reinterpret_cast<void*>(fake_focus_get));
    CHECK(get(runtime, "content", 0).empty()); // not focused yet
    char value[64];
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == -2); // nothing changed yet
    focus_get_calls = focus_args_calls = root_focus_calls = root_resume_calls = root_display_calls = 0;
    /* Launch: the STATE event that follows the resume carries the argument. */
    fake.deliver(std::string("content=\"") + path + "\"");
    CHECK(focus_get_calls == 1 && focus_args_calls == 0);
    CHECK(root_resume_calls == 1 && root_display_calls == 1 && root_focus_calls == 0);
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 1 && !std::strcmp(value, path));
    CHECK(get(runtime, "content", 1) == path);
    CHECK(get(runtime, "other", 0).empty());
    CHECK(app_argument(runtime, "missing", value, sizeof value) == 0);
    /* A native dialog returning to the root is a new focus epoch without it. */
    BrtState state{}; CHECK(!brt_state(runtime, &state) && state.focused);
    uint64_t epoch = state.focus_epoch;
    fake.refocus();
    CHECK(root_focus_calls == 1 && !brt_state(runtime, &state) && state.focused && state.focus_epoch == epoch + 1);
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    CHECK(get(runtime, "content", 0).empty());
    /* Relaunch with the same argument while focused: a new epoch, argument again. */
    fake.deliver(std::string("content=\"") + path + "\"");
    CHECK(!brt_state(runtime, &state) && state.focus_epoch > epoch + 1);
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 1 && !std::strcmp(value, path));
    /* A plain resume (empty argument) belongs to a new focus without arguments. */
    fake.deliver("");
    CHECK(focus_get_calls == 3 && focus_args_calls == 0);
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    CHECK(get(runtime, "content", 0).empty());
    /* ...and so does a dialog refocus after it. */
    fake.refocus();
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    /* A pause ends the focus that owned the arguments. */
    fake.deliver("content=/a mode=b");
    CHECK(get(runtime, "content", 1) == "/a" && get(runtime, "mode", 1) == "b");
    fake.pause();
    CHECK(get(runtime, "content", 0).empty());
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    close_fixture(runtime);
}

static void delivery(const Profile *profile) {
    const char *path = "/mnt/user/userdata//books/alpha.zzz";
    char value[64];
    FakeApp fake(profile);
    BrtRuntime *runtime = open_fixture(fake, profile);
    fake.deliver("");
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    /* Relaunched while a native dialog is current: nothing until it returns. */
    fake.dialog = true;
    fake.deliver(std::string("content=\"") + path + "\"");
    BrtState state{}; CHECK(!brt_state(runtime, &state) && state.focused && !state.root_current);
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    CHECK(get(runtime, "content", 0).empty());
    fake.dialog = false; fake.refocus(); // the dialog returns to the root
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 1 && !std::strcmp(value, path));
    CHECK(get(runtime, "content", 1) == path);
    fake.dialog = true; fake.refocus(); // a refocus that leaves a dialog current is not the root
    fake.dialog = false; fake.refocus(); // second dialog round trip
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    CHECK(get(runtime, "content", 0).empty());
    /* A pause while the argument waits for the root discards it. */
    fake.dialog = true; fake.deliver("content=/pending");
    fake.pause(); fake.dialog = false; fake.refocus();
    CHECK(get(runtime, "content", 0).empty());
    /* A nested resume during an outer one keeps its own (newer) arguments. */
    fake.nested = "content=/inner";
    fake.deliver("content=/outer");
    CHECK(get(runtime, "content", 1) == "/inner");
    fake.nested = "";
    fake.deliver("content=/outer");
    CHECK(get(runtime, "content", 1) == "/outer");
    /* Quoted values keep their spaces, as ArgumentParser does. */
    fake.deliver("content=\"/a b.brf\" mode=x");
    CHECK(get(runtime, "content", 1) == "/a b.brf" && get(runtime, "mode", 1) == "x");
    close_fixture(runtime);
}

/* An app on one of its own pushed screens gets the argument with the launch's focus change, not
 * only once it pops back to the root; popping back later does not deliver it again. */
static void screens(const Profile *profile) {
    char value[64];
    FakeApp fake(profile);
    BrtRuntime *runtime = open_fixture(fake, profile);
    /* The app's screens share the root's vtable copy, so showing one (the runtime's set_current,
     * as for a pushed screen) reaches the runtime's focus hook through BaseApp::setCurrentContainer. */
    std::memcpy(fake.screen_container, fake.root, sizeof(void *));
    auto push = [&](BrtRuntime::ContainerKind kind) {
        auto node = std::make_shared<BrtRuntime::Container>();
        node->kind = kind; node->id = 7; node->serial = 100;
        node->native = Shared(fake.screen_container, [](void *) {});
        runtime->nodes.push_back(node);
        runtime->set_current(*node);
        CHECK(fake.screen == fake.screen_container);
    };
    auto pop = [&] { runtime->nodes.pop_back(); fake.screen = nullptr; fake.refocus(); };
    fake.deliver("");
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    /* A pushed surface is current: delivered at once. */
    push(BrtRuntime::ContainerKind::Surface);
    BrtState state{}; CHECK(!brt_state(runtime, &state) && state.surface_current && !state.root_current && state.current == 7);
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    fake.deliver("content=/surface.brf");
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 1 && !std::strcmp(value, "/surface.brf"));
    CHECK(get(runtime, "content", 1) == "/surface.brf");
    /* Back on the root: no second delivery, no stale path. */
    pop();
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    CHECK(get(runtime, "content", 0).empty());
    /* A pushed widget list is current: delivered at once too. */
    push(BrtRuntime::ContainerKind::List);
    CHECK(!brt_state(runtime, &state) && !state.surface_current && !state.root_current && state.current == 7);
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    fake.deliver("content=/list.brf");
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 1 && !std::strcmp(value, "/list.brf"));
    /* Held while a firmware screen that is not the app's is current, then delivered once when
     * it returns to the app's list (not only to the root)... */
    fake.dialog = true;
    fake.deliver("content=/held.brf");
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    CHECK(get(runtime, "content", 0).empty());
    fake.dialog = false; fake.refocus();
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 1 && !std::strcmp(value, "/held.brf"));
    /* ...and not again when the app returns to the root. */
    pop();
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    CHECK(get(runtime, "content", 0).empty());
    /* Held, then the app shows its own dialog whose vtable is the firmware's (a question, a value
     * dialog): no focus hook runs, and showing it delivers the argument. */
    static std::array<void*, 32> plain{};
    for (auto &slot : plain) slot = reinterpret_cast<void*>(other_slot);
    void **plain_vptr = plain.data() + 2; std::memcpy(fake.plain_container, &plain_vptr, sizeof plain_vptr);
    fake.dialog = true;
    fake.deliver("content=/question.brf");
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    fake.dialog = false;
    auto question = std::make_shared<BrtRuntime::Container>();
    question->kind = BrtRuntime::ContainerKind::Question; question->id = 9; question->serial = 101;
    question->native = Shared(fake.plain_container, [](void *) {});
    runtime->nodes.push_back(question);
    int hooked = root_focus_calls;
    runtime->set_current(*question);
    CHECK(root_focus_calls == hooked && fake.screen == fake.plain_container);
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 1 && !std::strcmp(value, "/question.brf"));
    pop();
    CHECK(app_state_argument(runtime, "content", value, sizeof value) == 0);
    close_fixture(runtime);
}

static void limits(const Profile *profile) {
    FakeApp fake(profile);
    BrtRuntime *runtime = open_fixture(fake, profile);
    focus_get_calls = focus_args_calls = 0;
    fake.deliver("content=" + std::string(4096, 'v'));
    CHECK(get(runtime, "content", 1).size() == 4096);
    fake.deliver("content=" + std::string(4097, 'v'));
    CHECK(get(runtime, "content", 0).empty());
    std::string pairs;
    for (int i = 0; i < 32; ++i) pairs += "k" + std::to_string(i) + "=v ";
    fake.deliver(pairs);
    CHECK(get(runtime, "k31", 1) == "v");
    fake.deliver(pairs + "k32=v");
    CHECK(get(runtime, "k0", 0).empty());
    fake.deliver(std::string(64, 'k') + "=v content=x");
    CHECK(get(runtime, "content", 1) == "x");
    fake.deliver(std::string(65, 'k') + "=v content=x");
    CHECK(get(runtime, "content", 0).empty());
    fake.deliver("=v content=x"); // empty key
    CHECK(get(runtime, "content", 0).empty());
    fake.deliver(std::string("k\0y=v content=x", 15)); // NUL in key
    CHECK(get(runtime, "content", 0).empty());
    fake.deliver(std::string("content=x v=a\0b", 15)); // NUL in value
    CHECK(get(runtime, "content", 0).empty());
    fake.deliver(std::string("content=x v=ab", 14));
    CHECK(get(runtime, "content", 1) == "x");
    CHECK(focus_get_calls == 10 && focus_args_calls == 0); // rejected arguments still redisplay
    close_fixture(runtime);
}

static void capacity(const Profile *profile) {
    FakeApp fake(profile);
    BrtRuntime *runtime = open_fixture(fake, profile);
    fake.deliver("content=\"/mnt/user/userdata//books/alpha.zzz\"");
    char small[35];
    CHECK(brt_focus_argument(runtime, "content", small, sizeof small) == -1);
    CHECK(std::strstr(brt_error(), "36"));
    CHECK(app_argument(runtime, "content", small, sizeof small) == -1);
    CHECK(std::strstr(app_error(), "36"));
    char exact[36];
    CHECK(brt_focus_argument(runtime, "content", exact, sizeof exact) == 1 && !std::strcmp(exact, "/mnt/user/userdata//books/alpha.zzz"));
    CHECK(brt_focus_argument(nullptr, "content", exact, sizeof exact) == -1);
    CHECK(brt_focus_argument(runtime, nullptr, exact, sizeof exact) == -1);
    CHECK(brt_focus_argument(runtime, "content", nullptr, sizeof exact) == -1);
    CHECK(app_argument(nullptr, "content", exact, sizeof exact) == -1);
    close_fixture(runtime);
}

static void mismatch(const Profile *profile) {
    for (int which = 0; which < 3; ++which) {
        FakeApp fake(profile);
        if (which == 0) fake.primary[profile->focus_get_slot + 2] = reinterpret_cast<void*>(other_slot);
        if (which == 1) fake.primary[profile->focus_args_slot + 2] = reinterpret_cast<void*>(other_slot);
        if (which == 2) fake.primary[0] = reinterpret_cast<void*>(intptr_t(-8));
        auto *runtime = new BrtRuntime;
        runtime->profile = profile; runtime->libraries[0] = dlopen(nullptr, RTLD_NOW);
        runtime->app = fake.object; runtime->root = Shared(fake.root, [](void *) {});
        BrtRuntime::instance = runtime;
        bool threw = false;
        try { runtime->install_guards(); }
        catch (const std::exception &e) { threw = std::strstr(e.what(), "mismatch") != nullptr; }
        CHECK(threw);
        /* Fail closed: no vtable was replaced. */
        CHECK(fake.at(0) == fake.primary.data() + 2 && fake.at(176) == fake.key.data() + 2 &&
              fake.at(184) == fake.focus.data() + 2);
        close_fixture(runtime);
    }
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    std::string group = argv[1];
    for (const auto &profile : profiles) {
        if (group == "focus") focus(&profile);
        else if (group == "delivery") delivery(&profile);
        else if (group == "screens") screens(&profile);
        else if (group == "limits") limits(&profile);
        else if (group == "capacity") capacity(&profile);
        else if (group == "mismatch") mismatch(&profile);
        else return 2;
    }
    if (failures) return 1;
    std::puts("ok");
    return 0;
}
