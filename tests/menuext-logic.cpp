// Host checks of bread-menuext's registry and file-type logic; run as
// "menuext-logic GROUP" or "menuext-logic check FILE" (see check_file).
#include <fstream>
#include <iterator>
#include "menuext.h"

#include <cstdio>
#include <cstring>

using namespace menuext;

static int failures;
#define CHECK(condition) do { if (!(condition)) { ++failures; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

static bool parse(const char *extensions, const char *mode, Entry &e, std::string &why) {
    std::string x = extensions ? extensions : "", m = mode ? mode : "";
    return parse_extensions(extensions ? &x : nullptr, mode ? &m : nullptr, e, why);
}
static bool accepts(const char *extensions, const char *mode = nullptr) {
    Entry e; std::string why; return parse(extensions, mode, e, why);
}
static Entry entry(unsigned id, std::vector<std::string> extensions, bool override_ = false) {
    Entry e; e.id = id; e.extensions = extensions; e.override_extensions = override_; return e;
}

static void extensions() {
    Entry e; std::string why;
    CHECK(parse(nullptr, nullptr, e, why) && e.extensions.empty() && !e.override_extensions);
    CHECK(parse(".TXT|.Brf|.tar-gz|.c++|.a_b", nullptr, e, why));
    CHECK((e.extensions == std::vector<std::string>{".txt", ".brf", ".tar-gz", ".c++", ".a_b"}));
    CHECK(accepts(".abcdefghijklmno"));        // 15 characters after the dot
    CHECK(!accepts(".abcdefghijklmnop"));      // 16
    CHECK(!accepts(""));
    CHECK(!accepts("."));
    CHECK(!accepts("txt"));
    CHECK(!accepts(".txt|"));
    CHECK(!accepts("|.txt"));
    CHECK(!accepts(".txt||.brf"));
    CHECK(!accepts(".t xt"));
    CHECK(!accepts(".t.xt"));
    CHECK(!accepts(".t/xt"));
    CHECK(!accepts(".txt\r"));
    CHECK(!accepts(".t\xc3\xa9"));
    CHECK(!accepts(".txt|.TXT"));              // duplicate after lowercasing
    std::string many;
    for (int i = 0; i < 32; ++i) many += (i ? "|.e" : ".e") + std::to_string(i);
    CHECK(accepts(many.c_str()));
    CHECK(!accepts((many + "|.e32").c_str()));
    CHECK(!parse(".txt|bad", nullptr, e, why) && e.extensions.empty() && !why.empty());
}

static void mode() {
    Entry e; std::string why;
    CHECK(parse(".txt", "fallback", e, why) && !e.override_extensions);
    CHECK(parse(".txt", "override", e, why) && e.override_extensions);
    CHECK(parse(".txt", nullptr, e, why) && !e.override_extensions);
    CHECK(!accepts(".txt", "Override"));
    CHECK(!accepts(".txt", ""));
    CHECK(!accepts(".txt", "replace"));
    CHECK(!accepts(nullptr, "fallback"));
    CHECK(!accepts(nullptr, "override"));
}

static void claims() {
    std::vector<std::string> notes;
    Claims c = build_claims({entry(100, {".md", ".txt"}), entry(101, {".md", ".pdf"}),
                             entry(102, {".txt"}, true), entry(103, {".txt", ".pdf"}, true),
                             entry(104, {".pdf"})}, notes);
    CHECK(c.size() == 3);
    CHECK(c[".md"].id == 100 && !c[".md"].override_);     // first fallback wins
    CHECK(c[".txt"].id == 102 && c[".txt"].override_);    // override beats fallback, first override wins
    CHECK(c[".pdf"].id == 103 && c[".pdf"].override_);    // later override beats earlier fallback
    CHECK(notes.size() == 5);
    notes.clear();
    CHECK(build_claims({entry(100, {})}, notes).empty() && notes.empty());
}

