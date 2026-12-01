# Flashes ONLY the application (0x10000) of the ESP32-S3 on COM3. Bootloader, partition
# table and NVS are not touched, nothing is erased.
# Precondition: board is in download mode (hold BOOT, tap RST, release BOOT).
#   -Step all      : flash-id, read back current app (rollback copy), write new app
#   -Step write    : only write the new app (if a previous run already read back)
#   -Step rollback : write the 2026-11-11 app back
# All runs at 115200 baud so consecutive esptool runs can re-attach to the stub loader
# without a baud mismatch.
param([ValidateSet('all', 'write', 'rollback')][string]$Step = 'all')

$ErrorActionPreference = 'Continue'
$esptool = 'C:\Users\HLC\AppData\Local\Arduino15\packages\esp32\tools\esptool_py\5.2.0\esptool.exe'
$dir = 'D:\WIRELESS-PC\backups\flash_20261115'
$common = @('--chip', 'esp32s3', '--port', 'COM3', '--baud', '115200')
$newApp = Join-Path $dir 'firmware_telegram_app.bin'
$oldApp = Join-Path $dir 'rollback_app_build_20261111.bin'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$log = Join-Path $dir "flash_$stamp.log"

function Run([string]$title, [string[]]$esptoolArgs) {
  # Output goes to the host only, so the function's return value is ONLY the exit code.
  "=== $title" | Tee-Object -FilePath $log -Append | Out-Host
  & $esptool @common @esptoolArgs 2>&1 | ForEach-Object { "$_" } | Tee-Object -FilePath $log -Append | Out-Host
  $code = $LASTEXITCODE
  "exit=$code" | Tee-Object -FilePath $log -Append | Out-Host
  return [int]$code
}

if ($Step -eq 'all') {
  if ((Run 'flash-id' @('--before', 'no-reset', '--after', 'no-reset', 'flash-id')) -ne 0) {
    'RESULT: could not reach the bootloader (not in download mode?). Nothing was written.' | Tee-Object -FilePath $log -Append
    exit 10
  }
  $back = Join-Path $dir "readback_app_before_telegram_$stamp.bin"
  if ((Run 'read-flash app0' @('--before', 'no-reset', '--after', 'no-reset', 'read-flash', '0x10000', '0x140000', $back)) -ne 0) {
    'RESULT: read-back failed. Nothing was written.' | Tee-Object -FilePath $log -Append
    exit 11
  }
}
$image = if ($Step -eq 'rollback') { $oldApp } else { $newApp }
$rc = Run "write-flash $([IO.Path]::GetFileName($image)) @0x10000" @('--before', 'no-reset', '--after', 'hard-reset', 'write-flash', '-z', '--flash-mode', 'keep', '--flash-freq', 'keep', '--flash-size', 'keep', '0x10000', $image)
if ($rc -ne 0) {
  'RESULT: write failed or could not connect. The old app may be intact or partially overwritten: re-enter download mode and run -Step write (or -Step rollback).' | Tee-Object -FilePath $log -Append
  exit 12
}
'RESULT: write verified by esptool; board reset to run the new firmware.' | Tee-Object -FilePath $log -Append
exit 0
