set positional-arguments

mode := "debug"
build-dir := "build-" + mode
prefix := "/usr/local"
cpp-std := "c++23"
# Defaults for asan mode. Leak detection is off: Mesa leaks its EGL setup on
# every renderer teardown, which buries a real finding. A later key wins, so
# ASAN_OPTIONS from the environment is appended and overrides these.
asan-options := "abort_on_error=1:detect_leaks=0:halt_on_error=1"

default:
    @just --list

[no-exit-message]
configure m=mode install_prefix=prefix:
    #!/usr/bin/env bash
    set -euo pipefail
    # Warnings fail every developer build; meson.build keeps werror off for packagers.
    args=(-Dcpp_std={{cpp-std}} -Dtests=auto -Dwerror=true --prefix "{{install_prefix}}")
    case "{{m}}" in
      release)
        args+=(--buildtype=release -Db_lto=true)
        ;;
      asan)
        args+=(--buildtype=debug -Db_sanitize=address)
        ;;
      tracy)
        # Packaged Tracy clients are the no-op stub; build one under ~/.local.
        # Debug info and frame pointers give Tracy's sampling usable call stacks.
        args+=(--buildtype=release -Db_lto=true -Dtracy=enabled -Ddebug=true)
        args+=(-Dc_args=-fno-omit-frame-pointer -Dcpp_args=-fno-omit-frame-pointer)
        args+=(-Dpkg_config_path="$HOME/.local/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}")
        ;;
      debug)
        args+=(--buildtype=debug)
        ;;
      *)
        # Recipes that build take the mode as their first argument, so a stray
        # argument lands here. Configuring build-{{m}} for it would run whatever
        # follows against a fresh throwaway build directory.
        echo "unknown build mode '{{m}}': expected debug, release, asan, or tracy" >&2
        echo "harness checks select by name, not mode: 'just check {{m}}'" >&2
        exit 2
        ;;
    esac
    if [[ -d "build-{{m}}" ]]; then
        # A build directory rejects an option added since it was configured
        # until Meson re-reads the option file, so regenerate and try again.
        meson setup "build-{{m}}" "${args[@]}" --reconfigure \
          || { meson setup "build-{{m}}" --reconfigure && meson setup "build-{{m}}" "${args[@]}" --reconfigure; }
    else
        meson setup "build-{{m}}" "${args[@]}"
    fi
    ln -sfn "build-{{m}}/compile_commands.json" compile_commands.json

[no-exit-message]
_ensure-configured m=mode:
    #!/usr/bin/env bash
    set -euo pipefail
    if [[ ! -f "build-{{m}}/build.ninja" ]]; then
        just configure {{m}}
    fi

