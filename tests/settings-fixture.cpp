// Host fixture for bread-settings: a fake Settings toolkit (libBaseApp and
// libhwcommon in one library) with the pinned symbols and object layouts the
// host calls, plus the scenarios test_settings_host.py runs through real ELF
// interposition. FIXTURE_NLS31 selects the NLS 3.1 HWLabel toolkit.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>
using Shared = std::shared_ptr<void>;
struct Item { std::string label, type; void *parent{}; bool active{};
    std::function<void(bool)> changed; std::function<bool(bool)> blocked; };
struct Page { std::string name; void *app{}, *parent{}; std::vector<Shared> items; };
static std::map<void *, Item> items;
static std::map<void *, Page> pages;
static std::map<void *, std::string> labels;
static void *current;
static unsigned errors, destroyed_pages, shows;
static std::string last_error;
#ifdef FIXTURE_NLS31
constexpr unsigned action_words = 29, action_slot = 25;
#else
constexpr unsigned action_words = 28, action_slot = 24;
#endif
extern "C" void *action_table[action_words] asm("_ZTV11BasicAction");
void *action_table[action_words]{};
static void *label_table[2]{};
static void *widget_table[28]{};
static void *page_table[44]{};
static void require(bool condition, const std::string &message) { if (!condition) throw std::runtime_error(message); }
extern "C" void *prompt_destroy(void *) asm("_ZN6PromptD1Ev");
extern "C" void *prompt_delete(void *) asm("_ZN6PromptD0Ev");
extern "C" void *prompt_destroy(void *p) { items.erase(p); return p; }
extern "C" void *prompt_delete(void *p) { prompt_destroy(p); ::operator delete(p); return p; }
static void label_delete(void *p) { labels.erase(p); ::operator delete(p); }
static Shared share_prompt(void *p) { return Shared(p, [](void *v) {
    auto table = *static_cast<void ***>(v);
    reinterpret_cast<void *(*)(void *)>(table[2])(v);
}); }
static void *make_item(const std::string &label, void *parent, const char *type) {
    void *p = ::operator new(112); *static_cast<void ***>(p) = widget_table + 2;
    items[p].label = label; items[p].parent = parent; items[p].type = type; return p;
}
static void page_common(void *p, const std::string &name, void *app, void *parent, const std::string &close) {
    *static_cast<void ***>(p) = page_table + 2;
    pages[p] = Page{name, app, parent, {}};
    if (parent && !close.empty()) pages[p].items.push_back(share_prompt(make_item(close, p, "back")));
}
#ifndef FIXTURE_NLS31
extern "C" void *label_ctor(void *, const std::string &) asm("_ZN5LabelC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE");
extern "C" void *label_ctor(void *p, const std::string &text) {
    *static_cast<void ***>(p) = label_table; labels[p] = text; return p;
}
extern "C" void *action_ctor(void *, Shared, void *) asm("_ZN11BasicActionC1ESt10shared_ptrI5LabelEP9Container");
extern "C" void *action_ctor(void *p, Shared label, void *parent) {
    *static_cast<void ***>(p) = action_table + 2;
    items[p].label = labels.at(label.get()); items[p].parent = parent; items[p].type = "action"; return p;
}
extern "C" void *page_ctor1(void *, const std::string &, void *, void *, Shared) asm("_ZN9ContainerC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP7BaseAppPS_St10shared_ptrI5LabelE");
extern "C" void *page_ctor1(void *p, const std::string &name, void *app, void *parent, Shared close) {
    page_common(p, name, app, parent, close ? labels.at(close.get()) : ""); return p;
}
extern "C" void *page_ctor2(void *, const std::string &, void *, void *, Shared) asm("_ZN9ContainerC2ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP7BaseAppPS_St10shared_ptrI5LabelE");
extern "C" void *page_ctor2(void *p, const std::string &n, void *a, void *parent, Shared close) { return page_ctor1(p, n, a, parent, std::move(close)); }
static void *make_page(void *p, const std::string &name, void *app, void *parent) {
    // The firmware constructs through the interposable PLT symbol.
    using Ctor = void *(*)(void *, const std::string &, void *, void *, Shared);
    auto ctor = reinterpret_cast<Ctor>(dlsym(RTLD_DEFAULT, std::getenv("UI_CTOR2") ? "_ZN9ContainerC2ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP7BaseAppPS_St10shared_ptrI5LabelE" : "_ZN9ContainerC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP7BaseAppPS_St10shared_ptrI5LabelE"));
    return ctor(p, name, app, parent, {});
}
extern "C" void show_error(void *, Shared, int, int) asm("_ZN7BaseApp9showErrorESt10shared_ptrI5LabelE12FeedbackType14MessageRefresh");
extern "C" void show_error(void *, Shared text, int, int) { last_error = labels.at(text.get()); require(!last_error.empty(), "empty error"); ++errors; }
extern "C" void *toggle_ctor(void *, Shared, void *, const std::string &, const std::string &, bool,
    const std::function<void(bool)> &, const std::function<bool(bool)> &, const std::string &)
    asm("_ZN17ToggleValuePromptC1ESt10shared_ptrI5LabelEP9ContainerRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEESC_bRKSt8functionIFvbEERKSD_IFbbEESC_");
