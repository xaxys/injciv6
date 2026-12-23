# injciv6-linux-gui

Native Linux **Qt6** frontend for `injciv6`, designed for playing the Windows version of **Civilization VI** on Linux via **Steam Play (Proton / Proton-GE)**, **Lutris**, **Heroic**, or **Wine**.

- **100% protocol compatible** with Windows `injciv6` v0.4.0 (`ICV6` v2 wire protocol, `ICV6-...` Crockford Base32 share codes, `injciv6-config.json` hot-reload, and live `ICV6State` telemetry).
- **Zero conflict** with the existing Windows components (`hookdll`, `injector`, `injciv6`, `injciv6-gui`).
- **Built-in i18n**: Auto-detects system locale with live **English / 简体中文** switching in *Tools → Settings & Proton*.
- **Theme-aware**: Follows your desktop light/dark theme and accent color (Wayland & X11).

---

## Prerequisites

You need two sets of tools:
1. **Linux C++ / Qt6 toolchain** — to build the native Linux GUI (`bin/injciv6-linux-gui`).
2. **x86_64 MinGW-w64 cross-compiler (`x86_64-w64-mingw32-g++`)** — to build the Windows PE hook DLL (`bin/hookdll64.dll`) and injector (`bin/injector64.exe`) that run inside Civ6's Proton/Wine prefix.

> **Don't want to install MinGW-w64?** You can skip step 2 and drop prebuilt Windows v0.4.0 `hookdll64.dll` and `injector64.exe` into `bin/`. Everything (injection, config hot-reload, IPv6/overlay, engine patches, probes, logs) works — the only feature requiring `hookdll64.dll` built from this tree is the live peer/topology telemetry on the **Status** tab (via `injciv6-state.bin`).

| Distribution | Linux Qt6 GUI deps | Windows cross-compiler (MinGW-w64) |
|---|---|---|
| **Debian / Ubuntu / Linux Mint / Pop!_OS** | `sudo apt install build-essential cmake qt6-base-dev` *(optional: `ninja-build`)* | `sudo apt install g++-mingw-w64-x86-64` |
| **Fedora / RHEL / Rocky / AlmaLinux** | `sudo dnf install gcc-c++ cmake qt6-qtbase-devel` *(optional: `ninja-build`)* | `sudo dnf install mingw64-gcc-c++` |
| **Arch / Manjaro / EndeavourOS / CachyOS** | `sudo pacman -S base-devel cmake qt6-base` *(optional: `ninja`)* | `sudo pacman -S mingw-w64-gcc` |
| **openSUSE (Tumbleweed / Leap)** | `sudo zypper install gcc-c++ cmake qt6-base-devel` *(optional: `ninja`)* | `sudo zypper install mingw64-cross-gcc-c++` |
| **Void Linux** | `sudo xbps-install base-devel cmake qt6-base-devel` *(optional: `ninja`)* | `sudo xbps-install cross-x86_64-w64-mingw32` |
| **NixOS (`nix-shell`)** | `nix-shell -p gcc cmake ninja qt6.qtbase pkgsCross.mingwW64.buildPackages.gcc` | *(included in the same `nix-shell`)* |

*(Optional: installing `protontricks` adds an extra injection fallback for customized Steam setups.)*

---

## Build & Test

From the repository root:

```bash
# 1. Build the native Linux Qt6 GUI -> bin/injciv6-linux-gui
make linux-gui

# 2. Run Linux core unit tests (share codes, parsing, config, mmap IPC, UDP probe)
ctest --test-dir injciv6-linux-gui/build --output-on-failure

# 3. Cross-compile Windows hookdll64.dll & injector64.exe -> bin/
make core
```

CMake automatically uses `ninja` when available and falls back to standard Unix Makefiles otherwise.

---

## Usage (Steam Proton / Proton-GE / Wine)

