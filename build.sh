#!/bin/sh

set -u

PROJECT_NAME="kmp3"
PROJECT_VERSION="2.0"
PROJECT_VERSION_MAJOR=2
PROJECT_VERSION_MINOR=0

CFLAGS=" -std=c11"
CFLAGS="${CFLAGS} -fno-strict-aliasing"
CFLAGS="${CFLAGS} -Werror=vla"
CFLAGS="${CFLAGS} -Wall -Wpedantic"
LDFLAGS=" -lm -lpthread"

DEFS=" -DPROJECT_COMMIT_HASH=\"$(git rev-parse --short HEAD)\""
DEFS="${DEFS} -DPROJECT_NAME=\"${PROJECT_NAME}\""
DEFS="${DEFS} -DPROJECT_VERSION=\"${PROJECT_VERSION}\""
DEFS="${DEFS} -DPROJECT_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}"
DEFS="${DEFS} -DPROJECT_VERSION_MINOR=${PROJECT_VERSION_MINOR}"

DBG_CFLAGS=" -Wno-unused-but-set-variable -Wno-unused-function"

MODE="release"

ALSA=1
PIPEWIRE=1
SNDIO=0
COREAUDIO=0
OSS=0
CHAFA=1
MPRIS=1
USER_KEYBINDS=1
LOGS=0
DEBUG_SYMBOLS=0
BEAR=0
STRIP=0
INSTALL=0
UNINSTALL=0
DUMMY_MIXER=0

SSE4_2=0
AVX2=0

isInstalled()
{
    if command -v $1 > /dev/null 2>&1; then
        return 0
    else
        return 1
    fi
}

if ! isInstalled pkg-config; then
    echo "pkg-config is required to build this program"
    exit 1
fi

if ! [ "${INSTALL_PATH+x}" ]; then INSTALL_PATH="/usr/local/bin"; fi
if [ "$(uname -s)" = "Darwin" ]; then COREAUDIO=1; fi
if [ "$(uname -s)" = "OpenBSD" ]; then SNDIO=1; fi
if [ "$(uname -s)" = "FreeBSD" ] || [ "$(uname -s)" = "DragonFly" ]; then OSS=1; fi
if isInstalled bear; then BEAR=1; fi

for arg in "$@"; do
    if [ "$arg" = "gcc" ]; then CC="gcc"
    elif [ "$arg" = "clang" ]; then CC="clang"
    elif [ "$arg" = "release" ]; then MODE="release"
    elif [ "$arg" = "debug" ]; then MODE="debug"
    elif [ "$arg" = "asan" ]; then MODE="asan"
    elif [ "$arg" = "alsa" ]; then ALSA=1
    elif [ "$arg" = "no-alsa" ]; then ALSA=0
    elif [ "$arg" = "pipewire" ]; then PIPEWIRE=1
    elif [ "$arg" = "no-pipewire" ]; then PIPEWIRE=0
    elif [ "$arg" = "sndio" ]; then SNDIO=1
    elif [ "$arg" = "no-sndio" ]; then SNDIO=0
    elif [ "$arg" = "oss" ]; then OSS=1
    elif [ "$arg" = "no-oss" ]; then OSS=0
    elif [ "$arg" = "coreaudio" ]; then COREAUDIO=1
    elif [ "$arg" = "no-coreaudio" ]; then COREAUDIO=0
    elif [ "$arg" = "chafa" ]; then CHAFA=1
    elif [ "$arg" = "no-chafa" ]; then CHAFA=0
    elif [ "$arg" = "mpris" ]; then MPRIS=1
    elif [ "$arg" = "no-mpris" ]; then MPRIS=0
    elif [ "$arg" = "no-user-keybinds" ]; then USER_KEYBINDS=0
    elif [ "$arg" = "sse4_2" ]; then SSE4_2=1
    elif [ "$arg" = "avx2" ]; then AVX2=1; SSE4_2=1
    elif [ "$arg" = "debug-symbols" ]; then DEBUG_SYMBOLS=1
    elif [ "$arg" = "logs0" ]; then LOGS=0
    elif [ "$arg" = "logs1" ]; then LOGS=1
    elif [ "$arg" = "logs2" ]; then LOGS=2
    elif [ "$arg" = "logs3" ]; then LOGS=3
    elif [ "$arg" = "logs4" ]; then LOGS=4
    elif [ "$arg" = "strip" ]; then STRIP=1
    elif [ "$arg" = "install" ]; then INSTALL=1
    elif [ "$arg" = "uninstall" ]; then UNINSTALL=1
    elif [ "$arg" = "dummy-mixer" ]; then DUMMY_MIXER=1
    fi
