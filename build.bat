@echo off
setlocal
pushd "%~dp0" || exit /b 1
set "PYTHON=python"
if exist ".venv\Scripts\python.exe" set "PYTHON=.venv\Scripts\python.exe"
"%PYTHON%" -m PyInstaller --noconfirm --windowed --onefile --name DnyManager --icon img/dfy.jpg --add-data "main.qml;." --add-data "svg;svg" --add-data "img;img" --collect-all PySide6 qml_ui.py
set "RESULT=%ERRORLEVEL%"
popd
exit /b %RESULT%
