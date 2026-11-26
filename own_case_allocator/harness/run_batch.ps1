$ErrorActionPreference = 'Continue'

$variants = @()
$variants += Get-ChildItem -Path '..\runs\*\allocator.c' -ErrorAction SilentlyContinue
$variants += Get-ChildItem -Path '..\variants\*.c' -ErrorAction SilentlyContinue
if (Test-Path -LiteralPath '..\task\allocator.c') {
    $variants += Get-Item -LiteralPath '..\task\allocator.c'
}

if ($variants.Count -eq 0) {
    Write-Output 'no allocator.c variants found under ../runs or ../task'
    exit 0
}

foreach ($v in $variants) {
    $label = if ($v.FullName -match 'task\\allocator.c$') { 'task' }
             elseif ($v.FullName -match 'variants\\.*\.c$') { $v.BaseName }
             else { $v.Directory.Name }
    $exe = Join-Path $env:TEMP ("alloc_" + $label + "_hidden.exe")

    $null = & gcc -std=c11 -Wall -Wextra -O1 -I '..\task' $v.FullName test_hidden.c -o $exe 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Output ("{0,-8} COMPILE_FAIL" -f $label)
        continue
    }

    $out = & $exe 2>&1
    $fails = @($out | Select-String '^\[FAIL\]')
    if ($fails.Count -eq 0) {
        $passes = @($out | Select-String '^\[PASS\]').Count
        Write-Output ("{0,-8} PASS {1}/7" -f $label, $passes)
    } else {
        $names = ($fails | ForEach-Object { ($_.ToString() -split ':')[0] -replace '\[FAIL\]\s*', '' }) -join ', '
        Write-Output ("{0,-8} FAIL {1} -> {2}" -f $label, $fails.Count, $names)
    }

    Remove-Item -LiteralPath $exe -Force -ErrorAction SilentlyContinue
}
