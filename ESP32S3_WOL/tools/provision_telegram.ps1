<#
.SYNOPSIS
  Stores the Telegram bot token and your numeric Telegram user id inside the ESP32
  (in its flash/NVS) over the USB cable. Nothing is written to any file on this PC.

.DESCRIPTION
  * The token is typed at a HIDDEN prompt. It is never printed, logged or saved.
  * Optionally checks the token with Telegram first (getMe) so typos are caught.
  * Talks to the firmware with a tiny line protocol (TGPING / TGSET / TGSTATUS /
    TGCLEAR). It does NOT flash, erase or reset anything on purpose.
  * Opening the serial port can make the ESP32 reboot (CH343 auto-reset). That is normal;
    the script waits for the firmware to answer.
  * Close the Arduino IDE Serial Monitor (or any other program using the port) first.

.PARAMETER Port       Serial port of the ESP32 (default COM3).
.PARAMETER Baud       Serial speed (default 115200).
.PARAMETER Clear      Erase the stored token/user id (revocation helper).
.PARAMETER Status     Only show whether credentials are stored (never shows the token).
.PARAMETER SkipVerify Do not contact Telegram to check the token before storing it.
.PARAMETER TokenFromEnv / UserIdFromEnv
  Environment variable names holding the values (automation/self-test only).
#>
[CmdletBinding()]
param(
  [string]$Port = 'COM3',
  [int]$Baud = 115200,
  [switch]$Clear,
  [switch]$Status,
  [switch]$SkipVerify,
  [string]$TokenFromEnv = '',
  [string]$UserIdFromEnv = '',
  [string]$ApiBase = 'https://api.telegram.org'
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

function Test-TgToken([string]$Token) {
  return $Token -match '^[0-9]{5,12}:[A-Za-z0-9_-]{30,64}$'
}

function Test-TgUserId([string]$Id) {
  return ($Id -match '^[0-9]{1,15}$') -and ([int64]$Id -gt 0)
}

function Read-HiddenText([string]$Prompt) {
  $secure = Read-Host -Prompt $Prompt -AsSecureString
  $bstr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure)
  try { return [Runtime.InteropServices.Marshal]::PtrToStringBSTR($bstr) }
  finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr); $secure.Dispose() }
}

# Reads lines from $SerialPort until one starts with $Prefix (other lines, e.g. the boot
# log, are discarded WITHOUT being printed). Returns the line, or $null on timeout.
function Wait-SerialLine($SerialPort, [string]$Prefix, [int]$TimeoutMs) {
  $deadline = [DateTime]::UtcNow.AddMilliseconds($TimeoutMs)
  while ([DateTime]::UtcNow -lt $deadline) {
    try {
      $line = $SerialPort.ReadLine()
    } catch {
      # A read timeout is normal (nothing arrived yet). The real SerialPort throws a bare
      # TimeoutException; wrappers (e.g. a test double) may nest it. Anything else is real.
      $ex = $_.Exception
      if ($ex -is [TimeoutException] -or $ex.InnerException -is [TimeoutException]) { continue }
      throw
    }
    if ($null -ne $line) {
      $line = $line.Trim()
      if ($line.StartsWith($Prefix)) { return $line }
    }
  }
  return $null
}

# Waits until the firmware answers TGPING (it may be rebooting because the port opened).
function Connect-Device($SerialPort, [int]$TotalMs = 30000) {
  $deadline = [DateTime]::UtcNow.AddMilliseconds($TotalMs)
  while ([DateTime]::UtcNow -lt $deadline) {
    $SerialPort.WriteLine('TGPING')
    if ($null -ne (Wait-SerialLine $SerialPort 'TGPONG' 700)) { return $true }
  }
  return $false
}

function Invoke-DeviceCommand($SerialPort, [string]$Command, [string]$ReplyPrefix, [int]$TimeoutMs = 6000) {
  $SerialPort.WriteLine($Command)
  return Wait-SerialLine $SerialPort $ReplyPrefix $TimeoutMs
}

function Show-DeviceStatus($SerialPort) {
  $reply = Invoke-DeviceCommand $SerialPort 'TGSTATUS' 'TGSTATUS'
  if ($null -eq $reply) { Write-Host 'The ESP32 did not report its status.'; return }
  if ($reply -match 'configured=yes user=([0-9]+)') {
    Write-Host ("ESP32 has credentials stored. Authorized Telegram user id: {0}. (The token is never shown.)" -f $Matches[1])
  } elseif ($reply -match 'configured=no') {
    Write-Host 'ESP32 has NO Telegram credentials stored.'
  } else {
    Write-Host 'The ESP32 sent an unexpected status reply.'
  }
}

