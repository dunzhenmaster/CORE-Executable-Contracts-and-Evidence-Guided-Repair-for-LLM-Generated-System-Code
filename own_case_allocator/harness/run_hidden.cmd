@echo off
if not exist "..\task\allocator.c" (
  echo ERROR: ..\task\allocator.c not found. Have the coding agent write allocator.c first.
  exit /b 1
)
gcc -std=c11 -Wall -Wextra -O1 ..\task\allocator.c test_hidden.c -o test_hidden.exe
if errorlevel 1 exit /b 1
test_hidden.exe
