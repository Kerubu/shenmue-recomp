# "2 Build the game.cmd": makes the game on this PC, out of the source in this folder and your own dump. Everything it makes lies in "build" and "game" beside the start files.
# It downloads nothing, installs nothing, sends nothing and needs no administrator rights.
param([int]$Jobs = 0, [switch]$All)      # -Jobs N: so many at a time; -All: does not stop at the first error
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')
$top = Split-Path -Parent $PSScriptRoot; $build = Join-Path $top 'build'; $game = Join-Path $top 'game'; $src = Join-Path $top 'source'
[Diagnostics.Process]::GetCurrentProcess().PriorityClass = 'BelowNormal'      # the PC stays usable meanwhile
$began = Get-Date
$script:part = ''; $script:lines = @()
function Clean([string]$t) {              # takes the way to this folder and your user name out of a text
    $t = $t.Replace($top, '(this folder)').Replace($top.Replace('\', '/'), '(this folder)')
    if ($env:USERPROFILE) { $t = [regex]::Replace($t, [regex]::Escape($env:USERPROFILE).Replace('\\', '[\\/]+'), '(you)', 'IgnoreCase') }
    if ($env:USERNAME -and $env:USERNAME.Length -gt 2) { $t = [regex]::Replace($t, '(?<![A-Za-z0-9])' + [regex]::Escape($env:USERNAME) + '(?![A-Za-z0-9])', '(you)', 'IgnoreCase') }
    return $t
}
function Stop-Here([string]$t) {          # says what is wrong, and writes it into build-report.txt with a few facts about this PC
    Write-Host ''; Write-Host $t -ForegroundColor Yellow
    $r = @('Shenmue Recompiled, the build stopped. You can put this file into an issue on GitHub. Nothing is sent by itself.', '', $script:part, $t, '') + $script:lines + @('')
    try { $w = Get-CimInstance Win32_OperatingSystem; $r += 'Windows    ' + $w.Caption + ' ' + $w.Version + ', ' + [Math]::Round($w.TotalVisibleMemorySize / 1MB) + ' GB of memory, ' + [Math]::Round($w.FreePhysicalMemory / 1MB, 1) + ' GB free' } catch {}
    try { $r += 'processor  ' + (@(Get-CimInstance Win32_Processor)[0].Name).Trim() + ', ' + [Environment]::ProcessorCount + ' threads' } catch {}
    try { foreach ($g in Get-CimInstance Win32_VideoController) { $r += 'graphics   ' + $g.Name + ', driver ' + $g.DriverVersion } } catch {}
    $r += 'folder     the way to it has ' + $top.Length + ' letters'
    try { [IO.File]::WriteAllLines((Join-Path $top 'build-report.txt'), [string[]]@($r | ForEach-Object { Clean $_ }), (New-Object Text.UTF8Encoding($true))); Write-Host 'The file "build-report.txt" in this folder says the same, for an issue on GitHub. Have a look into it before you post it.' } catch {}
    exit 1
}
function Step([string]$t) { $script:part = $t; Write-Host ''; Write-Host $t -ForegroundColor Cyan }
# runs a command line with its text going into build\NAME.txt; shows ninja's [12/140] while it goes
function Run([string]$name, [string]$line) {
    $log = Join-Path $build ($name + '.txt'); $bat = Join-Path $build ($name + '.cmd')
    [IO.File]::WriteAllText($bat, "@echo off`r`nchcp 65001 >nul`r`n" + $line + " > `"$log`" 2>&1`r`n", (New-Object Text.UTF8Encoding($false)))
    $i = New-Object Diagnostics.ProcessStartInfo; $i.FileName = $env:ComSpec; $i.Arguments = '/d /s /c ""' + $bat + '""'; $i.UseShellExecute = $false; $i.CreateNoWindow = $true; $i.WorkingDirectory = $top
    $p = [Diagnostics.Process]::Start($i); $last = ''
    while (-not $p.WaitForExit(1000)) {
        try { $f = New-Object IO.FileStream($log, 'Open', 'Read', 'ReadWrite'); $f.Seek([Math]::Max(0, $f.Length - 4000), 'Begin') | Out-Null; $t = (New-Object IO.StreamReader($f)).ReadToEnd(); $f.Close() } catch { $t = '' }
        $m = [regex]::Matches($t, '\[(\d+)/(\d+)\]')
        if ($m.Count) { $s = '  {0} of {1} parts, {2:0} min' -f $m[$m.Count - 1].Groups[1].Value, $m[$m.Count - 1].Groups[2].Value, [Math]::Floor(((Get-Date) - $began).TotalMinutes); if ($s -ne $last) { Write-Host ("{0}      `r" -f $s) -NoNewline; $last = $s } }
    }
    if ($last) { Write-Host '' }
    return $p.ExitCode
}
function Show-End([string]$name) {        # the lines that say what is wrong, without the way to this folder
    $l = Get-Content -LiteralPath (Join-Path $build ($name + '.txt')) -Encoding UTF8
    $e = @($l | Where-Object { $_ -match 'error|Error|fatal' } | Select-Object -First 8); if (-not $e) { $e = @($l | Select-Object -Last 8) }
    $script:lines += $e; foreach ($x in $e) { Write-Host ('    ' + (Clean $x)) }
}

Write-Host ''
Write-Host 'Building Shenmue Recompiled on this PC, from your own disc' -ForegroundColor Cyan
Write-Host $PalOnly
$bad = Bad-Place $top; if ($bad) { Stop-Here $bad }
$drive = New-Object IO.DriveInfo($top.Substring(0, 1)); if ($drive.AvailableFreeSpace -lt 3GB) { Stop-Here 'There is not enough room on this drive: 3 GB are needed.' }
Make-Dir $build
Remove-Item -Force -ErrorAction SilentlyContinue -LiteralPath (Join-Path $top 'build-report.txt')

Step 'Part 1 of 5: is everything here?'
$bad = @(); $n = 0
foreach ($l in [IO.File]::ReadAllLines((Join-Path $PSScriptRoot 'files.txt'))) {
    if ($l -notmatch '^([0-9a-f]{40}) (\d+) (.+)$') { continue }
    $n++; $p = Join-Path $top $Matches[3].Replace('/', '\'); $want = $Matches[1]; $name = $Matches[3]
    if (-not (Test-Path -LiteralPath $p)) { $bad += "missing: $name"; continue }
    if ((Get-FileHash -LiteralPath $p -Algorithm SHA1).Hash -ine $want) { $bad += "changed: $name" }
}
$script:lines += @($bad | Select-Object -First 20)
if ($bad | Where-Object { $_ -like 'missing*' }) { $bad | Select-Object -First 8 | ForEach-Object { Write-Host ('  ' + $_) }; Stop-Here 'This folder is not complete. Please download it again.' }
if ($bad) { Write-Host ('  ' + $bad.Count + ' files are not as they were published:'); $bad | Select-Object -First 8 | ForEach-Object { Write-Host ('  ' + $_) }; Write-Host '  That is fine if you changed them yourself.' } else { Write-Host "  all $n files are there and as they were packed" }

Step 'Part 2 of 5: your disc'
$gdi = Read-Disc1; Load-DiscCheck
if (-not $gdi) { foreach ($g in (Find-Gdi (Join-Path $top 'my discs'))) { $np = Not-Pal ([DiscCheck]::Header($g)); if ($np) { Stop-Here ($np + ' Nothing was built.') } } }
if (-not $gdi -or -not (Test-Path -LiteralPath $gdi)) { Stop-Here 'I don''t know where your disc is, or it is not there any more. Please start "1 Check my disc" first.' }
Load-DiscCheck
$r = [DiscCheck]::Header($gdi)
$np = Not-Pal $r; if ($np) { Stop-Here ($np + ' Nothing was built.') }
if (-not ($r.Known -and $r.Disc -eq 1)) { Show-Disc $r; Stop-Here 'This is not the disc this project is made for (the European Shenmue, MK-5105950, version V1.001, disc 1). Nothing was built.' }
Write-Host ('  ' + $r.Title + ', ' + $r.Product + ', ' + (Region-Name $r.Region) + ', ' + $r.Version + ', disc 1: the one this project knows')
$x = [DiscCheck]::Extract($gdi, (Join-Path $build 'extracted\fs')); if ($x) { Stop-Here ('The programs of the game could not be read from the dump: ' + $x) }
Write-Host '  its four programs are read out for the translation (they stay in "build" on this PC)'

Step 'Part 3 of 5: Microsoft''s tools'
$where = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$need = 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', 'Microsoft.VisualStudio.Component.VC.Llvm.Clang', 'Microsoft.VisualStudio.Component.VC.CMake.Project'
$vs = $null; $any = $null
if (Test-Path -LiteralPath $where) {
    $vs = & $where -latest -products * -requires $need -property installationPath
    $any = & $where -latest -products * -property displayName
}
if (-not $vs) {
    if ($any) { $l = "  $($any -join ', ') is installed, but a part of it is missing." } else { $l = '  Visual Studio is not installed.' }
    Write-Host $l; $script:lines += $l.Trim()
    Write-Host '  Needed is Visual Studio Community 2026 (free for private use, from visualstudio.microsoft.com). In its installer:'
    Write-Host '   - tick "Desktop development with C++"'
    Write-Host '   - on the right side, under "Optional", tick "C++ Clang tools for Windows" and leave "C++ CMake tools for Windows" ticked'
    Stop-Here 'Please install that, or start the Visual Studio Installer and choose "Modify", then start this again.'
}
$vs = @($vs)[0]; $llvm = Join-Path $vs 'VC\Tools\Llvm\x64\bin'
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'; $ninja = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'
foreach ($f in ($llvm + '\clang-cl.exe'), $cmake, $ninja) { if (-not (Test-Path -LiteralPath $f)) { Stop-Here "This part of Visual Studio is not where it should be: $f" } }
[IO.File]::WriteAllText("$build\env.cmd", "@echo off`r`ncall `"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>&1`r`nset`r`n", (New-Object Text.UTF8Encoding($false)))
foreach ($l in (& "$build\env.cmd")) { if ($l -match '^([^=]+)=(.*)$') { Set-Item -LiteralPath ('Env:' + $Matches[1]) -Value $Matches[2] } }
if (-not (Get-Command lib.exe -ErrorAction SilentlyContinue)) { Stop-Here 'Visual Studio''s C++ tools do not start (lib.exe was not found).' }
Write-Host ('  ' + (& $where -latest -products * -requires $need -property displayName) + ' ' + (& $where -latest -products * -requires $need -property catalog_productDisplayVersion) + ', ' + ((& "$llvm\clang-cl.exe" --version)[0] -replace ' \(.*', ''))

Step 'Part 4 of 5: preparing'
$vk = Join-Path $src 'third-party\vulkan'; $opt = @()
if (Test-Path -LiteralPath (Join-Path $vk 'vulkan\vulkan.h')) {
    if (Run 'vulkan-lib' "lib.exe /nologo /machine:x64 `"/def:$PSScriptRoot\vulkan-1.def`" `"/out:$build\vulkan-1.lib`"") { Show-End 'vulkan-lib'; Stop-Here 'The list of Vulkan''s functions could not be prepared.' }
    $opt += "`"-DDREAM_VULKAN_INCLUDE=$vk`" `"-DDREAM_VULKAN_LIB=$build\vulkan-1.lib`""
} elseif (-not $env:VULKAN_SDK) { Stop-Here 'The Vulkan SDK is needed too (free, from vulkan.lunarg.com). Please install it, then start this again.' }
Make-Dir (Join-Path $build 'config'); Copy-One (Join-Path $src 'port\game\shenmue1.toml') (Join-Path $build 'config\shenmue1.toml')
foreach ($t in @('rc', 'RC_COMPILER'), @('mt', 'MT')) { $f = "$llvm\llvm-" + $t[0] + '.exe'; if (Test-Path -LiteralPath $f) { $opt += "`"-DCMAKE_" + $t[1] + "=$f`"" } }
$opt += "`"-DCMAKE_MAKE_PROGRAM=$ninja`"", "`"-DCMAKE_C_COMPILER=$llvm\clang-cl.exe`"", "`"-DCMAKE_CXX_COMPILER=$llvm\clang-cl.exe`"", "`"-DDREAMCOMP_DIR=$src\dreamcomp`"", "`"-DSDL3_DIR=$src\third-party\SDL3\cmake`"", "`"-DDREAM_GAME_CONFIG=$build\config\shenmue1.toml`""
$c = "`"$cmake`" -S `"$src\port`" -B `"$build`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DDREAM_GAME_PIECES=24 -DDREAM_BUILD_TESTS=OFF " + (($opt -join ' ').Replace('\', '/'))       # CMake wants / in its paths
if (Run 'prepare' $c) { Show-End 'prepare'; Stop-Here 'Preparing the build did not work. The whole text is in build\prepare.txt.' }
if (-not (Select-String -LiteralPath (Join-Path $build 'prepare.txt') -Pattern 'port Shenmue \(shenmue1\) configured' -Quiet)) { Show-End 'prepare'; Stop-Here 'Preparing the build did not work: a part was left out. The whole text is in build\prepare.txt.' }
Write-Host '  done'

Step 'Part 5 of 5: translating the game''s programs and building (about 2 minutes on a fast PC, 5 to 10 on an ordinary one, longer on an old one)'
if ($Jobs -le 0) { $free = (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1MB; $Jobs = [Math]::Max(1, [Math]::Min([Environment]::ProcessorCount, [int][Math]::Floor(($free - 1) / 0.5))) }
Write-Host "  $Jobs at a time"
$more = ''; if ($All) { $more = ' -- -k 0' }
if (Run 'build' "`"$cmake`" --build `"$build`" --target shenmue1_boot --parallel $Jobs$more") { Show-End 'build'; Stop-Here 'The build stopped. The whole text is in build\build.txt. Often it helps to start this again: what is done stays done.' }
if (Run 'start' "`"$llvm\clang-cl.exe`" /nologo /std:c++20 /O2 /EHsc /MT /W3 `"/Fe:$build\play.exe`" `"/Fo:$build\play.obj`" `"$PSScriptRoot\start.cpp`"") { Show-End 'start'; Stop-Here 'The start file could not be built.' }
# The finished program must have no way to the internet: it is not linked to any of Windows' network libraries.
$libs = & dumpbin.exe /nologo /dependents "$build\game\shenmue-recomp.exe"; $net = $libs | Where-Object { $_ -match 'ws2_32|wsock32|winhttp|wininet|urlmon|iphlpapi|dnsapi|rasapi' }
if ($net) { Stop-Here ('The finished program is linked to a network library (' + ($net -join ' ').Trim() + '). That must not be. Nothing was installed.') }
foreach ($d in 'frontend', 'data', 'config') { Make-Dir (Join-Path $game $d) }
Copy-One "$build\game\shenmue-recomp.exe" "$game\shenmue-recompiled.exe"; Copy-One "$src\third-party\SDL3\lib\x64\SDL3.dll" "$game\SDL3.dll"
$from = "$build\game\frontend"; foreach ($f in [IO.Directory]::GetFiles($from, '*', 'AllDirectories')) { $to = "$game\frontend" + $f.Substring($from.Length); Make-Dir (Split-Path -Parent $to); Copy-One $f $to }
Copy-One "$build\config\shenmue1.toml" "$game\config\shenmue1.toml"
foreach ($f in "$PSScriptRoot\settings.ini", "$src\port\game\keys-remastered.txt") { $to = Join-Path "$game\data" (Split-Path -Leaf $f); if (-not (Test-Path -LiteralPath $to)) { Copy-One $f $to } }      # your own settings stay when you build again
Copy-One "$build\play.exe" "$top\Shenmue.exe"
Write-Host '  done. The program is not linked to any of Windows'' network libraries: it has no way to go online.'

Write-Host ''
Write-Host ('Finished after {0:0} minutes. Start the game with "Shenmue.exe".' -f ((Get-Date) - $began).TotalMinutes) -ForegroundColor Green
Write-Host 'The README says what is in it and what is not finished.'
exit 0
