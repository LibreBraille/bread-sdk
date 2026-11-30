"""Exercise the runtime's containers and events without loading firmware libraries.

Building containers, making them current and the firmware's own key handling need the firmware
environment and are covered by the emulator UI tests. This checks the host-testable half.

Create, show and destroy are validated when requested: ids are unique, parents exist, dialogs
need a parent, the root and containers with children are not destroyed, and widgets go only in
list containers. Requests queue while a native callback is in flight, and events carry the
container. An askChoice row answers, a message's row dismisses, and a question's confirm/cancel
answers, each closing to the parent without destroying. Destroying keeps objects for the grace
period and refuses the showing container. A message times out. The key hook reports CLOSED when
the firmware closed a container to its parent, and EXIT when a container without one left Exit
unhandled.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(os.name == 'posix' and shutil.which('g++'), 'requires Linux C++ toolchain')
class NativeContainers(unittest.TestCase):
    def test_containers_projection_and_events(self):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'containers.cpp'
            binary = Path(temporary) / 'containers'
            source.write_text(r'''
#include "native_runtime.cpp"
#include <cassert>
#include <cstring>
#include <string>
using C = BrtRuntime::Container;
using K = BrtRuntime::ContainerKind;
static int fake_current_storage;
static void *fake_current = nullptr;
static void *current_of(void *) { return fake_current; }
static void no_combo(void *, const void *) {}
static void no_destroy(void *) {}
static int exit_command(void *, const void *, const char *, char *out, size_t size) {
    std::snprintf(out, size, "Exit"); return 0;
}
static std::shared_ptr<C> make(BrtRuntime &rt, uint64_t serial, uint32_t id, K kind, std::shared_ptr<C> parent) {
    auto node = std::make_shared<C>();
    node->serial = serial; node->id = id; node->kind = kind; node->parent = parent;
    node->native = Shared(new int(0), [](void *p) { delete static_cast<int*>(p); });
    rt.nodes.push_back(node);
    return node;
}
int main() {
    const bread_native::Profile *nls31 = nullptr, *nls301 = nullptr;
    for (const auto &candidate : bread_native::profiles) {
        if (!std::strcmp(candidate.name, "nls-3.1")) nls31 = &candidate;
        if (!std::strcmp(candidate.name, "nls")) nls301 = &candidate;
    }
    assert(nls31 && nls31->question_bytes == 328 && nls31->question_confirm == 256);
    for (const auto &candidate : bread_native::profiles)
        if (!std::strcmp(candidate.name, "braille-reader-2.6"))
            assert(candidate.question_bytes == 320 && candidate.question_confirm == 248);
    assert(nls301 && nls301->question_bytes == 320 && nls301->question_confirm == 248);
    assert(nls301->value_bytes == 296 && nls301->wait_bytes == 288 && nls301->multiline_bytes == 368);
    /* Every widget field zero, as in the profile of an uncharacterized firmware. */
    static bread_native::Profile blank = *nls301;
    blank.toggle_bytes = blank.toggle_value = 0; blank.toggle_words = 0;
    blank.edit_bytes = blank.edit_mode = blank.choice_bytes = blank.question_bytes = blank.question_confirm = 0;
    blank.edit_words = blank.choice_words = 0;
    blank.status_bytes = 0; blank.status_words = 0; blank.diff_bytes = 0; blank.diff_words = 0;
    blank.document_bytes = 0; blank.document_words = 0; blank.wait_bytes = blank.wait_progress = 0; blank.wait_words = 0;
    blank.value_bytes = blank.value_confirm = blank.value_cancel = blank.form_bytes = blank.form_confirm = 0;
    blank.multiline_bytes = blank.loading_bytes = blank.dial_bytes = blank.dismiss_bytes = 0;
    const bread_native::Profile *unknown = &blank;

    BrtRuntime rt;
    rt.profile = nls31;
    BrtRuntime::instance = &rt;
    assert(rt.nodes.size() == 1 && rt.root_node().serial == 1 && !rt.root_node().parent);

    // Requests are validated when made; while a key is in flight they queue.
    rt.native_depth = 1;
    assert(brt_create_container(&rt, 5, BRT_NO_PARENT, "Settings") == 1);
    assert(brt_set_can_back(&rt, 5, 1) == 1);                              // a just-requested root keeps Exit
    assert(brt_create_container(&rt, 5, 0, "Again") == -1);
    assert(std::string(brt_error()) == "duplicate container id");
    assert(brt_create_container(&rt, 6, 42, "Orphan") == -1);
    assert(std::string(brt_error()) == "unknown parent container");
    assert(brt_create_container(&rt, BRT_NO_PARENT, 0, "Bad") == -1);
    assert(brt_create_message(&rt, 7, BRT_NO_PARENT, "Saved", 0, 0) == -1);   // dialogs need a parent
    assert(std::string(brt_error()) == "a dialog needs a parent to return to");
    assert(brt_create_message(&rt, 7, 5, "Saved", 0, -1) == -1);              // bad feedback
    assert(brt_create_message(&rt, 7, 5, "Saved", 0, 0) == 1);
    BrtRow options[] = {{1, "Name"}, {2, "Date"}};
    assert(brt_create_ask_choice(&rt, 9, 5, "Sort", options, 2, 2) == -1);    // initial out of range
    assert(brt_create_ask_choice(&rt, 9, 5, "Sort", options, 2, 1) == 1);
    assert(brt_create_question(&rt, 20, 5, "Delete?", "", "Keep", 0) == -1);  // labels required
    assert(brt_create_question(&rt, 20, 5, "Delete?", "Delete", "Keep", 0) == 1);
    BrtRow rows[] = {{51, "Alpha"}};
    assert(brt_set_rows(&rt, 9, rows, 1) == -1);                              // not a list
    assert(std::string(brt_error()) == "only list containers and forms hold rows and widgets");
    assert(brt_set_rows(&rt, 42, rows, 1) == -1);
    assert(brt_set_rows(&rt, 5, rows, 1) == 1 && brt_set_label(&rt, 5, 0, "A") == 1);
    assert(brt_set_label(&rt, 0, 0, "x") == -1);                              // the root has no rows yet
    assert(brt_show_container(&rt, 42) == -1 && brt_show_container(&rt, 9) == 1);
    assert(brt_destroy_container(&rt, 0) == -1);                              // the root stays
    assert(brt_destroy_container(&rt, 5) == -1);                              // it has children
    assert(std::string(brt_error()) == "container has children; destroy them first");
    assert(brt_destroy_container(&rt, 20) == 1 && brt_destroy_container(&rt, 20) == -1);
    assert(brt_create_question(&rt, 20, 5, "Again?", "Yes", "No", 0) == 1);  // an id freed by destroy
    assert(rt.nodes.size() == 1);                                             // nothing applied yet
    rt.pending.clear(); rt.native_depth = 0;
    rt.projected_containers.resize(1);

    // Events carry the container; dialogs close to their parent and stay until destroyed.
    auto list = make(rt, 10, 5, K::List, nullptr);
    unsigned char row_a = 0, row_b = 0, choice_row = 0, other_row = 0, message_row = 0;
    rt.root_node().actions.push_back({&row_a, 1, "First", {}});
    list->actions.push_back({&row_b, 51, "Alpha", {}});
    assert(BrtRuntime::activate(&row_b) && BrtRuntime::activate(&row_a));
    assert(rt.events.size() == 2 && rt.events[0].kind == BRT_EVENT_ACTIVATED && rt.events[0].container == 5 &&
           rt.events[0].row == 51 && rt.events[1].container == 0 && rt.events[1].row == 1);
    rt.events.clear();

    auto ask = make(rt, 11, 9, K::AskChoice, list);
    ask->actions.push_back({&other_row, 1, "Name", {}});
    ask->actions.push_back({&choice_row, 2, "Date", {}});
    assert(BrtRuntime::activate(&choice_row));                                // choosing answers + closes
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_ANSWERED && rt.events[0].container == 9 &&
           rt.events[0].row == 2 && rt.events[0].value == 1);
    assert(rt.nodes.size() == 3 && ask->actions.size() == 2);                 // closed, not destroyed
    rt.events.clear();

    auto message = make(rt, 12, 7, K::Message, list);
    message->actions.push_back({&message_row, 0, "Saved", {}});
    assert(BrtRuntime::activate(&message_row));
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_CLOSED && rt.events[0].container == 7 &&
           rt.events[0].value == BRT_CLOSED_BY_USER);
    rt.events.clear();

    auto question = make(rt, 13, 20, K::Question, list);
    rt.answer(question, 0);                                                   // Exit or the cancel row
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_ANSWERED && rt.events[0].container == 20 &&
           rt.events[0].value == 0);
    rt.events.clear();

    // Destroying: never the showing container; otherwise kept for the grace period.
    rt.current = question->native.get();
    bool refused = false;
    try { rt.destroy_node(question); } catch (const std::exception &e) { refused = std::string(e.what()).find("showing") != std::string::npos; }
    assert(refused && rt.nodes.size() == 5);
    rt.current = nullptr;
    rt.destroy_node(question);
    assert(rt.nodes.size() == 4 && !rt.retired.empty() && !question->parent);
    rt.answer(question, 1);                                                   // a destroyed dialog: nothing
    assert(rt.events.empty());
    rt.destroy_node(rt.nodes.front());                                        // the root never goes
    assert(rt.nodes.size() == 4);

    // A shown message past its timeout closes as timed out, once.
    message->deadline = BrtRuntime::Clock::now() - std::chrono::milliseconds(1);
    rt.expire_messages(); rt.expire_messages();
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_CLOSED && rt.events[0].container == 7 &&
           rt.events[0].value == BRT_CLOSED_BY_TIMEOUT);
    rt.events.clear();

    // The key hook: the firmware closed a container to its parent -> CLOSED; Exit left unhandled
    // in one without a parent -> EXIT; otherwise nothing.
    rt.current_container = current_of;
    rt.combination_ctor = no_combo; rt.combination_destroy = no_destroy; rt.command = exit_command;
    uint32_t chord[5] = {2, 255, 0, 0xF811, 1};
    fake_current = list->native.get();
    ++rt.key_serial; rt.after_native_key(ask, ask->native.get(), true, chord);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_CLOSED && rt.events[0].container == 9);
    rt.events.clear();
    ++rt.key_serial; rt.after_native_key(list, list->native.get(), false, chord);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_EXIT && rt.events[0].container == 5);
    rt.events.clear();
    fake_current = &fake_current_storage;
    ++rt.key_serial; rt.after_native_key(ask, ask->native.get(), true, chord);                  // handled, still showing
    ++rt.key_serial; rt.after_native_key(ask, ask->native.get(), false, chord);                 // has a parent: no EXIT
    assert(rt.events.empty());

    // Row focus: reported with the row's id and display index, once per change of focused row;
    // a prompt the runtime has not recorded yet (being added) or does not own is not reported.
    unsigned char r0 = 0, r1 = 0, r2 = 0, pending_row = 0, foreign = 0;
    list->actions = {{&r0, 51, "Alpha", {}}};
    list->toggles = {{&r1, 70, {}}};
    list->actions.push_back({&r2, 53, "Gamma", {}});
    list->order = {&r0, &r1, &r2, &pending_row};
    rt.report_focus(&r1); rt.report_focus(&r1);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_FOCUSED && rt.events[0].container == 5 &&
           rt.events[0].row == 70 && rt.events[0].value == 1);
    rt.events.clear();                                                        // (read by the app)
    rt.report_focus(&r2);
    assert(rt.events.size() == 1 && rt.events[0].row == 53 && rt.events[0].value == 2);
    rt.report_focus(&pending_row); rt.report_focus(&foreign);
    assert(rt.events.size() == 1);
    rt.report_focus(&r1);                       // back again: reported, replacing the unread move
    assert(rt.events.size() == 1 && rt.events[0].row == 70 && rt.events[0].value == 1);
    rt.retire_widgets(*list);                                                 // retiring forgets it
    assert(list->order.empty() && rt.last_focus == nullptr);
    rt.events.clear(); rt.retired.clear();

    // Inserting and removing rows by display index (validated against the projection).
    rt.projected_containers.push_back({10, 5, K::List, BRT_NO_PARENT, {}});
    BrtRow two[] = {{1, "One"}, {2, "Two"}};
    rt.native_depth = 1;
    assert(brt_set_rows(&rt, 5, two, 2) == 1);
    assert(brt_add_toggle(&rt, 5, 70, "Wifi", "On", "Off", 0) == -1 || rt.profile->toggle_bytes);
    assert(brt_insert_row(&rt, 5, 4, 3, "Far") == -1);                       // past the end
    assert(brt_insert_row(&rt, 5, 1, 3, "Middle") == 1);                     // One, Middle, Two, (Wifi)
    assert(brt_set_label(&rt, 5, 1, "Centre") == 1);
    assert(brt_set_label(&rt, 5, 3, "x") == -1);                             // the toggle
    assert(std::string(brt_error()) == "not an action row");
    assert(brt_remove_row(&rt, 5, 0) == 1);                                  // Middle, Two, (Wifi)
    assert(brt_set_cursor(&rt, 5, 2) == 1 && brt_set_cursor(&rt, 5, 3) == -1);
    assert(brt_remove_row(&rt, 5, 3) == -1);
    assert(brt_move_row(&rt, 5, 0, 1) == 1 && brt_move_row(&rt, 5, 0, 3) == -1);   // Two, Middle, (Wifi)
    assert(rt.projected_containers.back().items[0].id == 2 && rt.projected_containers.back().items[1].id == 3);
    rt.pending.clear(); rt.native_depth = 0;

    // Status rows and documents: sizes, validation, paragraphs.
    assert(nls31->status_bytes == 120 && nls31->status_words == 27 && nls31->diff_bytes == 240 &&
           nls31->document_bytes == 456 && nls31->document_words == 53);
    const bread_native::Profile *classic = nullptr;
    for (const auto &candidate : bread_native::profiles) if (!std::strcmp(candidate.name, "braille-reader-2.6")) classic = &candidate;
    assert(classic && classic->status_bytes == 112 && classic->diff_bytes == 0 && classic->document_bytes == 448);
    rt.native_depth = 1;
    assert(brt_add_status(&rt, 5, 80, "Ready", 0) == 1 && brt_add_status(&rt, 5, 81, "1 of 9", BRT_STATUS_DIFF) == 1);
    assert(brt_add_status(&rt, 5, 80, "Again", 0) == -1);                    // ids shared with widgets
    assert(brt_add_status(&rt, 5, 82, "x", 2) == -1);                        // unknown flag
    assert(brt_set_status(&rt, 5, 80, "Done", 1) == 1 && brt_set_status(&rt, 5, 99, "x", 1) == -1);
    assert(brt_create_document(&rt, 60, BRT_NO_PARENT, "Help", "text") == -1);   // needs a parent
    assert(brt_create_document(&rt, 60, 0, "Help", "One\nTwo") == 1);
    assert(brt_set_document(&rt, 60, "Three") == 1 && brt_set_document(&rt, 5, "x") == -1);
    assert(std::string(brt_error()) == "not a document");
    // Wait screens, closing by the app, toasts: validation (the native work needs the firmware).
    assert(nls31->wait_bytes == 296 && nls31->wait_progress == 244 && nls31->wait_words == 44);
    assert(brt_create_wait(&rt, 61, BRT_NO_PARENT, "Copying", 0) == -1);   // needs a parent
    assert(brt_create_wait(&rt, 61, 0, "Copying", 4) == -1);               // unknown flag
    assert(brt_create_wait(&rt, 61, 0, "Copying", BRT_WAIT_PERCENT | BRT_WAIT_STEP) == 1);
    assert(brt_set_progress(&rt, 61, 3, 10) == 1);
    assert(brt_set_progress(&rt, 61, 11, 10) == -1 && brt_set_progress(&rt, 61, 0, 0) == -1);
    assert(brt_set_wait(&rt, 61, "Saving") == 1 && brt_set_step(&rt, 61, "Disc 2") == 1);
    assert(brt_set_wait(&rt, 5, "x") == -1 && std::string(brt_error()) == "not a wait screen");
    assert(brt_close_container(&rt, 61) == 1);
    assert(brt_close_container(&rt, 0) == -1);                              // nothing to return to
    assert(brt_toast(&rt, "x", 0, 4) == -1 && brt_toast(&rt, "x", -1, 0) == -1);
    assert(brt_feedback(&rt, -1) == -1 && brt_feedback(&rt, 256) == -1);
    assert(brt_say_after(&rt, nullptr) == -1);
    const uint32_t key_codes[] = {0xf817, 0xf89e};
    assert(brt_set_keys(&rt, 5, nullptr, 1, 0) == -1 && brt_set_keys(&rt, 5, key_codes, 2, 2) == -1);
    assert(brt_set_keys(&rt, 99, key_codes, 2, 0) == -1 && std::string(brt_error()) == "unknown container id");
    assert(brt_set_keys(&rt, 5, key_codes, 2, BRT_KEYS_UNHANDLED) >= 0 && brt_set_keys(&rt, 5, nullptr, 0, 0) >= 0);
    BrtSystemDialog system{"Delete?", "Yes", nullptr, nullptr, nullptr, 0, 1, 0};
    uint32_t system_id = 0;
    assert(brt_system_dialog(&rt, BRT_SYSTEM_QUESTION, &system, &system_id) == -1);    // one answer
    system = {"Saved", "Yes", "No", nullptr, nullptr, 0, 1, 0};
    assert(brt_system_dialog(&rt, BRT_SYSTEM_MESSAGE, &system, &system_id) == -1);     // not a question
    assert(std::string(brt_error()) == "only a question has options or a title");
    system = {"Q?", nullptr, nullptr, nullptr, nullptr, 0, 1, 8};
    assert(brt_system_dialog(&rt, BRT_SYSTEM_QUESTION, &system, &system_id) == -1);    // unknown flag
    assert(brt_system_dialog(&rt, 3, &system, &system_id) == -1 && brt_system_close(&rt, 7) == -1);   // no such kind
    // Priority: 0 and 1 are the app's; 2 is the centre's fatal level (it never gives focus back)
    // and is refused, as is anything below 0. 0 and 1 pass validation (sending them needs the
    // system bus, which the host does not have, so only the validation error is checked).
    for (int priority : {2, -1, 3}) {
        system = {"Saved", nullptr, nullptr, nullptr, nullptr, 0, priority, 0};
        assert(brt_system_dialog(&rt, BRT_SYSTEM_MESSAGE, &system, &system_id) == -1);
        assert(std::string(brt_error()) == "invalid system dialog");
    }
    for (int priority : {0, 1}) {
        system = {"Saved", nullptr, nullptr, nullptr, nullptr, 0, priority, 0};
        int sent = brt_system_dialog(&rt, BRT_SYSTEM_MESSAGE, &system, &system_id);
        assert(sent == 1 || std::string(brt_error()) != "invalid system dialog");
        system = {"Q?", nullptr, nullptr, nullptr, nullptr, 0, priority, 0};
        sent = brt_system_dialog(&rt, BRT_SYSTEM_QUESTION, &system, &system_id);
        assert(sent == 1 || std::string(brt_error()) != "invalid system dialog");
    }
    char key_name[8];
    assert(brt_key_command(&rt, 0xf817, "", key_name, sizeof key_name) == -1);
    // Value dialogs, forms, text flags: validation (the native work needs the firmware).
    char text[8];
    assert(nls31->value_bytes == 304 && nls31->value_confirm == 256 && nls31->value_cancel == 288 &&
           nls31->form_bytes == 272 && nls31->form_confirm == 244);
    assert(brt_create_value(&rt, 62, BRT_NO_PARENT, "Name", "Bob", "OK", "Cancel", 0) == -1);   // needs a parent
    assert(brt_create_value(&rt, 62, 0, "Name", "Bob", "OK", "", 0) == -1);                     // a cancel label
    assert(brt_create_value(&rt, 62, 0, "Name", "Bob", "OK", "Cancel",
                            BRT_TEXT_COMPUTER_BRAILLE | BRT_TEXT_CONTRACTED) == -1);             // one grade
    assert(brt_create_value(&rt, 62, 0, "Name", "Bob", "OK", "Cancel", BRT_TEXT_COMPUTER_BRAILLE | BRT_TEXT_NUMERIC) == 1);
    assert(brt_value_text(&rt, 5, text, sizeof text) == -1);
    assert(brt_add_text(&rt, 5, 85, "URL", "x", 32) == -1 && brt_add_text(&rt, 5, 85, "URL", "x", BRT_TEXT_UNCONTRACTED) == 1);
    assert(brt_create_form(&rt, 63, BRT_NO_PARENT, "Settings", "Save", "Cancel") == -1);
    assert(brt_create_form(&rt, 63, 0, "Settings", "Save", "Cancel") == 1);
    assert(brt_add_toggle(&rt, 63, 1, "Wifi", "On", "Off", 0) == -1 || rt.profile->toggle_bytes);   // widgets: yes
    BrtRow form_row{1, "Row"};
    assert(brt_set_rows(&rt, 63, &form_row, 1) == -1 && std::string(brt_error()) == "a form's rows are inserted one at a time");
    {   // widgets can be removed and moved (0.3-7); the cursor reaches the confirm and cancel rows
        size_t widgets = brt_add_status(&rt, 63, 3, "Ready", 0) == 1 ? 1 : 0;
        widgets += brt_add_text(&rt, 63, 4, "Name", "", 0) == 1;
        if (rt.profile->toggle_bytes) ++widgets;
        assert(brt_set_cursor(&rt, 63, widgets + 1) == 1 && brt_set_cursor(&rt, 63, widgets + 2) == -1);
        if (widgets >= 2) assert(brt_move_row(&rt, 63, 0, widgets - 1) == 1);
        assert(brt_remove_row(&rt, 63, 0) == (widgets ? 1 : -1));
        assert(brt_move_row(&rt, 63, 0, widgets) == -1);
        // action rows (0.4-6): inserted among the widgets, before the confirm and cancel rows
        if (widgets) --widgets;                // the one removed
        assert(brt_insert_row(&rt, 63, widgets + 1, 2, "Row") == -1);
        assert(brt_insert_row(&rt, 63, 0, 2, "Notes") == 1);
        assert(brt_set_cursor(&rt, 63, widgets + 2) == 1 && brt_set_cursor(&rt, 63, widgets + 3) == -1);
        assert(brt_set_label(&rt, 63, 0, "Notes: 2 lines") == 1);
    }
    assert(nls31->multiline_bytes == 376);
    assert(brt_create_editor(&rt, 65, BRT_NO_PARENT, "Notes", "hi") == -1);   // needs a parent
    assert(brt_create_editor(&rt, 65, 0, "Notes", "hi") == 1);
    assert(brt_editor_text(&rt, 5, text, sizeof text) == -1 && std::string(brt_error()) == "not an editor");
    assert(brt_translate(&rt, nullptr, 0, text, sizeof text) == -1);
    assert(brt_translate(&rt, "Mess_Confirm", 0, nullptr, 8) == -1);         // no buffer for 8 bytes
    rt.profile = classic;
    assert(classic->wait_bytes == 288 && classic->wait_progress == 236 && classic->wait_words == 44);
    assert(classic->value_bytes == 296 && classic->value_confirm == 248 && classic->value_cancel == 280 &&
           classic->form_bytes == 272 && classic->form_confirm == 236);
    assert(classic->multiline_bytes == 368 && classic->loading_bytes == 360);
    assert(nls31->loading_bytes == 376);
    assert(brt_add_progress(&rt, 5, 86, "Copying", BRT_WAIT_PERCENT | BRT_WAIT_STEP) == 1);
    assert(brt_add_progress(&rt, 5, 86, "Dup", 0) == -1);                    // id shared with widgets
    assert(brt_add_progress(&rt, 5, 87, "x", 4) == -1);                      // unknown flag
    assert(brt_update_progress(&rt, 5, 86, 1, 2, "Disc 2") == 1 && brt_update_progress(&rt, 5, 99, 1, 2, nullptr) == -1);
    assert(brt_update_progress(&rt, 5, 86, 3, 2, nullptr) == -1);            // done > total
    assert(brt_add_status(&rt, 5, 83, "1 of 9", BRT_STATUS_DIFF) == -1);    // 3.1 only
    assert(std::string(brt_error()) == "diff status rows unavailable for this firmware profile");
    rt.profile = nls31;
    rt.pending.clear(); rt.native_depth = 0;
    // The editor moves by paragraph between line breaks, and blank lines only separate them.
    assert(BrtRuntime::document_text("One.\r\n\n  \nTwo.\nThree.\n") == "One.\nTwo.\nThree.");
    assert(BrtRuntime::document_text("").empty() && BrtRuntime::document_text("\n\n").empty());

    // The event queue: an answer survives a flood of keys, cursor moves on one container are
    // one event, and events other than cursor moves and keys are kept past 256.
    rt.events.clear();
    rt.report({BRT_EVENT_ANSWERED, 9, 2, 1});
    for (uint32_t i = 0; i < 300; ++i) rt.report({BRT_EVENT_KEY, 0, i, 0});
    assert(rt.events.size() == 256 && rt.events[0].kind == BRT_EVENT_ANSWERED && rt.events[1].row == 45 &&
           rt.events.back().row == 299);
    rt.events.clear();
    for (uint32_t i = 0; i < 300; ++i) rt.report({BRT_EVENT_FOCUSED, 5, i, static_cast<int32_t>(i)});
    rt.report({BRT_EVENT_FOCUSED, 6, 1, 1});
    assert(rt.events.size() == 2 && rt.events[0].row == 299 && rt.events[1].container == 6);
    rt.events.clear();
    rt.events_dropped = 0;
    for (uint32_t i = 0; i < 300; ++i) rt.report({BRT_EVENT_ACTIVATED, 0, i, 0});
    assert(rt.events.size() == 300 && rt.events_dropped == 0);      // kept, and nothing counted
    rt.report({BRT_EVENT_KEY, 0, 1, 0});                           // full of must-keep: the key goes
    assert(rt.events.size() == 300 && rt.events.back().row == 299 && rt.events_dropped == 1);
    rt.events.clear();
    // A container's only cursor position outlives a flood of keys; the keys go first.
    rt.report({BRT_EVENT_FOCUSED, 5, 3, 3});
    for (uint32_t i = 0; i < 300; ++i) rt.report({BRT_EVENT_KEY, 0, i, 0});
    assert(rt.events.size() == 256 && rt.events[0].kind == BRT_EVENT_FOCUSED && rt.events[0].row == 3);
    rt.events.clear(); rt.events_dropped = 0;

    // An uncharacterized firmware refuses questions.
    rt.profile = unknown;
    assert(brt_create_question(&rt, 21, 0, "Q?", "Yes", "No", 0) == -1);
    assert(std::string(brt_error()) == "question dialog unavailable for this firmware profile");
    assert(brt_create_wait(&rt, 64, 0, "Copying", 0) == -1);
    assert(std::string(brt_error()) == "wait screen unavailable for this firmware profile");
    assert(brt_create_value(&rt, 64, 0, "Name", "", "OK", "Cancel", 0) == -1);
    assert(std::string(brt_error()) == "value dialog unavailable for this firmware profile");
    assert(brt_create_form(&rt, 64, 0, "Form", "OK", "Cancel") == -1);
    assert(brt_add_progress(&rt, 64, 1, "x", 0) == -1);
    assert(brt_create_editor(&rt, 64, 0, "Notes", "hi") == -1);
    assert(std::string(brt_error()) == "editor unavailable for this firmware profile");

    rt.retired.clear(); rt.root_node().actions.clear();
    while (rt.nodes.size() > 1) rt.nodes.pop_back();
    BrtRuntime::instance = nullptr;
    puts("native container tests passed");
}
''')
            subprocess.run(['g++', '-std=c++17', '-O2', '-Wno-subobject-linkage',
                            '-I' + str(sdk), str(source), str(sdk / 'native_keys.cpp'),
                            '-ldl', '-pthread', '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('native container tests passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
