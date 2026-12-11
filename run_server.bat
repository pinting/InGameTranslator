@echo off
setlocal
set "ROOT_DIR=%~dp0"
if "%ROOT_DIR:~-1%"=="\" set "ROOT_DIR=%ROOT_DIR:~0,-1%"
cd /d "%ROOT_DIR%"

if "%IGT_MODELS_DIR%"=="" set "IGT_MODELS_DIR=%ROOT_DIR%\models"

if not exist "%ROOT_DIR%\.venv" (
    uv sync
    if errorlevel 1 exit /b 1
)

if not exist "%IGT_MODELS_DIR%\gguf\HY-MT1.5-1.8B-Q4_K_M.gguf" (
    uv run igt-prefetch --models-dir "%IGT_MODELS_DIR%"
    if errorlevel 1 exit /b 1
)

uv run igt-server --models-dir "%IGT_MODELS_DIR%" %*
