@echo off
setlocal enabledelayedexpansion

where cl >nul 2>&1
if errorlevel 1 (
    set "VCVARS="
    set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if exist "!VSWHERE!" (
        for /f "usebackq tokens=*" %%i in (`"!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
            if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
        )
    )
    if "!VCVARS!"=="" (
        for %%p in (
            "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
            "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
            "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
            "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
        ) do (
            if "!VCVARS!"=="" if exist %%~p set "VCVARS=%%~p"
        )
    )
    if "!VCVARS!"=="" (
        echo ERROR: Could not find Visual Studio x64 C++ Build Tools ^(vcvars64.bat^).
        echo Please install Visual Studio 2022 ^(Desktop development with C++^) or run this script from an "x64 Native Tools Command Prompt".
        exit /b 1
    )
    call "!VCVARS!"
    if errorlevel 1 exit /b 1
)

cd /d "%~dp0"
if not exist build mkdir build
if not exist build\imgui mkdir build\imgui
if not exist build\minhook mkdir build\minhook

echo [1/5] Assembling winhttp_proxy.asm...
ml64 /nologo /c /Fo"build\winhttp_proxy.obj" winhttp_proxy.asm
if errorlevel 1 exit /b 1

echo [2/5] Compiling MinHook...
cl /nologo /c /MP /O2 /MT /DNDEBUG /W3 /Ithird_party\minhook /Fo"build\minhook\\" ^
    third_party\minhook\buffer.c ^
    third_party\minhook\hook.c ^
    third_party\minhook\trampoline.c ^
    third_party\minhook\hde\hde64.c
if errorlevel 1 exit /b 1

echo [3/5] Compiling Dear ImGui (Win32 + DX11 + DX12)...
cl /nologo /c /MP /O2 /MT /EHsc /DNDEBUG /W3 /std:c++17 /DIMGUI_IMPL_WIN32_DISABLE_GAMEPAD ^
    /Ithird_party\imgui /Ithird_party\imgui\backends /Fo"build\imgui\\" ^
    third_party\imgui\imgui.cpp ^
    third_party\imgui\imgui_draw.cpp ^
    third_party\imgui\imgui_tables.cpp ^
    third_party\imgui\imgui_widgets.cpp ^
    third_party\imgui\backends\imgui_impl_win32.cpp ^
    third_party\imgui\backends\imgui_impl_dx11.cpp ^
    third_party\imgui\backends\imgui_impl_dx12.cpp
if errorlevel 1 exit /b 1

echo [4/5] Compiling mod sources...
cl /nologo /c /MP /O2 /MT /EHsc /DNDEBUG /W3 /std:c++17 ^
    /Ithird_party\imgui /Ithird_party\imgui\backends /Ithird_party\minhook /Fo"build\\" ^
    main.cpp gui.cpp overlay.cpp render_hook.cpp
if errorlevel 1 exit /b 1

echo [5/5] Linking winhttp.dll...
link /nologo /DLL /DEF:winhttp.def /OUT:"build\winhttp.dll" ^
    build\main.obj build\gui.obj build\overlay.obj build\render_hook.obj build\winhttp_proxy.obj ^
    build\minhook\buffer.obj build\minhook\hook.obj build\minhook\trampoline.obj build\minhook\hde64.obj ^
    build\imgui\imgui.obj build\imgui\imgui_draw.obj build\imgui\imgui_tables.obj build\imgui\imgui_widgets.obj ^
    build\imgui\imgui_impl_win32.obj build\imgui\imgui_impl_dx11.obj build\imgui\imgui_impl_dx12.obj ^
    kernel32.lib user32.lib gdi32.lib ole32.lib dxgi.lib d3dcompiler.lib
if errorlevel 1 exit /b 1

echo BUILD SUCCEEDED: build\winhttp.dll
