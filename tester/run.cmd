@echo off
setlocal
set "TESTER_DEPS=%~dp0..\.local\audio-tester-deps"
set "PYTHONPATH=%TESTER_DEPS%;%PYTHONPATH%"
python -B -c "import sounddevice" >nul 2>&1
if errorlevel 1 (
    python -m pip install --target "%TESTER_DEPS%" -r "%~dp0requirements.txt"
    if errorlevel 1 goto failed
)
python -B "%~dp0."
if errorlevel 1 goto failed
exit /b 0

:failed
echo The voice tester could not start. Check the message above and make sure Python is on PATH.
pause
exit /b 1
