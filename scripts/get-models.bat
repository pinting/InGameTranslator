@echo off
rem Downloads the OCR and translation models into models\ next to this script.
rem Usage: get-models.bat [pair ...]     Default: es-en en-es
setlocal
pushd "%~dp0"
if not defined OCR_URL set "OCR_URL=https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5"
if not defined HF_URL set "HF_URL=https://huggingface.co/Xenova"
set "PAIRS=%*"
if not defined PAIRS set "PAIRS=es-en en-es"

echo OCR (PP-OCRv5^)
call :get "%OCR_URL%/det/ch_PP-OCRv5_det_mobile.onnx" models\ocr\ch_PP-OCRv5_det_mobile.onnx 4d97c44a20d30a81aad087d6a396b08f786c4635742afc391f6621f5c6ae78ae || goto :fail
call :get "%OCR_URL%/rec/latin_PP-OCRv5_rec_mobile.onnx" models\ocr\latin_PP-OCRv5_rec_mobile.onnx b20bd37c168a570f583afbc8cd7925603890efbcdc000a59e22c269d160b5f5a || goto :fail
call :get "%OCR_URL%/rec/en_PP-OCRv5_rec_mobile.onnx" models\ocr\en_PP-OCRv5_rec_mobile.onnx c3461add59bb4323ecba96a492ab75e06dda42467c9e3d0c18db5d1d21924be8 || goto :fail
call :get "%OCR_URL%/rec/ch_PP-OCRv5_rec_server.onnx" models\ocr\ch_PP-OCRv5_rec_server.onnx e09385400eaaaef34ceff54aeb7c4f0f1fe014c27fa8b9905d4709b65746562a || goto :fail
call :get "%OCR_URL%/det/ch_PP-OCRv5_det_server.onnx" models\ocr\ch_PP-OCRv5_det_server.onnx 0f8846b1d4bba223a2a2f9d9b44022fbc22cc019051a602b41a7fda9667e4cad || goto :fail

for %%p in (%PAIRS%) do call :pair %%p || goto :fail
echo Models ready.
popd
exit /b 0

:fail
echo Download failed. Try again.
popd
exit /b 1

:pair
echo Translation (opus-mt-%1^)
set "HF=%HF_URL%/opus-mt-%1/resolve/main"
call :get "%HF%/onnx/encoder_model_quantized.onnx" models\opus-mt\%1\encoder.onnx || exit /b 1
call :get "%HF%/onnx/decoder_model_quantized.onnx" models\opus-mt\%1\decoder.onnx || exit /b 1
call :get "%HF%/onnx/decoder_with_past_model_quantized.onnx" models\opus-mt\%1\decoder_with_past.onnx || exit /b 1
for %%f in (tokenizer.json config.json generation_config.json) do call :get "%HF%/%%f" models\opus-mt\%1\%%f || exit /b 1
exit /b 0

rem :get <url> <file> [sha256]
:get
if exist "%~2" exit /b 0
echo   %~nx2
if not exist "%~dp2" mkdir "%~dp2"
curl -fsSL --retry 3 -o "%~2.part" %1 || exit /b 1
if not "%~3"=="" (
    certutil -hashfile "%~2.part" SHA256 | findstr /i /x "%~3" >nul || (echo   checksum mismatch & del "%~2.part" & exit /b 1)
)
move "%~2.part" "%~2" >nul
exit /b
