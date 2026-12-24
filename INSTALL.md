# Installing NAAb

## Pre-built Binaries (Recommended)

Download the latest release from [GitHub Releases](https://github.com/b-macker/NAAb/releases):

| Platform | File |
|----------|------|
| Linux x86_64 | `naab-linux-x86_64.tar.gz` |
| Linux aarch64 | `naab-linux-aarch64.tar.gz` |
| macOS arm64 | `naab-macos-arm64.tar.gz` |
| Windows x86_64 | `naab-windows-x86_64.zip` |

```bash
# Linux/macOS
tar xzf naab-linux-x86_64.tar.gz
sudo mv naab-lang naab-gov /usr/local/bin/

# Verify
naab-lang --version
```

**Linux:** the programs need glibc 2.38 or later (Ubuntu 24.04, Debian 13, Fedora 39 and later) and four system libraries. Most desktops have them; a minimal server or container image may not:

```bash
sudo apt-get install -y libcurl4 libffi8 libsqlite3-0 libssl3
```

On an older system, build from source.

**macOS:** Apple silicon only, and the programs need Homebrew's OpenSSL: `brew install openssl@3`.

**2.0.3 only:** its Linux and macOS programs also stop at startup unless one exact Python library is installed: Python 3.14's on Linux x86_64 (`libpython3.14.so.1.0`), 3.12's on Linux aarch64, and Homebrew's `python@3.15` on macOS. Later releases need no Python to start.

On Windows, unpack the whole zip into one folder and add that folder to `PATH`: the programs need the DLLs beside them. Each file has a `.sha256` beside it on the release page.

## Build from Source

### Prerequisites

- C++17 compiler (GCC 9+, Clang 10+, or Visual Studio)
- CMake 3.16+
- SQLite3 development libraries
- OpenSSL development libraries
- libcurl development libraries
- Python 3 development libraries and `pybind11` (optional; without pybind11, as
  in the release downloads, each `<<python>>` block runs in a separate `python3`:
  it starts without the variables of the block before it, and a project that
  disables the shell cannot run it. `naab-lang version` says which you have)

### Linux (Ubuntu/Debian)

```bash
sudo apt-get install cmake ninja-build libsqlite3-dev python3-dev \
  libssl-dev libffi-dev libcurl4-openssl-dev pkg-config
python3 -m pip install pybind11   # enables the embedded Python executor

git clone --recursive https://github.com/b-macker/NAAb.git
cd NAAb
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
sudo cp build/naab-lang build/naab-gov /usr/local/bin/
```

### macOS

```bash
brew install cmake ninja openssl@3 sqlite3 pkg-config curl
python3 -m pip install pybind11   # enables the embedded Python executor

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
pkg install cmake ninja clang libsqlite python openssl libcurl pkg-config
pip install pybind11   # enables the embedded Python executor

git clone --recursive https://github.com/b-macker/NAAb.git
cd NAAb
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
cp build/naab-lang build/naab-gov $PREFIX/bin/
```

## Verify Installation

```bash
naab-lang --version    # the version, e.g. "naab-lang 2.0.3"
naab-lang version      # the version, the build, and the languages this machine can run
naab-gov --version
```

Then `naab-lang init` in a project directory writes the `govern.json` a program needs.