extern "C" void *toggle_ctor(void *p, Shared label, void *parent, const std::string &on, const std::string &off, bool active,
    const std::function<void(bool)> &changed, const std::function<bool(bool)> &blocked, const std::string &) {
    *static_cast<void ***>(p) = widget_table + 2;
    auto &v = items[p]; v.label = labels.at(label.get()) + " [" + on + "/" + off + "]"; v.parent = parent; v.type = "toggle";
    v.active = active; v.changed = changed; v.blocked = blocked; return p;
}
#else
using Segments31 = std::vector<std::tuple<std::string, int, unsigned>>;
static void *hw_table31[2];
static unsigned hw_live31;
static Segments31 &segments31(void *p) { return *reinterpret_cast<Segments31 *>(static_cast<void **>(p) + 1); }
static std::string text31(const void *p) { auto &v = segments31(const_cast<void *>(p)); return v.empty() ? "" : std::get<0>(v.front()); }
static void hw_destroy31(void *p) { segments31(p).~Segments31(); --hw_live31; }
extern "C" void *hw_ctor31(void *, const Segments31 &) asm("_ZN7HWLabelC1ERKSt6vectorIN5sdbus6StructIJNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEijEEESaIS9_EE");
extern "C" void *hw_ctor31(void *p, const Segments31 &v) {
    hw_table31[0] = reinterpret_cast<void *>(hw_destroy31); *static_cast<void ***>(p) = hw_table31;
    new (static_cast<void **>(p) + 1) Segments31(v); ++hw_live31; return p;
}
extern "C" std::string hw_text31(const void *) asm("_ZNK7HWLabel12getTTSStringB5cxx11Ev");
extern "C" std::string hw_text31(const void *p) { return text31(p); }
struct Label31 { void *storage[6]{}; explicit Label31(const std::string &s) { hw_ctor31(storage, Segments31{{s, 0, 0u}}); } ~Label31() { hw_destroy31(storage); } };
extern "C" void *page_ctor31(void *, const void *, void *, void *, void *) asm("_ZN9ContainerC1ERK7HWLabelP7BaseAppPS_S0_");
extern "C" void *page_ctor31(void *p, const void *title, void *app, void *parent, void *close) {
    page_common(p, text31(title), app, parent, text31(close)); return p;
}
extern "C" void *page_ctor31_2(void *, const void *, void *, void *, void *) asm("_ZN9ContainerC2ERK7HWLabelP7BaseAppPS_S0_");
extern "C" void *page_ctor31_2(void *p, const void *title, void *app, void *parent, void *close) { return page_ctor31(p, title, app, parent, close); }
static void *make_page(void *p, const std::string &name, void *app, void *parent) {
    using Ctor = void *(*)(void *, const void *, void *, void *, void *);
    auto ctor = reinterpret_cast<Ctor>(dlsym(RTLD_DEFAULT, std::getenv("UI_CTOR2") ? "_ZN9ContainerC2ERK7HWLabelP7BaseAppPS_S0_" : "_ZN9ContainerC1ERK7HWLabelP7BaseAppPS_S0_"));
    Label31 title(name), close("");
    return ctor(p, title.storage, app, parent, close.storage);
}
extern "C" void *action_ctor31(void *, const void *, void *) asm("_ZN11BasicActionC1ERK7HWLabelP9Container");
extern "C" void *action_ctor31(void *p, const void *label, void *parent) {
    *static_cast<void ***>(p) = action_table + 2; auto &v = items[p]; v.label = text31(label); v.parent = parent; v.type = "action"; return p;
}
extern "C" void show_error31(void *, const void *, int, int) asm("_ZN7BaseApp9showErrorERK7HWLabel12FeedbackType14MessageRefresh");
extern "C" void show_error31(void *, const void *p, int, int) { last_error = text31(p); require(!last_error.empty(), "empty error"); ++errors; }
extern "C" void *toggle_ctor31(void *, const void *, void *, void *, void *, bool, const std::function<void(bool)> &, const std::function<bool(bool)> &, void *)
    asm("_ZN17ToggleValuePromptC1ERK7HWLabelP9ContainerS0_S0_bRKSt8functionIFvbEERKS5_IFbbEES0_");