static void inject() {
    std::vector<std::string> notes;
    Claims c = build_claims({entry(100, {".md", ".txt"}), entry(101, {".pdf"}, true), entry(102, {".epub"})}, notes);
    std::map<std::string, ExtSet> stock = {
        {"_NLSBR20", {".txt", ".pdf", ".brf"}},
        {"_HWBT20", {".txt", ".doc", ".epub"}},
    };
    std::map<std::string, std::string> lists = {{"_NLSBR20", ".txt|.PDF|.brf"}, {"_HWBT20", ".txt"}, {"_EMPTY", ""}};
    FileTypes state;
    apply_claims(c, stock, lists, state);
    CHECK(lists["_NLSBR20"] == ".txt|.PDF|.brf|.epub|.md");  // fallback .txt is stock; .pdf already listed
    CHECK(lists["_HWBT20"] == ".txt|.md|.pdf");                // .epub is stock on this model
    CHECK(lists["_EMPTY"] == ".epub|.md|.pdf|.txt");     // no stock list for this model
    CHECK((state.remap["_NLSBR20"] == std::map<std::string, unsigned>{{".md", 100}, {".pdf", 101}, {".epub", 102}}));
    CHECK((state.remap["_HWBT20"] == std::map<std::string, unsigned>{{".md", 100}, {".pdf", 101}}));
    CHECK(state.stock["_HWBT20"] == stock["_HWBT20"]);
    CHECK(state.stock["_EMPTY"].empty());
    // Second call: the lists and the stock seen now include what was appended.
    auto before = lists; auto remap = state.remap;
    std::map<std::string, ExtSet> later = stock;
    for (auto &kv : lists) { auto s = split_extensions(kv.second); later[kv.first].insert(s.begin(), s.end()); }
    apply_claims(c, later, lists, state);
    CHECK(lists == before);
    CHECK(state.remap == remap);
    // A fresh copy of the stock lists in a later call is extended identically.
    std::map<std::string, std::string> fresh = {{"_NLSBR20", ".txt|.PDF|.brf"}};
    apply_claims(c, stock, fresh, state);
    CHECK(fresh["_NLSBR20"] == before["_NLSBR20"]);
    CHECK((split_extensions(".TXT||.brf|") == ExtSet{".txt", ".brf"}));
    // A model only the editor lists (no book reader entry) still records its stock
    // set, so with no recorded model its stock .doc vetoes the fallback.
    std::vector<std::string> doc_notes;
    Claims doc = build_claims({entry(100, {".doc"})}, doc_notes);
    FileTypes editor_only;
    std::map<std::string, std::string> book = {{"_HWBT20", ".txt"}};
    apply_claims(doc, {{"_HWBT20", {".txt"}}, {"_X", {".doc"}}}, book, editor_only);
    CHECK(editor_only.stock.count("_X") && editor_only.stock["_X"].count(".doc"));
    CHECK(!editor_only.remap.count("_X"));
    CHECK(launch_target(editor_only, nullptr, 1, "content=/m/a.doc") == 1);
    const std::string hw = "_HWBT20";
    CHECK(launch_target(editor_only, &hw, 3, "content=/m/a.doc") == 100);
}

static void launch() {
    FileTypes s;
    s.remap["_NLSBR20"] = {{".md", 100}, {".pdf", 101}, {".rtf", 103}};
    s.remap["_HWBT20"] = {{".md", 100}, {".pdf", 102}};
    const std::string nls = "_NLSBR20", hw = "_HWBT20", other = "_APHBT20";
    CHECK(launch_target(s, &nls, 3, "content=\"/media/a/notes.MD\"") == 100);
    CHECK(launch_target(s, &nls, 3, "content=/media/a/notes.md") == 100);
    CHECK(launch_target(s, &nls, 1, "content=/media/a/notes.md") == 100);
    CHECK(launch_target(s, &nls, 29, "content=/media/a/notes.md") == 100);
    CHECK(launch_target(s, &nls, 3, "/media/a/notes.md") == 100);
    CHECK(launch_target(s, &nls, 4, "content=/media/a/notes.md") == 4);
    CHECK(launch_target(s, &nls, 0, "content=/media/a/notes.md") == 0);
    CHECK(launch_target(s, &nls, 3, "content=/media/a/book.txt") == 3);
    CHECK(launch_target(s, &nls, 3, "content=/media/a/README") == 3);
    CHECK(launch_target(s, &nls, 3, "content=/media/a.md/README") == 3);
    CHECK(launch_target(s, &nls, 3, "content=\"/media/a/notes.md") == 100); // unbalanced quotes
    CHECK(launch_target(s, &nls, 3, "content=/media/a/notes.md\"") == 100);
    CHECK(launch_target(s, &nls, 3, "content=/media/a/doc.pdf") == 101);
    CHECK(launch_target(s, &hw, 3, "content=/media/a/doc.pdf") == 102);
    CHECK(launch_target(s, &hw, 3, "content=/media/a/doc.rtf") == 3);
    CHECK(launch_target(s, &other, 3, "content=/media/a/notes.md") == 3);   // model without claims
    CHECK(launch_target(s, nullptr, 3, "content=/media/a/notes.md") == 100); // consistent
    CHECK(launch_target(s, nullptr, 3, "content=/media/a/doc.rtf") == 103);  // only one model maps it
    CHECK(launch_target(s, nullptr, 3, "content=/media/a/doc.pdf") == 3);    // inconsistent
    CHECK(launch_target(s, nullptr, 3, "content=/media/a/book.txt") == 3);
    CHECK(launch_target(FileTypes{}, &nls, 3, "content=/media/a/notes.md") == 3);
    // Unknown model: a model where the stock application opens the extension
    // unclaimed vetoes a fallback mapped on another model; an override does not.
    FileTypes t = s;
    t.stock["_HWBT20"] = {".rtf", ".md"};
    t.stock["_NLSBR20"] = {".txt"};
    CHECK(launch_target(t, nullptr, 3, "content=/media/a/doc.rtf") == 3);
    CHECK(launch_target(t, nullptr, 3, "content=/media/a/notes.md") == 100);   // remapped on _HWBT20 too
    CHECK(launch_target(t, &nls, 3, "content=/media/a/doc.rtf") == 103);       // recorded model still decides
}

