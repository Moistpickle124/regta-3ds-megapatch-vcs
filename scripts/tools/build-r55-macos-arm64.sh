#!/bin/bash
# Build devkitARM release 55 (GCC 10.2.0, binutils 2.34, newlib 3.3.0) natively
# on an Apple Silicon Mac, for building the games without CI.
#
#   scripts/tools/build-r55-macos-arm64.sh [WORKDIR]     (default ~/devkitpro-r55)
#
# Follows devkitPro buildscripts ef789ed (the r55 commit, dkarm-eabi): the
# same patches and configure options, then devkitarm-rules v1.2.0 and
# devkitarm-crtls v1.0.0. Host-only differences, none of which change the
# ARM code the compiler generates:
#   - GMP/MPFR/MPC built in-tree (newer releases that support arm64 macOS);
#   - binutils uses the system zlib (its bundled copy breaks on the macOS SDK);
#   - documentation is skipped (MAKEINFO=true);
#   - a few diagnostics are relaxed so Apple clang accepts the 2020 sources;
#   - r55_macos_hostfix.py: libc++/safe-ctype include order, and generic host
#     hooks for arm64 Darwin.
# Needs: Xcode Command Line Tools, git, curl, python3, and an installed
# devkitPro for its host tools (3dsxtool, smdhtool, picasso, bin2s), which do
# not depend on the compiler version (default /opt/devkitpro/tools, or set
# DKP_TOOLS). Downloads about 120 MB; the build takes about 30 minutes and
# 5 GB. Each step leaves a stamp, so a rerun resumes where it stopped.
#
# Afterwards:
#   export DEVKITPRO=WORKDIR DEVKITARM=WORKDIR/devkitARM
#   export PATH="$DEVKITARM/bin:$DEVKITPRO/tools/bin:$PATH"
#   ./scripts/build.sh revcs
set -e
[ "$(uname -s)/$(uname -m)" = "Darwin/arm64" ] || { echo "this script is for Apple Silicon macOS"; exit 1; }
HERE="$(cd "$(dirname "$0")" && pwd)"
T="${1:-$HOME/devkitpro-r55}"
case "$T" in *" "*) echo "the work directory must not contain spaces"; exit 1;; esac
DKP_TOOLS="${DKP_TOOLS:-/opt/devkitpro/tools}"
[ -x "$DKP_TOOLS/bin/3dsxtool" ] || { echo "no devkitPro host tools in $DKP_TOOLS (set DKP_TOOLS)"; exit 1; }
mkdir -p "$T"; T="$(cd "$T" && pwd)"
A="$T/archives"; S="$T/src"; B="$T/build"
PREFIX="$T/devkitARM"
TARGET=arm-none-eabi
JOBS=${JOBS:-$(sysctl -n hw.ncpu)}
BUILD_TRIPLE=aarch64-apple-darwin$(uname -r | cut -d. -f1)
mkdir -p "$A" "$S" "$B" "$PREFIX"

export CC=clang CXX=clang++
RELAX="-Wno-error=implicit-function-declaration -Wno-error=implicit-int \
-Wno-error=int-conversion -Wno-error=incompatible-function-pointer-types \
-Wno-error=incompatible-pointer-types -Wno-error=deprecated-non-prototype -Wno-error"
export CFLAGS="-O2 $RELAX"
export CXXFLAGS="-O2 -std=gnu++14 -Wno-register $RELAX"
export MAKEINFO=true
export PATH="$PREFIX/bin:$PATH"
MAKE="make MAKEINFO=true"

stamp() { [ -f "$B/.$1" ]; }
done_() { touch "$B/.$1"; }

# ---- sources ----
if ! stamp download; then
	cd "$A"
	while read -r sum url; do
		f="${url##*/}"
		[ -f "$f" ] || curl -fL --retry 3 -o "$f" "$url"
		echo "$sum  $f" | shasum -a 256 -c -
	done <<'EOF'
b8dd4368bb9c7f0b98188317ee0254dd8cc99d1e3a18d0ff146c855fe16c1d8c https://ftp.gnu.org/gnu/gcc/gcc-10.2.0/gcc-10.2.0.tar.xz
f00b0e8803dc9bab1e2165bd568528135be734df3fabf8d0161828cd56028952 https://ftp.gnu.org/gnu/binutils/binutils-2.34.tar.xz
58dd9e3eaedf519360d92d84205c3deef0b3fc286685d1c562e245914ef72c66 https://sourceware.org/pub/newlib/newlib-3.3.0.tar.gz
a3c2b80201b89e68616f4ad30bc66aee4927c3ce50e33929ca819d5c43538898 https://ftp.gnu.org/gnu/gmp/gmp-6.3.0.tar.xz
277807353a6726978996945af13e52829e3abd7a9a5b7fb2793894e18f1fcbb2 https://ftp.gnu.org/gnu/mpfr/mpfr-4.2.1.tar.xz
ab642492f5cf882b74aa0cb730cd410a81edcdbec895183ce930e706c1c759b8 https://ftp.gnu.org/gnu/mpc/mpc-1.3.1.tar.gz
EOF
	cd "$S"
	[ -d buildscripts ] || git clone -q https://github.com/devkitPro/buildscripts.git
	git -C buildscripts checkout -q ef789eddb72421c1b3774767c02ee519cb38fc9e
	done_ download
fi

