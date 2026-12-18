# Compile le firmware Bevel OS sous Windows et, si on donne un port, le flasher.
# A lancer dans « ESP-IDF 5.5 PowerShell », depuis n'importe quel dossier :
#   .\tools\build_firmware.ps1                 # compile seulement
#   .\tools\build_firmware.ps1 -Port COM5      # compile puis flashe (carte branchee sur le port COM, pas AUX)
#   .\tools\build_firmware.ps1 -Clean          # repart de zero (a faire si la compilation se comporte bizarrement)
param([string]$Port = "", [switch]$Clean)
Set-Location (Join-Path $PSScriptRoot "..")
if ($Clean) { idf.py fullclean }
idf.py build
if ($LASTEXITCODE -ne 0) { Write-Host "La compilation a echoue." -ForegroundColor Red; exit 1 }
# fichier unique a flasher a l'offset 0x0 (bootloader + table des partitions + firmware)
python -m esptool --chip esp32s3 merge_bin -o build\bevel-os-merged.bin --flash_mode dio --flash_size 16MB --flash_freq 80m `
    0x0 build\bootloader\bootloader.bin 0x8000 build\partition_table\partition-table.bin 0x10000 build\vga_os.bin
Write-Host "Fichier pret : build\bevel-os-merged.bin" -ForegroundColor Green
if ($Port -ne "") {
    idf.py -p $Port -b 921600 flash
}