extern "C" void *toggle_ctor31(void *p, const void *label, void *parent, void *on, void *off, bool active,
    const std::function<void(bool)> &changed, const std::function<bool(bool)> &blocked, void *suffix) {
    require(text31(suffix).empty(), "HWLabel toggle suffix");
    *static_cast<void ***>(p) = widget_table + 2; auto &v = items[p];
    v.label = text31(label) + " [" + text31(on) + "/" + text31(off) + "]"; v.parent = parent; v.type = "toggle";
    v.active = active; v.changed = changed; v.blocked = blocked; return p;
}
#endif
static void insert(void *page, Shared p, int index = -1) {
    auto &v = pages.at(page).items;
    if (index >= 0 && static_cast<unsigned>(index) <= v.size()) v.insert(v.begin() + index, std::move(p));
    else if (!v.empty() && items.at(v.back().get()).type == "back") v.insert(v.end() - 1, std::move(p));
    else v.push_back(std::move(p));
}
extern "C" void *add_raw(void *, void *) asm("_ZN9Container9addPromptEP6Prompt");
extern "C" void *add_raw(void *page, void *p) { insert(page, share_prompt(p)); return p; }
extern "C" Shared add_shared(void *, Shared) asm("_ZN9Container9addPromptESt10shared_ptrI6PromptE");
extern "C" Shared add_shared(void *page, Shared p) { insert(page, p); return p; }
extern "C" Shared add_index(void *, Shared, int) asm("_ZN9Container9addPromptESt10shared_ptrI6PromptEi");
extern "C" Shared add_index(void *page, Shared p, int i) { insert(page, p, i); return p; }
extern "C" void clear_page(void *) asm("_ZN9Container5clearEv");
extern "C" void clear_page(void *p) { pages.at(p).items.clear(); }
// Like the firmware: adds the close row unless the page already has one.
extern "C" void add_close(void *) asm("_ZN9Container14addClosePromptEv");
extern "C" void add_close(void *page) {
    for (const auto &p : pages.at(page).items) if (items.at(p.get()).type == "close") return;
    pages.at(page).items.push_back(share_prompt(make_item("Mess_Close", page, "close")));
}
// getPromptByLabel: the row whose label matches, by the label's text.
static Shared prompt_labelled(void *page, const std::string &text) {
    for (const auto &p : pages.at(page).items) if (items.at(p.get()).label == text) return p;
    return Shared();
}
#ifdef FIXTURE_NLS31
extern "C" Shared find_prompt(void *, const void *) asm("_ZN9Container16getPromptByLabelERK7HWLabel");
extern "C" Shared find_prompt(void *page, const void *label) { return prompt_labelled(page, text31(label)); }
#else
extern "C" Shared find_prompt(void *, const Shared &) asm("_ZN9Container16getPromptByLabelERKSt10shared_ptrI5LabelE");
extern "C" Shared find_prompt(void *page, const Shared &label) { return prompt_labelled(page, labels.at(label.get())); }
#endif
extern "C" std::vector<Shared> *prompt_list(void *) asm("_ZN9Container10getPromptsEv");
extern "C" std::vector<Shared> *prompt_list(void *page) { return &pages.at(page).items; }
extern "C" int count_of(void *) asm("_ZN9Container18getNumberOfPromptsEv");
extern "C" int count_of(void *page) { return static_cast<int>(pages.at(page).items.size()); }
extern "C" void *destroy_page(void *) asm("_ZN9ContainerD1Ev");
extern "C" void *destroy_page(void *p) { pages.erase(p); ++destroyed_pages; return p; }
extern "C" void *destroy_page2(void *) asm("_ZN9ContainerD2Ev");
extern "C" void *destroy_page2(void *p) { return destroy_page(p); }
extern "C" void *delete_page(void *) asm("_ZN9ContainerD0Ev");
extern "C" void *delete_page(void *p) {
    // A deleting destructor reaches the complete one through the PLT.
    reinterpret_cast<void *(*)(void *)>(dlsym(RTLD_DEFAULT, "_ZN9ContainerD1Ev"))(p);
    ::operator delete(p); return p;
}
extern "C" void set_current(void *, void *, bool, bool) asm("_ZN7BaseApp19setCurrentContainerEP9Containerbb");
extern "C" void set_current(void *, void *p, bool, bool) { current = p; ++shows; }
extern "C" void set_current_shared(void *, Shared, bool) asm("_ZN7BaseApp19setCurrentContainerESt10shared_ptrI9ContainerEb");
extern "C" void set_current_shared(void *, Shared p, bool) { current = p.get(); ++shows; }
extern "C" bool refresh_prompt(void *, bool) asm("_ZN6Prompt14refreshDisplayEb");
extern "C" bool refresh_prompt(void *p, bool) { require(items.count(p) != 0, "refreshing dead prompt"); return true; }
extern "C" void set_toggle(void *, bool) asm("_ZN17ToggleValuePrompt21setFirstElementActiveEb");
extern "C" void set_toggle(void *p, bool v) { items.at(p).active = v; }

