# Launch the Windows player with per-sample and per-frame logging enabled.
#
# The GUI writes nothing by default: --stats and --trace are only honoured on
# the command line. This wrapper starts dist/Windows/3DS-Live.exe with both,
# into a timestamped folder under live/build/runs/, so a handheld run can be
# compared frame by frame afterwards.
#
#   .\scripts\run-player-trace.ps1
#   .\scripts\run-player-trace.ps1 -ExtraArgs '--fixed-rate','--jpeg-quality','40'
#
# Then stop the player normally and analyse with:
#   python scripts/analyze-top-delivery.py <live-stats.txt> <trace.jsonl>

[CmdletBinding()]
param(
    # Player executable. Defaults to the packaged build.
    [string]$Player,
    # Directory for stats.jsonl and trace.jsonl. Defaults to live/build/runs/<time>.
    [string]$OutputDirectory,
    # Extra player arguments, passed as separate strings.
    [string[]]$ExtraArgs = @(),
    # Print the resolved command without starting anything.
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
if (!$Player) { $Player = Join-Path $repo 'dist\Windows\3DS-Live.exe' }
if (!(Test-Path -LiteralPath $Player)) {
    throw "Player not found: $Player (use -Player to point at 3DS-Live.exe)"
}
if (!$OutputDirectory) {
    $OutputDirectory = Join-Path $repo ("live\build\runs\" + (Get-Date -Format 'yyyyMMdd-HHmmss'))
}
New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null

$stats = Join-Path $OutputDirectory 'stats.jsonl'
$trace = Join-Path $OutputDirectory 'trace.jsonl'
$arguments = @('--stats', "`"$stats`"", '--trace', "`"$trace`"") + $ExtraArgs

Write-Host "player: $Player"
Write-Host "stats:  $stats"
Write-Host "trace:  $trace"
if ($DryRun) {
    Write-Host ("command: `"{0}`" {1}" -f $Player, ($arguments -join ' '))
    return
}

Start-Process -FilePath $Player -ArgumentList $arguments -WorkingDirectory (Split-Path $Player -Parent) | Out-Null
Write-Host 'Player started. Stop it normally when the run is over, then read the two files above.'