cd "$S"
if ! stamp extract; then
	for f in gcc-10.2.0.tar.xz binutils-2.34.tar.xz newlib-3.3.0.tar.gz gmp-6.3.0.tar.xz mpfr-4.2.1.tar.xz mpc-1.3.1.tar.gz; do
		echo "extract $f"; tar xf "$A/$f"
	done
	patch -d gcc-10.2.0 -p1 < "$S/buildscripts/dkarm-eabi/patches/gcc-10.2.0.patch"
	patch -d newlib-3.3.0 -p1 < "$S/buildscripts/dkarm-eabi/patches/newlib-3.3.0.patch"
	ln -sfn ../gmp-6.3.0 gcc-10.2.0/gmp
	ln -sfn ../mpfr-4.2.1 gcc-10.2.0/mpfr
	ln -sfn ../mpc-1.3.1 gcc-10.2.0/mpc
	done_ extract
fi

if ! stamp hostfix; then
	python3 -I "$HERE/r55_macos_hostfix.py" "$S/gcc-10.2.0"
	done_ hostfix
fi

# ---- binutils ----
mkdir -p "$B/binutils"; cd "$B/binutils"
if ! stamp binutils; then
	"$S/binutils-2.34/configure" --build=$BUILD_TRIPLE --host=$BUILD_TRIPLE \
		--prefix="$PREFIX" --target=$TARGET --disable-nls --disable-werror \
		--enable-lto --enable-plugins --enable-poison-system-directories --with-system-zlib
	$MAKE -j$JOBS
	$MAKE install
	done_ binutils
fi

# ---- gcc, C compiler only ----
mkdir -p "$B/gcc"; cd "$B/gcc"
GCC_OPTS="--enable-languages=c,c++,objc,lto \
	--with-gnu-as --with-gnu-ld --with-gcc --with-march=armv4t \
	--enable-cxx-flags=-ffunction-sections --disable-libstdcxx-verbose \
	--enable-poison-system-directories --enable-interwork --enable-multilib \
	--enable-threads --disable-win32-registry --disable-nls --disable-debug \
	--disable-libmudflap --disable-libssp --disable-libgomp \
	--disable-libstdcxx-pch --enable-libstdcxx-time=yes \
	--enable-libstdcxx-filesystem-ts --target=$TARGET --with-newlib \
	--with-headers=$S/newlib-3.3.0/newlib/libc/include --prefix=$PREFIX \
	--enable-lto --with-system-zlib --disable-tm-clone-registry \
	--disable-__cxa_atexit --without-isl \
	--with-bugurl=http://wiki.devkitpro.org/index.php/Bug_Reports"
if ! stamp gcc1; then
	CFLAGS_FOR_TARGET="-O2 -ffunction-sections -fdata-sections" \
	CXXFLAGS_FOR_TARGET="-O2 -ffunction-sections -fdata-sections" \
	LDFLAGS_FOR_TARGET="" \
	"$S/gcc-10.2.0/configure" --build=$BUILD_TRIPLE --host=$BUILD_TRIPLE \
		$GCC_OPTS "--with-pkgversion=devkitARM release 55"
	$MAKE -j$JOBS all-gcc
	$MAKE install-gcc
	done_ gcc1
fi

# ---- newlib (built by the new cross compiler) ----
mkdir -p "$B/newlib"; cd "$B/newlib"
if ! stamp newlib; then
	( unset CC CXX CFLAGS CXXFLAGS
	  CFLAGS_FOR_TARGET="-O2 -ffunction-sections -fdata-sections" \
	  "$S/newlib-3.3.0/configure" --disable-newlib-supplied-syscalls \
		--enable-newlib-mb --disable-newlib-wide-orient \
		--target=$TARGET --prefix="$PREFIX"
	  $MAKE -j$JOBS
	  $MAKE install -j1 )
	done_ newlib
fi

# ---- gcc, everything (libgcc, libstdc++) ----
cd "$B/gcc"
if ! stamp gcc2; then
	$MAKE -j$JOBS all
	$MAKE install
	rm -rf "$PREFIX/$TARGET/sys-include"
	done_ gcc2
fi

# ---- devkitARM rules and startup objects ----
export DEVKITPRO="$T" DEVKITARM="$PREFIX"
cd "$S"
if ! stamp rules; then
	rm -rf devkitarm-rules devkitarm-crtls rules-stage crtls-stage
	git clone -q --branch v1.2.0 --depth 1 https://github.com/devkitPro/devkitarm-rules.git
	$MAKE -C devkitarm-rules install DESTDIR="$S/rules-stage"
	cp -a "$S/rules-stage/opt/devkitpro/devkitARM/." "$PREFIX/"
	git clone -q --branch v1.0.0 --depth 1 https://github.com/devkitPro/devkitarm-crtls.git
	# Its Makefile leaves DEPSDIR empty, which writes dependency files to /.
	$MAKE -C devkitarm-crtls -j$JOBS DEPSDIR="$S/devkitarm-crtls"
	$MAKE -C devkitarm-crtls DEPSDIR="$S/devkitarm-crtls" install DESTDIR="$S/crtls-stage"
	cp -a "$S/crtls-stage/opt/devkitpro/devkitARM/." "$PREFIX/"
	done_ rules
fi

ln -sfn "$DKP_TOOLS" "$T/tools"

"$PREFIX/bin/arm-none-eabi-gcc" --version | head -1
test "$("$PREFIX/bin/arm-none-eabi-gcc" -dumpfullversion)" = 10.2.0
test -f "$PREFIX/3ds_rules"
test -f "$PREFIX/arm-none-eabi/lib/armv6k/fpu/3dsx_crt0.o"
echo
echo "devkitARM r55 ready. To build the games:"
echo "  export DEVKITPRO=$T DEVKITARM=$PREFIX"
echo "  export PATH=\"\$DEVKITARM/bin:\$DEVKITPRO/tools/bin:\$PATH\""
echo "  ./scripts/build.sh revcs"
