# The 14-seed animation measuring batch (anim_inventory.md: the p6A / step-1 / step-4 command line), any seeds, any prefix:
# CPU games with -TagHlFull telemetry into %LOCALAPPDATA%\TAGAnim\<Prefix>_<seed>\ (run.log, telemetry\c###.csv), read by
# catch_hands.py, ground_glide.py, shown_truth.py, pass_plan.py, catch_kinds.py, tackle_plan.py, qb_pocket.py, throw_fit.py.
#
#   powershell -ExecutionPolicy Bypass -File Tools\Realism\run_seeds.ps1 -Prefix x     all 14 seeds, 4 at once (~10 min)
#   ... -Prefix x -Seeds 29,71 -Extra "-TagFc5Off"     two seeds with an A/B flag
#   ... -Editor                                        the editor's game, fast, one at a time (~3 min a game, ~42 min)
#   ... -Realtime                                      the old way: the editor's game drawn, one at a time (~6-8 min a game)
#   ... -Jobs 2                                        at most this many games at once (default 4 packaged, 1 editor)
#   ... -DryRun                                        print the command lines only
#
# Every mode keeps the batch's fixed 1/30 s step (-UseFixedTimeStep -FPS=30) and its telemetry. The default and -Editor add
# -TagFast -nullrhi (Game/TagClock.h): no frame cap, nothing drawn (the bodies still pose every frame), the game's timers
# on the stepped clock, the capture draw loaded whole at once - the same plays and the same measures every run (only the
# replay / shot picks between plays still vary a little: the engine seeds its random numbers from the clock).
#  - default (packaged): the cooked game (-Cooked, C:\TAGBuild's paks) with this tree's code. The Development game target is
#    built (UBT, incremental: ~3.5 min after a code change, ~20 s when nothing changed) and its exe put in -Stage, a copy
#    whose cooked files are hard links to -Cooked's (no disk; -Cooked itself is never written). ~1.5 GB a game (the
#    editor's ~13): four at once, the CPU then ~95 % busy. Code changes only: when Content\ is newer than the cook the
#    editor is used instead (re-cook -Cooked to measure content changes the fast way).
#  - -Editor: the uncooked editor game, as the drawn runs: ~13 GB, so one at a time on a 32 GB PC.
# Equivalence (anim_inventory.md, "Fast measuring runs"): a fast editor run with the drawn run's capture draw played the
# same game with the same catch / glide / tackle numbers; drawn runs differ from each other by the draw the machine's free
# memory let them load (1900-2600 of 2573), fast runs load it whole. The cooked game loads 2776 of 2776 (its own draw).
# A game is started only while the machine has -FreeGB free (default 3 packaged, 13 editor), a few seconds apart, and never
# beside an UnrealEditor.exe / TAGGridiron.exe it did not start. Each run folder gets cmdline.txt, mem.csv (working set,
# private, machine free every 5 s) and a line in %LOCALAPPDATA%\TAGAnim\<Prefix>_batch.txt; per-frame telemetry is left
# for the tools (delete it once measured).
param(
    [string]$Prefix = "",
    [string]$Seeds = "7,11,29,41,53,67,71,83,97,101,113,127,139,151",
    [string]$Extra = "",
    [switch]$Realtime,
    [int]$Jobs = 0,
    [double]$FreeGB = 9,
    [int]$Timeout = 3600,
    [string]$Exe = "",
    [switch]$Editor,
    [string]$Stage = "C:\TAGStage\Windows",
    [string]$Cooked = "C:\TAGBuild\Windows",
    [switch]$DryRun
)
$ErrorActionPreference = "Stop"
if (-not $Prefix) { Write-Output "usage: run_seeds.ps1 -Prefix <name> [-Seeds 7,11,...] [-Extra `"...`"] [-Editor | -Realtime] [-Jobs n] [-DryRun]"; exit 2 }
$Proj   = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$Packaged = -not ($Editor -or $Realtime -or $Exe)
if ($Packaged) {
    $cook = Get-Item (Join-Path $Cooked "TAGGridiron\Content\Paks\TAGGridiron-Windows.utoc") -ErrorAction SilentlyContinue
    $newest = Get-ChildItem (Join-Path $Proj "Content") -Recurse -File -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $cook) { Write-Output "no cooked build at ${Cooked}: the editor's game instead"; $Packaged = $false }
    elseif ($newest -and $newest.LastWriteTime -gt $cook.LastWriteTime) {
        Write-Output ("Content changed since the cook ({0}, {1:s} > {2:s}): the editor's game instead" -f $newest.Name, $newest.LastWriteTime, $cook.LastWriteTime); $Packaged = $false
    }
}
if ($Packaged) {
    $UE = "C:\Program Files\Epic Games\UE_5.8"
    $built = Join-Path $Proj "Binaries\Win64\TAGGridiron.exe"
    if (-not $DryRun) {
        $blog = Join-Path $env:TEMP "tag_run_seeds_build.log"
        $t0 = Get-Date
        & cmd /d /c "`"$UE\Engine\Build\BatchFiles\Build.bat`" TAGGridiron Win64 Development -Project=`"$Proj\TAGGridiron.uproject`" -WaitMutex -NoHotReloadFromIDE" *> $blog
        if ($LASTEXITCODE -ne 0) { Write-Output "game target build failed (log $blog)"; exit 1 }
        Write-Output ("game target built in {0:N0} s" -f ((Get-Date) - $t0).TotalSeconds)
        $n = 0
        foreach ($f in Get-ChildItem $Cooked -Recurse -File) {
            $rel = $f.FullName.Substring($Cooked.Length + 1)
            if ($rel -match '^TAGGridiron\\Binaries\\Win64\\TAGGridiron\.(exe|pdb)$' -or $rel -match '\\Saved\\') { continue }
            $t = Join-Path $Stage $rel
            # (a link made before a re-cook still holds the old cook: the cook writes its files anew, so a staged copy
            # whose time or size is not the cook's own is linked again - stale paks ran the old pack tables, cf1 2026-12-01)
            $old = Get-Item $t -ErrorAction SilentlyContinue
            if ($old) {
                if ($old.LastWriteTimeUtc -eq $f.LastWriteTimeUtc -and $old.Length -eq $f.Length) { continue }
                Remove-Item -Force $t
            }
            New-Item -ItemType Directory -Force (Split-Path $t) | Out-Null
            New-Item -ItemType HardLink -Path $t -Target $f.FullName | Out-Null; $n++
        }
        if ($n) { Write-Output "staged $n cooked files from $Cooked as links in $Stage" }
        foreach ($x in "exe", "pdb") { $s = Join-Path $Proj "Binaries\Win64\TAGGridiron.$x"; if (Test-Path $s) { Copy-Item -Force $s (Join-Path $Stage "TAGGridiron\Binaries\Win64\") } }
    }
    $Exe = Join-Path $Stage "TAGGridiron\Binaries\Win64\TAGGridiron.exe"
    if ($Jobs -le 0) { $Jobs = 4 }
    if (-not $PSBoundParameters.ContainsKey("FreeGB")) { $FreeGB = 3 }
}
$EditorExe = "C:\Program Files\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe"
$Base   = Join-Path $env:LOCALAPPDATA "TAGAnim"
# league teams per seed (home away) and the sixteen pass calls the CPU offenses are held to (the sample of throws)
$Teams = @{ 101 = "18 19"; 11 = "16 17"; 113 = "20 21"; 127 = "22 23"; 139 = "24 25"; 151 = "26 27"; 29 = "0 1"; 41 = "8 9"; 53 = "2 3"; 67 = "6 7"; 7 = "4 5"; 71 = "10 11"; 83 = "12 13"; 97 = "14 15" }
$Plays = "gun_trips__smash,gun_doubles__dagger,gun_trips__flood,gun_spread__4verts,gun_doubles__hilo,sb_doubles__curls,gun_trey__deepover,gun_doubles__levels,gun_bunch__mesh,gun_doubles__comebacks,gun_spread__china,gun_trips__ycross,sb_doubles__smash,gun_ace__dblpost,gun_trips__curlflat,gun_doubles__slants"
$SeedL = @($Seeds -split "[,\s]+" | Where-Object { $_ } | ForEach-Object { [int]$_ })
# (a seed past 1000 plays the teams of the seed 1000 below it: other games of the same matchups - 1007 .. 1151)
foreach ($s in $SeedL) { if ($s -gt 1000 -and -not $Teams.ContainsKey($s) -and $Teams.ContainsKey($s - 1000)) { $Teams[$s] = $Teams[$s - 1000] } }
foreach ($s in $SeedL) { if (-not $Teams.ContainsKey($s)) { Write-Output "seed $s has no teams in the table (7,11,29,41,53,67,71,83,97,101,113,127,139,151)"; exit 2 } }
if ($Jobs -le 0) { $Jobs = 1 }
if (-not $Packaged -and -not $PSBoundParameters.ContainsKey("FreeGB")) { $FreeGB = 13 }
$Mode = if ($Realtime) { "" } else { "-TagFast -nullrhi" }

function Get-FreeMB { [int]((Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1024) }
function Get-Games { @(Get-CimInstance Win32_Process -Filter "Name='UnrealEditor.exe' OR Name='TAGGridiron.exe' OR Name='TAGGridiron-Win64-Shipping.exe'" -ErrorAction SilentlyContinue) }

$others = @(Get-Games)
for ($i = 0; $i -lt 30 -and $others.Count -and -not $DryRun; $i++) { Start-Sleep 2; $others = @(Get-Games) }   # (a game just ended takes a few seconds to go)
if ($others.Count -and -not $DryRun) { Write-Output ("BUSY: a game is running (pid " + (($others | ForEach-Object { $_.ProcessId }) -join ", ") + "); run_seeds never starts beside one it did not start"); exit 3 }

function Start-Seed([int]$Seed) {
    $ht = $Teams[$Seed] -split " "
    $root = Join-Path $Base "${Prefix}_$Seed"
    if (Test-Path $root) { Remove-Item -Recurse -Force $root }
    New-Item -ItemType Directory -Force -Path "$root\frames" | Out-Null
    $hl = ($root -replace '\\', '/') + "/frames"     # (no spaces allowed: the engine reads -TagHlDir= to the first space)
    # (-RenderOffscreen with -nullrhi too: Slate still lays out and ticks the game's widgets - the broadcast graphics, the
    # viewport's size the camera's on-screen tests use - only nothing reaches a GPU)
    $common = "-RenderOffscreen -ForceRes -ResX=1280 -ResY=720 -unattended -nosplash -TagNoBooth -TagAudioSilent -TagHighlights -TagHlFull -TagHlNoFrames " +
        "-UseFixedTimeStep -FPS=30 -TagTimeout=$Timeout -TagWeatherSeed=$Seed -TagPackSeed=$Seed -TagWeather=0 -TagHome=$($ht[0]) -TagAway=$($ht[1]) " +
        "-TagQuarterLen=300 -TagForcePlay=$Plays $Mode $Extra -TagHlDir=$hl -abslog=`"$root\run.log`""
    if ($Exe) { $file = $Exe; $a = "TAGGridiron $common"; $wd = Split-Path $Exe }
    else { $file = $EditorExe; $a = "`"$Proj\TAGGridiron.uproject`" -LiveCoding=0 -AsyncLoadingThread $common -game"; $wd = $Proj }
    $a = ($a -replace '\s+', ' ').Trim()
    Set-Content -Path "$root\cmdline.txt" -Value "$file $a"
    if ($DryRun) { Write-Output "$file $a"; return $null }
    "t,ws_mb,priv_mb,free_mb" | Set-Content "$root\mem.csv"
    $p = Start-Process -FilePath $file -ArgumentList $a -PassThru -WorkingDirectory $wd
    $null = $p.Handle
    Set-Content -Path "$root\pid.txt" -Value $p.Id
    [pscustomobject]@{ Seed = $Seed; P = $p; Root = $root; T0 = Get-Date; Free0 = Get-FreeMB; PeakWs = 0; PeakPriv = 0; MinFree = 1e9; LastSample = [datetime]::MinValue }
}

$t0 = Get-Date
$queue = New-Object System.Collections.Queue
foreach ($s in $SeedL) { $queue.Enqueue($s) }
$running = New-Object System.Collections.ArrayList
$lastStart = [datetime]::MinValue
$summary = Join-Path $Base "${Prefix}_batch.txt"
if (-not $DryRun) { "run_seeds $Prefix seeds $Seeds jobs $Jobs mode '$Mode' extra '$Extra' started $(Get-Date -Format s)" | Set-Content $summary }
try {
    while ($queue.Count -or $running.Count) {
        if ($DryRun) { while ($queue.Count) { Start-Seed $queue.Dequeue() }; break }
        # start the next one: a free slot, the memory for it, and 20 s after the last start
        if ($queue.Count -and $running.Count -lt $Jobs -and ((Get-Date) - $lastStart).TotalSeconds -ge $(if ($Packaged) { 5 } else { 20 }) -and
            ($running.Count -eq 0 -or (Get-FreeMB) -ge $FreeGB * 1024)) {
            $r = Start-Seed $queue.Dequeue(); [void]$running.Add($r); $lastStart = Get-Date
            Write-Output ("{0:HH:mm:ss} start {1}_{2} (pid {3}, {4} MB free)" -f (Get-Date), $Prefix, $r.Seed, $r.P.Id, $r.Free0)
        }
        foreach ($r in @($running)) {
            $el = ((Get-Date) - $r.T0).TotalSeconds
            if (((Get-Date) - $r.LastSample).TotalSeconds -ge 5 -and -not $r.P.HasExited) {
                $r.LastSample = Get-Date
                $g = Get-Process -Id $r.P.Id -ErrorAction SilentlyContinue
                $f = Get-FreeMB
                if ($g) {
                    $ws = [int]($g.WorkingSet64 / 1MB); $pv = [int]($g.PrivateMemorySize64 / 1MB)
                    if ($ws -gt $r.PeakWs) { $r.PeakWs = $ws }; if ($pv -gt $r.PeakPriv) { $r.PeakPriv = $pv }; if ($f -lt $r.MinFree) { $r.MinFree = $f }
                    "{0:N0},{1},{2},{3}" -f $el, $ws, $pv, $f | Add-Content "$($r.Root)\mem.csv"
                }
            }
            if ($el -gt $Timeout + 300 -and -not $r.P.HasExited) { Write-Output "backstop: stopping our pid $($r.P.Id)"; try { $r.P.Kill() } catch {} }
            if ($r.P.HasExited) {
                $code = try { $r.P.ExitCode } catch { "?" }
                $line = "{0}_{1}: exit {2} after {3:N1} min; {4} MB free at launch; peak ws {5} MB, private {6} MB; min free {7} MB" -f $Prefix, $r.Seed, $code, ($el / 60), $r.Free0, $r.PeakWs, $r.PeakPriv, $r.MinFree
                Write-Output ("{0:HH:mm:ss} {1}" -f (Get-Date), $line); Add-Content $summary $line
                $running.Remove($r)
            }
        }
        Start-Sleep -Milliseconds 500
    }
}
finally {
    foreach ($r in @($running)) { if (-not $r.P.HasExited) { Write-Output "interrupted: stopping our pid $($r.P.Id)"; try { $r.P.Kill() } catch {} } }
}
if (-not $DryRun) {
    $line = "batch $Prefix done: {0} games in {1:N1} min" -f $SeedL.Count, ((Get-Date) - $t0).TotalMinutes
    Write-Output $line; Add-Content $summary $line
}