static void pins() {
    const std::string baker = "6ee4576bab78bdb43f897521305c8944ba0937868ebf362005145d3496b4bd6a",
                      filemanager = "2e1ac52c67d789e5f789af281dc1b4da0b18edcd12386856df1c68fb033148f1";
    CHECK(pin_label(baker, "baker") && !strcmp(pin_label(baker, "baker"), "nls-3.1.0 baker"));
    CHECK(!pin_label(baker, "filemanager"));
    CHECK(pin_label(filemanager, "filemanager") && !strcmp(pin_label(filemanager, "filemanager"), "nls-3.1.0 filemanager"));
    CHECK(!pin_label(filemanager, "baker"));
    CHECK(!pin_label(filemanager, "appmenu"));
    CHECK(!pin_label(std::string(64, '0'), "filemanager"));
}

static std::string why_of(const std::string &text) {
    Entry e; std::string why; return parse_text(text, e, why) ? "ok" : why;
}

static void registry() {
    const std::string base = "id=2100\napp_id=org.example.app\nname=app\nexec=/opt/bin/app\n",
                      managed = "id=2100\napp_id=com.example.notes\nname=app\nexec=/opt/bin/app --x\n";
    Entry e; std::string why;
    CHECK(parse_text("# c\n\n" + base + "extensions=.MD\n", e, why) && e.id == 2100 && e.app_id == "org.example.app" &&
          e.name == "app" && e.exec == "/opt/bin/app " && e.extensions == std::vector<std::string>{".md"} && e.menu.empty());
    CHECK(parse_text(managed + "menu=My App (2)\nservice=my_app2", e, why) && e.menu == "My App (2)" && e.service == "my_app2");
    CHECK(why_of(managed + "service=a\nmenu=a\n") == "ok");                                   // any order
    CHECK(why_of(managed + "menu=a\nservice=" + std::string(48, 'a') + "\n") == "ok");
    CHECK(why_of(managed + "menu=" + std::string(64, 'm') + "\nservice=a\n") == "ok");
    CHECK(why_of(managed + "menu=" + std::string(65, 'm') + "\nservice=a\n") == "bad menu");
    CHECK(why_of(managed + "menu=a\n") == "menu without service");
    // A service without a menu gets only its D-Bus policy.
    CHECK(parse_text(managed + "service=my_app2\n", e, why) && e.menu.empty() && e.service == "my_app2");
    CHECK(why_of(managed + "service=\n") == "bad service");
    CHECK(why_of(managed + "service=A\n") == "bad service");
    CHECK(why_of(managed + "service=a\nservice=a\n") == "duplicate key service");
    CHECK(why_of(managed + "menu=\nservice=a\n") == "bad menu");
    CHECK(why_of(managed + "menu=a;b\nservice=a\n") == "bad menu");
    for (const char *bad : {"", "A", "1a", "_a", "a-b", "a.b", "a b", "aB", "a\r"})
        CHECK(why_of(managed + "menu=a\nservice=" + bad + "\n") == "bad service");
    CHECK(why_of(managed + "menu=a\nservice=" + std::string(49, 'a') + "\n") == "bad service");
    for (const char *key : {"id=2100", "app_id=org.example.app", "name=x", "exec=/x", "extensions=.a", "extensions_mode=override"})
        CHECK(why_of(base + "extensions=.b\nextensions_mode=fallback\n" + key + "\n") == "duplicate key " + std::string(key).substr(0, std::string(key).find('=')));
    CHECK(why_of(managed + "menu=a\nservice=a\nmenu=a\n") == "duplicate key menu");
    CHECK(why_of(managed + "menu=a\nservice=a\nservice=a\n") == "duplicate key service");
    CHECK(why_of(base + "bogus=1\n") == "unknown key bogus");
    CHECK(why_of(base + "no equals\n") == "malformed line");
    CHECK(why_of(base + std::string("name=a\0b\n", 9)) == "NUL byte");
    // app_id: 1-96 of letters, digits and ._-, outside com.humanware.; any one may have a menu.
    CHECK(why_of(base + "menu=a\nservice=a\n") == "ok");
    for (const std::string &good : std::initializer_list<std::string>{"org.example.app", "com.example.Notes", "a", "ab", "org.ex-ample.a",
                                                                      "org.bread.menutest.1002", "org.bread.app.2100", "com.humanwarex", std::string(96, 'c')})
        CHECK(why_of("id=2100\napp_id=" + good + "\nname=a\nexec=/a\nmenu=a\nservice=a\n") == "ok");
    for (const std::string &bad : std::initializer_list<std::string>{"", "org.example.a b", "org/example", "org.example;x", "com.humanware.clock",
                                                                     "com.humanware.", std::string(97, 'c')})
        CHECK(why_of("id=2100\napp_id=" + bad + "\nname=a\nexec=/a\n") == "bad app_id");
    // 1000-1999 belong to the system applications in reserved_ids.
    for (auto &r : reserved_ids)
        CHECK(why_of("id=" + std::to_string(r.id) + "\napp_id=" + r.app_id + "\nname=a\nexec=/a\nmenu=a\nservice=a\n") == "ok");
    CHECK(why_of("id=1001\napp_id=com.example.pm\nname=a\nexec=/a\n") == "id 1001 is reserved for org.librebraille.PackageManager");
    CHECK(why_of("id=1500\napp_id=com.example.x\nname=a\nexec=/a\n") == "ids 1000-1999 are reserved for system apps");
    CHECK(why_of("id=1999\napp_id=com.example.x\nname=a\nexec=/a\n") == "ids 1000-1999 are reserved for system apps");
    CHECK(why_of("id=999\napp_id=com.example.x\nname=a\nexec=/a\n") == "ok");
    CHECK(why_of("id=2000\napp_id=com.example.x\nname=a\nexec=/a\n") == "ok");
    // Without id= the number is the one bread-menu sync allocated (0 until looked up).
    CHECK(parse_text("app_id=com.example.notes\nname=a\nexec=/a\nmenu=a\nservice=a\n", e, why) && e.id == 0);
    CHECK(why_of("id=02100\napp_id=com.example.notes\nname=a\nexec=/a\n") == "ok");
    for (const char *id : {"", "99", "65536", "x"})
        CHECK(why_of(std::string("id=") + id + "\napp_id=com.example.notes\nname=a\nexec=/a\n") == "id must be 100..65535");
    // Baker's exec value tells the application its number, D-Bus name (when it has one) and name.
    e.id = 2000; e.service.clear(); e.name = "notes (beta)"; e.exec = "/opt/bin/bread-app-run /opt/lib/notes/notes ";
    CHECK(launch_command(e) == "BREAD_ACTIVITY=2000 BREAD_APP_NAME='notes (beta)' /opt/bin/bread-app-run /opt/lib/notes/notes ");
    e.service = "notes";
    CHECK(launch_command(e) == "BREAD_ACTIVITY=2000 BREAD_SERVICE=com.humanware.app.notes BREAD_APP_NAME='notes (beta)' "
                               "/opt/bin/bread-app-run /opt/lib/notes/notes ");
}