# Auto mode leaves test targets out of release and sanitized builds, so the recipes that need them turn them on
# for the build directory they run in. `harness` also turns on the harness-only behavior, which `check` needs and
# debug and asan builds already have.
[no-exit-message]
_enable-tests m=mode harness="no":
    #!/usr/bin/env bash
    set -euo pipefail
    configured="$(meson configure "build-{{m}}")"
    current() { awk -v key="$1" '$1 == key { print $2; exit }' <<<"$configured"; }
    args=()
    if [[ "{{m}}" != "debug" && "$(current tests)" != "enabled" ]]; then
        args+=(-Dtests=enabled)
    fi
    if [[ "{{harness}}" == "yes" && "{{m}}" != "debug" && "{{m}}" != "asan" && "$(current harness)" != "enabled" ]]; then
        args+=(-Dharness=enabled)
    fi
    if ((${#args[@]} > 0)); then
        meson configure "build-{{m}}" "${args[@]}"
    fi
    # meson configure only records options; regenerate now, since meson compile resolves target names before ninja would.
    ninja -C "build-{{m}}" build.ninja > /dev/null

build m=mode: (_ensure-configured m)
    meson compile -C build-{{m}} umbriel

debug: (build "debug")

asan: (build "asan")

release: (build "release")

tracy: (build "tracy")

install: (build "release")
    meson install -C build-release --no-rebuild

uninstall:
    sudo ninja -C build-release uninstall

run m=mode startup="": (build m)
    #!/usr/bin/env bash
    set -euo pipefail
    if [[ "{{m}}" == "asan" ]]; then
        export ASAN_OPTIONS="{{asan-options}}${ASAN_OPTIONS:+:${ASAN_OPTIONS}}"
    fi
    args=()
    if [[ -n "${2:-}" ]]; then
        args=(-s "$2")
    fi
    exec ./build-{{m}}/umbriel "${args[@]}"

test m=mode: (_ensure-configured m) (_enable-tests m)
    #!/usr/bin/env bash
    set -euo pipefail
    if [[ "{{m}}" == "asan" ]]; then
        export ASAN_OPTIONS="{{asan-options}}${ASAN_OPTIONS:+:${ASAN_OPTIONS}}"
    fi
    meson compile -C build-{{m}} unit-tests
    meson test -C build-{{m}} --print-errorlogs

# GPU checks need a real DRM render node, which a container or headless runner
# may not have. The renderer test runs against every node this machine exposes.
[no-exit-message]
gpu-test m=mode: (_ensure-configured m) (_enable-tests m "yes")
    #!/usr/bin/env bash
    set -euo pipefail
    if [[ "{{m}}" == "asan" ]]; then
        export ASAN_OPTIONS="{{asan-options}}${ASAN_OPTIONS:+:${ASAN_OPTIONS}}"
    fi
    nodes=(/dev/dri/renderD*)
    if [[ ! -e ${nodes[0]} ]]; then
        echo "no DRM render node under /dev/dri: nothing to check" >&2
        exit 1
    fi
    meson compile -C build-{{m}} umbriel harness-clients umbrielfx-renderer-test
    ./build-{{m}}/umbrielfx/umbrielfx-renderer-test "${nodes[@]}"
    CHECK_DIR="$PWD/tests/harness/gpu-checks" bash tests/harness/check.sh ./build-{{m}}/umbriel

# Regressions for the GitHub workflow scripts. Pure Python, builds nothing.
test-workflows:
    python3 -m unittest discover -s .github/workflows/scripts -p 'test_*.py'

# Fail on a new dependency between src/ directories or a new server/server.h includer; `just check-deps --update` rewrites the baseline.
check-deps *args:
    python3 .github/workflows/scripts/check-dependencies.py {{args}}

# Harness checks: the whole suite, or the ones whose names contain any given fragment, each against its own headless compositor instance. `just check overview/wheel`, `just check overview/wheel input_method`, `just check overview/`, `just check overview/wheel -v` to keep the output of passing checks. Checks run several at a time; `just check -j16` or `CHECK_JOBS=16` changes how many. Another build directory is `mode=`, as in `just mode=asan check overview/wheel`.
[no-exit-message]
check *filters: (_ensure-configured mode) (_enable-tests mode "yes")
    #!/usr/bin/env bash
    set -euo pipefail
    if [[ "{{mode}}" == "asan" ]]; then
        export ASAN_OPTIONS="{{asan-options}}${ASAN_OPTIONS:+:${ASAN_OPTIONS}}"
    fi
    # Silent unless it fails: the run's own report is the output.
    if ! build_log=$(meson compile -C build-{{mode}} umbriel harness-clients 2>&1); then
        printf '%s\n' "$build_log" >&2
        exit 1
    fi
    bash tests/harness/check.sh ./build-{{mode}}/umbriel {{filters}}

# Runs n copies of one harness check at once, each against its own instance, to expose races that load reveals. `just check-stress focus/dwindle_close`, `just check-stress focus/dwindle_close 64`.
[no-exit-message]
check-stress name n="32": (_ensure-configured mode) (_enable-tests mode "yes")
    #!/usr/bin/env bash
    set -euo pipefail
    if ! build_log=$(meson compile -C build-{{mode}} umbriel harness-clients 2>&1); then
        printf '%s\n' "$build_log" >&2
        exit 1
    fi
    mapfile -t matches < <(bash tests/harness/check.sh ./build-{{mode}}/umbriel --list {{name}})
    # An exact name wins over the longer names it is part of.
    for match in "${matches[@]}"; do
        [[ $match == {{name}} ]] && matches=("$match") && break
    done
    if ((${#matches[@]} != 1)); then
        echo "check-stress: '{{name}}' must match exactly one check, matched ${#matches[@]}: ${matches[*]}" >&2
        exit 2
    fi
    scratch=$(mktemp -d /tmp/umv-stress.XXXXXXXX)
    trap 'rm -rf "$scratch"' EXIT
    copy=${matches[0]//\//_}
    for ((i = 1; i <= {{n}}; i++)); do
        cp "tests/harness/checks/${matches[0]}.sh" "$scratch/$copy.$(printf '%03d' "$i").sh"
    done
    CHECK_DIR="$scratch" CHECK_DURATIONS_FILE="$scratch/durations" bash tests/harness/check.sh ./build-{{mode}}/umbriel -j {{n}}

# Names of every harness check. Boots and builds nothing.
check-names:
    @bash tests/harness/check.sh ./build-{{mode}}/umbriel --list

# Code and docs formatting.
format: format-code format-docs

# C++ and C sources plus GLSL shaders, all under the root .clang-format.
format-code:
    find src tests umbrielfx examples/effects \( -name '*.cpp' -o -name '*.c' -o -name '*.h' -o -name '*.frag' -o -name '*.vert' -o -name '*.glsl' \) -print0 | xargs -0 clang-format -i
    find src tests umbrielfx examples/effects \( -name '*.cpp' -o -name '*.c' -o -name '*.h' -o -name '*.frag' -o -name '*.vert' -o -name '*.glsl' \) -print0 | xargs -0 grep -ZlP '\s+$' | xargs -0 -r sed -i 's/[[:space:]]*$//'

_docs_formatter:
    #!/usr/bin/env bash
    set -euo pipefail
    if [[ ! tools/remark/node_modules/.package-lock.json -nt tools/remark/package-lock.json ]]; then
        npm ci --prefix tools/remark --no-audit --no-fund --loglevel=error
    fi

# Regenerate the user-guide screenshots in a nested compositor (needs noctalia, mpvpaper, grim, foot, magick, cwebp).
screenshots: debug
    tools/screenshots.sh build-debug/umbriel

# Tracked Markdown and MDX files, parsed with the docs site's remark plugins.
format-docs: _docs_formatter
    git ls-files -z '*.md' '*.mdx' | xargs -0 -r node tools/remark/format.mjs

format-docs-check: _docs_formatter
    git ls-files -z '*.md' '*.mdx' | xargs -0 -r node tools/remark/format.mjs --check

# clang-tidy over src and tests, or only the given files: `just lint`, `just lint src/core/animation.cpp`. Headers are
# checked through the sources that include them. Another build directory is `mode=`, as in `just mode=asan lint`.
# The compile database carries -Werror for the compiler; -Wno-error keeps clang-only warnings out of clang-tidy's errors.
[no-exit-message]
lint *files: (_ensure-configured mode) (_enable-tests mode)
    #!/usr/bin/env bash
    set -euo pipefail
    # clang-tidy needs the generated headers, not a build.
    ninja -C build-{{mode}} $(ninja -C build-{{mode}} -t targets all | sed -n 's/^\([^:]*\.h\): CUSTOM_COMMAND.*/\1/p')
    # Files go through run-clang-tidy, one process each: a single clang-tidy process over several files applies
    # the last file's .clang-tidy to all of them.
    pattern="$(realpath src)/.*|$(realpath tests)/.*"
    if (($# > 0)); then pattern="$(realpath -e -- "$@" | sed 's/[.]/\\./g' | paste -sd'|')"; fi
    run-clang-tidy -use-color -quiet -p "build-{{mode}}" -j "$(nproc)" -warnings-as-errors='*' -extra-arg=-Wno-error "^($pattern)$"

# Optimized build of everything, tests included, with warnings as errors: GCC's flow-based warnings
# (-Wmaybe-uninitialized, -Wstringop-*, -Warray-bounds) only fire when optimizing, so -O0 debug builds miss them.
# Uses its own build-warnings directory and leaves compile_commands.json alone.
warnings:
    #!/usr/bin/env bash
    set -euo pipefail
    args=(-Dcpp_std={{cpp-std}} --buildtype=release -Dtests=enabled -Dwerror=true)
    if [[ -f build-warnings/build.ninja ]]; then meson setup build-warnings "${args[@]}" --reconfigure; else meson setup build-warnings "${args[@]}"; fi
    ninja -C build-warnings

clean m=mode:
    #!/usr/bin/env bash
    set -euo pipefail
    if [[ -L compile_commands.json && "$(readlink compile_commands.json)" == "build-{{m}}/compile_commands.json" ]]; then
        rm -f compile_commands.json
    fi
    rm -rf build-{{m}}

rebuild m=mode: (clean m) (build m)
