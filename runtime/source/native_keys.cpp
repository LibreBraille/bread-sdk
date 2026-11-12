#include "native_keys.h"
#include "sha256.h"
#include "native_profiles.h"
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <string>
#include <unistd.h>

namespace {
using bread_native::Profile;
using bread_native::profiles;
const Profile *identify(const char *base,const char *bread,const char *input) {
    for(const auto &p:profiles)
        if(fingerprint(base,p.hash[0]) && fingerprint(bread,p.hash[1]) && fingerprint(input,p.input)) return &p;
    return nullptr;
}

using Destroy=void(*)(void*);
thread_local Destroy active_destroy=nullptr;
/* Native deleting destructor proves sizeof(event)==24. An explicitly
 * nontrivial copy/dtor is essential: ARM passes this by invisible reference,
 * not six integer registers. Preserve the native vptr and all five words.
 * InputHandler D1 is called on our temporary, never on the caller's event. */
struct Combination {
    std::uint32_t words[6];
    explicit Combination(const void *event) { std::memcpy(words,event,sizeof words); }
    Combination(const Combination &event) { std::memcpy(words,event.words,sizeof words); }
    ~Combination() { active_destroy(this); }
};
static_assert(sizeof(Combination)==24,"native KeyCombinationEvent ABI");
using GetCommand=std::string(*)(void*,std::string,Combination);
struct Binding { const Profile *profile=nullptr; GetCommand get=nullptr; Destroy destroy=nullptr; };
struct DestroyScope {
    Destroy old;
    explicit DestroyScope(Destroy value):old(active_destroy) { active_destroy=value; }
    ~DestroyScope() { active_destroy=old; }
};
constexpr const char *get_name="_ZN13KeyMapManager10getCommandENSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE19KeyCombinationEvent";
/* 3.1 takes the KeyCombinationEvent by const reference instead of by value. On
 * ARM both pass a pointer to the 24-byte event, so the call ABI is identical;
 * only the mangled name differs. getCommand lives in a UI library pulled in
 * transitively, so RTLD_DEFAULT resolves whichever variant this firmware ships. */
constexpr const char *get_name_cref="_ZN13KeyMapManager10getCommandENSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERK19KeyCombinationEvent";
constexpr const char *destroy_name="_ZN19KeyCombinationEventD1Ev";
Binding discover() {
    /* Production has no environment switch or caller-supplied profile. */
    if(sizeof(void*)!=4 || sizeof(std::string)!=24) return {};
#if !defined(__arm__) || !defined(__ARM_PCS_VFP)
    return {};
#endif
    void *base=dlsym(RTLD_DEFAULT,"_ZN7BaseApp19getCurrentContainerEv");
    void *bread=dlsym(RTLD_DEFAULT,"_ZNK15PlatformBaseApp10getSysLangB5cxx11Ev");
    void *get=dlsym(RTLD_DEFAULT,get_name); if(!get) get=dlsym(RTLD_DEFAULT,get_name_cref);
    void *destroy=dlsym(RTLD_DEFAULT,destroy_name);
    Dl_info bi{},pi{},gi{},di{};
    if(!base || !bread || !get || !destroy || !dladdr(base,&bi) || !dladdr(bread,&pi) ||
       !dladdr(get,&gi) || !dladdr(destroy,&di) || gi.dli_fbase!=di.dli_fbase) return {};
    const auto *profile=identify(bi.dli_fname,pi.dli_fname,gi.dli_fname);
    if(!profile) return {};
    return {profile,reinterpret_cast<GetCommand>(get),reinterpret_cast<Destroy>(destroy)};
}
#ifdef BREAD_NATIVE_KEYS_TESTING
thread_local bool test_override=false;
thread_local Binding test_binding;
#endif
Binding binding() {
#ifdef BREAD_NATIVE_KEYS_TESTING
    if(test_override) return test_binding;
#endif
    /* Native DSOs must already be loaded when the first real key arrives. */
    static const Binding native=discover();
    return native;
}
}

extern "C" int bread_native_command(void *app,const void *event,const char *context,char *out,size_t cap) {
    if(out && cap) *out=0;
    if(!app || !event || !context || !*context || !out || !cap) return -1;
    try {
        const auto native=binding();
        if(!native.profile || !native.get || !native.destroy) return -1;
        const bool baker=std::strcmp(context,"Baker")==0 || std::strcmp(context,"baker")==0;
        auto manager=static_cast<unsigned char*>(app)+(baker ? native.profile->baker : native.profile->ui);
        DestroyScope scope(native.destroy);
        /* The typed return supplies the hidden std::string result pointer;
         * the by-value context uses the matching native C++11 string ABI. */
        const std::string command=native.get(manager,baker ? "baker" : context,Combination(event));
        if(command.empty() || command=="N/A") return 0;
        if(command.size()>=cap || command.find('\0')!=std::string::npos) return -1;
        std::memcpy(out,command.c_str(),command.size()+1);
        return 1;
    } catch(...) { return -1; }
}
#ifdef BREAD_NATIVE_KEYS_TESTING
extern "C" int bread_native_keys_test_bind(const char *base,const char *bread,const char *input,void *get,void *destroy) {
    test_override=true;test_binding={};
    try {
        const auto *profile=identify(base,bread,input);
        if(!profile || !get || !destroy) return -1;
        test_binding={profile,reinterpret_cast<GetCommand>(get),reinterpret_cast<Destroy>(destroy)};
        return 1;
    } catch(...) { return -1; }
}
extern "C" void bread_native_keys_test_reset(void) { test_override=false;test_binding={}; }
#endif