// ---------------------------------------------------------------- scenarios
// Firmware-side calls go through the global symbol table, as the firmware's
// PLT does, so the preloaded host sees them.
template <class F> static F plt(const char *name) { auto f = reinterpret_cast<F>(dlsym(RTLD_DEFAULT, name)); require(f, name); return f; }
static void fw_add(void *page, void *p) { plt<void *(*)(void *, void *)>("_ZN9Container9addPromptEP6Prompt")(page, p); }
static void fw_show(void *app, void *page) { plt<void (*)(void *, void *, bool, bool)>("_ZN7BaseApp19setCurrentContainerEP9Containerbb")(app, page, true, true); }
static void fw_show_shared(void *app, void *page) { plt<void (*)(void *, Shared, bool)>("_ZN7BaseApp19setCurrentContainerESt10shared_ptrI9ContainerEb")(app, Shared(page, [](void *) {}), true); }
static void fw_clear(void *page) { plt<void (*)(void *)>("_ZN9Container5clearEv")(page); }
static void fw_close(void *page) { plt<void (*)(void *)>("_ZN9Container14addClosePromptEv")(page); }
static void fw_delete(void *page) { plt<void *(*)(void *)>("_ZN9ContainerD0Ev")(page); }

static std::vector<std::string> row_labels(void *page) {
    std::vector<std::string> out;
    for (const auto &p : pages.at(page).items) out.push_back(items.at(p.get()).label);
    return out;
}
static void *find(void *page, const std::string &label) {
    for (const auto &p : pages.at(page).items) {
        const auto &l = items.at(p.get()).label;
        if (l == label || l.rfind(label + " [", 0) == 0) return p.get();
    }
    throw std::runtime_error("missing row " + label);
}
static void activate(void *p) {
    auto &item = items.at(p);
    if (item.type == "back") { current = pages.at(item.parent).parent; return; }
    require(item.type == "action", "not an action: " + item.label);
    auto table = *static_cast<void ***>(p);
    require(reinterpret_cast<bool (*)(void *)>(table[action_slot])(p), "activation failed");
}
static void flip(void *page, const std::string &label) {
    auto &v = items.at(find(page, label));
    v.active = !v.active; v.changed(v.active);
}
static std::string join(const std::vector<std::string> &v) {
    std::string out;
    for (const auto &s : v) out += (out.empty() ? "" : "|") + s;
    return out;
}
static void report(const char *key, const std::string &value) { std::printf("%s=%s\n", key, value.c_str()); }

