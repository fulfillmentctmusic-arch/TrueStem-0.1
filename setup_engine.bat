@echo off
rem Requires Python 3.11 (python.org)
py -3.11 -m venv "%USERPROFILE%\TrueStem\venv" || goto fail
set PIP="%USERPROFILE%\TrueStem\venv\Scripts\python.exe" -m pip
where nvidia-smi >nul 2>nul
if %errorlevel%==0 (
  %PIP% install torch torchvision torchaudio --index-url https://download.pytorch.org/whl/cu121 || goto fail
  %PIP% install "audio-separator[gpu]" || goto fail
) else (
  %PIP% install "audio-separator[cpu]" || goto fail
)
%PIP% install demucs || goto fail
copy /Y "%~dp0live_engine.py" "%USERPROFILE%\TrueStem\" || goto fail
winget install -e --id Gyan.FFmpeg
echo DONE - restart your computer, then open Studio One
pause
exit /b 0
:fail
echo INSTALL FAILED
pause
