<#
  Offline self-test for tools\get_telegram_user_id.ps1 and tools\provision_telegram.ps1.
  No real token, no COM port, no Internet: a fake serial port object and a local mock
  "Telegram" HTTP server on 127.0.0.1 are used. The token-shaped value is made up at run
  time. Run:   powershell -NoProfile -ExecutionPolicy Bypass -File tests\tools_selftest.ps1
#>
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$idScript = Join-Path $root 'tools\get_telegram_user_id.ps1'
$provScript = Join-Path $root 'tools\provision_telegram.ps1'
$script:fail = 0
$script:count = 0
function Check([bool]$cond, [string]$what) {
  $script:count++
  if ($cond) { Write-Host "  PASS  $what" } else { Write-Host "  FAIL  $what"; $script:fail++ }
}

$fakeToken = '123456789' + ':' + ('T' * 35)          # shape only; not a real token
$wrongToken = '987654321' + ':' + ('W' * 35)

Write-Host '[1] Both scripts parse'
foreach ($s in $idScript, $provScript) {
  $errs = $null; $tokens = $null
  [void][System.Management.Automation.Language.Parser]::ParseFile($s, [ref]$tokens, [ref]$errs)
  Check ($errs.Count -eq 0) ("parses: " + (Split-Path $s -Leaf))
}

Write-Host '[2] provision_telegram.ps1: validation + protocol (fake serial port)'
. $provScript   # dot-sourced: loads functions only, does not run Main
Check (Test-TgToken $fakeToken) 'valid token shape accepted'
Check (-not (Test-TgToken '123:abc')) 'short token rejected'
Check (-not (Test-TgToken ($fakeToken + '!'))) 'token with bad character rejected'
Check (-not (Test-TgToken '')) 'empty token rejected'
Check (Test-TgUserId '1234567890') 'numeric user id accepted'
Check (-not (Test-TgUserId '@someone')) '@username rejected'
Check (-not (Test-TgUserId '0')) 'zero rejected'
Check (-not (Test-TgUserId '-12')) 'negative rejected'
Check (-not (Test-TgUserId '1234567890123456')) '16-digit id rejected'

function New-FakePort([hashtable]$Replies) {
  $p = New-Object PSObject
  $global:FakeQueue = New-Object System.Collections.Queue
  $global:FakeWritten = New-Object System.Collections.ArrayList
  $global:FakeReplies = $Replies
  Add-Member -InputObject $p -MemberType ScriptMethod -Name WriteLine -Value {
    param($line)
    [void]$global:FakeWritten.Add($line)
    $key = ($line -split ' ')[0]
    if ($global:FakeReplies.ContainsKey($key)) {
      foreach ($r in $global:FakeReplies[$key]) { $global:FakeQueue.Enqueue($r) }
    }
  }
  Add-Member -InputObject $p -MemberType ScriptMethod -Name ReadLine -Value {
    if ($global:FakeQueue.Count -eq 0) { Start-Sleep -Milliseconds 50; return $null }
    return $global:FakeQueue.Dequeue()
  }
  return $p
}

$fake = New-FakePort @{
  'TGPING'   = @('ets Jun  8 2016 boot noise', 'TGPONG')
  'TGSET'    = @('TGSET OK')
  'TGSTATUS' = @('TGSTATUS configured=yes user=1234567890 phase=wait-wifi')
}
$out = (Invoke-Provision $fake $fakeToken '1234567890' 5000 *>&1 | Out-String)
$setLines = @($global:FakeWritten | Where-Object { $_ -like 'TGSET *' })
Check ($setLines.Count -eq 1 -and $setLines[0] -eq "TGSET $fakeToken 1234567890") 'sends exactly one well-formed TGSET line'
Check ($out -match 'Stored') 'reports success'
Check (-not $out.Contains($fakeToken)) 'token is NOT in the script output'
Check ($out -match 'user id: 1234567890') 'shows the stored user id'
Check (-not ($out -match 'boot noise')) 'serial boot noise is not echoed'

$fake = New-FakePort @{ 'TGPING' = @('TGPONG'); 'TGSET' = @('TGSET ERR format') }
$out = (Invoke-Provision $fake $fakeToken '1234567890' 5000 *>&1 | Out-String)
Check ($out -match 'rejected' -and -not $out.Contains($fakeToken)) 'firmware format error reported without leaking the token'

$fake = New-FakePort @{ 'TGPING' = @('TGPONG'); 'TGSET' = @('TGSET ERR store') }
$out = (Invoke-Provision $fake $fakeToken '1234567890' 5000 *>&1 | Out-String)
Check ($out -match 'could not store' -and -not $out.Contains($fakeToken)) 'flash error reported without leaking the token'

$fake = New-FakePort @{}
$sw = [Diagnostics.Stopwatch]::StartNew()
$result = Invoke-Provision $fake $fakeToken '1234567890' 1500 *>&1
$sw.Stop()
Check (($result | Out-String) -match 'did not answer') 'silent device -> clear message'
Check ($sw.ElapsedMilliseconds -lt 6000) 'silent device -> bounded wait'
Check (@($global:FakeWritten | Where-Object { $_ -like 'TGSET *' }).Count -eq 0) 'no TGSET is sent when the device never answered'

