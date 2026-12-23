# injciv6-linux-gui

Native Linux **Qt6** frontend for `injciv6`, designed for playing the Windows version of **Civilization VI** on Linux via **Steam Play (Proton / Proton-GE)**.

- **100% protocol compatible** with Windows `injciv6` v0.4.0 (`ICV6` v2 wire protocol, `ICV6-...` Crockford Base32 share codes, `injciv6-config.json` hot-reload, and live `ICV6State` telemetry).
- **Zero conflict** with the existing Windows components (`hookdll`, `injector`, `injciv6`, `injciv6-gui`).
- **Built-in i18n**: Auto-detects system locale with live **English / 简体中文** switching in *Tools → Settings & Proton*.

## Prerequisites

### 1. Native Linux Qt6 GUI
- **Fedora:** `sudo dnf install gcc-c++ cmake qt6-qtbase-devel` (optional: `ninja-build`)
- **Ubuntu / Debian:** `sudo apt install g++ cmake qt6-base-dev` (optional: `ninja-build`)
- **Arch Linux:** `sudo pacman -S gcc cmake qt6-base` (optional: `ninja`)

### 2. Windows Hook DLL & Injector (cross-compiled on Linux)
Civ6 under Proton/Proton-GE runs Windows x64 PE binaries and requires `bin/hookdll64.dll` and `bin/injector64.exe`:
- **Fedora:** `sudo dnf install mingw64-gcc-c++`
- **Ubuntu / Debian:** `sudo apt install g++-mingw-w64-x86-64`
- **Arch Linux:** `sudo pacman -S mingw-w64-gcc`

*(Alternatively, copy prebuilt v0.4.0 `hookdll64.dll` and `injector64.exe` into `bin/`; note that live peer/topology telemetry on the **Status** tab requires `hookdll64.dll` built from this tree with the Wine/Proton `injciv6-state.bin` mirror in `src/icv6_ipc.cpp`.)*

## Build & Test

From the repository root:

```bash
# Build native Linux Qt6 GUI -> bin/injciv6-linux-gui
make linux-gui

# Run Linux core unit tests
ctest --test-dir injciv6-linux-gui/build --output-on-failure

# Cross-compile Windows hookdll64.dll & injector64.exe -> bin/
make core
```

## Usage (Steam Proton / Proton-GE)

1. Launch **Civilization VI** via Steam Play (**Proton** or **Proton-GE** — not the outdated Aspyr native Linux port).
2. Run `./bin/injciv6-linux-gui`.
3. Verify **Game** shows `Running (DX12/DX11 · GE-Proton…)` (detected via `/proc`).
4. **Hosting:** Click **Allow** next to *Firewall* (opens UDP `62056` and `62900–62999` via `pkexec` on `firewalld`/`ufw`), share your recommended IPv6 address or `ICV6-...` **Share Code**, and click **Inject / Apply**.
5. **Joining:** Paste the host's IPv6/IPv4/domain/share code (or invite text), click **Test Connection**, then click **Inject / Apply**.
6. In Civilization VI, go to **Multiplayer → Local Network** (not *Internet*) to create or discover rooms over the public Internet.

## How the Linux ↔ Proton Bridge Works

- **Process & DLL detection:** Native `/proc/<pid>/cmdline`, `/proc/<pid>/environ`, and `/proc/<pid>/maps`.
- **Injection / Unloading:** Invokes `injector64.exe` inside the running Civ6 prefix via `SteamLinuxRuntime_sniper/_v2-entry-point` + `proton runinprefix` (with automatic fallback to `protontricks-launch` or `WINELOADER`), preserving `WINE*`/`PROTON_*` (`NTSYNC`/`FSYNC`/`ESYNC`) environment variables.
- **Config hot-reload:** Writes `<game_dir>/injciv6-config.json` atomically; `hookdll64.dll` hot-reloads within 500 ms.
- **Live telemetry:** Under Wine/Proton, `src/icv6_ipc.cpp` mirrors the 10,304-byte `ICV6State` SeqLock struct to `<game_dir>/injciv6-state.bin`, which `injciv6-linux-gui` reads via read-only `mmap`.
