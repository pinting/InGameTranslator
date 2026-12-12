@echo off
rem Downloads the OCR and translation models into models\ next to this script.
rem Usage: get-models.bat [/defaults ^| pair ...]
rem Asks for each language (only English and Spanish default to yes). /defaults takes the
rem defaults without asking; pairs (es-en fr-en) downloads exactly those translation pairs.
setlocal
pushd "%~dp0"
if not defined OCR_URL set "OCR_URL=https://www.modelscope.cn/models/RapidAI/RapidOCR/resolve/v3.10.0/onnx/PP-OCRv5"
if not defined HF_URL set "HF_URL=https://huggingface.co/Xenova"
set "PAIRS=%*"
if /i "%~1"=="/defaults" (set "PAIRS=" & set "NOASK=1")
set "SUM_arabic=c1192e632d0baa9146ae5b756a0e635e3dc63c1733737ebfd1629e87144e9295"
set "SUM_ch=5825fc7ebf84ae7a412be049820b4d86d77620f204a041697b0494669b1742c5"
set "SUM_cyrillic=90f761b4bfcce0c8c561c0cb5c887b0971d3ec01c32164bdf7374a35b0982711"
set "SUM_devanagari=d6f0a906580e3fa6b324a318718f1f31f268b6ea8ef985f91c2012a37f52c91e"
set "SUM_el=b4368bccd557123c702b7549fee6cd1e94b581337d1c9b65310f109131542b7f"
set "SUM_en=c3461add59bb4323ecba96a492ab75e06dda42467c9e3d0c18db5d1d21924be8"
set "SUM_eslav=08705d6721849b1347d26187f15a5e362c431963a2a62bfff4feac578c489aab"
set "SUM_korean=cd6e2ea50f6943ca7271eb8c56a877a5a90720b7047fe9c41a2e541a25773c9b"
set "SUM_latin=b20bd37c168a570f583afbc8cd7925603890efbcdc000a59e22c269d160b5f5a"
set "SUM_ta=a42448808b7dea87597336f12438935f40353f1949e8360acd9e06b4da21bfe1"
set "SUM_te=a3690451b50028a09a3316a1274f7c05728151ea3f8fd392696397a7fefcbd92"
set "SUM_th=de541dd83161c241ff426f7ecfd602a0ba77d686cf3ab9a6c255ea82fd08006e"
if defined PAIRS goto :pairs

rem Choose everything first, then download.
call :ask en "English" Y
call :ask es "Spanish" Y
call :ask fr "French" N
call :ask de "German" N
call :ask it "Italian" N
call :ask pt "Portuguese (reading only, translates online)" N
call :ask nl "Dutch" N
call :ask sv "Swedish" N
call :ask da "Danish" N
call :ask no "Norwegian (reading only, translates online)" N
call :ask fi "Finnish" N
call :ask pl "Polish" N
call :ask cs "Czech" N
call :ask hu "Hungarian" N
call :ask ro "Romanian" N
call :ask tr "Turkish" N
call :ask id "Indonesian" N
call :ask vi "Vietnamese" N
call :ask et "Estonian" N
call :ask af "Afrikaans" N
call :ask ru "Russian" N
call :ask uk "Ukrainian" N
call :ask bg "Bulgarian (reading only, translates online)" N
call :ask el "Greek (reading only, translates online)" N
call :ask ja "Japanese" N
call :ask zh "Chinese" N
call :ask ko "Korean" N
call :ask th "Thai" N
call :ask hi "Hindi" N
call :ask ar "Arabic" N
call :ask ta "Tamil (reading only, translates online)" N
call :ask te "Telugu (reading only, translates online)" N

call :base || goto :fail
if defined WANT_en call :rec en || goto :fail
if defined WANT_es call :lang es latin 1 1 || goto :fail
if defined WANT_fr call :lang fr latin 1 1 || goto :fail
if defined WANT_de call :lang de latin 1 1 || goto :fail
if defined WANT_it call :lang it latin 1 1 || goto :fail
if defined WANT_pt call :lang pt latin 0 0 || goto :fail
if defined WANT_nl call :lang nl latin 1 1 || goto :fail
if defined WANT_sv call :lang sv latin 1 1 || goto :fail
if defined WANT_da call :lang da latin 1 1 || goto :fail
if defined WANT_no call :lang no latin 0 0 || goto :fail
if defined WANT_fi call :lang fi latin 1 1 || goto :fail
if defined WANT_pl call :lang pl latin 1 0 || goto :fail
if defined WANT_cs call :lang cs latin 1 1 || goto :fail
if defined WANT_hu call :lang hu latin 1 1 || goto :fail
if defined WANT_ro call :lang ro latin 0 1 || goto :fail
if defined WANT_tr call :lang tr latin 1 0 || goto :fail
if defined WANT_id call :lang id latin 1 1 || goto :fail
if defined WANT_vi call :lang vi latin 1 1 || goto :fail
if defined WANT_et call :lang et latin 1 0 || goto :fail
if defined WANT_af call :lang af latin 1 1 || goto :fail
if defined WANT_ru call :lang ru eslav 1 1 || goto :fail
if defined WANT_uk call :lang uk eslav 1 1 || goto :fail
if defined WANT_bg call :lang bg cyrillic 0 0 || goto :fail
if defined WANT_el call :lang el el 0 0 || goto :fail
if defined WANT_ja call :lang ja ch 1 0 || goto :fail
if defined WANT_zh call :lang zh ch 1 1 || goto :fail
if defined WANT_ko call :lang ko korean 1 0 || goto :fail
if defined WANT_th call :lang th th 1 0 || goto :fail
if defined WANT_hi call :lang hi devanagari 1 1 || goto :fail
if defined WANT_ar call :lang ar arabic 1 1 || goto :fail
if defined WANT_ta call :lang ta ta 0 0 || goto :fail
if defined WANT_te call :lang te te 0 0 || goto :fail
goto :done

