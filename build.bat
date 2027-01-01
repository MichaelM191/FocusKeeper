@echo off
rem Builds FocusKeeper.exe (single portable file). Needs Visual Studio C++ tools.
setlocal
cd /d "%~dp0"
set "VC=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build"
set "F=/nologo /O2 /MT /EHsc /W3 /std:c++17 /DUNICODE /D_UNICODE"
if not exist obj mkdir obj

setlocal
call "%VC%\vcvarsamd64_x86.bat" >nul || exit /b 1
cl %F% /Foobj\hook32.obj src\hook.cpp /LD /Fe:obj\hook32.dll /link /EXPORT:FkHookProc=_FkHookProc@12 || exit /b 1
cl %F% /Foobj\helper32.obj src\helper32.cpp /Fe:obj\helper32.exe /link /SUBSYSTEM:WINDOWS || exit /b 1
cl %F% /Foobj\probe32.obj test\probe.cpp /Fe:obj\fkprobe32.exe /link /SUBSYSTEM:WINDOWS || exit /b 1
endlocal

setlocal
call "%VC%\vcvars64.bat" >nul || exit /b 1
cl %F% /Foobj\hook64.obj src\hook.cpp /LD /Fe:obj\hook64.dll || exit /b 1
cl %F% /Foobj\probe64.obj test\probe.cpp /Fe:obj\fkprobe64.exe /link /SUBSYSTEM:WINDOWS || exit /b 1
> obj\res.rc echo 101 10 "hook64.dll"
>> obj\res.rc echo 102 10 "hook32.dll"
>> obj\res.rc echo 103 10 "helper32.exe"
pushd obj
rc /nologo res.rc || exit /b 1
popd
cl %F% /Foobj\main.obj src\main.cpp obj\res.res /Fe:FocusKeeper.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED || exit /b 1
endlocal
echo Built FocusKeeper.exe
