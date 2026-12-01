#pragma once
#include <string>
#include <tuple>
#include <vector>
// Pinned 3.1 HWLabel: vptr + vector + trailing word (20 bytes on ARM). Native construction
// accepts vector<sdbus::Struct<string,int,unsigned>>; Struct has tuple layout.
// Keep storage opaque and use its native complete destructor at vptr slot 0.
namespace settings_hwlabel {
inline constexpr const char *constructor="_ZN7HWLabelC1ERKSt6vectorIN5sdbus6StructIJNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEijEEESaIS9_EE";
class Value {
    // Match the validated runtime's padded native-label storage. The object
    // itself is 20 bytes on ARM; no host C++ container layout is imposed here.
    alignas(void*) unsigned char storage_[48]{};
public:
    Value(const std::string &text,void *ctor) {
        std::vector<std::tuple<std::string,int,unsigned>> segments;
        segments.emplace_back(text,0,0u);
        reinterpret_cast<void*(*)(void*,const void*)>(ctor)(storage_,&segments);
    }
    ~Value(){auto table=*reinterpret_cast<void***>(storage_);reinterpret_cast<void(*)(void*)>(table[0])(storage_);}
    Value(const Value&)=delete;Value& operator=(const Value&)=delete;
    void *get(){return storage_;}
};
}
