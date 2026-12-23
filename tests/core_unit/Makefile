# Core unit tests + deterministic multi-node overlay simulation + real DLL multi-process test
vpath %.cpp ../../src
cxx = x86_64-w64-mingw32-g++
cc = x86_64-w64-mingw32-gcc
cxxflags = -O2 -std=gnu++17 -I ../../inc -I ../../minhook/include -Wall -Wextra -Werror -D_WIN32_WINNT=0x0601
libs = -static -L ../../minhook/lib -l MinHook64 -l ws2_32 -l iphlpapi -l advapi32
objdir = ./obj/
core_src = overlay_engine.cpp icv6_config.cpp icv6_log.cpp enginepatch.cpp
core_obj = $(patsubst %.cpp, $(objdir)%.o, $(core_src))

all: check test_core.exe dll_node.exe cgo_c_check

$(objdir)%.o: %.cpp $(wildcard ../../inc/*.h)
	$(cxx) -c $(cxxflags) -o $@ $<

test_core.exe: test_core.cpp $(core_obj) $(wildcard ../../inc/*.h)
	$(cxx) $(cxxflags) -o $@ test_core.cpp $(core_obj) $(libs)

dll_node.exe: dll_node.cpp ../../inc/injciv6_ipc.h ../../inc/overlay_proto.h
	$(cxx) $(cxxflags) -o $@ dll_node.cpp $(libs)

# inject.cpp is compiled as C by the Go GUI (cgo): make sure it stays valid C99
cgo_c_check:
	$(cc) -x c -std=c99 -Wall -Wextra -Werror -I ../../inc -c ../../src/inject.cpp -o $(objdir)inject_c.o

run: all
	test_core.exe
	dll_node.exe driver

.PHONY: all check run cgo_c_check

check:
	@ if not exist obj md obj
