#pragma once
#include <cstddef>
#include <string>
#include <vector>

namespace menuext {
// Extension IDs start well above vendor IDs (3.1 uses 0..35).
constexpr unsigned min_id = 100, max_id = 65535;

struct Entry { unsigned id = 0; std::string app_id, name, exec; };
struct Result { size_t maps, inserted, rejected; };

bool check_entry(const std::string &id, Entry &entry, std::string &why);
std::vector<Entry> load_registry(const char *dir);
Result inject(const std::vector<Entry> &entries, const char *process, const std::string &exe_sha);
void run(const char *process);
}
