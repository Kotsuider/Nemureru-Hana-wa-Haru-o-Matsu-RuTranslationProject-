@echo off
setlocal
rem Run from an x86 Native Tools Command Prompt for Visual Studio.
pushd "%~dp0"
cl /nologo /LD /MT /O2 /EHsc /Iminhook\include version.cpp install-registry.cpp locale-launch.cpp minhook\src\buffer.c minhook\src\hook.c minhook\src\trampoline.c minhook\src\hde\hde32.c /link advapi32.lib gdi32.lib /DEF:version.def /OUT:version.dll
set "buildStatus=%errorlevel%"
popd
exit /b %buildStatus%