// Parity harness: "menuext-logic check FILE" prints "ok" (exit 0) or
// "reject: WHY" (exit 1) for a registry file's text, as parse_file would
// after its owner and mode checks.
static int check_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); return 2; }
    std::string text; char buf[4097]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    fclose(f);
    Entry e; std::string why;
    if (text.size() > 4096) why = "unreadable or too large";
    else if (parse_text(text, e, why)) { printf("ok\n"); return 0; }
    printf("reject: %s\n", why.c_str());
    return 1;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "check")) return check_file(argv[2]);
    // Fuzzing: one verdict line per file, and the entries the preload would load from DIR.
    if (argc >= 2 && !strcmp(argv[1], "check-all")) { for (int i = 2; i < argc; ++i) check_file(argv[i]); return 0; }
    // Baker's exec value for a registry file with an id=.
    if (argc == 3 && !strcmp(argv[1], "launch")) {
        std::ifstream in(argv[2], std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        Entry e; std::string why;
        if (!parse_text(text, e, why)) { printf("reject: %s\n", why.c_str()); return 1; }
        printf("%s\n", launch_command(e).c_str());
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "load")) {
        for (auto &e : load_registry(argv[2])) printf("%u %s\n", e.id, e.app_id.c_str());
        return 0;
    }
    struct { const char *name; void (*run)(); } groups[] = {
        {"extensions", extensions}, {"mode", mode}, {"claims", claims}, {"inject", inject}, {"launch", launch}, {"pins", pins},
        {"registry", registry},
    };
    int ran = 0;
    for (auto &g : groups) if (argc < 2 || !strcmp(argv[1], g.name)) { g.run(); ++ran; }
    if (!ran) { printf("unknown group\n"); return 2; }
    return failures ? 1 : 0;
}
