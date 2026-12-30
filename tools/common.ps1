# What the steps share. Windows PowerShell 5.1, nothing else is needed for step 1.
$ProgressPreference = 'SilentlyContinue'
# Paths are taken as they are everywhere (a [ in a folder's name is a pattern for PowerShell otherwise).
function Make-Dir([string]$p) { [void][IO.Directory]::CreateDirectory($p) }
function Copy-One([string]$from, [string]$to) { [IO.File]::Copy($from, $to, $true) }
function Load-DiscCheck {
    if (-not ('DiscCheck' -as [type])) { Add-Type -TypeDefinition ([IO.File]::ReadAllText((Join-Path $PSScriptRoot 'DiscCheck.cs'))) -Language CSharp }
}
# What is wrong with the place this folder lies in, or nothing. Tried: letters of other languages, blanks, ' [ ] ( ) . - _ + in the way work; a & does not, and the rest was not tried.
function Bad-Place([string]$p) {
    if ($p.Length -gt 110) { return "This folder lies too deep: the way to it is $($p.Length) letters long, and Windows' tools stop at about 110 here. Please move the whole folder, for example to C:\Shenmue, and start again." }
    $m = [regex]::Match($p.Substring(2), "[^\p{L}\p{M}\p{N} \\\-_.()\[\]'+]")
    if ($m.Success) { return "The way to this folder has the sign $($m.Value) in it, and the build tools can't cope with that. Please move the whole folder, for example to C:\Shenmue, and start again." }
    return ''
}
# every .gdi in a folder and the folders below it, or the one file
function Find-Gdi([string]$p) {
    if (-not $p -or -not (Test-Path -LiteralPath $p)) { return @() }
    $i = Get-Item -LiteralPath $p
    if (-not $i.PSIsContainer) { if ($i.Extension -ieq '.gdi') { return @($i.FullName) } else { return @() } }
    return @(Get-ChildItem -LiteralPath $p -Recurse -File -Filter *.gdi | Sort-Object FullName | ForEach-Object { $_.FullName })
}
function Region-Name([string]$r) {
    $n = @(); if ($r -match 'J') { $n += 'Japan' }; if ($r -match 'U') { $n += 'America' }; if ($r -match 'E') { $n += 'Europe' }
    if ($n) { '{0} ({1})' -f $r, ($n -join ', ') } else { $r }
}
# One sentence for a disc of another region, or nothing. The header names the regions a disc is for: J, U, E.
$PalOnly = 'Only the European (PAL) Shenmue works for now. The American and Japanese versions come later.'
function Not-Pal($r) { if ($r.Product -and $r.Region -notmatch 'E') { return 'This disc is for ' + (Region-Name $r.Region) + '. ' + $PalOnly }; return '' }
function Show-Disc($r) {
    if ($r.Product) {
        $d = $r.Date; if ($d.Length -ge 8) { $d = '{0}-{1}-{2}' -f $d.Substring(0, 4), $d.Substring(4, 2), $d.Substring(6, 2) }
        Write-Host ('  title            ' + $r.Title)
        Write-Host ('  product number   ' + $r.Product)
        Write-Host ('  region           ' + (Region-Name $r.Region))
        Write-Host ('  version          ' + $r.Version + ' of ' + $d)
        Write-Host ('  disc             ' + $r.Disc + ' of ' + $r.Discs)
    }
    if ($r.Whole) { Write-Host '  the dump         whole: every file is there, and every sector''s own checksum is right' }
    else { Write-Host '  the dump         NOT in order:' -ForegroundColor Yellow; foreach ($f in $r.Faults) { Write-Host ('                   - ' + $f) } }
    if ($r.Known) { Write-Host '  this project     knows this release' }
    elseif ($r.Product -eq [DiscCheck]::KnownProduct -and $r.Disc -eq 4) { Write-Host '  this project     does not use this disc (Shenmue Passport is not part of it)' }
    elseif ($r.Product) { Write-Host '  this project     does NOT know this release' -ForegroundColor Yellow }
}
# discs.ini in the main folder: the start program takes disc 1 from it, and the game finds discs 2 and 3 in it when it asks for them. A dump inside this folder is written as a way from here.
function Save-Discs($good) {
    $home0 = Split-Path -Parent $PSScriptRoot
    $t = @('; Where your discs are. Written by Shenmue.exe; it asks again when they are not there any more.')
    foreach ($n in ($good.Keys | Sort-Object)) {
        $p = $good[$n]; if ($p.StartsWith($home0 + '\', [StringComparison]::OrdinalIgnoreCase)) { $p = $p.Substring($home0.Length + 1) }
        $t += "[disc $n]"; $t += "Disc=$n"; $t += "GDI=$p"
    }
    [IO.File]::WriteAllLines((Join-Path $home0 'discs.ini'), $t, (New-Object Text.UTF8Encoding($false)))
}
function Read-Disc1 {
    $home0 = Split-Path -Parent $PSScriptRoot; $ini = Join-Path $home0 'discs.ini'
    if (-not (Test-Path -LiteralPath $ini)) { return $null }
    $d = 0
    foreach ($l in [IO.File]::ReadAllLines($ini)) {
        if ($l -match '^Disc=(\d)') { $d = [int]$Matches[1] }
        if ($d -eq 1 -and $l -match '^GDI=(.+)$') { $p = $Matches[1].Trim(); if (-not [IO.Path]::IsPathRooted($p)) { $p = Join-Path $home0 $p }; return $p }
    }
    return $null
}
