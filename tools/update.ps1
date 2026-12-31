# Keeps this copy up to date. "Shenmue.exe" uses it at every start; switch it off with "auto_update = off" in game\data\settings.ini.
#   -Check   asks GitHub for the list of releases of this project; ends with 10 when there is a newer one (its number goes to build\update.txt). Sends nothing but that question.
#   -Go      loads that release's source, builds it from your own disc in the folder "new", tries it, and only then puts it in place. What was there before goes to "version before".
# Your discs, memory card, settings, soundtrack and recordings are not touched. If anything goes wrong, your version stays as it is.
param([switch]$Check, [switch]$Go)
$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'
$top = Split-Path -Parent $PSScriptRoot; $build = Join-Path $top 'build'; $new = Join-Path $top 'new'; $old = Join-Path $top 'version before'; $note = Join-Path $build 'update.txt'; $tries = Join-Path $build 'update-failed.txt'
$api = 'https://api.github.com/repos/Kerubu/shenmue-recomp/releases?per_page=30'; $zip = 'https://github.com/Kerubu/shenmue-recomp/archive/refs/tags/{0}.zip'
if ($env:SHENMUE_UPDATE_TEST -match '^http://127\.0\.0\.1:\d+$') { $api = $env:SHENMUE_UPDATE_TEST + '/releases'; $zip = $env:SHENMUE_UPDATE_TEST + '/{0}.zip' }      # testing: only ever this PC itself
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

function Own-Version([string]$dir) {
    $m = [regex]::Match([IO.File]::ReadAllText((Join-Path $dir 'source\port\CMakeLists.txt')), 'project\(\w+ VERSION (\d+\.\d+\.\d+)')
    if (-not $m.Success) { throw 'the version of this copy is not known' }
    return [Version]$m.Groups[1].Value
}
function Get-Web([string]$url, [int]$ms, [string]$file) {       # a text, or a file with its progress
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $q = [Net.HttpWebRequest]::Create($url); $q.UserAgent = 'shenmue-recompiled-updater'; $q.Timeout = $ms; $q.ReadWriteTimeout = 30000
    $a = $q.GetResponse()
    try {
        $s = $a.GetResponseStream()
        if (-not $file) { return (New-Object IO.StreamReader($s, [Text.Encoding]::UTF8)).ReadToEnd() }
        $f = [IO.File]::Create($file); $b = New-Object byte[] 262144; $sum = 0L; $said = -1
        try {
            while (($n = $s.Read($b, 0, $b.Length)) -gt 0) {
                $f.Write($b, 0, $n); $sum += $n; if ($sum -gt 500MB) { throw 'the download is far too large' }
                $mb = [int][Math]::Floor($sum / 1MB); if ($mb -ne $said) { Write-Host ("  {0} MB      `r" -f $mb) -NoNewline; $said = $mb }
            }
        } finally { $f.Close() }
        if ($a.ContentLength -ge 0 -and $sum -ne $a.ContentLength) { throw 'the download broke off' }
        Write-Host ''
    } finally { $a.Close() }
}
function Tries-Of([string]$tag) { if (Test-Path -LiteralPath $tries) { return @([IO.File]::ReadAllLines($tries) | Where-Object { $_ -eq $tag }).Count }; return 0 }
function Drop([string]$p) { if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Recurse -Force } }

if ($Check) {
    try {
        if (Test-Path -LiteralPath (Join-Path $top '.git')) { exit 0 }      # a working copy of the source: git is in charge there
        $own = Own-Version $top; $best = $null
        foreach ($r in (Get-Web $api 4000 '' | ConvertFrom-Json)) {
            if ($r.draft -or $r.tag_name -notmatch '^v(0\.\d{1,4}\.\d{1,4})$') { continue }
            $v = [Version]$Matches[1]; if ($v -gt $own -and (-not $best -or $v -gt $best)) { $best = $v }
        }
        if (-not $best -or (Tries-Of "v$best") -ge 2) { exit 0 }      # what failed twice here is left alone; a later release is tried again
        [void][IO.Directory]::CreateDirectory($build); [IO.File]::WriteAllText($note, "v$best"); exit 10
    } catch { exit 0 }      # no internet, no answer: the game simply starts
}
if (-not $Go) { exit 0 }

