@echo off
"C:\Users\Administrator\AppData\Local\Python\pythoncore-3.14-64\python.exe" -m PyInstaller --noconfirm --windowed --onefile --name DnyManager --icon img/dfy.jpg --add-data "main.qml;." --add-data "svg;svg" --add-data "img;img" --collect-all PySide6 qml_ui.py
echo.
echo Build done, exe in dist\DnyManager.exe
pause
