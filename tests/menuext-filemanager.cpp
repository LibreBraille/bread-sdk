// Host stand-in for the stock file manager's open-file path.
//   -DSTUB_LIBRARY: libfmstub.so exporting the four firmware symbols bread-menuext
//                   interposes, with their firmware mangled names.
//   otherwise:      the "filemanager" executable: VARIANT PATH... where VARIANT is
//                   "nls" (book reader list only, ID 3, quoted path) or "2.6"
//                   (editor 1, book reader 3, notes 29, unquoted path).
// -DNO_GET_EXTENSIONS (both builds): the library lacks AppConfig::get_extensions
// and the executable reads the lists through lists_for_test() instead.
// FM_MODEL sets the model key; FM_SKIP_MODEL=1 keeps the executable from asking
// for it (the preload then has no recorded model).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

enum ModelType { kModelDefault };

class AppConfig {
public:
    AppConfig() = default;
    explicit AppConfig(const std::string &id) : app_id(id) {}
    virtual ~AppConfig();
    const std::map<std::string, std::string> &get_extensions() const;
    const std::map<std::string, std::string> &lists_for_test() const;
    std::string app_id;
};

class MainMenuAppsConfig {
public:
    static std::map<std::string, AppConfig> getDefaultAppsConfigs();
};

std::string GetModelNameStringInternal(ModelType);

namespace hwcommon {
class DBusActivityMngrProxy {
public:
    int launchWithArgument(const int &id, const std::string &argument, bool, bool);
};
}

#ifdef STUB_LIBRARY
AppConfig::~AppConfig() {}

// Extension lists live outside the AppConfig copies, like the 3.1 handler's
// cached lists: a second call sees what an earlier call appended.
static std::map<std::string, std::map<std::string, std::string>> &store() {
    static std::map<std::string, std::map<std::string, std::string>> lists = {
        {"com.humanware.book_reader", {{"_NLSBR20", ".txt|.brf|.pdf"}, {"_HWBT20", ".txt|.epub"}}},
        {"com.humanware.editor", {{"_HWBT20", ".txt|.doc"}}},
        {"com.humanware.notes", {{"_HWBT20", ".note"}}},
    };
    return lists;
}

const std::map<std::string, std::string> &AppConfig::lists_for_test() const { return store()[app_id]; }
#ifndef NO_GET_EXTENSIONS
const std::map<std::string, std::string> &AppConfig::get_extensions() const { return store()[app_id]; }
#endif

std::map<std::string, AppConfig> MainMenuAppsConfig::getDefaultAppsConfigs() {
    std::map<std::string, AppConfig> out;
    for (const char *id : {"com.humanware.main_menu", "com.humanware.editor", "com.humanware.book_reader",
                           "com.humanware.notes", "com.humanware.wiki"})
        out.emplace(id, AppConfig(id));
    return out;
}

std::string GetModelNameStringInternal(ModelType) {
    const char *model = getenv("FM_MODEL");
    return model ? model : "_NLSBR20";
}

int hwcommon::DBusActivityMngrProxy::launchWithArgument(const int &id, const std::string &argument, bool a, bool b) {
    printf("LAUNCH %d %s %d%d\n", id, argument.c_str(), a, b);
    return 0;
}
#else
static std::string lower(std::string s) {
    for (auto &c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

static bool listed(const std::string &list, const std::string &ext) {
    return ("|" + list + "|").find("|" + ext + "|") != std::string::npos;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    bool nls = !strcmp(argv[1], "nls");
    hwcommon::DBusActivityMngrProxy proxy;
    for (int i = 2; i < argc; ++i) {
        std::string path = argv[i], name = path.substr(path.rfind('/') + 1);
        size_t dot = name.rfind('.');
        std::string ext = dot == std::string::npos ? "" : lower(name.substr(dot));
        auto configs = MainMenuAppsConfig::getDefaultAppsConfigs();
        // AppConfig must sit right after the key, where bread-menuext expects it.
        auto it = configs.begin();
        if (reinterpret_cast<char *>(&it->second) - reinterpret_cast<char *>(it._M_node) !=
            static_cast<long>(sizeof(std::_Rb_tree_node_base) + sizeof(std::string))) return 3;
        const char *skip = getenv("FM_SKIP_MODEL");
        std::string model = skip && !strcmp(skip, "1") ? (getenv("FM_MODEL") ? getenv("FM_MODEL") : "_NLSBR20")
                                                       : GetModelNameStringInternal(kModelDefault);
        struct { const char *app; int id; } order[] = {
            {"com.humanware.editor", 1}, {"com.humanware.book_reader", 3}, {"com.humanware.notes", 29}};
        int launched = -1;
        for (auto &o : order) {
            if (nls && o.id != 3) continue;
            auto c = configs.find(o.app);
            if (c == configs.end()) continue;
#ifdef NO_GET_EXTENSIONS
            auto &lists = c->second.lists_for_test();
#else
            auto &lists = c->second.get_extensions();
#endif
            auto l = lists.find(model);
            if (o.id == 3) printf("LIST %s %s\n", model.c_str(), l == lists.end() ? "-" : l->second.c_str());
            if (!ext.empty() && l != lists.end() && listed(lower(l->second), ext)) { launched = o.id; break; }
        }
        if (launched < 0) { printf("NOAPP %s\n", path.c_str()); continue; }
        proxy.launchWithArgument(launched, nls ? "content=\"" + path + "\"" : "content=" + path, false, true);
    }
    fflush(stdout);
    return 0;
}
#endif
