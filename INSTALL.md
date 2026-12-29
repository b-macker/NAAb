# Installing NAAb

## Pre-built Binaries (Recommended)

Download the latest release from [GitHub Releases](https://github.com/b-macker/NAAb/releases):

| Platform | File |
|----------|------|
| Linux x86_64 | `naab-linux-x86_64.tar.gz` |
| Linux aarch64 | `naab-linux-aarch64.tar.gz` |
| Linux, nothing to install first | `naab-linux-x86_64-portable.tar.gz`, `naab-linux-aarch64-portable.tar.gz` |
| macOS arm64 | `naab-macos-arm64.tar.gz` |
| Windows x86_64 | `naab-windows-x86_64.zip` |
| Windows, nothing to install first | `naab-windows-x86_64-portable.zip` |

```bash
# Linux/macOS
tar xzf naab-linux-x86_64.tar.gz
sudo mv naab-lang naab-gov /usr/local/bin/

# Verify
naab-lang --version
```

`naab-licenses.txt`, in each of these files, holds NAAb's licence and those of the software built into it.

On Linux the programs use a few common libraries. Most desktops have them; a server or a container may not. The downloads need Ubuntu 24.04, Debian 13, or another system at least as new:

<!-- download-packages -->
```bash
sudo apt-get install libcurl4 libffi8 libsqlite3-0 libssl3
```
<!-- end -->

The `portable` files carry those libraries inside, and run on Ubuntu 22.04, Debian 12, Fedora and other systems from 2022 on. Apps you make with one need nothing installed either ([One-file apps](docs/one-file-apps.md)). The libraries inside are as new as the release, so take each NAAb release for their security fixes. A bare container may also lack the list of certificate authorities that every HTTPS address needs: `sudo apt-get install ca-certificates`.

The macOS download needs macOS 15 or newer, and nothing else. If a browser downloaded it, macOS does not open the programs at first, because NAAb has no membership in Apple's developer program: choose **Open Anyway** for each in System Settings, Privacy & Security.

On Windows, unpack the whole zip into one folder and add that folder to `PATH`: the programs need the DLLs beside them, and Microsoft's [Visual C++ Redistributable](https://aka.ms/vs/17/release/vc_redist.x64.exe). The two programs in the `portable` zip need neither, and so do the apps you make with them. Each file has a `.sha256` beside it on the release page.

### Python blocks

`<<python>>` blocks use the Python that `python3` names on your machine, version 3.10 or later. No version is built in, and a program without Python blocks does not need one. `naab-lang version` says what it found:

```
Python blocks: inside NAAb (Python 3.13.18, /usr/lib/x86_64-linux-gnu/libpython3.13.so.1.0)
```

If it says `through python3`, NAAb found no shared library for that Python and starts `python3` for each block. Blocks still return their values, but variables do not last from one block to the next. A project whose `govern.json` says `"mode": "enforce"` may refuse them. With the shell disabled, as `naab-lang init` sets up, it always does. Otherwise it does on Linux and macOS, where the system cannot hold a separate program to all of the project's rules; the message says which rule. To run them inside NAAb, install the library of your Python version:

```bash
sudo apt-get install libpython3.13    # for Python 3.13; Debian and Ubuntu leave it out of python3
```

On Fedora, Homebrew and python.org installs, and in conda, it is already there. Apple's own `python3` cannot be loaded; `brew install python3` gives one that can. On Windows, Python blocks always go through `python3`.

## Build from Source

### Prerequisites

- C++17 compiler (GCC 9+, Clang 10+, or Visual Studio)
- CMake 3.16+
- SQLite3 development libraries
- OpenSSL development libraries
- libcurl development libraries

No Python is needed to build. NAAb looks for the one on your machine when it runs (see [Python blocks](#python-blocks)).

### Linux (Ubuntu/Debian)

```bash
sudo apt-get install cmake ninja-build libsqlite3-dev \
  libssl-dev libffi-dev libcurl4-openssl-dev pkg-config

git clone --recursive https://github.com/b-macker/NAAb.git
cd NAAb
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
sudo cp build/naab-lang build/naab-gov /usr/local/bin/
```

### macOS

```bash
brew install cmake ninja openssl@3 sqlite3 pkg-config curl

git clone --recursive https://github.com/b-macker/NAAb.git
cd NAAb
cmake -B build -DCMAKE_BUILD_TYPE=Release -DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)
cmake --build build -j$(sysctl -n hw.ncpu)
cp build/naab-lang build/naab-gov /usr/local/bin/
```

### Windows

```powershell
# Install vcpkg dependencies
vcpkg install sqlite3 openssl curl --triplet x64-windows

git clone --recursive https://github.com/b-macker/NAAb.git
cd NAAb
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Release
# Add build/ to PATH
```

### Termux (Android)

```bash
pkg install cmake ninja clang libsqlite openssl libcurl pkg-config

git clone --recursive https://github.com/b-macker/NAAb.git
cd NAAb
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
cp build/naab-lang build/naab-gov $PREFIX/bin/
```

## Verify Installation

```bash
naab-lang --version    # the version, e.g. "naab-lang 2.0.4"
naab-lang version      # the version, the build, the languages this machine can run, and its Python
naab-gov --version
```

Then `naab-lang init` in a project directory writes the `govern.json` a program needs.
