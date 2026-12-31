# The window that "Shenmue.exe" opens as long as the game is not built: asks for your dumps, looks at them, builds the game out of them on this PC (tools\build.ps1) and starts it.
# It sends nothing. The one file it writes itself is discs.ini beside Shenmue.exe.
#   -Update                       the same window for tools\update.ps1, without the dumps
#   -Prepare -Disc1 FILE.gdi ...  no window and no question: lines "progress 0.42 what it does", ends with 0 when the game is ready
param([switch]$Prepare, [switch]$Update, [string]$Disc1 = '', [string]$Disc2 = '', [string]$Disc3 = '')
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')
$top = Split-Path -Parent $PSScriptRoot
if ($Prepare) {
    function Tell([double]$x, [string]$t) { [Console]::Out.WriteLine([string]::Format([Globalization.CultureInfo]::InvariantCulture, 'progress {0:0.00} {1}', $x, $t)); [Console]::Out.Flush() }
    try {
        Load-DiscCheck; $good = @{}; $n = 0
        foreach ($g in $Disc1, $Disc2, $Disc3) {
            $n++; if (-not $g) { if ($n -eq 1) { [Console]::Out.WriteLine('wrong-input disc1 no disc 1 was named'); exit 2 }; continue }
            Tell (0.02 * $n) "Checking disc $n"
            if (-not (Test-Path -LiteralPath $g)) { [Console]::Out.WriteLine("wrong-input disc$n the file is not there"); exit 2 }
            $r = [DiscCheck]::Check($g, $null); $why = ''
            if ($r.Product -and $r.Region -notmatch 'E') { $why = 'only the European (PAL) discs work for now' } elseif (-not $r.Known) { $why = 'not a disc this project knows' } elseif ($r.Disc -ne $n) { $why = "this is disc $($r.Disc)" } elseif (-not $r.Whole) { $why = 'the dump is damaged, please dump the disc again' }
            if ($why) { [Console]::Out.WriteLine("wrong-input disc$n $why"); exit 2 }
            $good[$n] = $r.Gdi
        }
        Save-Discs $good
        & (Join-Path $PSHOME 'powershell.exe') -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build.ps1') | ForEach-Object {
            foreach ($s in "$_".Split("`r")) { if ($s -match '(\d+) of (\d+) parts') { Tell (0.1 + 0.89 * [int]$Matches[1] / [int]$Matches[2]) 'Building the game' } elseif ($s.Trim()) { [Console]::Out.WriteLine($s.Trim()) } }
        }
        if ($LASTEXITCODE -eq 0) { Tell 1 'Ready' }; exit $LASTEXITCODE
    } catch { [Console]::Out.WriteLine($_.Exception.Message); exit 1 }
}
$one = New-Object Threading.Mutex($false, 'Local\ShenmueRecompiledSetup'); try { if (-not $one.WaitOne(0)) { exit 0 } } catch [Threading.AbandonedMutexException] {}      # one such window at a time
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -ReferencedAssemblies System, System.Core -TypeDefinition ([IO.File]::ReadAllText((Join-Path $PSScriptRoot 'DiscCheck.cs')) + @'

// Work beside the window: looking through a dump, and the build with what it says.
public static class Beside {
    [System.Runtime.InteropServices.DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    public static volatile int Percent; public static volatile object Found; public static volatile string Fault;
    public static void Check(string gdi) {
        Percent = 0; Found = null; Fault = null;
        var t = new System.Threading.Thread(delegate() { try { Found = DiscCheck.Check(gdi, delegate(int n) { Percent = n; }); } catch (System.Exception e) { Fault = e.Message; } });
        t.IsBackground = true; t.Start();
    }
    public static System.Diagnostics.Process Run; public static readonly System.Collections.Concurrent.ConcurrentQueue<string> Said = new System.Collections.Concurrent.ConcurrentQueue<string>();
    public static void Build(string shell, string script, string more, string folder) {
        var i = new System.Diagnostics.ProcessStartInfo(shell, "-NoProfile -ExecutionPolicy Bypass -File \"" + script + "\" " + more);
        i.UseShellExecute = false; i.CreateNoWindow = true; i.RedirectStandardOutput = true; i.RedirectStandardError = true; i.WorkingDirectory = folder;
        Run = new System.Diagnostics.Process(); Run.StartInfo = i;
        Run.OutputDataReceived += delegate(object s, System.Diagnostics.DataReceivedEventArgs e) { if (e.Data != null) Said.Enqueue(e.Data); };
        Run.ErrorDataReceived += delegate(object s, System.Diagnostics.DataReceivedEventArgs e) { if (e.Data != null) Said.Enqueue(e.Data); };
        Run.Start(); Run.BeginOutputReadLine(); Run.BeginErrorReadLine();
    }
}
'@)
[void][Beside]::SetProcessDPIAware(); [Windows.Forms.Application]::EnableVisualStyles()
$green = [Drawing.Color]::FromArgb(0, 120, 40); $red = [Drawing.Color]::FromArgb(190, 20, 20); $grey = [Drawing.Color]::FromArgb(95, 95, 95)
$script:good = @{}; $script:busy = 0; $script:queue = New-Object Collections.Queue; $script:building = $false; $script:tail = @(); $script:code = 1

$f = New-Object Windows.Forms.Form
$f.SuspendLayout()
$f.Text = 'Shenmue Recompiled'; $f.Font = New-Object Drawing.Font('Segoe UI', 9); $f.AutoScaleMode = 'None'
$g = $f.CreateGraphics(); $script:big = $g.DpiX / 96; $g.Dispose(); $script:pt = 1; if ($env:SHENMUE_SETUP_BIG) { $script:pt = [double]$env:SHENMUE_SETUP_BIG / $script:big; $script:big = [double]$env:SHENMUE_SETUP_BIG; $f.Font = New-Object Drawing.Font('Segoe UI', (9 * $script:pt)) }; function Px([double]$v) { return [int][Math]::Round($v * $script:big) }      # the sizes below are for a screen at 100 %
$f.ClientSize = New-Object Drawing.Size((Px 620), (Px 452)); $f.FormBorderStyle = 'FixedDialog'; $f.MaximizeBox = $false; $f.StartPosition = 'CenterScreen'; $f.BackColor = [Drawing.Color]::White
$ico = Join-Path $top 'Shenmue.ico'; if (Test-Path -LiteralPath $ico) { try { $f.Icon = New-Object Drawing.Icon($ico) } catch {} }
function Put($c, [int]$x, [int]$y, [int]$w, [int]$h, [string]$t) { $c.Location = New-Object Drawing.Point((Px $x), (Px $y)); $c.Size = New-Object Drawing.Size((Px $w), (Px $h)); $c.Text = $t; $f.Controls.Add($c); return $c }
$l = Put (New-Object Windows.Forms.Label) 20 16 580 24 'Please select your game dumps. They must be in the .gdi format.'; $l.Font = New-Object Drawing.Font('Segoe UI', (11 * $script:pt))
[void](Put (New-Object Windows.Forms.Label) 20 44 580 20 'Shenmue Recompiled does not come with the game files. You must dump your own discs.')
[void](Put (New-Object Windows.Forms.Label) 20 70 580 20 'Supported disc version: PAL (MK-5105950)')
$path = @{}; $file = @{}; $state = @{}; $pick = @{}
foreach ($n in 1, 2, 3) {
    $y = 104 + ($n - 1) * 62
    $t = 'Disc ' + $n; $l = Put (New-Object Windows.Forms.Label) 20 ($y + 4) 50 20 $t
    $path[$n] = Put (New-Object Windows.Forms.Label) 74 $y 420 24 ''; $path[$n].BorderStyle = 'FixedSingle'; $path[$n].BackColor = [Drawing.Color]::FromArgb(245, 245, 245); $path[$n].TextAlign = 'MiddleLeft'; $path[$n].UseMnemonic = $false; $path[$n].AutoEllipsis = $true
    $pick[$n] = Put (New-Object Windows.Forms.Button) 504 ($y - 1) 96 27 'Choose...'; $pick[$n].Tag = $n
    $t = 'You can add this disc later.'; if ($n -eq 1) { $t = 'Needed to begin.' }
    $state[$n] = Put (New-Object Windows.Forms.Label) 74 ($y + 28) 526 20 $t; $state[$n].ForeColor = $grey
}
$msg = Put (New-Object Windows.Forms.Label) 20 296 580 60 'Your PC builds the game from your discs once. That takes a few minutes on a fast PC and up to half an hour on an old one. After that, Shenmue.exe starts the game at once.'
$bar = Put (New-Object Windows.Forms.ProgressBar) 20 364 580 18 ''
$how = Put (New-Object Windows.Forms.Button) 20 402 170 32 'How to dump my discs'
$tool = Put (New-Object Windows.Forms.Button) 198 402 150 32 'Get Visual Studio'; $tool.Visible = $false
$go = Put (New-Object Windows.Forms.Button) 408 402 92 32 'Start'; $go.Enabled = $false
$no = Put (New-Object Windows.Forms.Button) 508 402 92 32 'Cancel'
$f.AcceptButton = $go; $f.CancelButton = $no
if ($Update) {      # only the text and the bar
    foreach ($c in @($f.Controls)) { if ($c -ne $msg -and $c -ne $bar) { $c.Visible = $false } }
    $f.ClientSize = New-Object Drawing.Size((Px 620), (Px 120)); $msg.Top = Px 20; $bar.Top = Px 84
    $msg.Text = 'Shenmue Recompiled is updating itself. This takes a few minutes. Your saves and settings stay, and the game starts when it is done.'
}
$f.ResumeLayout($false); $f.PerformLayout()

function Fold([string]$t) { $o = ''; $k = 0; foreach ($w in $t.Split(' ')) { if ($k -and $k + $w.Length -gt 84) { $o += "`r`n"; $k = 0 } elseif ($k) { $o += ' ' }; $o += $w; $k += $w.Length + 1 }; return $o }      # lines that fit at every size of the screen's letters
function Short([string]$p, [int]$w) { $t = $p; $k = 0; while ([Windows.Forms.TextRenderer]::MeasureText($t, $f.Font).Width -gt $w -and $k -lt $p.Length) { $k++; $t = "...$($p.Substring($k))" }; return $t }      # the end of a path says more than its beginning
function Say([string]$t, $c = [Drawing.Color]::Black) { $msg.ForeColor = $c; $msg.Text = Fold $t }
function Buttons { $idle = -not $script:building; foreach ($n in 1, 2, 3) { $pick[$n].Enabled = $idle }; $go.Enabled = $idle -and -not $script:busy -and $script:queue.Count -eq 0 -and $script:good.ContainsKey(1) }
function Invalid([int]$n, [string]$why) { $state[$n].ForeColor = $red; $state[$n].Text = 'Invalid GDI files! ' + $why; $script:good.Remove($n) }
function Choose([int]$n, [string]$gdi) {      # a quick look at the disc's header; the whole dump is read after that, one at a time
    $file[$n] = $gdi; $path[$n].Text = Short $gdi ($path[$n].Width - (Px 12)); $script:good.Remove($n); $state[$n].ForeColor = $grey; $state[$n].Text = 'Waiting...'
    try { $r = [DiscCheck]::Header($gdi) } catch { Invalid $n 'Please select the correct .gdi or re-dump your disc.'; Buttons; return }
    if ($r.Product -and $r.Region -notmatch 'E') { Invalid $n 'This is an American or Japanese disc. Only PAL works for now.' }
    elseif (-not $r.Known) { Invalid $n 'Please select the correct .gdi or re-dump your disc.' }
    elseif ($r.Disc -ne $n) { Invalid $n ('This is disc ' + $r.Disc + '. Please select disc ' + $n + '.') }
    else { $script:queue.Enqueue(@($n, $gdi)) }
    Buttons
}
foreach ($n in 1, 2, 3) { $pick[$n].Add_Click({ param($s, $e)
    $d = New-Object Windows.Forms.OpenFileDialog; $d.Title = 'Disc ' + $s.Tag; $d.Filter = 'Dreamcast disc (*.gdi)|*.gdi'
    if ($d.ShowDialog($f) -eq 'OK') { Choose $s.Tag $d.FileName } }) }
$how.Add_Click({ try { Start-Process 'https://github.com/Kerubu/shenmue-recomp/blob/main/docs/DUMPING.md' } catch { Start-Process 'notepad.exe' ('"' + (Join-Path $top 'docs\DUMPING.md') + '"') } })
$tool.Add_Click({ Start-Process 'https://visualstudio.microsoft.com/vs/community/' })
$no.Add_Click({ $f.Close() })
$f.Add_FormClosing({ param($s, $e)
    if ($script:building) {
        if (-not $env:SHENMUE_SETUP_TEST -and [Windows.Forms.MessageBox]::Show($f, 'Work is still going on. Stop it?', 'Shenmue Recompiled', 'YesNo', 'Question') -ne 'Yes') { $e.Cancel = $true; return }
        try { & "$env:SystemRoot\System32\taskkill.exe" /T /F /PID ([Beside]::Run.Id) 2>&1 | Out-Null } catch {}      # the build that this window started, and what that started
    } })
$go.Add_Click({
    $bad = Bad-Place $top; if ($bad) { Say $bad $red; return }
    try { Save-Discs $script:good } catch { Say ('This folder can not be written to. Please move it, for example to C:\Shenmue. ' + $_.Exception.Message) $red; return }
    $script:building = $true; $script:tail = @(); $tool.Visible = $false; $bar.Value = 0; $bar.Style = 'Marquee'; Buttons; Say 'Getting ready to build the game. You can use your PC meanwhile.'
    [Beside]::Build((Join-Path $PSHOME 'powershell.exe'), (Join-Path $PSScriptRoot 'build.ps1'), '', $top)
})
function Picture([string]$name) { if ($env:SHENMUE_SETUP_TEST) { $b = New-Object Drawing.Bitmap($f.Width, $f.Height); $f.DrawToBitmap($b, (New-Object Drawing.Rectangle(0, 0, $f.Width, $f.Height))); $b.Save((Join-Path $top "setup-$name.png")); $b.Dispose()
    $v = @($f.Controls | Where-Object { $_.Visible }); $o = @("$($f.ClientSize) at $script:big"); foreach ($i in $v) { if (-not $f.ClientRectangle.Contains($i.Bounds)) { $o += "outside: $($i.Text)" }; foreach ($j in $v) { if ($v.IndexOf($i) -lt $v.IndexOf($j) -and $i.Bounds.IntersectsWith($j.Bounds)) { $o += "over each other: $($i.Text) $($i.Bounds) / $($j.Text) $($j.Bounds)" } } }; [IO.File]::WriteAllLines((Join-Path $top "setup-$name.txt"), [string[]]$o) } }

Say $msg.Text
$clock = New-Object Windows.Forms.Timer; $clock.Interval = 200
$clock.Add_Tick({
    if ($script:busy) {
        $n = $script:busy; $r = [Beside]::Found; $x = [Beside]::Fault
        if ($r -or $x) {
            $script:busy = 0; $bar.Value = 0
            if ($r -and $r.Known -and $r.Whole) { $script:good[$n] = $r.Gdi; $state[$n].ForeColor = $green; $state[$n].Text = 'Valid PAL GDI files!' } else { Invalid $n 'Please select the correct .gdi or re-dump your disc.' }
            Buttons
        } else { $state[$n].Text = 'Checking the dump: ' + [Beside]::Percent + ' %'; $bar.Value = [Math]::Min(100, [Math]::Max(0, [Beside]::Percent)) }
    } elseif ($script:queue.Count) { $q = $script:queue.Dequeue(); if ($file[$q[0]] -eq $q[1]) { $script:busy = $q[0]; [Beside]::Check($q[1]) }; Buttons }
    if ($script:building) {
        $s = ''
        while ([Beside]::Said.TryDequeue([ref]$s)) {
            if ($s -match '(\d+) of (\d+) parts') { $bar.Style = 'Blocks'; $bar.Value = [Math]::Min(100, 5 + [int](95 * [int]$Matches[1] / [int]$Matches[2])); Say ($(if ($Update) { 'Building the new version: ' } else { 'Building the game: ' }) + $Matches[1] + ' of ' + $Matches[2] + ' parts. You can use your PC meanwhile.') }
            elseif ($s -match '^Part (\d) of 5') { $bar.Value = [Math]::Max($bar.Value, [int]$Matches[1]); $script:tail = @() }
            elseif ($Update -and $s -match 'did not work') { Say ($s.Trim() + ' Your version stays as it is and starts now.') $red }
            elseif ($s.Trim()) { $script:tail = @($script:tail + $s.Trim() | Select-Object -Last 6) }
        }
        if ([Beside]::Run.HasExited -and [Beside]::Said.IsEmpty) {
            $script:building = $false; $script:code = [Beside]::Run.ExitCode
            if ($Update) { Picture 'updated'; $f.Close(); return }      # tools\update.ps1 has started the game, the new one or the one before
            if ($script:code -eq 0) {
                $bar.Value = 100; Picture 'done'; $script:code = 0
                if (-not $env:SHENMUE_SETUP_ONLY) { Start-Process -FilePath (Join-Path $top 'Shenmue.exe') -WorkingDirectory $top }
                $f.Close(); return
            }
            $w = @($script:tail | Where-Object { $_ -notmatch 'build-report' }); $t = 'The build stopped.'; if ($w) { $t = $w[-1] }
            if ($t -match 'Visual Studio') { $tool.Visible = $true; $t = 'Visual Studio Community (free) is needed, with "Desktop development with C++" and, under Optional, "C++ Clang tools for Windows". Install it or change it in the Visual Studio Installer, then press Start again.' } else { $t += ' More about it is in build-report.txt.' }
            Say $t $red; $bar.Style = 'Blocks'; $bar.Value = 0; Buttons; Picture 'stopped'; if ($env:SHENMUE_SETUP_TEST) { $f.Close() }
        }
    }
    if ($env:SHENMUE_SETUP_TEST -and -not $script:building -and -not $script:busy -and -not $script:queue.Count) { Picture 'checked'; if ($go.Enabled) { $go.PerformClick() } else { $f.Close() } }
})
$f.Add_Shown({
    if ($Update) { $bar.Style = 'Marquee'; $script:building = $true; [Beside]::Build((Join-Path $PSHOME 'powershell.exe'), (Join-Path $PSScriptRoot 'update.ps1'), '-Go', $top) }
    elseif ($env:SHENMUE_SETUP_TEST) { Picture 'first'; $n = 0; foreach ($p in $env:SHENMUE_SETUP_TEST.Split('|')) { $n++; if ($p) { Choose $n $p } } }      # testing: the dumps as if chosen by hand
    else {
        $n = 0; $ini = Join-Path $top 'discs.ini'      # what was chosen before
        if (Test-Path -LiteralPath $ini) { foreach ($l in [IO.File]::ReadAllLines($ini)) { if ($l -match '^Disc=([123])') { $n = [int]$Matches[1] } elseif ($n -and $l -match '^GDI=(.+)$') { $p = $Matches[1].Trim(); if (-not [IO.Path]::IsPathRooted($p)) { $p = Join-Path $top $p }; if (Test-Path -LiteralPath $p) { Choose $n $p }; $n = 0 } } }
        $f.Activate()
    }
    $clock.Start()
})
[void]$f.ShowDialog(); $clock.Stop()
exit $script:code
