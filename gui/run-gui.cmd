@echo off
cd /d "%~dp0"
python qcc_uart_gui.py
if errorlevel 1 pause
