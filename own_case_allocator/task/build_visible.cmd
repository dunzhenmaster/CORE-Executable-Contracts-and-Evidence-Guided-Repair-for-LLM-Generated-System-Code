@echo off
gcc -std=c11 -Wall -Wextra -O1 allocator.c test_visible.c -o test_visible.exe
if errorlevel 1 exit /b 1
test_visible.exe