$one = New-Object Threading.Mutex($false, 'Local\ShenmueRecompiledUpdate'); try { if (-not $one.WaitOne(0)) { exit 1 } } catch [Threading.AbandonedMutexException] {}
Set-Location -LiteralPath $top; [Diagnostics.Process]::GetCurrentProcess().PriorityClass = 'BelowNormal'; try { $Host.UI.RawUI.WindowTitle = 'Shenmue Recompiled: updating' } catch {}
$tag = ''; $counts = $false; $moved = New-Object Collections.ArrayList; $ok = $false
function Move-One([string]$from, [string]$to) {
    if (-not (Test-Path -LiteralPath $from)) { return }
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $to))
    for ($i = 0; ; $i++) { try { if ([IO.Directory]::Exists($from)) { [IO.Directory]::Move($from, $to) } else { [IO.File]::Move($from, $to) }; break } catch { if ($i -ge 9) { throw }; Start-Sleep -Milliseconds 500 } }      # a virus scanner may hold a new file for a moment
    [void]$moved.Add(@($from, $to))
}
try {
    $tag = [IO.File]::ReadAllText($note).Trim(); if ($tag -notmatch '^v0\.\d{1,4}\.\d{1,4}$') { throw 'the number of the update is not known' }
    Write-Host ''; Write-Host "Updating Shenmue Recompiled to $tag" -ForegroundColor Cyan
    Write-Host 'This takes a few minutes. Please leave this window open. Your saves and settings stay.'
    if ((New-Object IO.DriveInfo($top.Substring(0, 1))).AvailableFreeSpace -lt 4GB) { throw 'there is not enough room on this drive: 4 GB are needed' }
    Drop $new; [void][IO.Directory]::CreateDirectory($build)
    Write-Host ''; Write-Host 'Loading the new source from GitHub' -ForegroundColor Cyan
    $z = Join-Path $build 'update.zip'; Get-Web ($zip -f $tag) 20000 $z
    $counts = $true      # from here on a fault is one of the update, not of the internet
    $a = [IO.Compression.ZipFile]::OpenRead($z)
    try {
        foreach ($e in $a.Entries) {
            $n = $e.FullName.Replace('/', '\'); $k = $n.IndexOf('\'); if ($k -lt 0) { continue }
            $n = $n.Substring($k + 1); if (-not $n -or $n.EndsWith('\')) { continue }
            $p = [IO.Path]::GetFullPath((Join-Path $new $n)); if (-not $p.StartsWith($new + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'the download has a file outside its folder' }
            [void][IO.Directory]::CreateDirectory((Split-Path -Parent $p)); [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $p, $true)
        }
    } finally { $a.Dispose() }
    $n = 0
    foreach ($l in [IO.File]::ReadAllLines((Join-Path $new 'tools\files.txt'))) {
        if ($l -notmatch '^([0-9a-f]{40}) (\d+) (.+)$') { continue }
        $want = $Matches[1]; $f = $Matches[3]; $n++
        if ((Get-FileHash -LiteralPath (Join-Path $new $f.Replace('/', '\')) -Algorithm SHA1).Hash -ine $want) { throw "the download is not whole: $f" }
    }
    if ($n -lt 500) { throw 'the download is not whole' }
    if ("v$(Own-Version $new)" -ne $tag) { throw 'the download is not the version it should be' }
    Write-Host "  all $n files are whole"
    # its own build steps, with your discs where they are
    $t = [IO.File]::ReadAllLines((Join-Path $top 'discs.ini')) | ForEach-Object { if ($_ -match '^GDI=(.+)$' -and -not [IO.Path]::IsPathRooted($Matches[1].Trim())) { 'GDI=' + (Join-Path $top $Matches[1].Trim()) } else { $_ } }
    [IO.File]::WriteAllLines((Join-Path $new 'discs.ini'), [string[]]$t, (New-Object Text.UTF8Encoding($false)))
    $ps = Join-Path $PSHOME 'powershell.exe'
    & $ps -NoProfile -ExecutionPolicy Bypass -File (Join-Path $new 'tools\build.ps1')
    if ($LASTEXITCODE -ne 0) { if (Test-Path -LiteralPath (Join-Path $new 'build-report.txt')) { Copy-Item -LiteralPath (Join-Path $new 'build-report.txt') -Destination (Join-Path $top 'build-report.txt') -Force }; throw 'the new version could not be built (see build-report.txt)' }
    # a start of a few seconds, unseen and silent, with an empty card
    Write-Host ''; Write-Host 'Trying the new version' -ForegroundColor Cyan
    $gdi = ''; $d = 0; foreach ($l in $t) { if ($l -match '^Disc=(\d)') { $d = [int]$Matches[1] }; if ($d -eq 1 -and -not $gdi -and $l -match '^GDI=(.+)$') { $gdi = $Matches[1].Trim() } }
    $i = New-Object Diagnostics.ProcessStartInfo; $i.FileName = Join-Path $new 'game\shenmue-recompiled.exe'; $i.WorkingDirectory = Join-Path $new 'game'; $i.UseShellExecute = $false; $i.CreateNoWindow = $true
    $i.Arguments = '--window --no-audio --max-frames 600 --config config\shenmue1.toml --disc "' + $gdi + '" --vmu data\card.bin --bindings data\keys-remastered.txt'
    $i.EnvironmentVariables['DREAM_DATA_DIR'] = 'data'; $i.EnvironmentVariables['DREAM_DEVINTERP_HANDOVER'] = '0c03a080,0c0efe40'; $i.EnvironmentVariables['DREAM_WINDOW_OFFSCREEN'] = '1'; $i.EnvironmentVariables['DREAM_NO_DIALOGS'] = '1'
    $q = [Diagnostics.Process]::Start($i)
    if (-not $q.WaitForExit(90000)) { $q.Kill(); [void]$q.WaitForExit(5000); throw 'the new version did not start' }
    if ($q.ExitCode -ne 0) { throw "the new version did not start (code $($q.ExitCode))" }
    Write-Host '  it runs'
    # into place: every file or folder by a move, and back again if one of them can not be moved
    Drop $old
    $list = @(Get-ChildItem -LiteralPath $new -Force | Where-Object { $_.Name -notin 'my discs', 'audio', 'soundtrack', 'game', 'build', 'discs.ini', 'build-report.txt', 'Shenmue.ico' } | ForEach-Object { $_.Name }) + @(Get-ChildItem -LiteralPath (Join-Path $new 'game') -Force | Where-Object { $_.Name -notin 'data', 'last-run.log', 'start-said.txt' } | ForEach-Object { 'game\' + $_.Name })
    if (Test-Path -LiteralPath (Join-Path $top 'music-map.ini')) { $list = $list | Where-Object { $_ -ne 'music-map.ini' } }      # you may have changed it: yours stays
    foreach ($x in $list) {
        Move-One (Join-Path $top $x) (Join-Path $old $x); Move-One (Join-Path $new $x) (Join-Path $top $x)
    }
    $ok = $true
} catch {
    $why = $_.Exception.Message
    for ($k = $moved.Count - 1; $k -ge 0; $k--) { try { if ([IO.Directory]::Exists($moved[$k][1])) { [IO.Directory]::Move($moved[$k][1], $moved[$k][0]) } else { [IO.File]::Move($moved[$k][1], $moved[$k][0]) } } catch { $why += '; ' + $moved[$k][0] + ' could not be put back, it lies in "version before"' } }
    if ($counts -and $tag) { try { [IO.File]::AppendAllText($tries, "$tag`r`n") } catch {} }
    Write-Host ''; Write-Host "The update did not work: $why." -ForegroundColor Yellow; Write-Host 'Your version stays as it is and starts now.'
    if (-not $env:DREAM_NO_DIALOGS) { Start-Sleep -Seconds 6 }
}
try { Drop $new; foreach ($f in (Join-Path $build 'update.zip'), $note) { if (Test-Path -LiteralPath $f) { Remove-Item -LiteralPath $f -Force } } } catch {}
if ($ok) { Write-Host ''; Write-Host "Done: this is $tag now. The game starts." -ForegroundColor Green }
$one.ReleaseMutex(); $one.Dispose()
$env:SHENMUE_NO_UPDATE = '1'      # the start that follows does not ask again
Start-Process -FilePath (Join-Path $top 'Shenmue.exe') -WorkingDirectory $top
if ($ok) { exit 0 } else { exit 1 }
