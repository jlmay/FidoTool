@echo off
setlocal enabledelayedexpansion

echo ============================================================
echo  FidoTool - FIDO2 HID 测试工具 构建脚本
echo  技术栈: Win32 + DirectX11 + Dear ImGui
echo ============================================================
echo.

:: 检查 ImGui 源码是否存在
set IMGUI_DIR=D:\WorkBuddyWork\imgui\imgui-master
if not exist "%IMGUI_DIR%\imgui.h" (
    echo [ERROR] 未找到 ImGui 源码: %IMGUI_DIR%
    echo 请确认 imgui-master 路径正确
    pause
    exit /b 1
)
echo [OK] ImGui 源码: %IMGUI_DIR%

:: 查找 MSBuild
set MSBUILD=
for %%v in (2022 2019 2017) do (
    for %%e in (Enterprise Professional Community BuildTools) do (
        set "CANDIDATE=C:\Program Files\Microsoft Visual Studio\%%v\%%e\MSBuild\Current\Bin\MSBuild.exe"
        if exist "!CANDIDATE!" (
            if "!MSBUILD!"=="" set "MSBUILD=!CANDIDATE!"
        )
    )
)

:: 也尝试 VS 2019 旧路径
if "%MSBUILD%"=="" (
    for %%e in (Enterprise Professional Community BuildTools) do (
        set "CANDIDATE=C:\Program Files (x86)\Microsoft Visual Studio\2019\%%e\MSBuild\Current\Bin\MSBuild.exe"
        if exist "!CANDIDATE!" (
            if "!MSBUILD!"=="" set "MSBUILD=!CANDIDATE!"
        )
    )
)

if "%MSBUILD%"=="" (
    echo [ERROR] 未找到 MSBuild，请安装 Visual Studio 2017/2019/2022
    echo 或手动在 Visual Studio 中打开 FidoTool.sln 编译
    pause
    exit /b 1
)
echo [OK] MSBuild: %MSBUILD%

:: 执行 Release 构建
echo.
echo [BUILD] 开始 Release x64 编译...
"%MSBUILD%" "%~dp0FidoTool.sln" /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal

if %ERRORLEVEL% NEQ 0 (
    echo.
    echo [FAIL] 编译失败，错误码: %ERRORLEVEL%
    echo 请在 Visual Studio 中打开 FidoTool.sln 查看详细错误信息
    pause
    exit /b %ERRORLEVEL%
)

echo.
echo [OK] 编译成功！
echo 可执行文件位置: %~dp0..\x64\Release\FidoTool.exe
echo.

:: 询问是否运行
set /p RUN="是否立即运行? (y/N): "
if /i "%RUN%"=="y" (
    start "" "%~dp0..\x64\Release\FidoTool.exe"
)

endlocal
