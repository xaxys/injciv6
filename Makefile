subdir = hookdll injector injciv6 injciv6-gui
coredir = hookdll injector injciv6
cleandir = $(addprefix _clean_, $(subdir))

all: $(subdir)
	@ echo Make done !

# native parts only (no Go toolchain needed)
core: $(coredir)
	@ echo Core make done !

# native Linux Qt6 GUI (builds directly on Linux; zero conflict with Windows targets)
linux-gui:
	@if command -v ninja >/dev/null 2>&1; then \
		cmake -S injciv6-linux-gui -B injciv6-linux-gui/build -G Ninja -DCMAKE_BUILD_TYPE=Release; \
	else \
		cmake -S injciv6-linux-gui -B injciv6-linux-gui/build -DCMAKE_BUILD_TYPE=Release; \
	fi
	cmake --build injciv6-linux-gui/build --parallel
	@ echo Linux GUI build done !

$(subdir):
	$(MAKE) -C $@

# C++ unit + multi-node tests of the overlay engine and the hook DLL
test: core
	$(MAKE) -C tests/core_unit run

$(cleandir):
	$(MAKE) clean -C $(patsubst _clean_%, %, $@)

.PHONY: all core linux-gui test clean $(subdir)

clean: $(cleandir)
ifeq ($(OS),Windows_NT)
	@ if exist bin\*.exe del /q bin\*.exe
	@ if exist bin\*.dll del /q bin\*.dll
else
	rm -f bin/*.exe bin/*.dll bin/injciv6-linux-gui
	rm -rf injciv6-linux-gui/build
endif
	@ echo Clean done !
