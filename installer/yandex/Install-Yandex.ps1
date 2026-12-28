param(
    [string]$Runner = "",
    [string]$SourceRoot = "",
    [switch]$SkipToken
)

$ErrorActionPreference = "Stop"
$dataName = "gta6-custom-radio"

trap {
    Write-Host ""
    Write-Host "Ошибка: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}

$source = if ($SourceRoot) { (Resolve-Path -LiteralPath $SourceRoot).Path } else { $PSScriptRoot }
$srcPlugins = Join-Path $source "plugins"
$srcAsi = Join-Path $srcPlugins "$dataName.asi"
$srcData = Join-Path $srcPlugins $dataName
$srcTools = Join-Path $source "tools"
$tokenScript = Join-Path $srcTools "yandex-token.ps1"

if (-not (Test-Path -LiteralPath $srcAsi -PathType Leaf) -or
    -not (Test-Path -LiteralPath $srcData -PathType Container)) {
    Write-Host "Не найдены файлы плагина рядом с установщиком." -ForegroundColor Red
    Write-Host "Распакуйте весь архив и запустите Install-Yandex.cmd из его папки."
    exit 1
}

if (-not $Runner) {
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    $dialog.Description = "Выберите папку раннера GTA (там, где лежат xinput1_4.dll и папка plugins, например C:\vodka)"
    $dialog.ShowNewFolderButton = $false
    if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) {
        Write-Host "Установка отменена."
        exit 0
    }
    $Runner = $dialog.SelectedPath
}

if (-not (Test-Path -LiteralPath $Runner -PathType Container)) {
    Write-Host "Папка не найдена: $Runner" -ForegroundColor Red
    exit 1
}
$Runner = (Resolve-Path -LiteralPath $Runner).Path

$hasVise = $false
foreach ($marker in @("xinput1_4.dll", "vise_core.dll", "vise-bundle.json", "vise.ini")) {
    if (Test-Path -LiteralPath (Join-Path $Runner $marker) -PathType Leaf) { $hasVise = $true; break }
}
if (-not $hasVise) {
    Write-Host "В выбранной папке не найден VISE." -ForegroundColor Red
    Write-Host "Выберите папку раннера, куда установлен VISE (там есть xinput1_4.dll и папка plugins)."
    exit 1
}

$plugins = Join-Path $Runner "plugins"
if (-not (Test-Path -LiteralPath $plugins -PathType Container)) {
    New-Item -ItemType Directory -Force -Path $plugins | Out-Null
}
$data = Join-Path $plugins $dataName
New-Item -ItemType Directory -Force -Path $data | Out-Null

Write-Host "Устанавливаю в: $Runner"

# Plugin binary.
Copy-Item -LiteralPath $srcAsi -Destination (Join-Path $plugins "$dataName.asi") -Force

# Settings the user already has: never overwrite them.
$preserve = @("radio.ini", "yandex.ini", "logo.png")
function Copy-PluginData([string]$from, [string]$to) {
    New-Item -ItemType Directory -Force -Path $to | Out-Null
    Get-ChildItem -LiteralPath $from -Recurse -File | ForEach-Object {
        $relative = $_.FullName.Substring($from.Length).TrimStart("\")
        $destination = Join-Path $to $relative
        if (($preserve -contains $relative) -and (Test-Path -LiteralPath $destination -PathType Leaf)) { return }
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destination) | Out-Null
        Copy-Item -LiteralPath $_.FullName -Destination $destination -Force
    }
}
Copy-PluginData $srcData $data

# Helper that finds yandex.ini without a path when it lives in <runner>\tools.
if (Test-Path -LiteralPath $srcTools -PathType Container) {
    $tools = Join-Path $Runner "tools"
    New-Item -ItemType Directory -Force -Path $tools | Out-Null
    foreach ($name in @("yandex-token.ps1", "Get-Yandex-Token.cmd")) {
        $file = Join-Path $srcTools $name
        if (Test-Path -LiteralPath $file -PathType Leaf) {
            Copy-Item -LiteralPath $file -Destination (Join-Path $tools $name) -Force
        }
    }
}

# licences and source pointer next to the settings
foreach ($name in @("README.txt", "LICENSE", "LICENSE-NativeUI.txt", "LICENSE-MinHook.txt", "SOURCE.txt")) {
    $file = Join-Path $source $name
    if (Test-Path -LiteralPath $file -PathType Leaf) {
        Copy-Item -LiteralPath $file -Destination (Join-Path $data $name) -Force
    }
}

$iniPath = Join-Path $data "yandex.ini"
if (-not (Test-Path -LiteralPath $iniPath -PathType Leaf)) {
    Set-Content -LiteralPath $iniPath -Value "token=`nliked=1`nplaylist=*`ncache_mb=2048`n" -Encoding UTF8
}

$token = ""
if (Test-Path -LiteralPath $iniPath -PathType Leaf) {
    $line = Select-String -LiteralPath $iniPath -Pattern "^\s*token\s*=" | Select-Object -First 1
    if ($line) { $token = ($line.Line -replace "^\s*token\s*=\s*", "").Trim() }
}

Write-Host ""
Write-Host "Плагин установлен: $data"
if ($token) {
    Write-Host "Токен Яндекс Музыки уже есть — ничего вводить не нужно."
} elseif (-not $SkipToken) {
    $answer = Read-Host "Получить токен Яндекс Музыки сейчас? [Д/н; Enter = да]"
    if ($answer -notmatch "^(н|n|нет|no)$") {
        $installedScript = Join-Path (Join-Path $Runner "tools") "yandex-token.ps1"
        if (Test-Path -LiteralPath $installedScript -PathType Leaf) {
            Write-Host ""
            & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $installedScript -Ini $iniPath
            if ($LASTEXITCODE -ne 0) {
                Write-Host "Токен не сохранён. Позже запустите tools\Get-Yandex-Token.cmd." -ForegroundColor Yellow
            }
        } else {
            Write-Host "Скрипт получения токена не найден. Запустите tools\Get-Yandex-Token.cmd из архива с параметром -Ini `"$iniPath`"." -ForegroundColor Yellow
        }
    } else {
        Write-Host "Хорошо. Позже запустите tools\Get-Yandex-Token.cmd — путь вводить не нужно."
    }
}

if (-not $token) {
    Write-Host ""
    Write-Host "Токен также можно получить позже:"
    Write-Host "  $Runner\tools\Get-Yandex-Token.cmd"
    Write-Host "  (или перетащить yandex.ini на этот файл)"
}
Write-Host ""
Write-Host "Готово. Запустите игру и выберите на радиоколесе «Яндекс Музыка»."
