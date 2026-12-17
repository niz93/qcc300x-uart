@echo off
cd /d "%~dp0"
python -m pip install --target vendor -r requirements.txt
python qcc_uart_gui.py --selftest
pause