Write-Host '[3] get_telegram_user_id.ps1: parsing'
. $idScript
$sample = @'
{"ok":true,"result":[
 {"update_id":1,"message":{"message_id":1,"from":{"id":1234567890,"is_bot":false,"first_name":"Owner"},"chat":{"id":1234567890,"type":"private"},"date":1,"text":"hi"}},
 {"update_id":2,"message":{"message_id":2,"from":{"id":1234567890,"is_bot":false,"first_name":"Owner"},"chat":{"id":1234567890,"type":"private"},"date":2,"text":"again"}},
 {"update_id":3,"message":{"message_id":3,"from":{"id":555000111,"is_bot":false,"first_name":"Stranger"},"chat":{"id":555000111,"type":"private"},"date":3,"text":"yo"}},
 {"update_id":4,"message":{"message_id":4,"from":{"id":777,"is_bot":false,"first_name":"G"},"chat":{"id":-100123,"type":"supergroup"},"date":4,"text":"group"}},
 {"update_id":5,"message":{"message_id":5,"from":{"id":888,"is_bot":true,"first_name":"B"},"chat":{"id":888,"type":"private"},"date":5,"text":"bot"}},
 {"update_id":6,"edited_message":{"message_id":3,"date":6,"chat":{"id":1,"type":"private"},"text":"x"}}
]}
'@
$ids = Get-SenderIds ($sample | ConvertFrom-Json)
Check ($ids.Count -eq 2) 'only private, non-bot senders are listed'
Check ($ids['1234567890'] -eq 2 -and $ids['555000111'] -eq 1) 'message counts per id'
Check (-not $ids.ContainsKey('777') -and -not $ids.ContainsKey('888')) 'group and bot senders ignored'

Write-Host '[4] get_telegram_user_id.ps1: end to end against a local mock Telegram'
$tcp = New-Object Net.Sockets.TcpListener ([Net.IPAddress]::Loopback), 0
$tcp.Start(); $mockPort = $tcp.LocalEndpoint.Port; $tcp.Stop()
$job = Start-Job -ArgumentList $mockPort, $fakeToken, $sample -ScriptBlock {
  param($p, $goodToken, $body)
  $l = New-Object Net.HttpListener
  $l.Prefixes.Add("http://127.0.0.1:$p/")
  $l.Start()
  for ($i = 0; $i -lt 3; $i++) {
    $ctx = $l.GetContext()
    $path = $ctx.Request.Url.AbsolutePath
    if ($path -eq "/bot$goodToken/getUpdates") { $ctx.Response.StatusCode = 200; $text = $body }
    else { $ctx.Response.StatusCode = 401; $text = '{"ok":false,"error_code":401,"description":"Unauthorized"}' }
    $bytes = [Text.Encoding]::UTF8.GetBytes($text)
    $ctx.Response.ContentType = 'application/json'
    $ctx.Response.OutputStream.Write($bytes, 0, $bytes.Length)
    $ctx.Response.Close()
  }
  $l.Stop()
}
Start-Sleep -Milliseconds 800
$env:TGSELFTEST_TOKEN = $fakeToken
$o1 = (& powershell -NoProfile -ExecutionPolicy Bypass -File $idScript -ApiBase "http://127.0.0.1:$mockPort" -TokenFromEnv TGSELFTEST_TOKEN 2>&1 | Out-String)
Check ($o1 -match 'Telegram user id: 1234567890') 'prints the numeric user id'
Check ($o1 -match 'Telegram user id: 555000111' -and $o1 -match 'More than one person') 'warns when several people wrote to the bot'
Check (-not $o1.Contains($fakeToken) -and -not ($o1 -match 'Owner|Stranger|hi\b|again')) 'output contains no token, names or message text'
$env:TGSELFTEST_TOKEN = $wrongToken
$o2 = (& powershell -NoProfile -ExecutionPolicy Bypass -File $idScript -ApiBase "http://127.0.0.1:$mockPort" -TokenFromEnv TGSELFTEST_TOKEN 2>&1 | Out-String)
Check ($o2 -match '401' -and -not $o2.Contains($wrongToken) -and -not ($o2 -match 'bot\d')) 'HTTP 401 -> friendly message, token/URL not echoed'
$env:TGSELFTEST_TOKEN = 'not-a-token'
$o3 = (& powershell -NoProfile -ExecutionPolicy Bypass -File $idScript -ApiBase "http://127.0.0.1:$mockPort" -TokenFromEnv TGSELFTEST_TOKEN 2>&1 | Out-String)
Check ($o3 -match 'does not look like a bot token' -and -not $o3.Contains('not-a-token')) 'malformed token rejected locally, nothing sent, value not echoed'
Remove-Item Env:\TGSELFTEST_TOKEN
Stop-Job $job -ErrorAction SilentlyContinue; Remove-Job $job -Force -ErrorAction SilentlyContinue

Write-Host ''
Write-Host ("{0} checks, {1} failed" -f $script:count, $script:fail)
if ($script:fail -gt 0) { exit 1 }
