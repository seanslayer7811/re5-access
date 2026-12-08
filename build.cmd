@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul 2>nul || exit /b 1
cd /d "%~dp0"
if not exist build mkdir build
cl /nologo /std:c++17 /EHsc /O2 /MT /W3 /DUNICODE /D_UNICODE /LD src\re5access.cpp /Fobuild\re5access.obj /Febuild\dinput8.dll /link /DEF:src\dinput8.def user32.lib ole32.lib sapi.lib psapi.lib /IMPLIB:build\dinput8.lib >build\compile.log 2>&1
if errorlevel 1 (type build\compile.log & exit /b 1)
echo Built build\dinput8.dll
