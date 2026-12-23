# injector: injector64.exe (and injector32.exe when an i686 toolchain is available)
vpath %.cpp ../src
cxx = g++
cxxflags = -c -O2 -std=gnu++17 -I ../inc -Wall -Wextra -Werror -D_WIN32_WINNT=0x0601 -DUNICODE -D_UNICODE
cxx32prefix = i686-w64-mingw32-
cxx64prefix = x86_64-w64-mingw32-
objdir = ./obj/
bindir = ../bin/
src = injector.cpp inject.cpp
obj32 = $(patsubst %.cpp, $(objdir)%_32.o, $(src))
obj64 = $(patsubst %.cpp, $(objdir)%_64.o, $(src))
target32 = $(bindir)injector32.exe
target64 = $(bindir)injector64.exe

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
	$(cxx32prefix)$(cxx) -o $@ $^ -static -s

$(target64): $(obj64)
	$(cxx64prefix)$(cxx) -o $@ $^ -static -s

$(objdir)%_32.o: %.cpp ../inc/inject.h ../inc/platform.h
	$(cxx32prefix)$(cxx) $(cxxflags) -o $@ $<

$(objdir)%_64.o: %.cpp ../inc/inject.h ../inc/platform.h
	$(cxx64prefix)$(cxx) $(cxxflags) -o $@ $<

.PHONY: check clean all

check:
ifeq ($(OS),Windows_NT)
	@ if not exist obj md obj
else
	@ mkdir -p obj $(bindir)
endif

clean:
ifeq ($(OS),Windows_NT)
	@ if exist obj del /q obj\*.o
else
	@ rm -f obj/*.o
endif
