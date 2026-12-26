@echo off
setlocal
title eBPF Latency Observer - local monitor
wsl.exe -d Ubuntu --cd /home/seby7/Proiect_EBF -- python3 -B dashboard/session.py --overlay "%~dp0overlay.ps1" %*
exit /b %errorlevel%