:pairs
call :base || goto :fail
for %%p in (%PAIRS%) do for /f "tokens=1 delims=-" %%s in ("%%p") do call :script %%s || goto :fail
for %%p in (%PAIRS%) do call :pair %%p || goto :fail

:done
echo Models ready.
popd
exit /b 0

:fail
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

:base
echo OCR (PP-OCRv5^)
call :get "%OCR_URL%/det/ch_PP-OCRv5_det_mobile.onnx" models\ocr\ch_PP-OCRv5_det_mobile.onnx 4d97c44a20d30a81aad087d6a396b08f786c4635742afc391f6621f5c6ae78ae || exit /b 1
call :get "%OCR_URL%/rec/ch_PP-OCRv5_rec_server.onnx" models\ocr\ch_PP-OCRv5_rec_server.onnx e09385400eaaaef34ceff54aeb7c4f0f1fe014c27fa8b9905d4709b65746562a || exit /b 1
call :get "%OCR_URL%/det/ch_PP-OCRv5_det_server.onnx" models\ocr\ch_PP-OCRv5_det_server.onnx 0f8846b1d4bba223a2a2f9d9b44022fbc22cc019051a602b41a7fda9667e4cad || exit /b 1
exit /b 0

rem :ask <code> <name> <Y or N>: sets WANT_<code> on yes
:ask
set "ANSWER="
set "HINT=[y/N]"
if "%3"=="Y" set "HINT=[Y/n]"
if not defined NOASK set /p "ANSWER=Download %~2? %HINT% "
if not defined ANSWER set "ANSWER=%3"
if /i "%ANSWER:~0,1%"=="y" set "WANT_%1=1"
exit /b 0

rem :rec <writing system>: its OCR recognizer
:rec
call set "SUM=%%SUM_%1%%"
call :get "%OCR_URL%/rec/%1_PP-OCRv5_rec_mobile.onnx" models\ocr\%1_PP-OCRv5_rec_mobile.onnx %SUM%
exit /b

rem :lang <code> <writing system> <has code-en> <has en-code>
:lang
call :rec %2 || exit /b 1
if "%3"=="1" (call :pair %1-en || exit /b 1)
if "%4"=="1" if defined WANT_en (call :pair en-%1 || exit /b 1)
exit /b 0

rem :script <source language>: the recognizer needed to read it
:script
if /i "%1"=="en" (call :rec en & exit /b)
if /i "%1"=="es" (call :rec latin & exit /b)
if /i "%1"=="fr" (call :rec latin & exit /b)
if /i "%1"=="de" (call :rec latin & exit /b)
if /i "%1"=="it" (call :rec latin & exit /b)
if /i "%1"=="pt" (call :rec latin & exit /b)
if /i "%1"=="nl" (call :rec latin & exit /b)
if /i "%1"=="sv" (call :rec latin & exit /b)
if /i "%1"=="da" (call :rec latin & exit /b)
if /i "%1"=="no" (call :rec latin & exit /b)
if /i "%1"=="fi" (call :rec latin & exit /b)
if /i "%1"=="pl" (call :rec latin & exit /b)
if /i "%1"=="cs" (call :rec latin & exit /b)
if /i "%1"=="hu" (call :rec latin & exit /b)
if /i "%1"=="ro" (call :rec latin & exit /b)
if /i "%1"=="tr" (call :rec latin & exit /b)
if /i "%1"=="id" (call :rec latin & exit /b)
if /i "%1"=="vi" (call :rec latin & exit /b)
if /i "%1"=="et" (call :rec latin & exit /b)
if /i "%1"=="af" (call :rec latin & exit /b)
if /i "%1"=="ru" (call :rec eslav & exit /b)
if /i "%1"=="uk" (call :rec eslav & exit /b)
if /i "%1"=="bg" (call :rec cyrillic & exit /b)
if /i "%1"=="el" (call :rec el & exit /b)
if /i "%1"=="ja" (call :rec ch & exit /b)
if /i "%1"=="zh" (call :rec ch & exit /b)
if /i "%1"=="ko" (call :rec korean & exit /b)
if /i "%1"=="th" (call :rec th & exit /b)
if /i "%1"=="hi" (call :rec devanagari & exit /b)
if /i "%1"=="ar" (call :rec arabic & exit /b)
if /i "%1"=="ta" (call :rec ta & exit /b)
if /i "%1"=="te" (call :rec te & exit /b)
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
