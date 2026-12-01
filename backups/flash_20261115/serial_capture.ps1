# Read-only capture of the ESP32 serial log (COM3, 115200) for N seconds, timestamped.
# Sends nothing. Opening the port may reset the board (CH343 auto-reset) - harmless.
param([int]$Seconds = 120, [string]$Port = 'COM3')
$dir = 'D:\WIRELESS-PC\backups\flash_20261115'
$log = Join-Path $dir ("serial_{0}.log" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
$sp = New-Object System.IO.Ports.SerialPort $Port, 115200, ([System.IO.Ports.Parity]::None), 8, ([System.IO.Ports.StopBits]::One)
$sp.DtrEnable = $false
$sp.RtsEnable = $false
$sp.ReadTimeout = 500
$sp.NewLine = "`n"
try { $sp.Open() } catch { "Could not open $Port : $($_.Exception.Message)"; exit 2 }
$end = (Get-Date).AddSeconds($Seconds)
try {
  while ((Get-Date) -lt $end) {
    try {
      $line = $sp.ReadLine().TrimEnd("`r")
      $out = '[{0}] {1}' -f (Get-Date -Format 'HH:mm:ss.fff'), $line
      Add-Content -Path $log -Value $out -Encoding utf8
      $out
    } catch [TimeoutException] { }
  }
} finally { $sp.Close(); $sp.Dispose() }
"log: $log"
