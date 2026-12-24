param(
    [string]$GameDir = '',
    [switch]$IncludeConfigAndLog
)

$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($GameDir)) {
    $Candidates = @(
        'C:\Program Files (x86)\Steam\steamapps\common\STAR WARS Battlefront',
        'C:\Program Files\EA Games\STAR WARS Battlefront',
        'C:\Program Files (x86)\Origin Games\STAR WARS Battlefront',
        'C:\Games\STAR WARS Battlefront 2015',
        'C:\Games\STAR WARS Battlefront'
    )
    foreach ($c in $Candidates) {
        if (Test-Path (Join-Path $c 'starwarsbattlefront.exe')) {
            $GameDir = $c
            break
        }
    }
}

if ([string]::IsNullOrWhiteSpace($GameDir) -or -not (Test-Path $GameDir)) {
    throw "Game directory not found. Pass -GameDir '<path to your STAR WARS Battlefront folder>'."
}

$targets = @((Join-Path $GameDir 'dinput8.dll'))
if ($IncludeConfigAndLog) {
    $targets += (Join-Path $GameDir 'swbfvr.ini')
    $targets += (Join-Path $GameDir 'swbfvr.log')
    $targets += (Join-Path $GameDir 'swbfvr.prev.log')
}

foreach ($t in $targets) {
    if (Test-Path $t) {
        Remove-Item -Path $t -Force
        Write-Host "Removed $t" -ForegroundColor Yellow
    } else {
        Write-Host "Not present: $t" -ForegroundColor DarkGray
    }
}
