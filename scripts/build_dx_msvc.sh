#!/usr/bin/env bash
set -euo pipefail

# Centralized MSVC build script for clientdx9, clientdx10, clientdx11, clientdx12
# Usage: scripts/build_dx_msvc.sh [clientdx9 clientdx10 clientdx11 clientdx12]

WIN_HOST="${IGT_WIN_HOST:?Set IGT_WIN_HOST to the Windows build host IP/hostname}"
WIN_USER="${IGT_WIN_USER:?Set IGT_WIN_USER to the Windows SSH username}"
WIN_PASS="${IGT_WIN_PASS:-}"
WIN_BUILD_DIR="${IGT_WIN_BUILD_DIR:-C:\\Users\\${WIN_USER}\\igt_build}"

VS_DEV_CMD="C:\\Program Files (x86)\\Microsoft Visual Studio\\18\\BuildTools\\Common7\\Tools\\VsDevCmd.bat"
MSVC_VER="14.44.35207"
SDK_VER="10.0.28000.0"
CL_EXE="C:/Program Files (x86)/Microsoft Visual Studio/18/BuildTools/VC/Tools/MSVC/${MSVC_VER}/bin/HostX64/x64/cl.exe"
LIB_PATH="C:\\Program Files (x86)\\Microsoft Visual Studio\\18\\BuildTools\\VC\\Tools\\MSVC\\${MSVC_VER}\\lib\\x64;C:\\Program Files (x86)\\Windows Kits\\10\\Lib\\${SDK_VER}\\um\\x64;C:\\Program Files (x86)\\Windows Kits\\10\\Lib\\${SDK_VER}\\ucrt\\x64"
INC_PATH="C:\\Program Files (x86)\\Microsoft Visual Studio\\18\\BuildTools\\VC\\Tools\\MSVC\\${MSVC_VER}\\include;C:\\Program Files (x86)\\Windows Kits\\10\\Include\\${SDK_VER}\\um;C:\\Program Files (x86)\\Windows Kits\\10\\Include\\${SDK_VER}\\ucrt;C:\\Program Files (x86)\\Windows Kits\\10\\Include\\${SDK_VER}\\shared"

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TARGETS=("$@")
if [ ${#TARGETS[@]} -eq 0 ]; then
    TARGETS=(clientdx9 clientdx10 clientdx11 clientdx12)
fi

TAR_ARGS=(src/core src/client/third_party)
for t in "${TARGETS[@]}"; do
    TAR_ARGS+=("src/${t}")
done

echo "[build_dx_msvc] Packing ${TARGETS[*]}..."
tar -czf /tmp/igt_dx_all.tar.gz -C "${REPO_ROOT}" --exclude='*/build*' "${TAR_ARGS[@]}"

echo "[build_dx_msvc] Uploading to ${WIN_USER}@${WIN_HOST}..."
sshpass -p "${WIN_PASS}" scp -o StrictHostKeyChecking=no /tmp/igt_dx_all.tar.gz "${WIN_USER}@${WIN_HOST}:C:/Users/${WIN_USER}/igt_dx_all.tar.gz"

REMOTE_BUILD_CMDS="mkdir ${WIN_BUILD_DIR} 2>nul & tar -xzf C:\\Users\\${WIN_USER}\\igt_dx_all.tar.gz -C ${WIN_BUILD_DIR} && call \"${VS_DEV_CMD}\" -arch=x64 -host_arch=x64 && set \"LIB=${LIB_PATH};%LIB%\" && set \"INCLUDE=${INC_PATH};%INCLUDE%\""
for t in "${TARGETS[@]}"; do
    REMOTE_BUILD_CMDS+=" && cd /d ${WIN_BUILD_DIR}\\src\\${t} && cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=\"${CL_EXE}\" && cmake --build build"
done

echo "[build_dx_msvc] Building on ${WIN_HOST}..."
sshpass -p "${WIN_PASS}" ssh -o StrictHostKeyChecking=no "${WIN_USER}@${WIN_HOST}" "${REMOTE_BUILD_CMDS}"

for t in "${TARGETS[@]}"; do
    case "$t" in
        clientdx9)  dll="d3d9.dll" ;;
        clientdx10) dll="d3d10.dll" ;;
        clientdx11) dll="d3d11.dll" ;;
        clientdx12) dll="d3d12.dll" ;;
        *) continue ;;
    esac
    mkdir -p "${REPO_ROOT}/src/${t}/build-win"
    sshpass -p "${WIN_PASS}" scp -o StrictHostKeyChecking=no \
        "${WIN_USER}@${WIN_HOST}:C:/Users/${WIN_USER}/igt_build/src/${t}/build/${dll}" \
        "${REPO_ROOT}/src/${t}/build-win/${dll}"
    echo "[build_dx_msvc] Copied ${REPO_ROOT}/src/${t}/build-win/${dll}"
done
