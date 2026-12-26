# Clippy
A CLI and GUI clipboard manager written in C and SQlite.

Clippy stores clipboard history, provides a CLI interface, and includes a GTK-based GUI for managing copied items.

## Features
- Clipboard history
- SQLite storage
- Wayland clipboard monitoring
- CLI interface
- GTK4 graphical interface
- Pin/delete clipboard items

---

# Requirements
## Runtime dependencies

- Wayland compositor (wlroots data-control protocol)
- wl-clipboard
- SQLite3
- GTK4 (for GUI)

## Build dependencies

- GCC or Clang
- Make
- pkg-config

---

# Tested Environments

## Operating Systems

| OS | Status |
|----|--------|
| NixOS | ✅ Working |
| Arch Linux | ✅ Working |

## Wayland Compositors

| Window Manager / Desktop | Status |
|--------------------------|--------|
| Sway | ✅ Working |
| Hyprland | ✅ Working |
| GNOME Wayland | ❌ Not supported |
| KDE Plasma Wayland | ⚠️ Untested |

---

# Installation

## NixOS
```bash
git clone git@github.com:JivenTimsina/Clippy.git
cd Clippy
nix-shell
make && make gui
```

## Run this project
### move everything to your path
```bash
mv clippyd clippyctl clippy-gui ~/.local/bin
```
### run the daemon
```bash
clippyd --daemon
```
### run the clipboard watcher
```bash
wl-paste --watch clippyd
```

### run the GUI
```bash
clippy-gui
```
