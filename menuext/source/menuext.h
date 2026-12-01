#pragma once
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace menuext {
// Extension IDs start well above vendor IDs (3.1 uses 0..35).
constexpr unsigned min_id = 100, max_id = 65535;
// Activity numbers 1000-1999 belong to these system applications only
// (bread-menu's conf_awk carries the same table).
struct Reserved { unsigned id; const char *app_id; };
inline constexpr Reserved reserved_ids[] = {
    {1000, "org.librebraille.DevelopmentTools"},
    {1001, "org.librebraille.PackageManager"},
    {1002, "org.bread.menutest.1002"},
    {1003, "org.bread.menutest.1003"},
    {1004, "org.librebraille.BrailleShell"},
};
constexpr size_t max_extensions = 32, max_extension_length = 16;  // including the dot

struct Entry {
    unsigned id = 0; std::string app_id, name, exec;
    std::vector<std::string> extensions;  // lowercase, dot-prefixed; empty: no file types
    bool override_extensions = false;     // extensions_mode=override
    std::string menu, service;            // bread-menu sync keys; service is also passed at launch
    std::string group;                    // bread-menu sync: the main-menu folder for the row
};
struct Result { size_t maps, inserted, rejected; };

// The pinned executable's label, or nullptr when sha256 is not pinned for process.
const char *pin_label(const std::string &sha256, const char *process);
// id is nullptr when the registry file has no id= (entry.id 0: allocated by bread-menu sync).
bool check_entry(const std::string *id, Entry &entry, std::string &why);
// Parses registry text (key=value lines, blank lines and "#" comments; each key
// at most once; menu only with service) into a fresh entry and checks it.
bool parse_text(const std::string &text, Entry &entry, std::string &why);
// Optional extensions/extensions_mode keys; nullptr means the key is absent.
bool parse_extensions(const std::string *extensions, const std::string *mode, Entry &entry, std::string &why);
// system: the /etc registry, whose entries must have an id= (no allocation table in recovery).
std::vector<Entry> load_registry(const char *dir, bool system = false);
// Baker's exec value: Baker runs it through /bin/sh, so the application learns its number, D-Bus
// name and name, as from bread-menu's launcher.
std::string launch_command(const Entry &entry);
Result inject(const std::vector<Entry> &entries, const char *process, const std::string &exe_sha);
void run(const char *process);

// File-manager integration. Pure logic, independent of firmware types.
struct Claim { unsigned id = 0; bool override_ = false; };
using Claims = std::map<std::string, Claim>;  // extension -> winning registry entry
using ExtSet = std::set<std::string>;
// Resolves claims across entries in registry order: override beats fallback,
// otherwise the first entry wins. Each ignored claim is described in notes.
Claims build_claims(const std::vector<Entry> &entries, std::vector<std::string> &notes);
// Splits a stock "|"-joined list into lowercase items.
ExtSet split_extensions(const std::string &list);
struct FileTypes {
    std::map<std::string, ExtSet> stock;                               // model -> stock extensions
    std::map<std::string, std::map<std::string, unsigned>> remap;     // model -> extension -> id
};
// Adds claimed extensions to the book reader's per-model lists (model -> list).
// fresh_stock is the editor/book reader/notes union seen now; the first one seen
// per model is kept in state so later calls ignore what earlier calls appended.
// Idempotent: never appends an extension twice.
void apply_claims(const Claims &claims, const std::map<std::string, ExtSet> &fresh_stock,
                  std::map<std::string, std::string> &lists, FileTypes &state);
// The activity to launch instead of id for "content=<path>", or id unchanged.
// model is nullptr when the file manager has not asked for the model name.
int launch_target(const FileTypes &state, const std::string *model, int id, const std::string &argument);
}
