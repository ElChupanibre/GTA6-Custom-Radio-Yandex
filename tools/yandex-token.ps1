# Gets a Yandex Music OAuth token through Yandex's device login and optionally saves it in yandex.ini.
#
# Easiest: copy this tools folder into the runner folder, next to its plugins folder, and run
#   tools\Get-Yandex-Token.cmd
# It finds the installed plugins\gta6-custom-radio\yandex.ini by itself, so no path is needed.
# With a custom layout, pass the file (or drag yandex.ini onto Get-Yandex-Token.cmd):
#   powershell -ExecutionPolicy Bypass -File tools\yandex-token.ps1 -Ini "<runner>\plugins\gta6-custom-radio\yandex.ini"
# (-FindOnly prints the auto-detected path and exits; it does not contact Yandex.)
#
# The token is the same one the Yandex Music app uses. Keep it private: it gives access to the account's music.
param([string]$Ini = "", [switch]$FindOnly)

$ErrorActionPreference = "Stop"

# A runner folder contains VISE (xinput1_4.dll / vise_core.dll) and its plugins folder.
function Test-RunnerFolder([string]$dir) {
    if (-not $dir -or -not (Test-Path -LiteralPath $dir -PathType Container)) { return $false }
    foreach ($name in @("xinput1_4.dll", "vise_core.dll", "vise-bundle.json", "vise.ini")) {
        if (Test-Path -LiteralPath (Join-Path $dir $name) -PathType Leaf) { return $true }
    }
    return $false
}

function Find-YandexIni {
    $roots = @()
    $scriptDir = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Path }
    if ($scriptDir) {
        # Normal install: <runner>\tools\yandex-token.ps1 -> look in <runner>\plugins\gta6-custom-radio.
        $roots += (Split-Path -Parent $scriptDir)
        # If the script was copied into the plugin folder, accept that folder too.
        if ((Split-Path -Leaf $scriptDir) -eq "gta6-custom-radio") {
            $own = Join-Path $scriptDir "yandex.ini"
            if (Test-Path -LiteralPath $own -PathType Leaf) { return $own }
        }
    }
    $cwd = (Get-Location).Path
    if ($cwd) { $roots += $cwd }
    if ((Split-Path -Leaf $cwd) -eq "gta6-custom-radio") {
        $own = Join-Path $cwd "yandex.ini"
        if (Test-Path -LiteralPath $own -PathType Leaf) { return $own }
    }
    foreach ($root in ($roots | Select-Object -Unique)) {
        if (-not (Test-RunnerFolder $root)) { continue }
        $data = Join-Path $root "plugins\gta6-custom-radio"
        if (Test-Path -LiteralPath $data -PathType Container) { return (Join-Path $data "yandex.ini") }
    }
    return ""
}

if ($Ini) {
    if (Test-Path -LiteralPath $Ini -PathType Container) { $Ini = Join-Path $Ini "yandex.ini" }
} else {
    $Ini = Find-YandexIni
}
if ($FindOnly) {
    if ($Ini) { Write-Host $Ini } else { Write-Host "yandex.ini not found automatically." }
    exit 0
}
if (-not $Ini) {
    Write-Host "yandex.ini was not found automatically."
    Write-Host "Copy the tools folder next to the runner's plugins folder (so the path starts like <runner>\tools),"
    Write-Host "or pass the file explicitly:  tools\yandex-token.ps1 -Ini <path to yandex.ini>"
    if ([Environment]::UserInteractive -and -not [Console]::IsInputRedirected) {
        $answer = Read-Host "Path to yandex.ini (leave empty to only show the token)"
        if ($answer) { $Ini = $answer.Trim().Trim('"') }
        if ($Ini -and (Test-Path -LiteralPath $Ini -PathType Container)) { $Ini = Join-Path $Ini "yandex.ini" }
    }
}
if ($Ini) { Write-Host "yandex.ini: $Ini" }
# Windows PowerShell 5.1 may still default to older TLS versions: allow TLS 1.2 (and 1.3 where the OS has it).
try { [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12 } catch { }
try { [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls13 } catch { }
$clientId = "23cabbbdc6cd418abb4b39c32c41195d"      # the official Android app's public OAuth client
$clientSecret = "53bc75238f0c4d08a118e51fe9203300"
$deviceId = -join ((48..57) + (65..90) + (97..122) | Get-Random -Count 10 | ForEach-Object { [char]$_ })

function Get-ErrorBody($err) {
    if ($err.ErrorDetails -and $err.ErrorDetails.Message) { return $err.ErrorDetails.Message }
    try {
        $response = $err.Exception.Response
        if ($response) {
            $stream = $response.GetResponseStream()
            if ($stream) { return (New-Object System.IO.StreamReader($stream)).ReadToEnd() }
        }
    } catch { }
    return "$($err.Exception.Message)"
}

$form = "client_id=" + [uri]::EscapeDataString($clientId) +
        "&device_id=" + [uri]::EscapeDataString($deviceId) +
        "&device_name=" + [uri]::EscapeDataString("GTA6 Custom Radio")
Write-Host "Asking Yandex for a device code..."
$code = Invoke-RestMethod -Method Post -Uri "https://oauth.yandex.ru/device/code" -ContentType "application/x-www-form-urlencoded" -Body $form
if (-not $code.device_code) { Write-Host "Yandex didn't give a device code. Use the browser link in yandex.ini instead."; exit 1 }

$verification = if ($code.verification_url) { $code.verification_url } else { $code.verification_uri }
Write-Host ""
Write-Host "Open  $verification"
Write-Host "and enter the code:  $($code.user_code)"
Write-Host ""
$deadline = (Get-Date).AddSeconds([int]$code.expires_in)
$interval = [int]$code.interval
if ($interval -lt 1) { $interval = 5 }
$token = $null
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Seconds $interval
    $form = "grant_type=device_code&code=" + [uri]::EscapeDataString($code.device_code) +
            "&client_id=" + [uri]::EscapeDataString($clientId) +
            "&client_secret=" + [uri]::EscapeDataString($clientSecret)
    try {
        $answer = Invoke-RestMethod -Method Post -Uri "https://oauth.yandex.ru/token" -ContentType "application/x-www-form-urlencoded" -Body $form
        if ($answer.access_token) { $token = $answer.access_token; break }
    } catch {
        $body = Get-ErrorBody $_
        if ($body -match "authorization_pending") { continue }
        if ($body -match "slow_down") { $interval += 5; continue }
        Write-Host "Yandex answered: $body"
        exit 1
    }
}
if (-not $token) { Write-Host "The code expired before it was confirmed. Run the script again."; exit 1 }
Write-Host "Got a token."
Write-Host $token

if ($Ini) {
    $lines = @()
    if (Test-Path -LiteralPath $Ini) { $lines = @(Get-Content -LiteralPath $Ini -Encoding UTF8) }
    $found = $false
    for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($lines[$i] -match "^\s*token\s*=") { $lines[$i] = "token=$token"; $found = $true; break }
    }
    if (-not $found) { $lines += "token=$token" }
    Set-Content -LiteralPath $Ini -Value $lines -Encoding UTF8
    Write-Host ""
    Write-Host "Saved the token in $Ini. Restart the game."
} else {
    Write-Host ""
    Write-Host "Put it in yandex.ini next to radio.ini as:"
    Write-Host "    token=$token"
    Write-Host "then restart the game. (Run this script with -Ini <path to yandex.ini> to save it there.)"
}
