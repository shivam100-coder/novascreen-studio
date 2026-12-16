@echo off
setlocal
if not exist dist mkdir dist
rc /nologo /fo dist\app.res src\app.rc
if errorlevel 1 exit /b 1
cl /nologo /utf-8 /std:c++17 /EHsc /O2 /MT /DUNICODE /D_UNICODE /W4 /Fe:dist\NovaScreen.exe src\main.cpp dist\app.res /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib comctl32.lib shell32.lib ole32.lib mfplat.lib mfreadwrite.lib mfuuid.lib mf.lib winmm.lib shlwapi.lib uuid.lib
if errorlevel 1 exit /b 1
start /wait "" dist\NovaScreen.exe --self-test
if errorlevel 1 (
  if exist encoder-test-error.txt type encoder-test-error.txt
  exit /b 1
)
start /wait "" dist\NovaScreen.exe --window-test
if errorlevel 1 (
  if exist encoder-test-error.txt type encoder-test-error.txt
  exit /b 1
)
