#ifndef SHARED_LIBRARY_H_
#define SHARED_LIBRARY_H_

#include <dlfcn.h>

// Null on failure; dlerror() tells why.
inline void *OpenSharedLibrary(const char *path) { return dlopen(path, RTLD_NOW | RTLD_LOCAL); }

template <typename Function>
bool LoadFunction(void *library, const char *name, Function *&function) {
    function = reinterpret_cast<Function *>(dlsym(library, name));
    return function != nullptr;
}

#endif // SHARED_LIBRARY_H_
