@echo off
set PATH=C:\msys64\ucrt64\bin;%PATH%
g++ -mwindows -O2 -std=c++17 -static -o adaptive_demo.exe adaptive_demo.cpp -lpsapi
if errorlevel 1 (
  echo Build failed.
  exit /b 1
)
echo Built adaptive_demo.exe
