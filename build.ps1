# Builds dinput8.dll (32-bit) with the Zig C compiler: python -m pip install ziglang
param([string]$Python = "python")
$root = $PSScriptRoot
$outDir = Join-Path $root "build"
New-Item -ItemType Directory -Force $outDir | Out-Null
$out = Join-Path $outDir "dinput8.dll"
& $Python -m ziglang cc -target x86-windows-gnu -shared -O2 -s -fno-omit-frame-pointer `
    -o $out "$root\src\rtf_mod.c" "$root\src\dinput8.def" -luser32 -lkernel32
if ($LASTEXITCODE -eq 0) {
    Remove-Item -LiteralPath (Join-Path $outDir "rtf_mod.lib") -ErrorAction SilentlyContinue
    Write-Host "OK -> $out"
}
