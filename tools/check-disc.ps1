# "1 Check my disc.cmd": looks at your dumps, says what they are and whether they are whole, and writes down where disc 1 (and discs 2 and 3) lie.
# Reads only; the one file it writes is discs.ini beside the start files.
param([string]$Path = '')
$ErrorActionPreference = 'Stop'
$home0 = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'common.ps1')
Load-DiscCheck
Write-Host ''
Write-Host 'Checking your disc' -ForegroundColor Cyan
Write-Host $PalOnly
Write-Host 'Only a dump that you made yourself, from a disc that you own.'
Write-Host ''
$bad = Bad-Place $home0; if ($bad) { Write-Host $bad -ForegroundColor Yellow; Write-Host '' }
$found = @()
if ($Path) { $found = Find-Gdi $Path } else { $found = Find-Gdi (Join-Path $home0 'my discs') }
while (-not $found) {
    Write-Host 'I found no dump in the folder "my discs".'
    Write-Host 'Put the folder of your dump in there and start this again, or drag your .gdi file (or its folder)'
    Write-Host 'into this window now and press Enter. Enter alone ends this.'
    $p = Read-Host 'Dump'
    $p = "$p".Trim().Trim('"').Trim("'")
    if (-not $p) { exit 1 }
    $found = Find-Gdi $p
}
$good = @{}; $other = ''
foreach ($g in $found) {
    Write-Host ('Dump: ' + $g) -ForegroundColor Cyan
    $np = Not-Pal ([DiscCheck]::Header($g)); if ($np) { Write-Host ('  ' + $np) -ForegroundColor Yellow; Write-Host ''; $other = $np; continue }
    $script:last = -10
    $say = [Action[int]] { param($n) if ($n -ge $script:last + 10) { $script:last = $n; Write-Host ("  reading it: {0} %`r" -f $n) -NoNewline } }
    $r = [DiscCheck]::Check($g, $say)
    Write-Host '                              '
    Show-Disc $r
    if ($r.Known -and $r.Whole -and $r.Disc -ge 1 -and $r.Disc -le 3 -and -not $good.ContainsKey($r.Disc)) { $good[$r.Disc] = $r.Gdi }
    Write-Host ''
}
if ($good.ContainsKey(1)) {
    Save-Discs $good
    Write-Host 'RESULT: this is the disc this project is made for, and your dump of it is whole.' -ForegroundColor Green
    if ($good.ContainsKey(2) -and $good.ContainsKey(3)) { Write-Host 'Discs 2 and 3 are there too, so the whole game can be played.' }
    else { Write-Host 'Without discs 2 and 3 the game can be played as far as disc 1 goes. You can add them later: put them into "my discs" and start this again.' }
    Write-Host 'Go on with "2 Build the game".'
    exit 0
}
Write-Host 'RESULT: no dump here that this project can use.' -ForegroundColor Yellow
if ($other) { Write-Host $PalOnly -ForegroundColor Yellow; exit 2 }
Write-Host 'So far it knows one release only: the European Shenmue, MK-5105950, version V1.001, disc 1.'
Write-Host 'Please compare the numbers above with what is printed on your disc, and open an issue on GitHub with them (never with the dump).'
exit 2