1. **Use the Windows version of Civ6 via Proton** (Steam → *Properties → Compatibility → Force the use of a specific Steam Play compatibility tool*, e.g. **Proton-GE** or **Proton**). Aspyr's native Linux port (`Civ6Sub`) cannot load Windows DLLs and is version-mismatched with Windows multiplayer.
2. Launch **Civilization VI** and wait on the **Main Menu**.
3. Run `./bin/injciv6-linux-gui`.
4. Confirm **Game** shows `Running (DX12/DX11 · GE-Proton…)` (detected automatically via `/proc`).
5. **If Hosting:**
   - Open UDP ports **`62056`** and **`62900–62999`** in your Linux firewall (use the built-in **Allow** button for `firewalld`/`ufw`, or see manual rules below).
   - Copy your recommended **IPv6 address** or **`ICV6-...` Share Code** and send it to friends.
   - Click **Inject / Apply (Host Mode)** while still on the **Main Menu**, wait for **DLL** to show `Injected (Host)`, **then** enter **Multiplayer → Local Network → Create Game**.
6. **If Joining (Client):**
   - Paste the host's IPv6/IPv4/domain, `ICV6-...` share code, or full invite message.
   - Click **Test Connection** to verify reachability, then click **Inject / Apply (Client Mode)**.
   - In Civ6, go to **Multiplayer → Local Network** and click **Refresh**.

> **Important:** `injciv6` plays over the **public Internet** by intercepting Civ6's **Local Network** menu (bypassing Steam/2K servers). Both host and clients must use **Multiplayer → Local Network**, not *Multiplayer → Internet*.

---

## Firewall Rules (Manual Reference)

The GUI's **Allow / Revert** button automatically configures **`firewalld`** and **`ufw`** via `pkexec`. If you use a different firewall or prefer manual commands:

- **firewalld (Fedora, openSUSE, RHEL, etc.):**
  ```bash
  sudo firewall-cmd --add-port=62056/udp --add-port=62900-62999/udp
  sudo firewall-cmd --permanent --add-port=62056/udp --add-port=62900-62999/udp
  ```
- **ufw (Ubuntu, Debian, Mint, etc.):**
  ```bash
  sudo ufw allow 62056/udp
  sudo ufw allow 62900:62999/udp
  ```
- **nftables:**
  Allow inbound `udp dport { 62056, 62900-62999 } accept` in your input chain.
- **Router / ISP IPv6 Firewall:**
  If clients get **Timed out** when probing your global IPv6 address even with the Linux firewall open, check your router/modem's inbound IPv6 firewall settings.

---

## Troubleshooting

- **"Host is online, but ports 62056/62900 are not listening":**
  Your network and firewall are **working** — the host just hasn't bound the lobby sockets yet (or injected *after* creating the room). On the host: return to the Civ6 **Main Menu**, click **Inject / Apply**, verify `Injected (Host)`, then create the **Local Network** room. You can confirm sockets on Linux with:
  ```bash
  ss -ulnp | grep -E '62056|6290'
  ```
  You should see both `0.0.0.0` and `[::]` bound on `62056` / `62900`.
- **Flatpak Steam / custom game paths:**
  The GUI automatically scans `~/.local/share/Steam`, `~/.steam/steam`, and `~/.var/app/com.valvesoftware.Steam/.local/share/Steam`. If your library or DLL folder is elsewhere, set it under **Tools → Settings & Proton**.
- **Injection fails or no `injciv6-log.txt`:**
  Make sure Civ6 is running through Proton/Wine (not native Linux) and that `bin/hookdll64.dll` and `bin/injector64.exe` are in the same directory. Check **Tools → Logs** for details.

---

## How the Linux ↔ Proton Bridge Works

- **Process & DLL detection:** Native `/proc/<pid>/cmdline`, `/proc/<pid>/environ`, and `/proc/<pid>/maps`.
- **Injection / Unloading:** Runs `injector64.exe` inside the running Civ6 prefix via `SteamLinuxRuntime_sniper/_v2-entry-point` + `proton runinprefix` (falling back to direct `proton runinprefix`, `protontricks-launch`, `WINELOADER`, or system `wine`), preserving `WINE*`/`PROTON_*` (`NTSYNC`/`FSYNC`/`ESYNC`) variables from the live Civ6 process.
- **Config hot-reload:** Atomically writes `<game_dir>/injciv6-config.json`; `hookdll64.dll` hot-reloads within 500 ms.
- **Live telemetry:** Under Wine/Proton, `src/icv6_ipc.cpp` mirrors the 10,304-byte `ICV6State` SeqLock struct to `<game_dir>/injciv6-state.bin`, which `injciv6-linux-gui` reads via read-only `mmap`.
