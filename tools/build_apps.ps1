# Compile apps\*.c en disk\Apps\*.elf sous Windows.
# A lancer dans « ESP-IDF 5.5 PowerShell » (le compilateur xtensa-esp32s3-elf-gcc doit etre dans le PATH).
#   .\tools\build_apps.ps1            # toutes les applis
#   .\tools\build_apps.ps1 MonApp     # une seule (apps\MonApp.c)
param([string]$Only = "")
Set-Location (Join-Path $PSScriptRoot "..")
New-Item -ItemType Directory -Force disk\Apps | Out-Null
$cc = "xtensa-esp32s3-elf-gcc"
$strip = "xtensa-esp32s3-elf-strip"
Get-ChildItem apps\*.c | Where-Object { $_.BaseName -ne "crt" -and ($Only -eq "" -or $_.BaseName -eq $Only) } | ForEach-Object {
    $name = $_.BaseName
    $out = "disk\Apps\$name.elf"
    & $cc -Os -Wall -mlongcalls -fPIC -shared -nostartfiles -nostdlib -e bevel_entry `
        -fdata-sections -ffunction-sections "-Wl,--gc-sections" -fvisibility=hidden `
        "-Wl,--strip-all" "-Wl,--strip-debug" -Iapps apps\crt.c $_.FullName -lgcc -o $out
    if ($LASTEXITCODE -ne 0) { exit 1 }
    & $strip --strip-unneeded --remove-section=.comment --remove-section=.dynamic `
        --remove-section=.xt.lit --remove-section=.xt.prop --remove-section=.xtensa.info $out
    "{0,-16} {1,6} octets" -f "$name.elf", (Get-Item $out).Length
}
