subdir = hookdll injector injciv6 injciv6-gui
coredir = hookdll injector injciv6
cleandir = $(addprefix _clean_, $(subdir))

all: $(subdir)
	@ echo Make done !

# native parts only (no Go toolchain needed)
core: $(coredir)
	@ echo Core make done !

$(subdir):
	$(MAKE) -C $@

# C++ unit + multi-node tests of the overlay engine and the hook DLL
test: core
	$(MAKE) -C tests/core_unit run

$(cleandir):
	$(MAKE) clean -C $(patsubst _clean_%, %, $@)

.PHONY: all core test clean $(subdir)

clean: $(cleandir)
ifeq ($(OS),Windows_NT)
	@ if exist bin\*.exe del /q bin\*.exe
	@ if exist bin\*.dll del /q bin\*.dll
else
	@ rm -f bin/*.exe bin/*.dll
endif
	@ echo Clean done !
