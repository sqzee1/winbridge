@echo off
rem basic.bat - WinBridge cmd.exe test script (run with: cmd /c basic.bat alpha beta)
echo script: %~nx0
echo args: [%1] [%2] [%*]
set NAME=WinBridge
echo hello %NAME%
set /a X=6*7
echo X=%X%
set /a X+=8
echo X+8=%X%
if "%NAME%"=="WinBridge" echo if-equal ok
if /i "%NAME%"=="winbridge" (echo if-icase ok) else (echo if-icase FAIL)
if not defined UNDEFINED_VAR echo not-defined ok
if 10 GTR 9 echo numeric GTR ok
if 10 GTR 9 (
    echo multi-line block ok
    echo   second line of the block
)
call :sub one "two words"
echo after call errorlevel=%errorlevel%
cd /d %TEMP%
if exist wbscript rd /s /q wbscript
md wbscript\nested
cd wbscript
echo line1> file.txt
echo line2>> file.txt
type file.txt
copy file.txt copy.txt
ren copy.txt renamed.txt
dir /b
if exist renamed.txt echo exist ok
del renamed.txt
if not exist renamed.txt echo del ok
for %%i in (a b c) do echo for %%i
for /l %%n in (1,2,7) do echo range %%n
for %%f in (*.txt) do echo file %%f
"%WBTEST_BIN%\child.exe" args from cmd
"%WBTEST_BIN%\child.exe" exit 3
echo child errorlevel=%errorlevel%
"%WBTEST_BIN%\child.exe" exit 0 && echo and-ok
"%WBTEST_BIN%\child.exe" exit 1 || echo or-ok
echo piped text| "%WBTEST_BIN%\child.exe" upper
"%WBTEST_BIN%\child.exe" args redirected > out.txt
type out.txt
"%WBTEST_BIN%\child.exe" upper < file.txt
"%WBTEST_BIN%\child.exe" system
"%WBTEST_BIN%\child.exe" popen
setlocal
set NAME=inside
echo setlocal: %NAME%
endlocal
echo endlocal: %NAME%
setlocal enabledelayedexpansion
set V=1
for %%i in (x) do (set V=2& echo delayed: !V!)
endlocal
nosuchcommand 2> err.txt
echo not-found errorlevel=%errorlevel%
start /wait "title" cmd.exe /c exit 7
echo start /wait errorlevel=%errorlevel%
start /b nosuchprog.exe 2> err.txt
echo start missing errorlevel=%errorlevel%
reg add HKCU\Software\WbScript /v Name /d "two words" /f > err.txt
reg add HKCU\Software\WbScript\Sub /ve /t REG_DWORD /d 0x10 /f > err.txt
reg query HKCU\Software\WbScript /v Name
reg query HKCU\Software\WbScript\Sub
reg delete HKCU\Software\WbScript /f > err.txt
reg query HKCU\Software\WbScript 2> err.txt
echo reg deleted errorlevel=%errorlevel%
cd ..
rd /s /q wbscript
if not exist wbscript echo cleanup ok
echo done
exit /b 0

:sub
echo sub: [%1] [%~2]
exit /b 2
