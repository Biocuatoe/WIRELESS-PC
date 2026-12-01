<#
.SYNOPSIS
  Finds YOUR numeric Telegram user id so the ESP32 can be told whom to obey.

.DESCRIPTION
  1. Asks for the bot token with a HIDDEN prompt (it is never printed or saved).
  2. Asks Telegram which people recently wrote to your bot.
  3. Prints ONLY the numeric user id(s) -- never the token, never names or messages.

  Before running: open your bot in Telegram and send it any message (for example "hi")
  from YOUR OWN account. Then run this script.

  This script only READS (getUpdates). It does not confirm/consume any updates, change
  the bot, or touch the ESP32. Delete it after provisioning if you like: the ESP32
  firmware does not need it.

  Do NOT run it while the ESP32 is already running with this bot's token and has
  Telegram access: two programs polling one bot conflict (HTTP 409). Provision the
  ESP32 first AFTER you have the id, or clear it with provision_telegram.ps1 -Clear.

.PARAMETER ApiBase
  Telegram API base URL. Leave the default. (Only changed by the offline self-test.)

.PARAMETER TokenFromEnv
  Name of an environment variable that holds the token, instead of the hidden prompt.
  For automation/self-test only; the prompt is safer for normal use.
#>
[CmdletBinding()]
param(
  [string]$ApiBase = 'https://api.telegram.org',
  [string]$TokenFromEnv = ''
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

function Test-TgToken([string]$Token) {
  # 5-12 digits, ':', 30-64 of [A-Za-z0-9_-]   (same rule as the firmware)
  return $Token -match '^[0-9]{5,12}:[A-Za-z0-9_-]{30,64}$'
}

function Read-HiddenText([string]$Prompt) {
  $secure = Read-Host -Prompt $Prompt -AsSecureString
  $bstr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure)
  try { return [Runtime.InteropServices.Marshal]::PtrToStringBSTR($bstr) }
  finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr); $secure.Dispose() }
}

# Returns a hashtable id -> number of messages seen, from a decoded getUpdates reply.
function Get-SenderIds($Reply) {
  $ids = @{}
  foreach ($u in @($Reply.result)) {
    $msg = $null
    if ($u.PSObject.Properties['message']) { $msg = $u.message }
    if ($null -eq $msg) { continue }
    if (-not $msg.PSObject.Properties['from'] -or -not $msg.PSObject.Properties['chat']) { continue }
    if ($msg.chat.type -ne 'private') { continue }
    if ($msg.from.is_bot) { continue }
    $id = [string]$msg.from.id
    if ($id -notmatch '^[0-9]{1,15}$') { continue }
    if ($ids.ContainsKey($id)) { $ids[$id] += 1 } else { $ids[$id] = 1 }
  }
  return $ids
}

function Main {
  try { [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12 } catch { }

  $token = ''
  if ($TokenFromEnv -ne '') {
    $token = [Environment]::GetEnvironmentVariable($TokenFromEnv)
  } else {
    $token = Read-HiddenText 'Bot token from @BotFather (input is hidden)'
  }
  $token = ([string]$token).Trim()
  if (-not (Test-TgToken $token)) {
    Write-Host 'That does not look like a bot token (expected digits, a colon, then letters/digits).'
    Write-Host 'Nothing was sent. Copy the whole token from @BotFather and try again.'
    $token = $null
    exit 2
  }

  $reply = $null
  try {
    # The URL contains the token; it is never printed, logged or put in an error message.
    $reply = Invoke-RestMethod -Method Get -Uri "$ApiBase/bot$token/getUpdates?timeout=0&limit=100&allowed_updates=%5B%22message%22%5D" -TimeoutSec 20
  } catch {
    $code = $null
    try { $code = [int]$_.Exception.Response.StatusCode } catch { }
    $token = $null
    switch ($code) {
      401 { Write-Host 'Telegram says the token is not valid (401). Check it, or create a new one in @BotFather (/token).' }
      409 { Write-Host 'Telegram reports a conflict (409): another program is already polling this bot (maybe the ESP32).'
            Write-Host 'Stop it first, or clear the ESP32 with provision_telegram.ps1 -Clear, then retry.' }
      default {
        if ($null -ne $code) { Write-Host "Telegram request failed (HTTP $code)." }
        else { Write-Host 'Could not reach Telegram. Check this PC''s Internet connection and try again.' }
      }
    }
    exit 3
  }
  $token = $null

  if (-not $reply.ok) {
    Write-Host 'Telegram returned an error reply. Nothing found.'
    exit 3
  }

  $ids = Get-SenderIds $reply
  if ($ids.Count -eq 0) {
    Write-Host 'No messages found. Open your bot in Telegram, send it "hi" from YOUR account, then run this again.'
    exit 1
  }
  Write-Host ''
  foreach ($id in ($ids.Keys | Sort-Object)) {
    Write-Host ("Telegram user id: {0}   ({1} message(s) received from this id)" -f $id, $ids[$id])
  }
  if ($ids.Count -gt 1) {
    Write-Host ''
    Write-Host 'More than one person has written to your bot. Use only the id of YOUR OWN account.'
    Write-Host '(Anyone who finds your bot can message it; only the id you provision is ever obeyed.)'
  }
  Write-Host ''
  Write-Host 'Next: run  tools\provision_telegram.ps1  and enter this id when asked.'
}

if ($MyInvocation.InvocationName -ne '.') { Main }
