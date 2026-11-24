// Host stand-in for appmenu's menu parsing.
//   -DSTUB_LIBRARY: libappmenustub.so with AppMenuConfig::parse, parse_product and
//                   parse_apps under their firmware names. Each prints whether
//                   bread-menuext had injected (its status file exists) and returns
//                   a fixed result; parse() calls the other two, as appmenu's does.
//   otherwise:      the "appmenu" executable, which calls all three and prints the results.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

class AppMenuConfig {
public:
    bool parse();
    bool parse_product();
    bool parse_apps();
};

#ifdef STUB_LIBRARY
static int injected() {
    const char *dir = getenv("BREAD_MENUEXT_STATUS_DIR");
    return dir && access((std::string(dir) + "/bread-menuext.appmenu.status").c_str(), F_OK) == 0;
}
bool AppMenuConfig::parse_product() { printf("REAL parse_product %d\n", injected()); return false; }
bool AppMenuConfig::parse_apps() { printf("REAL parse_apps %d\n", injected()); return true; }
bool AppMenuConfig::parse() {
    printf("REAL parse %d\n", injected());
    bool product = parse_product(), apps = parse_apps();
    return !product && apps;
}
#else
int main() {
    AppMenuConfig config;
    printf("RESULT parse %d\n", config.parse());
    printf("RESULT parse_product %d\n", config.parse_product());
    printf("RESULT parse_apps %d\n", config.parse_apps());
    fflush(stdout);
    return 0;
}
#endif
