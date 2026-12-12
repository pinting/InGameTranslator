@echo off
rem Downloads llama.cpp and its translation model for "translator = llama" (igt-server.ini).
rem Usage: get-llama.bat [cuda^|cpu]     Default: cuda if an NVIDIA driver is installed.
setlocal
pushd "%~dp0"
set "BUILD=b13171"
set "MODEL=HY-MT1.5-1.8B-Q4_K_M.gguf"
if not defined LLAMA_URL set "LLAMA_URL=https://github.com/ggml-org/llama.cpp/releases/download/%BUILD%"
if not defined MODEL_URL set "MODEL_URL=https://huggingface.co/tencent/HY-MT1.5-1.8B-GGUF/resolve/main"

set "MODE=%~1"
if not defined MODE (
    set "MODE=cpu"
    where nvidia-smi >nul 2>&1 && set "MODE=cuda"
)
if /i "%MODE%"=="cpu" (
    set "FILES=llama-%BUILD%-bin-win-cpu-x64.zip"
) else if /i "%MODE%"=="cuda" (
    set "FILES=llama-%BUILD%-bin-win-cuda-12.4-x64.zip cudart-llama-bin-win-cuda-12.4-x64.zip"
) else (
    echo Usage: get-llama.bat [cuda^|cpu]
    goto :fail
)

echo Downloading llama.cpp %BUILD% (%MODE%)
if exist llama.new rmdir /s /q llama.new
mkdir llama.new || goto :fail
for %%f in (%FILES%) do (
    curl -fL --retry 3 -o llama.new\download.zip "%LLAMA_URL%/%%f" || goto :fail
    tar -xf llama.new\download.zip -C llama.new || goto :fail
    del llama.new\download.zip
)
if exist llama rmdir /s /q llama
if exist llama goto :fail
move llama.new llama >nul || goto :fail

if not exist "models\gguf\%MODEL%" (
    echo Downloading %MODEL% (1.1 GB^)
    if not exist models\gguf mkdir models\gguf
    curl -fL --retry 3 -o "models\gguf\%MODEL%.part" "%MODEL_URL%/%MODEL%" || goto :fail
    move "models\gguf\%MODEL%.part" "models\gguf\%MODEL%" >nul || goto :fail
)
echo Done. Set "translator = llama" in igt-server.ini.
popd
exit /b 0

:fail
echo Download failed. Close igt-server if it is running and try again.
popd
exit /b 1
