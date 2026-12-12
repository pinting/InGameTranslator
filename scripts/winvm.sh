#!/usr/bin/env bash
# Windows build VM helper (used by the Makefile and the Direct3D tests).
#
#   winvm.sh client <x86|x64>         configure + build the Windows client with MSVC
#   winvm.sh setup                    install the Rust toolchain (once)
#   winvm.sh server                   build the server for x64 (cargo, offline)
#   winvm.sh run <cmd...>             run a cmd.exe command in the repo (MSVC env, ARCH=x86|x64)
#   winvm.sh interactive <bat> [secs] run a batch file from the repo on the VM's desktop session
#   winvm.sh tunnel <port>            expose a local port to the VM (reverse SSH tunnel)
#
# The VM sees this repository through the VMware shared folder of $HOME ("Root"), mapped as Z:,
# so builds write straight into build/ and nothing is copied by hand.
#
# Connection settings come from .env (never printed, never committed):
#   IGT_WIN_HOST, IGT_WIN_USER, IGT_WIN_KEY (private key, default ~/.ssh/igt_winvm)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
[[ -f "$ROOT/.env" ]] && { set -a; . "$ROOT/.env"; set +a; }
: "${IGT_WIN_HOST:?set IGT_WIN_HOST in .env}" "${IGT_WIN_USER:?set IGT_WIN_USER in .env}"
KEY="${IGT_WIN_KEY:-$HOME/.ssh/igt_winvm}"
KEY="${KEY/#\~/$HOME}"

[[ "$ROOT" == "$HOME"/* ]] || { echo "the repo must live under \$HOME (the VMware shared folder)" >&2; exit 1; }
REL="${ROOT#"$HOME"/}"
REPO="Z:\\${REL//\//\\}"                 # the repo as seen from Windows
SHARE='\\vmware-host\Shared Folders\Root'
# Drive mappings are per logon session: map Z: in every command that needs it.
MAP_Z_BAT="if not exist Z:\\ (net use Z: /delete /y >nul 2>&1 & net use Z: \"$SHARE\" >nul)"
MAP_Z="($MAP_Z_BAT)"
VSDEVCMD='C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\Tools\VsDevCmd.bat'
VCVARS_VER=14.44

ssh_vm() {
    ssh -q -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes -o LogLevel=ERROR \
        "$IGT_WIN_USER@$IGT_WIN_HOST" "$@"
}

# Runs a command in the repo with the MSVC environment for the given target arch.
msvc() {
    local arch="$1"; shift
    ssh_vm "cmd /d /c \"$MAP_Z & call \"$VSDEVCMD\" -no_logo -arch=$arch -host_arch=x64 -vcvars_ver=$VCVARS_VER >nul && cd /d $REPO && $*\""
}

# Absolute or repo-relative POSIX path -> Windows path on Z:.
winpath() { local p="${1#"$ROOT"/}"; echo "$REPO\\${p//\//\\}"; }

case "${1:-}" in
client)
    arch="${2:?usage: winvm.sh client <x86|x64>}"
    msvc "$arch" "cmake -S . -B build\\win-$arch -G Ninja -DCMAKE_BUILD_TYPE=Release >nul && cmake --build build\\win-$arch" ;;
setup)
    # One-time toolchain setup: Rust from the MSI the Makefile downloads (the VM is offline).
    ssh_vm "if not exist \"%ProgramFiles%\\Rust stable MSVC 1.100\\bin\\cargo.exe\" msiexec /i \"$SHARE\\${ROOT#"$HOME"/}\\build\\deps\\rust-windows-x64.msi\" /qn /norestart ALLUSERS=1" ;;
server)
    # The VM is offline: Rust comes from the MSI and the crates from build/deps/vendor
    # (both prepared by the Makefile on this side). ONNX Runtime needs the Visual C++ runtime,
    # so its redistributable DLLs are placed next to the executable.
    vendor="${REPO//\\//}/build/deps/vendor"
    msvc x64 "set \"PATH=%ProgramFiles%\\Rust stable MSVC 1.100\\bin;%PATH%\" && cd src\\server && cargo build --release --offline --locked --target-dir $REPO\\build\\server-win-x64 --config \"source.crates-io.replace-with='vendored'\" --config \"source.vendored.directory='$vendor'\" \
        && cd $REPO && @for /d %e in (\"%ProgramFiles(x86)%\\Microsoft Visual Studio\\*\") do @for /d %i in (\"%e\\*\") do @for /d %v in (\"%i\\VC\\Redist\\MSVC\\14.*\") do @for /d %d in (\"%v\\x64\\Microsoft.VC*.CRT\") do @for %f in (msvcp140 msvcp140_1 vcruntime140 vcruntime140_1) do @copy /y \"%d\\%f.dll\" build\\server-win-x64\\release\\ >nul" ;;
run)
    shift; msvc "${ARCH:-x64}" "$*" ;;
tunnel)
    # Lets the VM reach a port on this machine (e.g. a test server) as its own 127.0.0.1:<port>.
    port="${2:?usage: winvm.sh tunnel <port>}"
    exec ssh -q -N -i "$KEY" -o IdentitiesOnly=yes -o BatchMode=yes -o ExitOnForwardFailure=yes \
        -R "$port:127.0.0.1:$port" "$IGT_WIN_USER@$IGT_WIN_HOST" ;;
interactive)
    # Windows and swapchains need a desktop, which SSH sessions lack: run the batch file as a
    # scheduled task in the logged-on user's session. Its output goes to <bat>.log. The batch
    # file runs from a UNC path: use "pushd %~dp0" (not "cd /d") to enter its folder.
    bat="${2:?usage: winvm.sh interactive <bat> [secs]}"; secs="${3:-120}"
    bat="$(cd "$(dirname "$bat")" && pwd)/$(basename "$bat")"
    rm -f "$bat.log" "$bat.done"
    # UNC paths throughout: the desktop session's own Z: mapping may be stale.
    unc() { local p="$SHARE\\${1#"$HOME"/}"; echo "${p//\//\\}"; }
    win="$(unc "$bat")"
    job="$ROOT/build/winvm-job.bat"     # short wrapper: schtasks /tr is limited to 261 chars
    mkdir -p "$ROOT/build"
    printf '@echo off\r\ncall "%s" > "%s.log" 2>&1\r\necho done > "%s.done"\r\n' \
        "$win" "$win" "$win" > "$job"
    jobunc="$(unc "$job")"
    ssh_vm "schtasks /create /f /tn IGT_Interactive /sc once /st 00:00 /it /ru $IGT_WIN_USER /tr \"\\\"$jobunc\\\"\" >nul 2>&1 && schtasks /run /tn IGT_Interactive >nul"
    for _ in $(seq "$secs"); do [[ -f "$bat.done" ]] && break; sleep 1; done
    # The shared folder may show the marker before the log's last writes: wait until it settles.
    for _ in 1 2 3 4 5; do
        size="$(stat -c %s "$bat.log" 2>/dev/null || echo 0)"; sleep 1
        [[ "$size" == "$(stat -c %s "$bat.log" 2>/dev/null || echo 0)" ]] && break
    done
    ssh_vm "schtasks /delete /f /tn IGT_Interactive >nul"
    cat "$bat.log" 2>/dev/null || true
    [[ -f "$bat.done" ]] || { echo "timed out after ${secs}s" >&2; exit 1; } ;;
*)
    sed -n '2,14p' "$0"; exit 1 ;;
esac
