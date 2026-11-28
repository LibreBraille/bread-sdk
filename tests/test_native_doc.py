"""The runtime's document (brt_create_doc and the brt_doc_* calls) over a fake SpeakableDocument.

Showing the firmware's document, its drawing and its own editing keys need the firmware and are
covered by the emulator acceptance runs. This checks the host-testable half: the profile fields,
the projection rules, construction (the vtable copy and its hooks, the exit function), Exit and the
context-menu key in the key hook, and focus.

The fakes are the firmware's exported symbols, defined here under their mangled names and exported
with -rdynamic, which the runtime resolves with dlsym as it does on the reader. A 64-bit host
cannot hold the 32-bit object layout (its pointers and std::function are larger), so the fake
document is laid out by a test profile with the same fields at aligned host offsets."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

import sanitizers

ROOT = Path(__file__).resolve().parents[1]

PROGRAM = r'''
#include "native_runtime.cpp"
#include <cassert>
#include <cstring>
#include <new>
#include <vector>
#include <atomic>
#include <thread>
using C = BrtRuntime::Container;
using K = BrtRuntime::ContainerKind;
static const bread_native::Profile *find(const char *name) {
    for (const auto &candidate : bread_native::profiles) if (!std::strcmp(candidate.name, name)) return &candidate;
    return nullptr;
}
/* The test profile: 3.1's, with the Document fields at host-aligned offsets. */
static bread_native::Profile host;
static size_t prompt_edit() { return host.edit_mode; }

/* ---- the fake firmware ---- */
static unsigned char prompt[512];             // the document's MultilineEditPrompt
static void *ctor_parent; static std::string ctor_label("unset");
static int d0_calls, focus_calls, key_calls, enable_calls;
static bool firmware_handles = true, firmware_exits, firmware_closes;
static void *fake_current;
static void *parent_of_doc;
static int cursor = 42;
/* The document's content, as the firmware keeps it: wide text, the cursor, the display start. */
static std::wstring text_model;
static bool has_selection;
static void flag(bool changed);
static unsigned display_model;
static int set_calls, position_calls;
static unsigned last_display, last_cursor;
static std::wstring from_utf8(const std::string &s) {   // valid UTF-8 only, as the runtime checks it
    std::wstring out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i]; unsigned n = c < 0x80 ? 0 : c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        uint32_t v = n ? c & (0x3f >> n) : c;
        for (unsigned k = 1; k <= n; ++k) v = v << 6 | (s[i + k] & 0x3f);
        out += static_cast<wchar_t>(v); i += n + 1;
    }
    return out;
}
extern "C" bool fake_set_content(void *, const std::string &)
    __asm__("_ZN8Document18setDocumentContentERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE");
extern "C" bool fake_set_content(void *, const std::string &utf8) {
    ++set_calls; text_model = from_utf8(utf8); cursor = 0; display_model = 0; has_selection = false; flag(false); return true;
}
extern "C" std::wstring fake_get_content(void *) __asm__("_ZN8Document18getDocumentContentB5cxx11Ev");
extern "C" std::wstring fake_get_content(void *) { return text_model; }
extern "C" void fake_set_position(void *, unsigned, unsigned) __asm__("_ZN8Document13setDisplayPosEjj");
extern "C" void fake_set_position(void *, unsigned display, unsigned at) {
    ++position_calls; last_display = display; last_cursor = at;
    if (at != UINT_MAX) { cursor = static_cast<int>(std::min<size_t>(at, text_model.size())); has_selection = false; }
    if (display != UINT_MAX) display_model = display;
}
/* The selection, as EditableContent keeps it: content indices, shifted by the label and the edit
 * bracket (selection_shift; 1 with the empty label). The EditableContent is a separate object. */
static unsigned selection_shift = 1, selection_start, selection_end;
static bool changed_flag, crlf_flag;
static unsigned char editable[8];
extern "C" void *fake_get_content_object(void *) __asm__("_ZN10EditPrompt10getContentEv");
extern "C" void *fake_get_content_object(void *) { return editable; }
extern "C" void fake_select(void *, unsigned, unsigned) __asm__("_ZN10EditPrompt12setSelectionEjj");
extern "C" void fake_select(void *, unsigned start, unsigned end) {
    selection_start = start; selection_end = end; has_selection = start != end;
    cursor = static_cast<int>(end);
}
extern "C" bool fake_has_selection(void *) __asm__("_ZN15EditableContent12hasSelectionEv");
extern "C" bool fake_has_selection(void *content) { assert(content == editable); return has_selection; }
extern "C" unsigned fake_selection_start(void *) __asm__("_ZN15EditableContent11getSelStartEv");
extern "C" unsigned fake_selection_start(void *) { return selection_start + selection_shift; }
extern "C" unsigned fake_selection_end(void *) __asm__("_ZN15EditableContent9getSelEndEv");
extern "C" unsigned fake_selection_end(void *) { return selection_end + selection_shift; }
extern "C" void fake_cancel_selection(void *) __asm__("_ZN8Document15cancelSelectionEv");
extern "C" void fake_cancel_selection(void *) { has_selection = false; }
extern "C" unsigned fake_display_start(void *) __asm__("_ZN8Document18getDisplayStartPosEv");
extern "C" unsigned fake_display_start(void *) { return display_model; }
extern "C" unsigned fake_display_end(void *) __asm__("_ZN8Document16getDisplayEndPosEv");
extern "C" unsigned fake_display_end(void *) { return display_model + 20; }
extern "C" bool fake_is_changed(void *) __asm__("_ZN8Document17isChangedDocumentEv");
extern "C" bool fake_is_changed(void *) { return changed_flag; }
extern "C" bool fake_crlf(void *) __asm__("_ZN8Document21hadWindowsLineEndingsEv");
extern "C" bool fake_crlf(void *) { return crlf_flag; }
static std::function<void(bool)> unsaved;          // the runtime's, as setUnsavedDocumentCallback keeps it
extern "C" void fake_unsaved(void *, const std::function<void(bool)> &)
    __asm__("_ZN8Document26setUnsavedDocumentCallbackERKSt8functionIFvbEE");
extern "C" void fake_unsaved(void *, const std::function<void(bool)> &callback) { unsaved = callback; }
static void flag(bool changed) { if (changed != changed_flag) { changed_flag = changed; if (unsaved) unsaved(changed); } }
static int moved_to = -1;                           // where the firmware's next key puts the cursor
/* A key whose handler is slow (the firmware working, or waiting on the bus), for the gate. */
static std::atomic<bool> key_started{false};
static void slow_key(void *, const void *) { key_started = true; std::this_thread::sleep_for(std::chrono::milliseconds(700)); }
/* Six-dot braille and BRF: the prompt's calls, a toast (with a classic Label), Perkins emulation. */
static int use_table = -1, brf_on = -1, brf_cells, brf_lines, formatted, cancelled, toasts, toast_sound;
static std::string toast_text, label_text;
static std::vector<int> perkins;
extern "C" void fake_use_table(void *, bool) __asm__("_ZN10EditPrompt18setUseBrailleTableEb");
extern "C" void fake_use_table(void *, bool on) { use_table = on; }
extern "C" void fake_brf(void *, bool) __asm__("_ZN10EditPrompt16setBrfFormattingEb");
extern "C" void fake_brf(void *, bool on) { brf_on = on; }
extern "C" void fake_brf_limits(void *, int, int) __asm__("_ZN10EditPrompt18setBrfFormatLimitsEii");
extern "C" void fake_brf_limits(void *, int cells, int lines) { brf_cells = cells; brf_lines = lines; }
extern "C" void fake_format(void *, bool) __asm__("_ZN10EditPrompt9formatBrfEb");
extern "C" void fake_format(void *, bool) { ++formatted; }
extern "C" void fake_cancel_format(void *) __asm__("_ZN10EditPrompt16cancelFormattingEv");
extern "C" void fake_cancel_format(void *) { ++cancelled; }
static void delete_label(void *p) { ::operator delete(p); }
static void *label_vtable[2] = {nullptr, reinterpret_cast<void*>(delete_label)};
extern "C" void fake_label(void *, const std::string &) __asm__("_ZN5LabelC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE");
extern "C" void fake_label(void *p, const std::string &text) { *static_cast<void***>(p) = label_vtable; label_text = text; }
extern "C" void fake_toast(void *, const Shared *, int, int, int)
    __asm__("_ZN7BaseApp12displayToastERKSt10shared_ptrI5LabelE12FeedbackTypeN13Notifications5QueueENS6_7LoggingE");
extern "C" void fake_toast(void *, const Shared *, int sound, int, int) { ++toasts; toast_text = label_text; toast_sound = sound; }
static unsigned char fake_app[0x200], fake_proxy;
extern "C" void fake_perkins(void *, const bool &) __asm__("_ZN8hwcommon21DBusActivityMngrProxy21forcePerkinsEmulationERKb");
extern "C" void fake_perkins(void *proxy, const bool &on) { assert(proxy == &fake_proxy); perkins.push_back(on); }
static std::vector<int> changed_calls;
static int read_mode_calls, brackets_calls;
extern "C" void fake_replace(void *, std::wstring, bool)
    __asm__("_ZN10EditPrompt24replaceSelectionWithTextENSt7__cxx1112basic_stringIwSt11char_traitsIwESaIwEEEb");
extern "C" void fake_replace(void *p, std::wstring text, bool) {
    if (static_cast<unsigned char*>(p)[host.edit_readonly]) return;        // the firmware refuses it then
    size_t start = has_selection ? selection_start : static_cast<size_t>(cursor), end = has_selection ? selection_end : start;
    text_model.replace(start, end - start, text);
    cursor = static_cast<int>(start); has_selection = false;
}
extern "C" void fake_set_changed(void *, bool) __asm__("_ZN8Document12setIsChangedEb");
extern "C" void fake_set_changed(void *, bool changed) { changed_calls.push_back(changed); flag(changed); }
extern "C" void fake_read_mode(void *, bool) __asm__("_ZN8Document11setReadModeEb");
extern "C" void fake_read_mode(void *, bool on) { ++read_mode_calls; prompt[host.edit_readonly] = on; }
extern "C" void fake_brackets(void *, bool) __asm__("_ZN19MultilineEditPrompt26setDisplayBeginEndBracketsEb");
extern "C" void fake_brackets(void *, bool on) { ++brackets_calls; selection_shift = on ? 2 : 1; }
/* EditableContent::whereAmI: eleven words with a page layout, one message without. */
static std::vector<std::string> where = {"Mess_Page", " ", "3", ", ", "Mess_Line", " ", "12", ", ", "Mess_Char", " ", "7"};
extern "C" std::vector<std::string> fake_where(void *) __asm__("_ZN15EditableContent8whereAmIB5cxx11Ev");
extern "C" std::vector<std::string> fake_where(void *content) { assert(content == editable); return where; }
/* The braille grade override on the content: -1 none, else the grade; refreshes counted. */
static int grade_override = -1, refreshes;
extern "C" void fake_grade(void *, int) __asm__("_ZN11BaseContent23setBrailleGradeOverrideE12BrailleGrade");
extern "C" void fake_grade(void *content, int grade) { assert(content == editable); grade_override = grade; }
extern "C" void fake_grade_reset(void *) __asm__("_ZN11BaseContent25resetBrailleGradeOverrideEv");
extern "C" void fake_grade_reset(void *content) { assert(content == editable); grade_override = -1; }
extern "C" void fake_refresh(void *) __asm__("_ZN15EditableContent22refreshEditableContentEv");
extern "C" void fake_refresh(void *content) { assert(content == editable); ++refreshes; }
/* The firmware's Bookmark class: one list for the process, as the class keeps it. */
static std::list<BookmarkEntry> marks;
static void *bookmark_app; static int bookmark_built, word_start = 4;
extern "C" void fake_bm_ctor(void *, void *) __asm__("_ZN8BookmarkC1EP7BaseApp");
extern "C" void fake_bm_ctor(void *self, void *app) { std::memcpy(self, &app, sizeof app); bookmark_app = app; ++bookmark_built; }
extern "C" bool fake_bm_number_free(void *, const int &) __asm__("_ZNK8Bookmark25isBookmarkNumberAvailableERKi");
extern "C" bool fake_bm_number_free(void *, const int &n) { for (auto &m : marks) if (m.number == n) return false; return true; }
extern "C" bool fake_bm_pos_free(void *, const int &) __asm__("_ZNK8Bookmark22isBookmarkPosAvailableERKi");
extern "C" bool fake_bm_pos_free(void *, const int &p) { for (auto &m : marks) if (m.position == p) return false; return true; }
extern "C" std::list<BookmarkEntry> fake_bm_list() __asm__("_ZN8Bookmark12getBookmarksB5cxx11Ev");
extern "C" std::list<BookmarkEntry> fake_bm_list() { return marks; }
extern "C" int fake_bm_next() __asm__("_ZN8Bookmark30getNextAvailableBookmarkNumberEv");
extern "C" int fake_bm_next() { for (int n = 1;; ++n) if (fake_bm_number_free(nullptr, n)) return n; }
static void bm_add(BookmarkEntry e) {
    auto at = marks.begin();
    while (at != marks.end() && at->number < e.number) ++at;
    marks.insert(at, e);
}
extern "C" BookmarkEntry fake_bm_insert(void *, int, int) __asm__("_ZN8Bookmark14insertBookmarkEii");
extern "C" BookmarkEntry fake_bm_insert(void *self, int n, int p) {
    assert(*static_cast<void**>(self) == bookmark_app);
    assert(fake_bm_number_free(self, n) && fake_bm_pos_free(self, p));     // the runtime checked first: no message
    bm_add({n, p}); return {n, p};
}
extern "C" int fake_bm_pos(void *, int) __asm__("_ZN8Bookmark20getBookmarkCursorPosEi");
extern "C" int fake_bm_pos(void *, int n) { for (auto &m : marks) if (m.number == n) return m.position; return -1; }
extern "C" bool fake_bm_remove(int) __asm__("_ZN8Bookmark14removeBookmarkEi");
extern "C" bool fake_bm_remove(int n) {
    for (auto at = marks.begin(); at != marks.end(); ++at) if (at->number == n) { marks.erase(at); return true; }
    return false;
}
extern "C" void fake_bm_clear() __asm__("_ZN8Bookmark18removeAllBookmarksEv");
extern "C" void fake_bm_clear() { marks.clear(); }
extern "C" void fake_bm_add(void *, BookmarkEntry, bool) __asm__("_ZN8Bookmark11addBookmarkE13BookmarkEntryb");
extern "C" void fake_bm_add(void *, BookmarkEntry e, bool sorted) { assert(sorted); bm_add(e); }
extern "C" unsigned fake_word_start(void *) __asm__("_ZN8Document23getWordStartForBookmarkEv");
extern "C" unsigned fake_word_start(void *) { return static_cast<unsigned>(word_start); }
static int command_calls[13];
#define COMMAND(n, name) extern "C" void fake_command##n(void *) __asm__(name); \
    extern "C" void fake_command##n(void *) { ++command_calls[n]; }
COMMAND(1, "_ZN8Document11performFindEv") COMMAND(2, "_ZN8Document15performFindNextEv")
COMMAND(3, "_ZN8Document19performFindPreviousEv") COMMAND(4, "_ZN8Document14performReplaceEv")
COMMAND(8, "_ZN8Document16performSelectAllEv")
/* Copy, cut and paste: EditPrompt's own, on the prompt (the Document's would wait on a message). */
static bool edit_result = true;
#define EDIT(n, name) extern "C" bool fake_command##n(void *) __asm__(name);     extern "C" bool fake_command##n(void *p) { assert(p == prompt); ++command_calls[n]; return edit_result; }
EDIT(5, "_ZN10EditPrompt11performCopyEv") EDIT(6, "_ZN10EditPrompt10performCutEv") EDIT(7, "_ZN10EditPrompt12performPasteEv")
COMMAND(9, "_ZN8Document15handleSelectionEv") COMMAND(11, "_ZN8Document17performInsertDateEv")
COMMAND(12, "_ZN8Document17performInsertTimeEv")
static std::function<void()> &exit_function(void *doc) {
    return *reinterpret_cast<std::function<void()>*>(static_cast<char*>(doc) + host.doc_exit);
}
static void fake_d0(void *doc) {
    ++d0_calls;
    exit_function(doc).~function();
    ::operator delete(doc);
}
static void fake_focus(void *) { ++focus_calls; }
static bool fake_key(void *doc, const void *) {
    ++key_calls;
    if (firmware_exits) exit_function(doc)();
    if (firmware_closes) fake_current = parent_of_doc;
    if (moved_to >= 0) cursor = moved_to;
    return firmware_handles;
}
extern "C" void *fake_doc_vtable[48] __asm__("_ZTV17SpeakableDocument");
void *fake_doc_vtable[48];
extern "C" void fake_doc_ctor(void *, const std::string &, void *)
    __asm__("_ZN17SpeakableDocumentC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP9Container");
extern "C" void fake_doc_ctor(void *doc, const std::string &label, void *parent) {
    std::memset(doc, 0, host.doc_bytes);
    *static_cast<void***>(doc) = fake_doc_vtable + 2;
    new (static_cast<char*>(doc) + host.doc_exit) std::function<void()>();
    *reinterpret_cast<void**>(static_cast<char*>(doc) + host.doc_prompt) = prompt;
    prompt[prompt_edit()] = 1;                // born in edit mode
    ctor_parent = parent; ctor_label = label;
}
extern "C" int fake_cursor(void *) __asm__("_ZN8Document12getCursorPosEv");
extern "C" int fake_cursor(void *) { return cursor; }
extern "C" void fake_enable(void *) __asm__("_ZN10EditPrompt14enableEditModeEv");
extern "C" void fake_enable(void *p) { ++enable_calls; static_cast<unsigned char*>(p)[prompt_edit()] = 1; }
extern "C" void fake_set_current(void *, void *, bool, bool) __asm__("_ZN7BaseApp19setCurrentContainerEP9Containerbb");
extern "C" void fake_set_current(void *, void *container, bool, bool) { fake_current = container; }
static void *current_of(void *) { return fake_current; }
/* Keys: the fake combination keeps the event's words, and the keymap is this table. */
static bool edit_exit_bound;
static void copy_combo(void *combo, const void *event) { std::memcpy(combo, event, 20); }
static void no_destroy(void *) {}
static int keymap(void *, const void *combo, const char *context, char *out, size_t size) {
    uint32_t code = static_cast<const uint32_t*>(combo)[3];
    const char *name = "";
    bool edit = !std::strcmp(context, "EditPrompt"), multi = !std::strcmp(context, "MultilineEditPrompt");
    if (code == 0xF811) name = !std::strcmp(context, "Container") ? "Exit" : edit && edit_exit_bound ? "Exit" : "";
    else if (code == 0xF840) name = !std::strcmp(context, "Container") ? "Exit" : edit ? "BackSpace" : "";
    else if (code == 0xF813) name = !std::strcmp(context, "BaseBookshelf") ? "ContextualMenu" : "";
    else if (code == 0xF852) name = multi ? "ReadingMode" : "";
    (void)multi;
    std::snprintf(out, size, "%s", name);
    return *name ? 1 : 0;
}
static uint32_t (&press(uint32_t code))[5] {
    static uint32_t event[5];
    uint32_t value[5] = {2, 255, 0, code, 1};
    std::memcpy(event, value, sizeof event);
    return event;
}
static size_t events_of(BrtRuntime &rt, BrtEventKind kind) {
    size_t n = 0;
    for (const auto &e : rt.events) n += e.kind == kind;
    return n;
}

int main() {
    // 1. Profiles: the document fields per firmware; 3.0.1 refuses documents.
    auto nls31 = find("nls-3.1"), classic = find("braille-reader-2.6"), nls301 = find("nls");
    assert(nls31 && nls31->doc_bytes == 384 && nls31->doc_prompt == 0xf4 && nls31->doc_exit == 0xfc &&
           nls31->doc_read_mode == 0x10c && nls31->doc_unsaved == 0x15c && nls31->doc_words == 48 &&
           nls31->edit_readonly == 0xa4 && nls31->edit_braille_table == 0xa6 && nls31->multiline_confirm == 0x161 &&
           nls31->content_unsaved == 0xc0 && nls31->multiline_words == 110);
    assert(classic && classic->doc_bytes == 376 && classic->doc_prompt == 0xec && classic->doc_exit == 0xf4 &&
           classic->doc_read_mode == 0x104 && classic->doc_unsaved == 0x154 && classic->doc_words == 48 &&
           classic->edit_readonly == 0x9c && classic->edit_braille_table == 0x9e && classic->multiline_confirm == 0x159 &&
           classic->content_unsaved == 0xa8 && classic->multiline_words == 107);
    assert(nls301 && !nls301->doc_bytes && !nls301->doc_words && !nls301->edit_readonly);
    for (const auto &candidate : bread_native::profiles)
        assert(static_cast<size_t>(candidate.doc_words) <= BrtRuntime().doc_table.size());
    host = *nls31;
    host.hwlabel = false;                       // classic labels: the toast's is a fake
    host.doc_bytes = 0x200; host.doc_prompt = 0xf8; host.doc_exit = 0x100; host.doc_read_mode = 0x130; host.doc_unsaved = 0x160;
    fake_doc_vtable[6] = reinterpret_cast<void*>(fake_d0);
    fake_doc_vtable[30] = reinterpret_cast<void*>(fake_focus);
    fake_doc_vtable[33] = reinterpret_cast<void*>(fake_key);

    BrtRuntime rt;
    BrtRuntime::instance = &rt;
    rt.profile = nls301;
    assert(brt_create_doc(&rt, 70, 0, 0) == -1 && std::string(brt_error()) == "document unavailable for this firmware profile");
    rt.profile = &host;

    // 2. The projection: a document needs a parent, ids are unique, it holds no rows or widgets.
    rt.native_depth = 1;
    assert(brt_create_doc(&rt, 70, BRT_NO_PARENT, 0) == -1 && std::string(brt_error()) == "a dialog needs a parent to return to");
    assert(brt_create_doc(&rt, 70, 42, 0) == -1 && std::string(brt_error()) == "unknown parent container");
    assert(brt_create_doc(&rt, 70, 0, 0x80000000u) == -1 && std::string(brt_error()) == "invalid document flags");
    assert(brt_create_doc(&rt, 70, 0, 0) == 1);
    assert(brt_create_doc(&rt, 70, 0, 0) == -1 && std::string(brt_error()) == "duplicate container id");
    BrtRow rows[] = {{1, "x"}};
    assert(brt_set_rows(&rt, 70, rows, 1) == -1 && std::string(brt_error()) == "only list containers and forms hold rows and widgets");
    assert(brt_add_status(&rt, 70, 2, "x", 0) == -1);
    const uint32_t keys[] = {0xF811};
    assert(brt_set_keys(&rt, 70, keys, 1, 0) == 1);
    assert(brt_create_message(&rt, 71, 70, "over it", 0, 0) == 1);       // dialogs go over a document
    assert(brt_destroy_container(&rt, 70) == -1 && std::string(brt_error()) == "container has children; destroy them first");
    assert(brt_destroy_container(&rt, 71) == 1 && brt_destroy_container(&rt, 70) == 1);
    rt.pending.clear(); rt.native_depth = 0; rt.projected_containers.resize(1);

    // 3. Construction: the firmware's constructor with an empty label and the parent's Container,
    // the vtable copy with focus and key hooked, the prompt, an exit function.
    int root_native = 0;
    rt.nodes.front()->native = Shared(&root_native, [](void *) {});
    rt.current_container = current_of; fake_current = &root_native;
    rt.combination_ctor = copy_combo; rt.combination_destroy = no_destroy; rt.command = keymap;
    rt.create_doc_now(5, 70, 0, 0);
    rt.projected_containers.push_back({5, 70, K::Doc, 0, {}});
    assert(rt.nodes.size() == 2);
    auto doc = rt.nodes.back();
    void *native = doc->native.get();
    parent_of_doc = &root_native; fake_current = native;   // showing
    assert(doc->kind == K::Doc && doc->id == 70 && doc->parent == rt.nodes.front());
    assert(ctor_label.empty() && ctor_parent == &root_native);
    assert(*static_cast<void***>(native) == rt.doc_table.data() + 2);
    assert(rt.doc_table[33] == reinterpret_cast<void*>(BrtRuntime::doc_key) &&
           rt.doc_table[30] == reinterpret_cast<void*>(BrtRuntime::doc_focus) && rt.doc_table[6] == fake_doc_vtable[6]);
    assert(doc->doc_prompt == prompt && exit_function(native) && unsaved);
    for (size_t i = host.doc_words; i < rt.doc_table.size(); ++i) assert(!rt.doc_table[i]);

    // 4. Exit is EXIT (BREAD_EVENT_BACK), once per key, and never closes the document.
    ++rt.key_serial;
    exit_function(native)();                   // the firmware's exit function (Document::onDiscard)
    exit_function(native)();
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_EXIT && rt.events[0].container == 70);
    rt.events.clear();
    // Exit while editing, not bound by the editing keymap: taken before the firmware.
    edit_exit_bound = false; key_calls = 0;
    assert(BrtRuntime::doc_key(native, press(0xF811)) && key_calls == 0);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_EXIT);
    rt.events.clear();
    // Bound by the editing keymap: the editor's, whose exit function reports it, once.
    edit_exit_bound = true; firmware_exits = true;
    assert(BrtRuntime::doc_key(native, press(0xF811)) && key_calls == 1);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_EXIT);
    rt.events.clear();
    // Dot 7 is BackSpace while editing, though Container binds it to Exit: the editor's.
    firmware_exits = false;
    assert(BrtRuntime::doc_key(native, press(0xF840)) && key_calls == 2 && rt.events.empty());
    // Out of edit mode it is Exit.
    prompt[prompt_edit()] = 0;
    assert(BrtRuntime::doc_key(native, press(0xF840)) && key_calls == 2 && events_of(rt, BRT_EVENT_EXIT) == 1);
    prompt[prompt_edit()] = 1;
    rt.events.clear();
    // Should the firmware close it to its parent, it is shown again and that is an Exit.
    rt.running = true; rt.focused = true; firmware_closes = true;
    assert(BrtRuntime::doc_key(native, press(0x2801)));
    assert(fake_current == native && rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_EXIT);
    firmware_closes = false; rt.events.clear();
    assert(std::find(rt.nodes.begin(), rt.nodes.end(), doc) != rt.nodes.end() && !events_of(rt, BRT_EVENT_CLOSED));

    // 5. The context-menu key is MENU with the cursor; a key the app takes goes to it first.
    cursor = 42; doc->last_cursor = 42;
    assert(BrtRuntime::doc_key(native, press(0xF813)) && key_calls == 3);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_MENU && rt.events[0].row == 0 && rt.events[0].value == 42);
    rt.events.clear();
    doc->keys = {0xF811};
    assert(BrtRuntime::doc_key(native, press(0xF811)) && key_calls == 3);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_KEY && rt.events[0].value == 0xF811);
    doc->keys.clear(); rt.events.clear();
    // Other keys are the firmware's; one it leaves goes to the app with BRT_KEYS_UNHANDLED.
    firmware_handles = false; doc->key_flags = BRT_KEYS_UNHANDLED;
    assert(BrtRuntime::doc_key(native, press(0x2803)) && key_calls == 4 && rt.events.size() == 1 &&
           rt.events[0].kind == BRT_EVENT_KEY && rt.events[0].value == 0x2803);
    firmware_handles = true; doc->key_flags = 0; rt.events.clear();

    // 8. Whole text: UTF-8 in (strictly checked) and out, the cursor and the display.
    set_calls = position_calls = 0;
    const std::string sample = "a\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80\nz";       // a é € 😀 \n z: 6 code points
    assert(brt_doc_set_text(&rt, 70, sample.data(), sample.size(), 0, SIZE_MAX) == 0);
    assert(set_calls == 1 && position_calls == 0 && text_model.size() == 6 && text_model[3] == 0x1F600);
    size_t size = 0;
    char *back = brt_doc_text(&rt, 70, &size);
    assert(back && size == sample.size() && !std::memcmp(back, sample.data(), size) && !back[size]);
    std::free(back);
    assert(brt_doc_set_text(&rt, 70, sample.data(), sample.size(), 4, SIZE_MAX) == 0);
    assert(position_calls == 1 && last_cursor == 4 && last_display == UINT_MAX && cursor == 4);
    assert(brt_doc_set_text(&rt, 70, sample.data(), sample.size(), 99, 2) == 0);   // clamped to the text
    assert(last_cursor == 6 && last_display == 2);
    assert(brt_doc_set_text(&rt, 70, sample.data(), sample.size(), SIZE_MAX, SIZE_MAX) == 0 && last_cursor == 6);
    const char *invalid[] = {"\xc3", "\xc0\xaf", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\x80", "\xe2\x82"};
    for (const char *bad : invalid) {
        assert(brt_doc_set_text(&rt, 70, bad, std::strlen(bad), 0, SIZE_MAX) == -1);
        assert(std::string(brt_error()) == "document text is not valid UTF-8");
    }
    assert(brt_doc_set_text(&rt, 70, "a\0b", 3, 0, SIZE_MAX) == -1);           // no NUL
    assert(set_calls == 4 && text_model.size() == 6);                          // nothing set by a refusal
    assert(brt_doc_set_text(&rt, 70, nullptr, 0, 0, SIZE_MAX) == 0 && text_model.empty());
    back = brt_doc_text(&rt, 70, nullptr);
    assert(back && !*back); std::free(back);
    assert(brt_doc_set_text(&rt, 70, nullptr, 1, 0, SIZE_MAX) == -1);
    assert(!brt_doc_text(&rt, 0, &size) && std::string(brt_error()) == "not a document");
    assert(!brt_doc_text(&rt, 99, &size) && std::string(brt_error()) == "unknown container id");
    // A document requested while a key is in flight is built at the next poll: busy until then.
    rt.native_depth = 1;
    assert(brt_create_doc(&rt, 72, 0, 0) == 1);
    assert(!brt_doc_text(&rt, 72, &size) && std::string(brt_error()) == "document busy");
    assert(brt_destroy_container(&rt, 72) == 1);
    rt.pending.clear(); rt.native_depth = 0;
    assert(!brt_doc_text(&rt, 72, &size) && std::string(brt_error()) == "unknown container id");

    // 9. Cursor, selection and state. The selection offset was measured when it was built.
    assert(doc->doc_offset == 1);
    const char hello[] = "hello world";
    assert(brt_doc_set_text(&rt, 70, hello, 11, 0, SIZE_MAX) == 0);
    assert(brt_doc_select(&rt, 70, 2, 5) == 0 && cursor == 5);
    BrtDocState state{};
    state.size = sizeof state;
    changed_flag = true; crlf_flag = true; prompt[host.edit_readonly] = 1;
    assert(brt_doc_state(&rt, 70, &state) == 0);
    assert(state.size == sizeof state && state.length == 11 && state.cursor == 5 && state.selection_start == 2 &&
           state.selection_end == 5 && state.display_start == 0 && state.display_end == 20 && state.changed == 1 &&
           state.read_only == 1 && state.crlf == 1);
    changed_flag = crlf_flag = false; prompt[host.edit_readonly] = 0;
    assert(brt_doc_select(&rt, 70, 3, 3) == 0 && !has_selection && cursor == 3);
    assert(brt_doc_state(&rt, 70, &state) == 0 && state.selection_start == 3 && state.selection_end == 3 && !state.changed);
    assert(brt_doc_select(&rt, 70, 5, 2) == -1 && std::string(brt_error()) == "invalid document selection");
    assert(brt_doc_select(&rt, 70, 0, 12) == -1 && std::string(brt_error()) == "selection out of range");
    assert(brt_doc_set_cursor(&rt, 70, 7, SIZE_MAX) == 0 && cursor == 7 && last_display == UINT_MAX);
    assert(brt_doc_set_cursor(&rt, 70, SIZE_MAX, 4) == 0 && cursor == 7 && display_model == 4 && last_cursor == UINT_MAX);
    position_calls = 0;
    assert(brt_doc_set_cursor(&rt, 70, SIZE_MAX, SIZE_MAX) == 0 && !position_calls);
    // An older, smaller state: only the fields that fit are written.
    BrtDocState small;
    std::memset(&small, 0xaa, sizeof small);
    small.size = offsetof(BrtDocState, cursor);
    assert(brt_doc_state(&rt, 70, &small) == 0 && small.length == 11 && small.cursor == static_cast<size_t>(-1) / 0xff * 0xaa);
    small.size = 0;
    assert(brt_doc_state(&rt, 70, &small) == -1 && brt_doc_state(&rt, 70, nullptr) == -1);
    // Measured again (the offset moved, with the begin and end brackets) on a text with a selection,
    // read before, which is put back.
    assert(brt_doc_select(&rt, 70, 2, 4) == 0);
    auto was = rt.doc_span(*doc);
    selection_shift = 7;
    rt.doc_calibrate(*doc, was);
    assert(doc->doc_offset == 7 && has_selection && selection_start == 2 && selection_end == 4);
    assert(brt_doc_state(&rt, 70, &state) == 0 && state.selection_start == 2 && state.selection_end == 4 && state.length == 11);
    was = rt.doc_span(*doc); selection_shift = 1; rt.doc_calibrate(*doc, was);
    assert(doc->doc_offset == 1);

    // 10. Replace (also in a read-only document), the changed state, flags and commands.
    assert(brt_doc_set_text(&rt, 70, hello, 11, 0, SIZE_MAX) == 0 && brt_doc_select(&rt, 70, 0, 5) == 0);
    changed_calls.clear(); read_mode_calls = brackets_calls = 0;
    const char hey[] = "h\xc3\xa9y";
    assert(brt_doc_replace(&rt, 70, hey, sizeof hey - 1) == 0);
    assert(text_model == L"h\u00e9y world" && cursor == 0 && changed_calls == std::vector<int>{1});
    assert(brt_doc_replace(&rt, 70, "\xff", 1) == -1 && std::string(brt_error()) == "document text is not valid UTF-8");
    assert(brt_doc_set_changed(&rt, 70, 0) == 0 && changed_calls.back() == 0);
    assert(brt_doc_set_flags(&rt, 70, BRT_DOC_READ_ONLY, BRT_DOC_READ_ONLY) == 0 && read_mode_calls == 1 &&
           prompt[host.edit_readonly] == 1 && doc->doc_flags == BRT_DOC_READ_ONLY);
    assert(brt_doc_set_flags(&rt, 70, BRT_DOC_READ_ONLY, BRT_DOC_READ_ONLY) == 0 && read_mode_calls == 1);   // unchanged
    assert(brt_doc_replace(&rt, 70, "!", 1) == 0 && text_model == L"!h\u00e9y world" && prompt[host.edit_readonly] == 1);
    // Computer braille: the content's grade override, then a refresh; off resets it.
    assert(brt_doc_set_flags(&rt, 70, BRT_DOC_COMPUTER, BRT_DOC_COMPUTER) == 0 && grade_override == 0 && refreshes == 1 &&
           (doc->doc_flags & BRT_DOC_COMPUTER));
    assert(brt_doc_set_flags(&rt, 70, BRT_DOC_COMPUTER, BRT_DOC_COMPUTER) == 0 && refreshes == 1);   // unchanged
    assert(brt_doc_set_flags(&rt, 70, 0, BRT_DOC_COMPUTER) == 0 && grade_override == -1 && refreshes == 2);
    for (unsigned bad : {32u, 64u, 0x80000000u})
        assert(brt_doc_set_flags(&rt, 70, bad, bad) == -1 && std::string(brt_error()) == "invalid document flags");
    assert(brt_doc_set_flags(&rt, 70, 0, BRT_DOC_READ_ONLY) == 0 && read_mode_calls == 2 && !prompt[host.edit_readonly]);
    assert(brt_doc_set_flags(&rt, 70, BRT_DOC_CONFIRM_DELETE, BRT_DOC_CONFIRM_DELETE) == 0 && prompt[host.multiline_confirm] == 1);
    assert(brt_doc_set_flags(&rt, 70, 0, BRT_DOC_CONFIRM_DELETE) == 0 && prompt[host.multiline_confirm] == 0);
    // The brackets move the content's coordinates: the offset is measured again.
    assert(brt_doc_set_flags(&rt, 70, BRT_DOC_BRACKETS, BRT_DOC_BRACKETS) == 0 && brackets_calls == 1 && doc->doc_offset == 2);
    assert(brt_doc_set_flags(&rt, 70, 0, BRT_DOC_BRACKETS) == 0 && brackets_calls == 2 && doc->doc_offset == 1);
    // The read-mode key is held in a read-only document, and the firmware's otherwise.
    assert(brt_doc_set_flags(&rt, 70, BRT_DOC_READ_ONLY, BRT_DOC_READ_ONLY) == 0);
    int before = key_calls;
    assert(BrtRuntime::doc_key(native, press(0xF852)) && key_calls == before);
    assert(brt_doc_set_flags(&rt, 70, 0, BRT_DOC_READ_ONLY) == 0);
    assert(BrtRuntime::doc_key(native, press(0xF852)) && key_calls == before + 1);
    rt.events.clear();
    // Commands: find and replace need the document showing.
    rt.current = nullptr;
    assert(brt_doc_command(&rt, 70, BRT_DOC_FIND) == -1 && std::string(brt_error()) == "document is not showing");
    assert(brt_doc_command(&rt, 70, BRT_DOC_REPLACE) == -1 && !command_calls[1] && !command_calls[4]);
    rt.current = native;
    for (int command = BRT_DOC_FIND; command <= BRT_DOC_INSERT_TIME; ++command) assert(brt_doc_command(&rt, 70, command) == 0);
    for (int command = 1; command <= 12; ++command) assert(command == 10 || command_calls[command] == 1);
    // Copy, cut and paste say so with a toast; nothing when the firmware did nothing.
    assert(toasts == 3 && toast_text == "Mess_Pasted" && toast_sound == 0);
    assert(brt_doc_command(&rt, 70, BRT_DOC_COPY) == 0 && toasts == 4 && toast_text == "Mess_Copied");
    assert(brt_doc_command(&rt, 70, BRT_DOC_CUT) == 0 && toasts == 5 && toast_text == "Mess_Cut");
    edit_result = false;
    assert(brt_doc_command(&rt, 70, BRT_DOC_PASTE) == 0 && toasts == 5 && command_calls[7] == 2);
    edit_result = true; toasts = 0;
    assert(brt_doc_command(&rt, 70, 0) == -1 && brt_doc_command(&rt, 70, 13) == -1);
    assert(rt.current == native);
    // Flags given at creation are applied as it is built.
    rt.projected_containers.push_back({6, 73, K::Doc, 0, {}});
    read_mode_calls = brackets_calls = 0;
    auto unsaved_70 = unsaved;              // the fake keeps one callback: document 70's comes back after
    rt.create_doc_now(6, 73, 0, BRT_DOC_READ_ONLY | BRT_DOC_BRACKETS);
    assert(read_mode_calls == 1 && brackets_calls == 1 && rt.nodes.back()->doc_flags == (BRT_DOC_READ_ONLY | BRT_DOC_BRACKETS) &&
           rt.nodes.back()->doc_offset == 2);
    { auto extra = rt.nodes.back(); rt.destroy_node(extra); }
    rt.retired.clear(); rt.projected_containers.pop_back(); unsaved = unsaved_70;
    d0_calls = 0; selection_shift = 1; prompt[host.edit_readonly] = 0;

    // 11. CHANGED on each transition of the unsaved flag, never for a whole new text; CURSOR after a
    // key moved the cursor, one queued per document.
    flag(false); rt.events.clear();
    assert(brt_doc_set_changed(&rt, 70, 1) == 0 && brt_doc_set_changed(&rt, 70, 1) == 0);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_CHANGED && rt.events[0].container == 70 && rt.events[0].value == 1);
    assert(brt_doc_set_changed(&rt, 70, 0) == 0 && rt.events.size() == 2 && rt.events[1].value == 0);
    rt.events.clear();
    flag(true);                                     // typing, on the key thread
    assert(rt.events.size() == 1 && rt.events[0].value == 1);
    rt.events.clear();
    assert(brt_doc_set_text(&rt, 70, hello, 11, 0, SIZE_MAX) == 0 && !changed_flag && rt.events.empty());
    assert(!doc->doc_mute);
    moved_to = 4;
    assert(BrtRuntime::doc_key(native, press(0x2801)) && cursor == 4);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_CURSOR && rt.events[0].value == 4);
    moved_to = 6; BrtRuntime::doc_key(native, press(0x2801));
    assert(rt.events.size() == 1 && rt.events[0].value == 6);           // the latest replaces it
    BrtRuntime::doc_key(native, press(0x2801));                        // not moved: nothing
    assert(rt.events.size() == 1);
    rt.report({BRT_EVENT_FOCUSED, 70, 1, 1});
    moved_to = 2; BrtRuntime::doc_key(native, press(0x2801));
    assert(rt.events.size() == 3 && rt.events[2].kind == BRT_EVENT_CURSOR && rt.events[2].value == 2);
    rt.events.clear();
    // The app's own moves are not reported, and a key that leaves the cursor where the app put it
    // reports nothing.
    moved_to = -1;
    assert(brt_doc_set_cursor(&rt, 70, 9, SIZE_MAX) == 0 && rt.events.empty());
    BrtRuntime::doc_key(native, press(0x2801));
    assert(rt.events.empty());
    // Past 256 queued, a document's superseded cursor moves go first, as rows' do.
    for (uint32_t i = 0; i < 300; ++i) rt.report({BRT_EVENT_KEY, 70, 0, static_cast<int32_t>(i)});
    rt.report({BRT_EVENT_CURSOR, 70, 0, 5});
    assert(rt.events.size() == 256 && rt.events.back().kind == BRT_EVENT_CURSOR);
    rt.events.clear();

    // 12. The gate: while a key is being handled (its handler slow), a document call waits at most
    // 250 ms and fails as busy, and works once the key is done. The callbacks never wait for it.
    {
        rt.original_key = slow_key;
        uint32_t event[5] = {2, 255, 0, 0x2801, 1};
        std::thread keys([&] { BrtRuntime::key(nullptr, event); });
        while (!key_started) std::this_thread::yield();
        auto start = std::chrono::steady_clock::now();
        size_t size = 0;
        assert(!brt_doc_text(&rt, 70, &size) && std::string(brt_error()) == "document busy");
        auto waited = std::chrono::steady_clock::now() - start;
        assert(waited >= std::chrono::milliseconds(240) && waited < std::chrono::milliseconds(650));
        start = std::chrono::steady_clock::now();
        exit_function(native)();                    // the exit function, and the unsaved callback
        flag(!changed_flag);
        assert(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(100));
        keys.join();
        char *text = brt_doc_text(&rt, 70, &size);
        assert(text && size == 11);
        std::free(text);
        rt.events.clear(); rt.original_key = nullptr;
    }

    // 13. Six-dot braille: untranslated cells and only cells and controls as text; typed cells are
    // the firmware's unless the app filters them; Perkins emulation only as the app asks.
    {
        void *proxy = &fake_proxy;
        std::memcpy(fake_app + 0x100, &proxy, sizeof proxy);
        rt.app = fake_app;
        rt.focused = true; rt.current = native;
        assert(brt_doc_set_flags(&rt, 70, BRT_DOC_BRAILLE, BRT_DOC_BRAILLE) == 0 && use_table == 0 && perkins.empty());
        assert(brt_doc_set_text(&rt, 70, "a", 1, 0, SIZE_MAX) == -1 &&
               std::string(brt_error()).find("six-dot cells") != std::string::npos);
        const char cells[] = "\xe2\xa0\x93\n\xe2\xa0\xbf\x0c";   // dots 125, line break, 123456, form feed
        assert(brt_doc_set_text(&rt, 70, cells, sizeof cells - 1, 0, SIZE_MAX) == 0 && text_model.size() == 4);
        assert(brt_doc_set_text(&rt, 70, "\xe2\xa1\x80", 3, 0, SIZE_MAX) == -1);   // U+2840: dot 7
        assert(brt_doc_replace(&rt, 70, "x", 1) == -1 && brt_doc_replace(&rt, 70, "\xe2\xa0\x81", 3) == 0);
        int keys_before = key_calls;
        uint32_t dot78[5] = {1, 1, 0, 0x128c1, 1};                  // dots 1, 7, 8, with the firmware's 0x10000 bit
        // No filter: the firmware's (it types the cell), with no notice of the runtime's.
        rt.events.clear();
        assert(BrtRuntime::doc_key(native, dot78) && key_calls == keys_before + 1 && !toasts && !events_of(rt, BRT_EVENT_KEY));
        // The app's key filter: a typed cell with one of its dots is the app's, as KEY with the cell.
        keys_before = key_calls;
        assert(brt_doc_filter(&rt, 70, 0xc0) == 0 && doc->doc_filter == 0xc0);
        assert(BrtRuntime::doc_key(native, dot78) && key_calls == keys_before);
        assert(events_of(rt, BRT_EVENT_KEY) == 1 && rt.events.back().kind == BRT_EVENT_KEY && rt.events.back().container == 70 &&
               rt.events.back().value == 0x28c1);
        uint32_t plain[5] = {1, 1, 0, 0x2803, 1};
        BrtRuntime::doc_key(native, plain);
        assert(key_calls == keys_before + 1 && events_of(rt, BRT_EVENT_KEY) == 1);     // without those dots: typed
        assert(brt_doc_filter(&rt, 70, 0x100) == -1 && std::string(brt_error()) == "invalid document key filter");
        assert(brt_doc_filter(&rt, 70, 0) == 0);
        rt.events.clear();
        // Focus changes switch nothing by themselves.
        {
            std::lock_guard<std::recursive_mutex> lock(rt.ui_mutex);
            rt.focused = false; rt.note_current(native);
            rt.focused = true; rt.note_current(native);
        }
        assert(perkins.empty() && !rt.perkins_on);
        // The app's own Perkins switch: told once each way; off again at close.
        assert(brt_perkins(&rt, 1) == 0 && perkins == (std::vector<int>{1}));
        assert(brt_perkins(&rt, 1) == 0 && perkins.size() == 1);
        assert(brt_perkins(&rt, 0) == 0 && perkins == (std::vector<int>{1, 0}));
        assert(brt_perkins(&rt, 1) == 0);
        rt.sync_perkins(true);                                       // closing
        assert(perkins.back() == 0 && !rt.perkins_on);
        { std::lock_guard<std::recursive_mutex> lock(rt.ui_mutex); rt.perkins_asked = false; }
        perkins.clear();
        assert(brt_doc_set_flags(&rt, 70, 0, BRT_DOC_BRAILLE) == 0 && use_table == 1);
        assert(brt_doc_set_text(&rt, 70, hello, 11, 0, SIZE_MAX) == 0);
        // BRF page layout and pagination.
        assert(brt_doc_brf(&rt, 70, 40, 25) == 0 && brf_on == 1 && brf_cells == 40 && brf_lines == 25);
        assert(brt_doc_brf(&rt, 70, 9, 25) == -1 && brt_doc_brf(&rt, 70, 40, 31) == -1 && brt_doc_brf(&rt, 70, 0, 25) == -1);
        assert(std::string(brt_error()) == "invalid BRF page layout");
        assert(brt_doc_paginate(&rt, 70, 1) == 0 && formatted == 1 && brt_doc_paginate(&rt, 70, 0) == 0 && cancelled == 1);
        assert(brt_doc_brf(&rt, 70, 0, 0) == 0 && brf_on == 0);
        // The firmware's page, line and column; none without a page layout.
        int page = 0, line = 0, column = 0;
        assert(brt_doc_position(&rt, 70, &page, &line, &column) == 0 && page == 3 && line == 12 && column == 7);
        assert(brt_doc_position(&rt, 70, nullptr, nullptr, nullptr) == 0);
        where = {"Mess_NotBrf"};
        assert(brt_doc_position(&rt, 70, &page, &line, &column) == -1 && std::string(brt_error()) == "no BRF page layout");
        where = {"Mess_Page", " ", "x", ", ", "Mess_Line", " ", "1", ", ", "Mess_Char", " ", "1"};
        assert(brt_doc_position(&rt, 70, &page, nullptr, nullptr) == -1 && std::string(brt_error()) == "unexpected position from the firmware");
        assert(brt_doc_position(&rt, 0, &page, &line, &column) == -1 && std::string(brt_error()) == "not a document");
        // Bookmarks: the firmware's class, built once with the app; inserted at the word start or
        // a position, refused (before the firmware would show a message) when taken.
        assert(brt_doc_set_text(&rt, 70, hello, 11, 6, SIZE_MAX) == 0);
        assert(brt_doc_bookmark(&rt, 70, 0, SIZE_MAX) == 1 && marks.size() == 1 && marks.front().position == 4);
        assert(bookmark_built == 1 && bookmark_app == fake_app);
        assert(brt_doc_bookmark(&rt, 70, 5, 9) == 5 && brt_doc_bookmark(&rt, 70, 0, 2) == 2 && bookmark_built == 1);
        assert(brt_doc_bookmark(&rt, 70, 5, 3) == -1 && std::string(brt_error()) == "bookmark number in use");
        assert(brt_doc_bookmark(&rt, 70, 7, 9) == -1 && std::string(brt_error()) == "a bookmark is already at that position");
        assert(brt_doc_bookmark(&rt, 70, 7, 12) == -1 && std::string(brt_error()) == "bookmark position out of range");
        assert(brt_doc_bookmark(&rt, 70, 99, 3) == -1 && brt_doc_bookmark(&rt, 70, -1, 3) == -1 &&
               std::string(brt_error()) == "invalid bookmark number");
        BrtBookmark list[4]{};
        assert(brt_doc_bookmarks(&rt, 70, list, 4) == 3 && list[0].number == 1 && list[0].position == 4 &&
               list[1].number == 2 && list[1].position == 2 && list[2].number == 5 && list[2].position == 9);
        assert(brt_doc_bookmarks(&rt, 70, list, 1) == 3 && brt_doc_bookmarks(&rt, 70, nullptr, 0) == 3);
        assert(brt_doc_bookmark_go(&rt, 70, 5) == 0 && cursor == 9 && last_display == UINT_MAX);
        assert(brt_doc_bookmark_go(&rt, 70, 6) == -1 && std::string(brt_error()) == "no such bookmark");
        assert(brt_doc_bookmark_remove(&rt, 70, 2) == 0 && marks.size() == 2);
        assert(brt_doc_bookmark_remove(&rt, 70, 2) == -1 && std::string(brt_error()) == "no such bookmark");
        // Replaced as a whole (what an app restores for a file), checked first.
        const BrtBookmark again[] = {{3, 1}, {9, 10}};
        assert(brt_doc_set_bookmarks(&rt, 70, again, 2) == 0 && marks.size() == 2 && marks.front().number == 3 &&
               marks.back().position == 10);
        const BrtBookmark twice[] = {{3, 1}, {4, 1}}, far[] = {{3, 12}}, zero[] = {{0, 1}};
        assert(brt_doc_set_bookmarks(&rt, 70, twice, 2) == -1 && std::string(brt_error()) == "bookmarks repeat a number or a position");
        assert(brt_doc_set_bookmarks(&rt, 70, far, 1) == -1 && brt_doc_set_bookmarks(&rt, 70, zero, 1) == -1);
        assert(marks.size() == 2);                                         // a refused list changes nothing
        // When the app replaces text, the runtime removes the bookmarks in it first, silently, so the
        // document does not.
        const BrtBookmark three[] = {{1, 2}, {2, 5}, {3, 8}};
        assert(brt_doc_set_bookmarks(&rt, 70, three, 3) == 0 && brt_doc_select(&rt, 70, 4, 8) == 0);
        assert(brt_doc_replace(&rt, 70, "\xe2\xa0\x81", 3) == 0 && marks.size() == 2 &&
               marks.front().number == 1 && marks.back().number == 3);
        assert(brt_doc_set_bookmarks(&rt, 70, nullptr, 0) == 0 && marks.empty());
        assert(brt_doc_bookmarks(&rt, 0, list, 4) == -1 && std::string(brt_error()) == "not a document");
        rt.app = nullptr;
        rt.events.clear();
    }

    // 6. Focus: the firmware's onFocus, then edit mode again if it was left.
    prompt[prompt_edit()] = 0;
    BrtRuntime::doc_focus(native);
    assert(focus_calls == 1 && enable_calls == 1 && prompt[prompt_edit()] == 1);
    BrtRuntime::doc_focus(native);
    assert(focus_calls == 2 && enable_calls == 1);      // already editing
    assert(!rt.native_depth);

    // 7. Destroying keeps it for the grace period; its deleting destructor frees it once.
    fake_current = &root_native; rt.current = &root_native;
    rt.destroy_node(doc);
    assert(rt.nodes.size() == 1 && d0_calls == 0);
    doc.reset();
    rt.retired.clear();
    assert(d0_calls == 1);

    rt.running = false;
    BrtRuntime::instance = nullptr;
    puts("native document tests passed");
}
'''


@unittest.skipUnless(os.name == 'posix' and shutil.which('g++'), 'requires Linux C++ toolchain')
class NativeDoc(unittest.TestCase):
    def build(self, temporary, flags):
        sdk = ROOT / 'runtime/source'
        source = Path(temporary) / 'doc.cpp'
        binary = Path(temporary) / 'doc'
        source.write_text(PROGRAM)
        subprocess.run(['g++', '-std=c++17', '-O1', '-Wall', '-Wno-subobject-linkage', *flags, '-I' + str(sdk),
                        str(source), str(sdk / 'native_keys.cpp'), '-rdynamic', '-ldl', '-pthread', '-o', str(binary)],
                       check=True)
        return binary

    def test_document(self):
        with tempfile.TemporaryDirectory() as temporary:
            binary = self.build(temporary, sanitizers.flags())
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60, env=sanitizers.ENVIRONMENT)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('native document tests passed', result.stdout)

    def test_document_under_thread_sanitizer(self):
        # The same cases under ThreadSanitizer, which checks the gate against a key thread for data
        # races and for lock-order inversions between the gate and ui_mutex.
        flags = sanitizers.thread_flags()
        if not flags:
            self.skipTest('ThreadSanitizer unavailable')
        with tempfile.TemporaryDirectory() as temporary:
            binary = self.build(temporary, flags)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=120,
                                    env=sanitizers.THREAD_ENVIRONMENT)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertNotIn('ThreadSanitizer', result.stderr)
            self.assertIn('native document tests passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