done

if [ "$UNINSTALL" -eq 1 ]; then
    set -x
    rm "$INSTALL_PATH/$PROJECT_NAME"
    set +x
    exit 0
fi

if ! [ "${CC+x}" ]; then
    if isInstalled clang; then
        CC="clang"
        echo "using clang compiler"
    elif isInstalled gcc; then
        CC="gcc"
        echo "using gcc compiler"
    else
        echo "no C compiler found (gcc/clang)"
        exit 1
    fi
fi

if [ "$MODE" = "release" ]; then
    CFLAGS="${CFLAGS} -O3 -flto=auto"
    DEFS="${DEFS} -DNDEBUG"
    echo "building release"
    if [ "$DEBUG_SYMBOLS" -eq 1 ]; then
        echo "compiling with debug symbols in release"
        CFLAGS="${CFLAGS} -g"
    fi
elif [ "$MODE" = "asan" ]; then
    CFLAGS="${CFLAGS} -g -O0 -fsanitize=address ${DBG_CFLAGS}"
    echo "building asan"
else
    CFLAGS="${CFLAGS} -g -O0 ${DBG_CFLAGS}"
    echo "building debug"
fi

if [ "$USER_KEYBINDS" -eq 1 ]; then
    DEFS="${DEFS} -DOPT_USER_KEYBINDS"
    echo "adding user keybinds"
fi

case "$CC" in
    "clang"*)
        compilerVersion=$("$CC" --version | sed -n 's/.*clang version \([0-9]*\).*/\1/p' | head -n 1)
        if [ -n "$compilerVersion" ] && [ "$compilerVersion" -gt 21 ]; then
            CFLAGS="${CFLAGS} -fcolor-diagnostics -Wno-c2y-extensions"
        fi

        CFLAGS="${CFLAGS} -Wno-microsoft-anon-tag"
        ;;
    *)
        ;;
esac

if [ "$SSE4_2" -eq 1 ]; then
    CFLAGS="${CFLAGS} -msse4.2"
    DEFS="${DEFS} -DOPT_SSE4_2"
    echo "using sse4.2"
fi

if [ "$AVX2" -eq 1 ]; then
    CFLAGS="${CFLAGS} -mavx2"
    DEFS="${DEFS} -DOPT_AVX2"
    echo "using avx2"
fi

if [ "$LOGS" -ge 0 ] && [ "$LOGS" -le 4 ]; then
    DEFS="${DEFS} -DK_CTX_LOG_LEVEL=$LOGS"
    echo "setting compile time log level to $LOGS [0, 1, 2, 3, 4] (none, errors, warnings, info, debug)"
fi

OPTS=""

applyPkgConfigFlags()
{
    if pkg-config --exists "$1"; then
        CFLAGS="${CFLAGS} $(pkg-config --cflags "$1")"
        LDFLAGS="${LDFLAGS} $(pkg-config --libs "$1")"
        if [ "$#" -ge 3 ]; then
            OPTS="${OPTS} -DOPT_$3"
        fi

        return 0
    else
        if [ "$2" -eq 1 ]; then
            echo "headers for library $1 have to be installed"
            exit 1
        else
            echo "headers for library $1 not found, skipping"
            return 1
        fi
    fi
}

applyPkgConfigFlagsAndDontLink()
{
    if pkg-config --exists "$1"; then
        CFLAGS="${CFLAGS} $(pkg-config --cflags "$1")"
        if [ "$#" -ge 3 ]; then
            OPTS="${OPTS} -DOPT_$3"
        fi

        return 0
    else
        if [ "$2" -eq 1 ]; then
            echo "headers for library $1 have to be installed"
            exit 1
        else
            echo "headers for library $1 not found, skipping"
            return 1
        fi
    fi
}

