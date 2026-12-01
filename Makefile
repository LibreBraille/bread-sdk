# Cross-builds the Bread SDK packages for the reader (ARM hard float, glibc 2.26 or older).
CC = arm-linux-gnueabihf-gcc
CXX = arm-linux-gnueabihf-g++
READELF = arm-linux-gnueabihf-readelf
PYTHON = python3 -I

DIST = dist
OBJ = $(DIST)/obj
SDK = runtime/source
MENUEXT = menuext

ARMFLAGS = -mcpu=cortex-a5 -mfpu=vfpv3-d16 -mfloat-abi=hard -fno-tree-vectorize -D_TIME_BITS=32 -D_FILE_OFFSET_BITS=32
CFLAGS = -std=gnu11 -O2 -Wall -Wextra -Werror
WRAP = -Wl,--wrap=dlopen,--wrap=dlsym,--wrap=dlclose,--wrap=dlerror,--wrap=dladdr,--wrap=dladdr1
DBUSFLAGS = -Ithird_party/dbus-armhf-headers/include -Ithird_party/dbus-armhf-headers/architecture
IMPORTS = -L$(OBJ)/imports

version = $(shell $(PYTHON) -c "import runpy, sys; print(runpy.run_path(sys.argv[1])['VERSION'])" $(1))
RUNTIME_VERSION := $(call version,runtime/package_runtime.py)
MENUEXT_VERSION := $(call version,menuext/package_runtime.py)
RUNTIME_IPK = $(DIST)/bread-app-runtime_$(RUNTIME_VERSION)_armv7-3.2.ipk
MENUEXT_IPK = $(DIST)/bread-menuext_$(MENUEXT_VERSION)_armv7-3.2.ipk

RUNTIME_SOURCES = $(wildcard $(SDK)/*.c $(SDK)/*.cpp $(SDK)/*.h) build/glibc-compat.c
MENUEXT_SOURCES = $(wildcard $(MENUEXT)/source/*) build/glibc-compat.c build/menuext-compat.c
DEVICE_OBJECTS = $(OBJ)/device.o
MENUEXT_PAYLOAD = $(MENUEXT)/package_runtime.py $(wildcard $(MENUEXT)/package/*)

.PHONY: all test clean
.DELETE_ON_ERROR:

all: $(DIST)/libbread-app.so $(DIST)/bread-menuext.so $(DIST)/bread-settings.so $(RUNTIME_IPK) $(MENUEXT_IPK)

$(OBJ)/imports/libdl.so.2: build/target-imports.py
	$(PYTHON) build/target-imports.py $(OBJ)/imports

$(OBJ)/%.o: $(SDK)/%.c $(wildcard $(SDK)/*.h)
	@mkdir -p $(OBJ)
	$(CC) $(CFLAGS) $(ARMFLAGS) -fPIC -I$(SDK) $(DBUSFLAGS) -c $< -o $@

$(OBJ)/glibc-compat.o: build/glibc-compat.c
	@mkdir -p $(OBJ)
	$(CC) $(CFLAGS) $(ARMFLAGS) -fPIC -DBREAD_RUNTIME_SHARED -c $< -o $@

$(OBJ)/menuext-compat.o: build/menuext-compat.c
	@mkdir -p $(OBJ)
	$(CC) $(CFLAGS) $(ARMFLAGS) -fPIC -c $< -o $@

$(DIST)/libbread-app.so: $(RUNTIME_SOURCES) $(OBJ)/app.o $(OBJ)/view.o $(OBJ)/translation.o $(OBJ)/picker.o $(DEVICE_OBJECTS) $(OBJ)/glibc-compat.o $(OBJ)/imports/libdl.so.2 build/check-target-abi.py build/elf_info.py
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Werror -fPIC -fno-rtti -pthread $(ARMFLAGS) \
	    -shared $(SDK)/native_runtime.cpp $(SDK)/native_keys.cpp \
	    $(OBJ)/app.o $(OBJ)/view.o $(OBJ)/translation.o $(OBJ)/picker.o $(DEVICE_OBJECTS) \
	    $(OBJ)/glibc-compat.o $(WRAP) \
	    -Wl,-soname,libbread-app.so -Wl,--enable-new-dtags,-rpath,/opt/lib/bread-app-runtime \
	    $(IMPORTS) -Wl,--no-as-needed -l:libdl.so.2 -l:libpthread.so.0 -Wl,--as-needed -o $@
	$(PYTHON) build/check-target-abi.py --policy library $@ >$(OBJ)/libbread-app.abi.json

$(DIST)/bread-menuext.so: $(MENUEXT_SOURCES) $(OBJ)/glibc-compat.o $(OBJ)/menuext-compat.o $(OBJ)/imports/libdl.so.2 build/check-target-abi.py build/elf_info.py $(MENUEXT)/tests/check_versions.py
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Werror -fPIC -fvisibility=hidden $(ARMFLAGS) \
	    -I$(MENUEXT)/source -shared $(MENUEXT)/source/menuext.cpp \
	    $(OBJ)/glibc-compat.o $(OBJ)/menuext-compat.o $(WRAP) \
	    -Wl,--wrap=pthread_create,--wrap=pthread_attr_setstacksize \
	    -Wl,-soname,bread-menuext.so -Wl,-z,now \
	    $(IMPORTS) -Wl,--no-as-needed -l:libdl.so.2 -l:libpthread.so.0 -Wl,--as-needed -o $@
	$(PYTHON) build/check-target-abi.py --policy providers $@ >$(OBJ)/bread-menuext.abi.json
	$(READELF) -h -A -d --version-info $@ >$(OBJ)/menuext.elf.txt
	$(PYTHON) $(MENUEXT)/tests/check_versions.py $(OBJ)/menuext.elf.txt

# The Settings host: preloaded only into a pinned SystemSettings.
$(DIST)/bread-settings.so: $(MENUEXT_SOURCES) $(OBJ)/glibc-compat.o $(OBJ)/imports/libdl.so.2 build/check-target-abi.py build/elf_info.py $(MENUEXT)/tests/check_versions.py
	$(CXX) -std=c++17 -O2 -Wall -Wextra -Werror -fPIC -fvisibility=hidden $(ARMFLAGS) \
	    -I$(MENUEXT)/source -shared $(MENUEXT)/source/settings.cpp \
	    $(OBJ)/glibc-compat.o $(WRAP) \
	    -Wl,-soname,bread-settings.so -Wl,-z,now \
	    $(IMPORTS) -Wl,--no-as-needed -l:libdl.so.2 -l:libpthread.so.0 -Wl,--as-needed -o $@
	$(PYTHON) build/check-target-abi.py --policy providers $@ >$(OBJ)/bread-settings.abi.json
	$(READELF) -h -A -d --version-info $@ >$(OBJ)/settings.elf.txt
	$(PYTHON) $(MENUEXT)/tests/check_versions.py $(OBJ)/settings.elf.txt

$(RUNTIME_IPK): $(DIST)/libbread-app.so runtime/package_runtime.py $(SDK)/bread-app-run
	$(PYTHON) runtime/package_runtime.py --library $< --output $@

$(MENUEXT_IPK): $(DIST)/bread-menuext.so $(DIST)/bread-settings.so $(MENUEXT_PAYLOAD)
	$(PYTHON) $(MENUEXT)/package_runtime.py --library $< --settings $(DIST)/bread-settings.so --output $@

test: all
	$(PYTHON) -m unittest discover -s tests -p 'test_*.py'

clean:
	rm -rf $(DIST)
