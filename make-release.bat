@echo off
rem Makes a NuMC3DS release: clean build, signed update files and the full zip, all in build\releases\v<build>.
rem   make-release.bat                                     asks for the build number and the patch notes
rem   make-release.bat --build 2336 --notes notes.txt      asks nothing
rem Needs MSYS2 in C:\msys64 with devkitPro (3ds-dev), and in UCRT64: gcc, ffmpeg, python, python-numpy,
rem python-pyelftools. The signing key is read from %USERPROFILE%\NuMC3DS-keys\update-key.pem, or from the path in
rem NUMC3DS_UPDATE_KEY. Never put the key in the repository.
setlocal
if not exist C:\msys64\ucrt64\bin\python.exe (
    echo Python was not found in C:\msys64\ucrt64. Install MSYS2 and the packages listed in this file.
    if "%~1"=="" pause
    exit /b 1
)
set "PATH=C:\msys64\ucrt64\bin;C:\msys64\usr\bin;%PATH%"
C:\msys64\ucrt64\bin\python.exe -I "%~dp0build\tools\make_update.py" publish %*
set RESULT=%errorlevel%
if "%~1"=="" pause
exit /b %RESULT%
