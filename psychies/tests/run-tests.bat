@echo off
rem Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
rem Builds and runs the offline tests (MSVC + the clang-cl of the ninja-release build; no game, no Steam needed).
setlocal
if not defined VCVARS for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
call "%VCVARS%" >nul 2>nul
where cl >nul 2>nul || (echo No Visual Studio C++ tools found: set VCVARS to your vcvars64.bat & exit /b 1)
cd /d "%~dp0..\.."
if not exist stage\tests mkdir stage\tests
set CLF=/nologo /std:c++20 /EHsc /W4 /wd4100 /Isrc /Isrc\net\online /Fostage\tests\
cl %CLF% /Isrc\net\protocol /Festage\tests\test_online_order.exe psychies\tests\test_online_order.cpp || exit /b 1
stage\tests\test_online_order.exe || exit /b 1
cl %CLF% /Isrc\net\protocol /Festage\tests\test_callouts.exe psychies\tests\test_callouts.cpp || exit /b 1
stage\tests\test_callouts.exe || exit /b 1
cl %CLF% /Festage\tests\test_log.exe psychies\tests\test_log.cpp || exit /b 1
stage\tests\test_log.exe || exit /b 1
cl %CLF% /Festage\tests\test_voxqueue.exe psychies\tests\test_voxqueue.cpp || exit /b 1
stage\tests\test_voxqueue.exe || exit /b 1
cl %CLF% /Festage\tests\test_lobby.exe psychies\tests\test_lobby.cpp || exit /b 1
cl %CLF% /Festage\tests\test_link.exe psychies\tests\test_link.cpp || exit /b 1
cl %CLF% /Festage\tests\test_gui2list.exe psychies\tests\test_gui2list.cpp || exit /b 1
cl %CLF% /Festage\tests\test_encvote.exe psychies\tests\test_encvote.cpp || exit /b 1
cl %CLF% /Festage\tests\test_barrier.exe psychies\tests\test_barrier.cpp || exit /b 1
cl %CLF% /Festage\tests\test_pose.exe psychies\tests\test_pose.cpp || exit /b 1
cl %CLF% /Festage\tests\test_animbase.exe psychies\tests\test_animbase.cpp || exit /b 1
cl %CLF% /Festage\tests\test_hurtguard.exe psychies\tests\test_hurtguard.cpp || exit /b 1
cl %CLF% /Festage\tests\test_downed.exe psychies\tests\test_downed.cpp || exit /b 1
cl %CLF% /Festage\tests\test_downed_hud.exe psychies\tests\test_downed_hud.cpp || exit /b 1
cl %CLF% /Festage\tests\test_downedanim.exe psychies\tests\test_downedanim.cpp || exit /b 1
rem borrowed-character run gate
rem src\coop\nrunlock.cpp with its game calls stubbed (psychies\tests\nrunlock-stubs first on the include path)
cl /Ipsychies\tests\nrunlock-stubs %CLF% /Festage\tests\test_nrgate.exe psychies\tests\test_nrgate.cpp src\coop\nrunlock.cpp || exit /b 1
cl %CLF% /Festage\tests\test_nrlook.exe psychies\tests\test_nrlook.cpp || exit /b 1
rem SafeRW / CopyJointName built EXACTLY like winmm.dll (the build's own clang-cl, /EHsc /O2, lld-link):
rem clang's SEH only guards calls, so an MSVC build of the same code would not show that bug.
set CLANGCL=
for /f "tokens=2 delims==" %%a in ('findstr /b "CMAKE_CXX_COMPILER:" build-ninja-release\CMakeCache.txt') do set CLANGCL=%%a
if not defined CLANGCL set CLANGCL=clang-cl
for /f "tokens=2 delims==" %%a in ('findstr /b "CMAKE_LINKER:" build-ninja-release\CMakeCache.txt') do set "PATH=%%~dpa;%PATH%"
"%CLANGCL%" /nologo /c /EHsc /O2 /Ob2 /DNDEBUG -clang:-std=c++23 -MT -fno-strict-aliasing /GR- /Isrc /Fostage\tests\test_seh.obj psychies\tests\test_seh.cpp || exit /b 1
lld-link /nologo /SUBSYSTEM:CONSOLE /OUT:stage\tests\test_seh.exe stage\tests\test_seh.obj || exit /b 1
rem the real anim hooks (src\net\anim\anim-hooks.cpp, built like winmm.dll) while the heap moves the characters between our ticks
"%CLANGCL%" /nologo /c /EHsc /O2 /Ob2 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS -clang:-std=c++23 -MT -fno-strict-aliasing /GR- /Ipsychies\tests\anim-stubs /Isrc /Isrc\net\base /Isrc\net\protocol /Isrc\net\online /Isrc\net\match /Isrc\net\anim /Isrc\net\game /Isrc\net\ui /Fostage\tests\test_animmove.obj psychies\tests\test_animmove.cpp || exit /b 1
lld-link /nologo /SUBSYSTEM:CONSOLE /OUT:stage\tests\test_animmove.exe stage\tests\test_animmove.obj || exit /b 1
rem the receive side against a partner with a changed build: real net-steam.cpp, net-transport.cpp and anim-codec.cpp, fake Steam
"%CLANGCL%" /nologo /c /EHsc /O2 /Ob2 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS -clang:-std=c++23 -MT -fno-strict-aliasing /GR- /Ipsychies\tests\anim-stubs /Isrc /Isrc\net\base /Isrc\net\protocol /Isrc\net\online /Isrc\net\match /Isrc\net\anim /Isrc\net\game /Isrc\net\ui /Fostage\tests\test_untrusted.obj psychies\tests\test_untrusted.cpp || exit /b 1
lld-link /nologo /SUBSYSTEM:CONSOLE /OUT:stage\tests\test_untrusted.exe stage\tests\test_untrusted.obj || exit /b 1
stage\tests\test_lobby.exe || exit /b 1
stage\tests\test_link.exe || exit /b 1
stage\tests\test_gui2list.exe || exit /b 1
stage\tests\test_encvote.exe || exit /b 1
stage\tests\test_barrier.exe || exit /b 1
stage\tests\test_pose.exe || exit /b 1
stage\tests\test_animbase.exe || exit /b 1
stage\tests\test_hurtguard.exe || exit /b 1
stage\tests\test_downed.exe || exit /b 1
stage\tests\test_downed_hud.exe || exit /b 1
stage\tests\test_downedanim.exe || exit /b 1
stage\tests\test_nrgate.exe || exit /b 1
stage\tests\test_nrlook.exe || exit /b 1
stage\tests\test_seh.exe || exit /b 1
stage\tests\test_animmove.exe || exit /b 1
stage\tests\test_untrusted.exe || exit /b 1
