# hookdll: builds hookdll64.dll (and hookdll32.dll when an i686 toolchain is available)
vpath %.cpp ../src
cxx = g++
cxxflags = -c -O2 -std=gnu++17 -I ../inc -I ../minhook/include -Wall -Wextra -Werror -D_WIN32_WINNT=0x0601 -DWINVER=0x0601
linkflags = -shared -static -s -l ws2_32 -l iphlpapi -l advapi32
linkflags32 = -L ../minhook/lib -l MinHook32 -Wl,--kill-at
linkflags64 = -L ../minhook/lib -l MinHook64
cxx32prefix = i686-w64-mingw32-
cxx64prefix = x86_64-w64-mingw32-
objdir = ./obj/
bindir = ../bin/
src = hookdll.cpp fkhook.cpp icv6_log.cpp icv6_config.cpp icv6_ipc.cpp overlay_engine.cpp enginepatch.cpp
hdr = $(wildcard ../inc/*.h)
obj32 = $(patsubst %.cpp, $(objdir)%_32.o, $(src))
obj64 = $(patsubst %.cpp, $(objdir)%_64.o, $(src))
target32 = $(bindir)hookdll32.dll
target64 = $(bindir)hookdll64.dll

# 32-bit build only when the cross compiler exists (override with HAVE32=1 / HAVE32=)
ifeq ($(OS),Windows_NT)
HAVE32 ?= $(shell where $(cxx32prefix)$(cxx) 2>NUL)
else
HAVE32 ?= $(shell command -v $(cxx32prefix)$(cxx) 2>/dev/null)
endif
targets = $(target64)
ifneq ($(strip $(HAVE32)),)
targets += $(target32)
endif

all: check $(targets)

$(target32): $(obj32)
	$(cxx32prefix)$(cxx) -o $@ $^ $(linkflags) $(linkflags32)

$(target64): $(obj64)
	$(cxx64prefix)$(cxx) -o $@ $^ $(linkflags) $(linkflags64)

$(objdir)%_32.o: %.cpp $(hdr)
	$(cxx32prefix)$(cxx) $(cxxflags) -o $@ $<

$(objdir)%_64.o: %.cpp $(hdr)
	$(cxx64prefix)$(cxx) $(cxxflags) -o $@ $<

.PHONY: check clean all

check:
ifeq ($(OS),Windows_NT)
	@ if not exist obj md obj
else
	@ mkdir -p obj $(bindir)
endif
ifeq ($(strip $(HAVE32)),)
	@ echo [hookdll] i686-w64-mingw32-g++ not found, building 64-bit only
endif

clean:
ifeq ($(OS),Windows_NT)
	@ if exist obj del /q obj\*.o
else
	@ rm -f obj/*.o
endif