function Test-TokenWithTelegram([string]$Token) {
  try { [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12 } catch { }
  try {
    # The URL contains the token; it is never printed.
    $r = Invoke-RestMethod -Method Get -Uri "$ApiBase/bot$Token/getMe" -TimeoutSec 20
    if ($r.ok -and $r.result.username) {
      Write-Host ("Telegram accepted the token. Bot username: @{0}" -f $r.result.username)
      return $true
    }
    return $false
  } catch {
    $code = $null
    try { $code = [int]$_.Exception.Response.StatusCode } catch { }
    if ($code -eq 401) { Write-Host 'Telegram rejected the token (401). Nothing was stored.' }
    elseif ($null -ne $code) { Write-Host "Could not verify the token (HTTP $code)." }
    else { Write-Host 'Could not reach Telegram to verify the token.' }
    return $false
  }
}

# Core of the tool, separated from the COM-port handling so it can be unit-tested with
# a fake port object.
function Invoke-Provision($SerialPort, [string]$Token, [string]$UserId, [int]$ConnectTimeoutMs = 30000) {
  Write-Host 'Waiting for the ESP32 firmware to answer (it may reboot when the port opens)...'
  if (-not (Connect-Device $SerialPort $ConnectTimeoutMs)) {
    Write-Host 'The ESP32 did not answer. Check the port, close the Serial Monitor, and make sure this firmware version is flashed.'
    return $false
  }
  $reply = Invoke-DeviceCommand $SerialPort ("TGSET {0} {1}" -f $Token, $UserId) 'TGSET'
  if ($reply -eq 'TGSET OK') {
    Write-Host 'Stored. The ESP32 will now connect to Telegram by itself.'
    Show-DeviceStatus $SerialPort
    return $true
  }
  if ($null -eq $reply) { Write-Host 'No reply from the ESP32; credentials may not be stored. Run with -Status to check.' }
  elseif ($reply -like 'TGSET ERR format*') { Write-Host 'The ESP32 rejected the token or id format. Nothing was stored.' }
  else { Write-Host 'The ESP32 could not store the credentials (flash write error).' }
  return $false
}

function Open-DevicePort([string]$Name, [int]$BaudRate) {
  $sp = New-Object System.IO.Ports.SerialPort $Name, $BaudRate, ([System.IO.Ports.Parity]::None), 8, ([System.IO.Ports.StopBits]::One)
  $sp.NewLine = "`n"
  $sp.ReadTimeout = 300
  $sp.WriteTimeout = 3000
  $sp.DtrEnable = $false
  $sp.RtsEnable = $false
  $sp.Open()
  return $sp
}

function Main {
  $sp = $null
  try {
    if ($Clear -or $Status) {
      # no secrets needed
    } else {
      $token = ''
      if ($TokenFromEnv -ne '') { $token = [Environment]::GetEnvironmentVariable($TokenFromEnv) }
      else { $token = Read-HiddenText 'Bot token from @BotFather (input is hidden)' }
      $token = ([string]$token).Trim()
      if (-not (Test-TgToken $token)) {
        Write-Host 'That does not look like a bot token (digits, a colon, then letters/digits). Nothing was sent or stored.'
        exit 2
      }
      $userId = ''
      if ($UserIdFromEnv -ne '') { $userId = [Environment]::GetEnvironmentVariable($UserIdFromEnv) }
      else { $userId = Read-Host -Prompt 'Your numeric Telegram user id (see get_telegram_user_id.ps1)' }
      $userId = ([string]$userId).Trim()
      if (-not (Test-TgUserId $userId)) {
        Write-Host 'The user id must be a positive number (digits only), not a @username. Nothing was stored.'
        exit 2
      }
      if (-not $SkipVerify) {
        if (-not (Test-TokenWithTelegram $token)) { exit 3 }
      }
    }

    try { $sp = Open-DevicePort $Port $Baud }
    catch {
      Write-Host "Could not open $Port. Is the ESP32 plugged in, and is another program (Arduino IDE Serial Monitor) using it?"
      exit 4
    }

    if ($Clear) {
      if (-not (Connect-Device $sp)) { Write-Host 'The ESP32 did not answer.'; exit 5 }
      $r = Invoke-DeviceCommand $sp 'TGCLEAR' 'TGCLEAR'
      if ($r -eq 'TGCLEAR OK') { Write-Host 'Telegram token and user id erased from the ESP32. The Wake relay keeps working.' }
      else { Write-Host 'No confirmation from the ESP32.'; exit 5 }
      return
    }
    if ($Status) {
      if (-not (Connect-Device $sp)) { Write-Host 'The ESP32 did not answer.'; exit 5 }
      Show-DeviceStatus $sp
      return
    }

    if (-not (Invoke-Provision $sp $token $userId)) { exit 5 }
    Write-Host ''
    Write-Host 'Next: in Telegram open your bot and send /start to get the dashboard.'
  }
  finally {
    $token = $null
    $userId = $null
    if ($null -ne $sp) { try { $sp.Close() } catch { } ; try { $sp.Dispose() } catch { } }
  }
}

# Dot-sourcing (used by the self-test) loads the functions without running Main.
if ($MyInvocation.InvocationName -ne '.') { Main }