extern "C" int fixture_run(const char *argument) {
    try {
        label_table[1] = reinterpret_cast<void *>(label_delete);
        widget_table[3] = reinterpret_cast<void *>(prompt_destroy); widget_table[4] = reinterpret_cast<void *>(prompt_delete);
        std::string mode(argument);
        int app = 1;
        void *root = make_page(::operator new(240), "Setting container", &app, nullptr);
        fw_add(root, make_item("Language", root, "native"));
        fw_add(root, make_item("Speech", root, "native"));
        void *other = make_page(::operator new(240), "Other", &app, root);
        const bool late = std::getenv("UI_CLOSE_LATE") != nullptr;
        // NLS and Braille Reader Settings add close as an ordinary row.
        if (std::getenv("UI_CLOSE_ROW")) fw_add(root, make_item("Mess_Close", root, "native"));
        else if (!late) fw_close(root);
        if (mode == "shared") fw_show_shared(&app, root); else fw_show(&app, root);
        if (late) fw_close(root);
        report("root", join(row_labels(root)));
        if (mode == "plain" || mode == "shared") {
            for (const auto &label : row_labels(root)) {
                if (label == "Language" || label == "Speech" || label == "Mess_Close") continue;
                activate(find(root, label));
                report("page", label + ":" + join(row_labels(current)));
                if (std::getenv("UI_FLIP")) {
                    if (std::getenv("UI_BEFORE_FLIP")) require(std::system(std::getenv("UI_BEFORE_FLIP")) == 0, "before-flip command");
                    if (const char *where = std::getenv("UI_EXTRA_FD")) {  // an fd Settings would leak without CLOEXEC
                        int fd = open("/dev/null", O_RDONLY);
                        std::ofstream(where) << fd;
                    }
                    flip(current, std::getenv("UI_FLIP"));
                    report("after", join(row_labels(current)));
                    for (const auto &p : pages.at(current).items) {
                        auto &v = items.at(p.get());
                        if (v.type == "toggle") report("state", v.label + "=" + (v.active ? "on" : "off"));
                    }
                }
                activate(find(current, "Mess_Back"));
                require(current == root, "Back did not return to the root");
            }
            fw_show(&app, other);
            report("other_shown", current == other ? "yes" : "no");
            fw_show(&app, root);
            report("again", join(row_labels(root)));
            // A rebuilt root gets the rows back once, at its next show.
            fw_clear(root);
            fw_add(root, make_item("Language", root, "native"));
            fw_close(root);
            fw_show(&app, root);
            report("rebuilt", join(row_labels(root)));
        }
        report("errors", std::to_string(errors));
        report("last_error", last_error);
        report("shows", std::to_string(shows));
        current = nullptr;
        fw_delete(other);
        fw_delete(root);
        require(pages.empty(), "pages leaked: " + std::to_string(pages.size()));
        require(items.empty(), "prompts leaked: " + std::to_string(items.size()));
#ifndef FIXTURE_NLS31
        require(labels.empty(), "labels leaked");
#else
        require(hw_live31 == 0, "HWLabels leaked");
#endif
        std::printf("PASS %s\n", argument);
        return 0;
    } catch (const std::exception &e) {
        std::printf("FAIL %s: %s\n", argument, e.what());
        return 1;
    }
}
