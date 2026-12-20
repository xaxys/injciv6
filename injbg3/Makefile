# injbg3: injbg3.exe (inject) and bg3remove.exe (clean unload), 64-bit only (BG3 is x64)
vpath %.cpp ../src
cxx = g++
cxxflags = -c -O2 -std=gnu++17 -I ../inc -Wall -Wextra -Werror -D_WIN32_WINNT=0x0601 -DUNICODE -D_UNICODE
cxx64prefix = x86_64-w64-mingw32-
objdir = ./obj/
bindir = ../bin/
src_inject = injbg3.cpp inject.cpp
src_remove = bg3remove.cpp inject.cpp
obj_inject = $(patsubst %.cpp, $(objdir)%.o, $(src_inject))
obj_remove = $(patsubst %.cpp, $(objdir)%.o, $(src_remove))
target_inject = $(bindir)injbg3.exe
target_remove = $(bindir)bg3remove.exe

all: check $(target_inject) $(target_remove)

$(target_inject): $(obj_inject)
	$(cxx64prefix)$(cxx) -o $@ $^ -static -s -mwindows

$(target_remove): $(obj_remove)
	$(cxx64prefix)$(cxx) -o $@ $^ -static -s -mwindows

$(objdir)%.o: %.cpp injbg3.h ../inc/inject.h
	$(cxx64prefix)$(cxx) $(cxxflags) -o $@ $<

.PHONY: check clean all

check:
	@ if not exist obj md obj

clean:
	@ if exist obj del /q obj\*.o
