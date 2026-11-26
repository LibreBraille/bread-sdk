#pragma once
#include <cstddef>
/* One inspected whole-file profile inventory for runtime and native key ABI.
 * NLS: app 0x4f0, UI +0x118, Baker +0x4a0.
 * Braille Reader 2.6: app 0x570, UI +0x118, Baker +0x51c.
 * PlatformBaseApp deleting destructors pass these exact sizes to sized delete:
 * NLS libBreadCommon 0xe8d4 -> 0xe8e2 (0x4f0), Braille Reader 2.6 0x39d48 -> 0x39d56 (0x570).
 * NLS constructor 0x11574 calls registerApplication at 0x1173e and initConfigs
 * at 0x11744; its name-existence wait uses 0x7530 (30,000 ms).
 * These are static ABI findings. */
namespace bread_native {
inline constexpr const char *files[] = {"libBaseApp.so", "libBreadCommon.so", "libhwcommon.so", "libsdbus-c++.so.1.2.0"};
inline constexpr const char *input_file = "libInputHandler.so";
/* hwlabel/container_bytes/prompt_bytes/action_words/activate_slot carry the
 * per-firmware toolkit ABI that the runtime hand-constructs. 3.0.1/2.6 share the
 * classic Label ABI (240/112/28, activate slot 26); 3.1 uses the HWLabel value
 * ABI with larger objects (248/120) and a 29-word BasicAction vtable whose pure
 * virtual (activate) slot is word 27. Key/focus handling (install_guards) is
 * identical across all three: observer offsets app+176/+184, Container onFocus
 * slot 30 / onKey slot 33, confirmed on 3.1.
 * primary_slots/focus_get_slot/focus_args_slot describe PlatformBaseApp's
 * primary vtable (_ZTV15PlatformBaseApp+8 in libBreadCommon; slots count from
 * there): 44/27/28 on 3.0.1, 50/27/28 on 2.6, 51/29/30 on 3.1. The two focus
 * slots hold BaseApp::onFocusGet() and BaseApp::onFocusGetWithArgument(Args&),
 * which BaseApp::onResumeEvent calls for an empty or non-empty argument.
 * Widget fields: NLS 3.0.1 build 3486 (libBaseApp f1737d89, and the menuext copy,
 * whose two patches touch only AppConfig::parse / App::parse) equals 2.6 in every
 * widget size, offset and vtable slot except MultipleValuePrompt (192), and has no
 * DiffPrompt. Each 3.0.1 size has a D0 sized delete plus a new/make_shared site;
 * the per-field 3.0.1 evidence is given with each field. Static findings only. */
struct Profile { const char *name; size_t app_bytes; const char *hash[4]; const char *input; size_t ui,baker;
    bool hwlabel; size_t container_bytes, prompt_bytes; int action_words, activate_slot;
    /* ToggleValuePrompt ABI (all zero = profile not yet characterized, so toggles are refused).
     * toggle_bytes: object size passed to operator new (and matched by its sized delete);
     * toggle_value: byte offset of the bool state; toggle_words: full vtable length to clone.
     * Its activatePrompt override occupies activate_slot, the same word BasicAction::activate uses
     * (NLS 3.1 word 27 / classic word 26), so one override drops into the existing action pattern.
     * 2.6: 192/0x80/28 (classic Label+std::string value text). 3.1: 208/0x94/29 (HWLabel). Both
     * cross-checked across SystemSettings/appmenu/Keypad/UpdateMngr and the menuext libBaseApp.
     * 3.0.1: 192/0x80/28 as 2.6 (D0 0x5bde4 sized delete 192; new(192) in SystemSettings 0x47434
     * and UpdateMngr 0x2a4c8; setFirstElementActive 0x5cbca strb #128). */
    size_t toggle_bytes, toggle_value; int toggle_words;
    /* EditPrompt object size (0 = not characterized, so text fields are refused). The runtime
     * keeps its own vtable: commit and cancel arrive at the parent Container's onValidate /
     * onDiscard (Container slots 0/1), which the root's vtable copy already overrides.
     * 2.6: 280 (operator delete(p, 280) in D0; make_shared block 296 = 16 + 280);
     * 3.1: 288 (D0 sized delete; new(288) in SystemSettings and FindReplaceDialog).
     * edit_mode is the editing flag byte that enable/disableEditMode write (2.6 +0x9d, 3.1 +0xa5,
     * next to the read-only byte); app-side value changes are refused while it is set.
     * 3.0.1: 280, +0x9d as 2.6 (D0 0x55fa0 sized delete; new(280) libBaseApp 0x8d01e; make_shared
     * 296 appmenu 0x55404; enableEditMode 0x5980a). */
    size_t edit_bytes, edit_mode;
    /* MultipleValuePrompt object size (0 = not characterized). The firmware's own vtable is used
     * unchanged; selection is reported by its value-changed std::function. 2.6: 216, 3.1: 224
     * (new(216)/new(224) before the constructor in SystemSettings and nfbNewsLine; make_shared
     * blocks 232/240; the destructor's last member is a std::string at +192/+200).
     * 3.0.1: MultipleValuePrompt 192 (libBaseApp D0 0x57c78 sized delete; SystemSettings new(192)
     * 0x373ce, make_shared 208 at 0x48888): it lacks 2.6's trailing std::string. */
    size_t choice_bytes;
    /* QuestionDialog object size and its confirm std::function<void()> (cancel follows at +16);
     * 0 = not characterized. Both are empty after construction and the dialog never closes itself:
     * the firmware's own non-blocking users (filemanager, WifiManager) assign them and restore the
     * previous Container in them, as the runtime does. 2.6: 320 (D0 operator delete(p, 320);
     * BaseApp::ask make_shared block 336), confirm +248. 3.1: 328 (D0 sized delete; make_shared
     * 344 in ask, WifiManager, filemanager), confirm +256. Deleting destructor in vptr slot 4.
     * 3.0.1: 320, confirm +248 as 2.6 (D0 0x3f060; make_shared 336 appmenu 0x2b638; onConfirm
     * 0x5e438). */
    size_t question_bytes, question_confirm;
    /* Vtable words (from the start of _ZTV) of EditPrompt and MultipleValuePrompt, which the
     * runtime copies to report row focus (Prompt::onFocus, word 12 in every Prompt vtable):
     * 2.6 and 3.0.1 93 and 29, 3.1 96 and 30 (the _ZTV symbol sizes). */
    int edit_words, choice_words;
    /* Status rows: plain Prompt (2.6 112 bytes, 26 vtable words; 3.1 120, 27: D0 sized delete, and
     * new() before Prompt(label, Container*) at 20 sites) and, on 3.1 only, DiffPrompt (240 bytes,
     * 27 words: D0 sized delete; downloadManager's make_shared block 256). 3.0.1: Prompt 112/26 as
     * 2.6 (_ZN6PromptD0Ev 0x68cf8; new(112) at SystemSettings 0x28fb8); no DiffPrompt at all. */
    size_t status_bytes; int status_words; size_t diff_bytes; int diff_words;
    /* DocumentReaderContainer: 2.6 448, 3.1 456 bytes (D0 sized delete; make_shared 464/472), 53
     * vtable words on both, no secondary vptr; its key handler (SpeakableDocument::onKey) is word 33
     * like Container's, and its deleting destructor word 6. 3.0.1: 448/53 (D0 0x5f2ec; make_shared
     * 464 SystemSettings 0x29002). */
    size_t document_bytes; int document_words;
    /* PleaseWaitContainer: 2.6 288, 3.1 296 bytes (D0 sized delete), 44 vtable words on both (the
     * _ZTV symbol size), key handler word 33 like Container's, deleting destructor word 6. Its
     * LoadingPrompt (the message and progress row it builds in init) is held at +236 / +244
     * (setMessage and setInitialWaitTime load it from there). 3.0.1: 288/+236/44 (D0 0x376d0
     * final sized delete; make_shared 304 UpdateMngr 0x2a73a; setMessage 0x74670). */
    size_t wait_bytes, wait_progress; int wait_words;
    /* EnterValueContainer (D0 sized delete: 2.6 296, 3.1 304 bytes): its confirm
     * std::function<void(const std::string&)>, which onConfirm calls with the value, and its
     * cancel std::function<void()>, which close() calls (setOnCancelCallback's): 2.6 +248 / +280,
     * 3.1 +256 / +288. FormDialog (272 bytes on both): its confirm std::function<void()>, which
     * onConfirmFormDialog calls: 2.6 +236, 3.1 +244. 3.0.1 as 2.6: EnterValueContainer 296,
     * +248 / +280 (D0 0x5c4cc; make_shared 312 SystemSettings 0x48e44; onCancel 0x5c3b2), FormDialog
     * 272, +236 (D0 0x7c118; onConfirmFormDialog 0x7bd2e). 3.0.1's EnterValueContainer::setValue is
     * non-const (_ZN, not _ZNK), which the runtime's lookup allows for. */
    size_t value_bytes, value_confirm, value_cancel, form_bytes, form_confirm;
    /* MultilineEditPrompt object size (D0 sized delete: 2.6 368, 3.1 376). An EditPrompt subclass
     * (primary base at +0, so onFocus / setValue / getValue / the edit_mode byte are inherited);
     * Enter inserts a line break while editing, so it needs its own commit key. 3.0.1: 368 (D0
     * 0x8a454 final sized delete; make_shared 384 libBaseApp 0x613f0). */
    size_t multiline_bytes;
    /* LoadingPrompt as a standalone progress row (2.6 360, 3.1 376 bytes); ArrowDialPrompt, a value
     * dial (2.6 176, 3.1 184); AutoDismissContainer, a self-closing info screen (2.6 240, 3.1 248).
     * 3.0.1 as 2.6: LoadingPrompt 360 (D0 0x70108; make_shared 376 libBaseApp 0x760d6), ArrowDial
     * 176 (D0 0x45818 only: no constructor call site on 3.0.1), AutoDismiss 240 (D0 0x6aa60). */
    size_t loading_bytes, dial_bytes, dismiss_bytes;
    /* PlatformBaseApp's primary vtable (see above). tests/test_runtime_profiles.py reads them by
     * position, so later fields are appended after them. */
    int primary_slots, focus_get_slot, focus_args_slot;
    /* SpeakableDocument, the stock editors' document view (0 = not characterized, so documents are
     * refused): SpeakableDocument : Document : Container, single inheritance. doc_bytes is its size
     * (D0 sized delete, vtable word 6: 3.1 384, 2.6 376; a 64-byte canary past it stays intact
     * through construction, 1 MB of edits and D1). Document fields, 2.6 at 3.1's offset minus 8
     * (the Container base is 8 bytes smaller and its tail padding is reused): doc_prompt the
     * shared_ptr<MultilineEditPrompt>, raw pointer first (every Document::perform* loads it; 3.1
     * 0xf4, 2.6 0xec); doc_exit the std::function<void()> Document::onDiscard calls instead of
     * close() when set (0xfc / 0xf4); doc_read_mode the read-mode bool (0x10c / 0x104); doc_unsaved
     * the std::function<void(bool)> setUnsavedDocumentCallback stores (0x15c / 0x154). doc_words:
     * _ZTV17SpeakableDocument, 48 words on both (onFocus word 30, onKey word 33, D0 word 6).
     * MultilineEditPrompt bytes: edit_readonly (EditPrompt::setReadOnlyMode; 3.1 +0xa4, 2.6 +0x9c),
     * edit_braille_table (setUseBrailleTable; +0xa6 / +0x9e), multiline_confirm (the delete
     * confirmation that handleCharacter / handleKeyCombination read; +0x161 / +0x159) and
     * content_unsaved (the EditableContent copy of the unsaved callback, which is what fires it;
     * informational: +0xc0 / +0xa8). multiline_words: _ZTV19MultilineEditPrompt's symbol size in
     * words (3.1 110, 2.6 107: a 98 / 95-word primary part and two secondary vtables). NLS 3.0.1's
     * document is not characterized: its doc fields are 0; multiline_words is its own vtable's. */
    size_t doc_bytes, doc_prompt, doc_exit, doc_read_mode, doc_unsaved; int doc_words;
    size_t edit_readonly, edit_braille_table, multiline_confirm, content_unsaved; int multiline_words; };
inline constexpr Profile profiles[] = {
    {"nls", 0x4f0, {
        "f1737d8912db4367c478fbb0eda4045f41b524323eade9c18f21dc1f83853bc0",
        "8e869be5a5d36c7e895a8422a7955fcc8a693c9efaf163c1e5cd1eb406175a95",
        "857d8bd56524b69944961d2e1722bc288fd7caf56a3c0b7c7986150dce570a1f",
        "1ea40b8d02e55d797a7f735971f1a91141df467561a1f2c6413af7fe1ebe20e3"},
     "d5ac1637b189efc1f9e1e7bf2d370ff13b764e61804c75bee9ddfbbc4163b28f",0x118,0x4a0, false,240,112,28,26, 192,0x80,28, 280,0x9d, 192, 320,248, 93,29, 112,26,0,0, 448,53, 288,236,44, 296,248,280,272,236, 368, 360,176,240, 44,27,28, 0,0,0,0,0,0, 0,0,0,0,107},
    {"braille-reader-2.6", 0x570, {
        "6a4549e1891f451394d54c4c10383b311b6e253d77d7074f49e3443510b07f87",
        "75ded9ad4a3ff43d9635487ace5c7590d0c9d88a590c8cde45d60ddc4bc5175a",
        "ed2af3491191ae88fe818d0387c5c8f8a8072b7a66d751e971e889b8c83f20f7",
        "bb6c8f0599feec8ed07f1618d723febf5de8a087a551db423f94abb37f3f10ad"},
     "d39b8fb5091de92bc99b72bca3882c7598d372bdc7c859737a5bf50a297ee971",0x118,0x51c, false,240,112,28,26, 192,0x80,28, 280,0x9d, 216, 320,248, 93,29, 112,26,0,0, 448,53, 288,236,44, 296,248,280,272,236, 368, 360,176,240, 50,27,28, 376,0xec,0xf4,0x104,0x154,48, 0x9c,0x9e,0x159,0xa8,107},
    /* The *-menuext entries are the libBaseApp copies that bread-menuext before 0.3-1 patched and
     * bind-mounted; a reader runs one until it reboots after upgrading. */
    {"nls-menuext", 0x4f0, {
        "e4ed258f7be7d2753ed50a99827f7042c1f5e8bbcc1566c24a7c153c9fdd7a8e",
        "8e869be5a5d36c7e895a8422a7955fcc8a693c9efaf163c1e5cd1eb406175a95",
        "857d8bd56524b69944961d2e1722bc288fd7caf56a3c0b7c7986150dce570a1f",
        "1ea40b8d02e55d797a7f735971f1a91141df467561a1f2c6413af7fe1ebe20e3"},
     "d5ac1637b189efc1f9e1e7bf2d370ff13b764e61804c75bee9ddfbbc4163b28f",0x118,0x4a0, false,240,112,28,26, 192,0x80,28, 280,0x9d, 192, 320,248, 93,29, 112,26,0,0, 448,53, 288,236,44, 296,248,280,272,236, 368, 360,176,240, 44,27,28, 0,0,0,0,0,0, 0,0,0,0,107},
    {"braille-reader-2.6-menuext", 0x570, {
        "8ea6fe80bfc68641749ded62e8437d08f28601d140593ac713bfcbca0a428b10",
        "75ded9ad4a3ff43d9635487ace5c7590d0c9d88a590c8cde45d60ddc4bc5175a",
        "ed2af3491191ae88fe818d0387c5c8f8a8072b7a66d751e971e889b8c83f20f7",
        "bb6c8f0599feec8ed07f1618d723febf5de8a087a551db423f94abb37f3f10ad"},
     "d39b8fb5091de92bc99b72bca3882c7598d372bdc7c859737a5bf50a297ee971",0x118,0x51c, false,240,112,28,26, 192,0x80,28, 280,0x9d, 216, 320,248, 93,29, 112,26,0,0, 448,53, 288,236,44, 296,248,280,272,236, 368, 360,176,240, 50,27,28, 376,0xec,0xf4,0x104,0x154,48, 0x9c,0x9e,0x159,0xa8,107},
    /* The 2.6 copy patched by bread-menuext 0.2-2 and earlier. */
    {"braille-reader-2.6-menuext-0.2-2", 0x570, {
        "f745bbb0760ea39a58e0e33a187be1b7a6a25189d4a402500f3a7834fe30c517",
        "75ded9ad4a3ff43d9635487ace5c7590d0c9d88a590c8cde45d60ddc4bc5175a",
        "ed2af3491191ae88fe818d0387c5c8f8a8072b7a66d751e971e889b8c83f20f7",
        "bb6c8f0599feec8ed07f1618d723febf5de8a087a551db423f94abb37f3f10ad"},
     "d39b8fb5091de92bc99b72bca3882c7598d372bdc7c859737a5bf50a297ee971",0x118,0x51c, false,240,112,28,26, 192,0x80,28, 280,0x9d, 216, 320,248, 93,29, 112,26,0,0, 448,53, 288,236,44, 296,248,280,272,236, 368, 360,176,240, 50,27,28, 376,0xec,0xf4,0x104,0x154,48, 0x9c,0x9e,0x159,0xa8,107},
    /* NLS_eReader 3.1.0_build4432. libBaseApp.so is the first fingerprint file,
     * so two entries: stock, and the copy older bread-menuext boot hooks patched
     * and bind-mounted over /usr/lib/libBaseApp.so (sha 2bf9889b). The other
     * four libraries, and the ABI sizes, are identical between them. app_bytes
     * 0x588 is the size PlatformBaseApp's deleting destructor passes to sized
     * delete (libBreadCommon 0x42e88 -> 0x42e96). ui 0x118 and baker 0x538 are the
     * two KeyMapManager members, read from initConfigs' setLocale sites (this+0x118,
     * this+0x538) and confirmed against handleKeyCombination (this+0x118). */
    {"nls-3.1", 0x588, {
        "fd34a7ccc11acac71ecfca48266ca39b1f6a008c7a9c575bd12986c743740e22",
        "e2d9e62c3291287fde1560806297fce6415d62dbaedcf2365ad2702478ba5408",
        "367863df1b7c3a241006cbca92e0c2748d766a701891d1d7eb9c23ff2d176efb",
        "bb6c8f0599feec8ed07f1618d723febf5de8a087a551db423f94abb37f3f10ad"},
     "a03cfea68969b2db1b1dfb8ffc5abc7652cf6bf759fc903aa912719d591a22b3",0x118,0x538, true,248,120,29,27, 208,0x94,29, 288,0xa5, 224, 328,256, 96,30, 120,27,240,27, 456,53, 296,244,44, 304,256,288,272,244, 376, 376,184,248, 51,29,30, 384,0xf4,0xfc,0x10c,0x15c,48, 0xa4,0xa6,0x161,0xc0,110},
    {"nls-3.1-menuext", 0x588, {
        "2bf9889b13c798bdab92a2107a6789d7383eb990a83580820e8d8e7c93b14b2e",
        "e2d9e62c3291287fde1560806297fce6415d62dbaedcf2365ad2702478ba5408",
        "367863df1b7c3a241006cbca92e0c2748d766a701891d1d7eb9c23ff2d176efb",
        "bb6c8f0599feec8ed07f1618d723febf5de8a087a551db423f94abb37f3f10ad"},
     "a03cfea68969b2db1b1dfb8ffc5abc7652cf6bf759fc903aa912719d591a22b3",0x118,0x538, true,248,120,29,27, 208,0x94,29, 288,0xa5, 224, 328,256, 96,30, 120,27,240,27, 456,53, 296,244,44, 304,256,288,272,244, 376, 376,184,248, 51,29,30, 384,0xf4,0xfc,0x10c,0x15c,48, 0xa4,0xa6,0x161,0xc0,110}
};
}