GOT_SOUND=0
if [ "$DUMMY_MIXER" -eq 1 ]; then
    GOT_SOUND=1
    echo "adding dummy mixer"
fi

if [ "$ALSA" -eq 1 ]; then
    if applyPkgConfigFlags alsa 0 ALSA; then
        GOT_SOUND=1
        echo "adding alsa sound backend"
    fi
fi

if [ "$PIPEWIRE" -eq 1 ]; then
    if applyPkgConfigFlags libpipewire-0.3 0 PIPEWIRE; then
        GOT_SOUND=1
        echo "adding pipewire sound backend"
    fi
fi

if [ "$SNDIO" -eq 1 ]; then
    if applyPkgConfigFlags sndio 0 SNDIO; then
        GOT_SOUND=1
        echo "adding sndio sound backend"
    fi
fi

if [ "$OSS" -eq 1 ]; then
    GOT_SOUND=1
    OPTS="${OPTS} -DOPT_OSS"
    echo "adding oss sound backend"
fi

if [ "$COREAUDIO" -eq 1 ]; then
    DEFS="${DEFS} -DOPT_COREAUDIO"
    CFLAGS="${CFLAGS} -framework CoreAudio -framework AudioToolbox -framework CoreServices"
    GOT_SOUND=1
    echo "adding coreaudio sound backend"
fi

if [ "$GOT_SOUND" -eq 0 ]; then
    echo "we need at least one of these sound backends to build this program: pipewire (linux), alsa (linux), sndio (openbsd), coreaudio (mac)"
    exit 1
fi

if [ "$CHAFA" -eq 1 ]; then
    if pkg-config --exists libswscale; then
        applyPkgConfigFlags chafa 0 CHAFA
        applyPkgConfigFlagsAndDontLink libswscale 0

        if pkg-config --atleast-version 1.14 chafa; then
            OPTS="${OPTS} -DOPT_CHAFA_SYMBOLS"
        fi
    else
        echo "libswscale is required to build with chafa"
    fi
else
    echo "chafa not found"
fi

if [ "$MPRIS" -eq 1 ]; then
    if pkg-config --exists libsystemd; then
        applyPkgConfigFlags libsystemd 0 SYSTEMD
        echo "using libsystemd mpris provider"
        OPTS="${OPTS} -DOPT_MPRIS"
    elif pkg-config --exists libelogind; then
        applyPkgConfigFlags libelogind 0 ELOGIND
        echo "using libelogind mpris provider"
    elif pkg-config --exists basu; then
        applyPkgConfigFlags basu 0 BASU
        echo "using basu mpris provider"
    else
        echo "no mpris provider found"
    fi
fi

applyPkgConfigFlagsAndDontLink libavformat 1
applyPkgConfigFlagsAndDontLink libavcodec 1
applyPkgConfigFlagsAndDontLink libavutil 1
applyPkgConfigFlagsAndDontLink libswresample 1

compile()
{
    set -- "$CC"
    if [ "$BEAR" -eq 1 ]; then
        set -- bear -- "$@"
    fi

    set -x
    "$@" $CFLAGS $OPTS $DEFS -I src/kmp3/klib/ThirdParty/ -I src/kmp3 src/kmp3/main.c $LDFLAGS -o "$PROJECT_NAME"
    set +x
    if [ "$STRIP" -eq 1 ]; then
        if isInstalled llvm-strip;then
            set -x
            llvm-strip "$PROJECT_NAME"
            set +x
        elif isInstalled strip; then
            set -x
            strip "$PROJECT_NAME"
            set +x
        else
            echo "no strip or llvm-strip found, leaving the binary bloated"
        fi
    fi
    set +x
}

compile

if [ "$INSTALL" -eq 1 ]; then
    set -x
    install -Dm755 "$PROJECT_NAME" "$INSTALL_PATH/$PROJECT_NAME"
    set +x
fi
