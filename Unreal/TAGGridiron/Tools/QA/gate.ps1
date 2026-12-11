# TAG Gridiron local gate (Research/NextLevel/07 A2): runs the checks, prints one PASS/FAIL table, writes
# Saved\Gate\<stamp>.json (+ each stage's log in Saved\Gate\<stamp>\) and exits 1 if any stage failed.
#
#   powershell -ExecutionPolicy Bypass -File Tools\QA\gate.ps1                  sim: sim build, SimTests, digest, crashes
#   powershell -ExecutionPolicy Bypass -File Tools\QA\gate.ps1 -Quick           + editor build + padplay, feel, replay, shots, soak (~11.5 min)
#   powershell -ExecutionPolicy Bypass -File Tools\QA\gate.ps1 -Full            + editor build + every self-checking game mode (~29 min; -Realtime ~93)
#   ... -Realtime                           the old way: game modes drawn, at real time, one after another; SimTests on
#                                           one thread (the fast way below must agree with it)
#   ... -Jobs 2                             game modes at once (default: free memory / -GameFreeGB (12), at most 3: an
#                                           editor game takes 12-13 GB, so 1 on a 32 GB PC with other programs open)
#   ... -Full -Modes pause,input            only these game modes (names from $GameModes below)
#   ... -Only simtests,crashes              only these stages (build-sim, simtests, digest, legacy, determinism, build-editor, game, crashes)
#   ... -Skip build-sim,build-editor        everything but these (e.g. binaries already built)
#   ... -DryRun                             show what each stage would run (and which would be SKIPPED); runs nothing
#   ... -Strict                             a SKIPPED stage fails the gate too
#   ... -TimeoutScale 2                     every timeout x2 (a slow day; 0.01 to test the timeout path)
#
# The fast way (the default; Tools/Realism/anim_inventory.md "Fast runs" has the timings and the equivalence runs):
#  - game modes run with -TagFast (Game/TagClock.h: the engine steps a fixed 1/60 s a frame with no frame cap, the game's
#    timers on that stepped clock, the capture draw loaded whole at once) and -nullrhi unless the mode is marked Draw
#    (no check reads pixels: the screenshots the modes take are for people; input and gfx need Slate's painted layout
#    and image sizes); as many at once as memory allows, started one at a time while the machine has the
#    memory for another (-GameFreeGB); each in its own saved folder (Saved_gate<n>: the user's settings copied in, so
#    one mode's saves - depth chart, bindings, recent calls - never reach another, nor the user's own); modes that pass
#    state through Saved (the hit-stop pair) share one folder and run in order;
#  - SimTests runs its tests across worker processes (SimTests.exe --jobs, identical output) and, with the digest,
#    beside the editor build and the game modes.
#
# Results: PASS, FAIL, TIMEOUT, BLOCKED (another UnrealEditor.exe is running: a running game holds the Live Coding
# build lock, the DLLs and the GPU), SKIPPED (its tool is missing, or what it needs failed first). FAIL, TIMEOUT and
# BLOCKED fail the gate. The gate kills only processes it started itself (and, for builds, their own child processes).
param(
    [switch]$Full,
    [switch]$Quick,
    [switch]$Realtime,
    [int]$Jobs = 0,
    [double]$GameFreeGB = 12,
    [string]$Only = "",
    [string]$Skip = "",
    [string]$Modes = "",
    [switch]$DryRun,
    [switch]$Strict,
    [double]$TimeoutScale = 1
)
$ErrorActionPreference = "Stop"
Set-StrictMode -Version 2

# ------------------------------------------------------------------------------------------------ configuration
$Proj      = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path          # Unreal\TAGGridiron
$Tools     = Join-Path $Proj "Tools"
$UProject  = Join-Path $Proj "TAGGridiron.uproject"
$UERoot    = "C:\Program Files\Epic Games\UE_5.8"
$Editor    = Join-Path $UERoot "Engine\Binaries\Win64\UnrealEditor.exe"
$BuildBat  = Join-Path $UERoot "Engine\Build\BatchFiles\Build.bat"
$VcVars    = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"  # (build_calibrate.bat needs it)
$GameDll   = Join-Path $Proj "Binaries\Win64\UnrealEditor-TAGGridiron.dll"

# golden sim digest (07 A3, Tools/SimDigest.cpp), built by build_calibrate.bat. With no arguments it checks this build
# against Tools/QA/golden_sim.txt (exit 0 match, 1 mismatch, 2 usage / no golden file, 3 non-deterministic).
# $DigestArgs may use {golden} (the quoted $DigestGolden) and {golden_dir} (its folder, for "--dir {golden_dir}");
# $DigestGolden is only used to report SKIPPED when the committed file is missing ("" = don't check).
$DigestExe    = Join-Path $Tools "build\SimDigest.exe"
$DigestArgs   = ""
$DigestGolden = Join-Path $Tools "QA\golden_sim.txt"
# SimTests: no arguments = one thread (-Realtime); the fast way's worker processes (Tools/SimTestsRun.h): the tests that
# change the shared league run in their serial order on one worker, the rest beside them from saved copies of the league
# as the serial run would hand it to them - output byte-identical to the serial run, ~630 s against ~960-1090 s (that
# chain is the floor; 4 workers reach it). (--fresh, every test on a new league, is ~225 s but is not the same suite: 2
# tests fail and 27 print other numbers, the injuries of earlier tests gone - not used here.)
$SimTestsFastArgs = "--jobs 4"
# the legacy list (Research/EAGameplay/08 D3, Tools/SimTestsLegacy.h): one test or more per long-running complaint about the
# big football games; a known finding is an expected fail (XFAIL) and does not fail the row, a new failure does. And the
# sim-only determinism check: the same seeds in two single-process runs and split over three worker processes in another
# order, every step of every play hashed, byte-identical. Both built by build_calibrate.bat (Tools/SimProof.cpp).
$ProofExe = Join-Path $Tools "build\SimProof.exe"
$DeterminismArgs = "--determinism --games 24"

$BuildTarget  = "TAGGridironEditor Win64 Development"
$BuildExtra   = "-WaitMutex -NoHotReloadFromIDE"

# timeouts in seconds
$TBuildSim = 900; $TSimTests = 2400; $TDigest = 900; $TBuildEditor = 2700; $TCrashes = 300; $TLegacy = 1500; $TDeterminism = 900

# flags every engine run gets (each mode adds its own; -abslog is added per mode)
$GameCommon = "-game -RenderOffscreen -ForceRes -ResX=1280 -ResY=720 -LiveCoding=0 -unattended -nosplash -AsyncLoadingThread -TagNoBooth -TagAudioSilent"
# ... and the fast way's (with -nullrhi unless the mode Draws; -RenderOffscreen stays: Slate still lays out and ticks the
# widgets - the graphics, the play call, the viewport size the cameras' on-screen tests use)
$FastCommon = "-TagFast"

# The self-checking game modes (07 section 2.1 inventory + the A2 soak). Each must log "TAG RESULT <mode> pass=<n> fail=<n>"
# and exit non-zero on failure; a missing result line, pass=0, fail>0, a non-zero exit, a timeout or a crash report
# written during the run is a FAIL. On = $false leaves a mode out of -Full (it still runs when named in -Modes).
# Quick: in -Quick. Timeout: the real-time run's; FastTimeout: the fast run's (~3x its measured time + the launch).
# Draw: drawn in the fast way too - input (Slate moves the focus by the widgets' painted geometry: under -nullrhi the menu's d-pad did not move it) and gfx (the team marks are images whose size comes from the renderer: 0 x 0 without one). Chain: modes that run in this order in one saved folder.
$GameModes = @(
    @{ Name = "pause";    On = $true; Timeout = 300; FastTimeout = 180; Flags = "-TagPauseTest -TagLoadSecs=3" },
    @{ Name = "input";    On = $true; Timeout = 300; FastTimeout = 240; Draw = $true; Flags = "-TagInputTest -TagNoLoad" },
    @{ Name = "controls"; On = $true; Timeout = 300; FastTimeout = 180; Flags = "-TagControlsTest -TagUserKicks -TagNoLoad" },
    @{ Name = "multi";    On = $true; Timeout = 480; FastTimeout = 180; Flags = "-TagMultiTest" },
    @{ Name = "artpad";   On = $true; Timeout = 480; FastTimeout = 180; Flags = "-TagArtTest -TagPadTest" },
    @{ Name = "padplay";  On = $true; Timeout = 660; FastTimeout = 300; Quick = $true; Flags = "-TagPadPlayTest" },
    @{ Name = "feel";        On = $true; Timeout = 900; FastTimeout = 240; Quick = $true; Flags = "-TagFeelTest" },
    @{ Name = "hitstop-off"; On = $true; Timeout = 900; FastTimeout = 360; Chain = "hitstop"; Flags = "-TagHitStopTest -TagNoHitStop -TagWeatherSeed=7 -TagHitStopPlays=16 -TagQuarterLen=120 -TagNoLoad" },
    @{ Name = "hitstop";     On = $true; Timeout = 900; FastTimeout = 300; Chain = "hitstop"; Flags = "-TagHitStopTest -TagWeatherSeed=7 -TagHitStopPlays=16 -TagQuarterLen=120 -TagNoLoad" },
    @{ Name = "recent"; On = $true; Timeout = 180; FastTimeout = 180; Flags = "-TagRecentTest -TagNoLoad" },
    @{ Name = "replay"; On = $true; Timeout = 900; FastTimeout = 240; Quick = $true; Flags = "-TagReplayTest -TagWeatherSeed=7 -TagNoLoad -TagRecentReset -TagRecentNoSave" },
    @{ Name = "shots";  On = $true; Timeout = 900; FastTimeout = 360; Quick = $true; Flags = "-TagShotTest -TagWeatherSeed=7 -TagNoLoad -TagRecentReset -TagRecentNoSave" },
    @{ Name = "pace";   On = $true; Timeout = 900; FastTimeout = 400; Flags = "-TagPaceTest -TagWeatherSeed=7 -TagNoLoad -TagRecentReset -TagRecentNoSave" },
    @{ Name = "open";   On = $true; Timeout = 300; FastTimeout = 180; Flags = "-TagOpenTest -TagWeatherSeed=7 -TagNoLoad -TagRecentReset -TagRecentNoSave" },
    @{ Name = "halftime"; On = $true; Timeout = 600; FastTimeout = 240; Flags = "-TagHalftimeTest -TagWeatherSeed=7 -TagNoLoad -TagRecentReset -TagRecentNoSave" },
    @{ Name = "postgame"; On = $true; Timeout = 900; FastTimeout = 300; Flags = "-TagPostgameTest -TagWeatherSeed=7 -TagNoLoad -TagRecentReset -TagRecentNoSave" },
    @{ Name = "callcoach"; On = $true; Timeout = 400; FastTimeout = 180; Flags = "-TagCallCoachTest -TagNoLoad" },
    @{ Name = "gfx";        On = $true; Timeout = 420; FastTimeout = 300; Draw = $true; Flags = "-TagGfxShots -TagNoLoad" },
    @{ Name = "mix";        On = $true; Timeout = 300; FastTimeout = 180; Flags = "-TagMixTest -TagSoak=120 -TagNoLoad -TagAudioLog" },
    @{ Name = "mix-legacy"; On = $true; Timeout = 300; FastTimeout = 180; Flags = "-TagMixTest -TagMixLegacy -TagSoak=120 -TagNoLoad -TagAudioLog" },
    @{ Name = "chart";    On = $true; Timeout = 900; FastTimeout = 400; Flags = "-TagChartTest -TagSoak=540 -TagQuarterLen=60 -TagNoLoad" },
    @{ Name = "soak";     On = $true; Timeout = 900; FastTimeout = 400; Quick = $true; Flags = "-TagSoak=600 -TagQuarterLen=60 -TagNoLoad -TagWeatherSeed=7" }
)
$ResultRx = 'TAG RESULT\s+(\S+)\s+pass=(\d+)\s+fail=(\d+)'
# processes the gate never stops, even when they descend from one it started
$Protected = @("zenserver", "CrashReportClient", "CrashReportClientEditor", "UnrealTraceServer")

# ------------------------------------------------------------------------------------------------ helpers
function Split-List([string]$s) { @($s -split "[,\s]+" | Where-Object { $_ }) }   # (-File hands a list over as one string)
function Get-Prop($h, [string]$k, $def) { if ($h.ContainsKey($k)) { $h[$k] } else { $def } }

$Stamp   = Get-Date -Format "yyyyMMdd_HHmmss"
$GateDir = Join-Path $Proj "Saved\Gate\$Stamp"
$Start   = Get-Date
$Rows    = New-Object System.Collections.ArrayList
$script:Running = $null      # the foreground process the gate is waiting on (stopped if the gate itself is interrupted)
$script:Bg = New-Object System.Collections.ArrayList   # background processes (SimTests, digest, game modes)

function Add-Row([string]$Stage, [string]$Result, [double]$Secs, [string]$Detail, [string]$Log = "") {
    $r = [pscustomobject]@{ Stage = $Stage; Result = $Result; Secs = [math]::Round($Secs, 0); Detail = $Detail; Log = $Log }
    [void]$Rows.Add($r)
    $line = "{0,-16} {1,-8} {2,5}s  {3}" -f $Stage, $Result, $r.Secs, $Detail
    Write-Output $line
}

function Get-OtherEditors {
    # UnrealEditor.exe processes the gate did not start itself
    $mine = @($script:Bg | ForEach-Object { $_.P.Id })
    @(Get-CimInstance Win32_Process -Filter "Name='UnrealEditor.exe'" -ErrorAction SilentlyContinue | Where-Object { $mine -notcontains [int]$_.ProcessId })
}

function Get-FreeMB { [int]((Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1024) }

function Get-OwnDescendants([int]$RootPid, [datetime]$RootStart) {
    $all = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue)
    $found = New-Object System.Collections.ArrayList
    $seen = @{}
    $queue = New-Object System.Collections.Queue
    $queue.Enqueue($RootPid)
    while ($queue.Count -gt 0) {
        $parent = $queue.Dequeue()
        foreach ($c in $all) {
            # (a child is ours only if it started after our root did: Windows reuses process ids)
            if ($c.ParentProcessId -eq $parent -and $c.ProcessId -ne $RootPid -and $c.CreationDate -ge $RootStart -and -not $seen.ContainsKey([int]$c.ProcessId)) {
                $seen[[int]$c.ProcessId] = $true
                [void]$found.Add($c); $queue.Enqueue([int]$c.ProcessId)
            }
        }
    }
    , $found
}

function Stop-Own($Proc, [switch]$Tree) {
    # stops a process this script started (and with -Tree its own descendants), never anything else
    if (-not $Proc -or $Proc.HasExited) { return }
    if ($Tree) {
        foreach ($c in (Get-OwnDescendants $Proc.Id $Proc.StartTime)) {
            $n = [IO.Path]::GetFileNameWithoutExtension($c.Name)
            if ($Protected -contains $n) { continue }
            try { Stop-Process -Id $c.ProcessId -Force -ErrorAction Stop } catch {}
        }
    }
    try { $Proc.Kill() } catch {}
    try { [void]$Proc.WaitForExit(30000) } catch {}
}

function Start-Own([string]$Exe, [string]$ArgLine, [string]$Log, [string]$WorkDir = $Proj, [switch]$NoRedirect) {
    $sp = @{ FilePath = $Exe; PassThru = $true; WorkingDirectory = $WorkDir }
    if ($ArgLine) { $sp.ArgumentList = $ArgLine }      # (Start-Process refuses an empty argument list)
    if (-not $NoRedirect) { $sp.NoNewWindow = $true; $sp.RedirectStandardOutput = $Log; $sp.RedirectStandardError = "$Log.err" }
    $p = Start-Process @sp
    $null = $p.Handle            # (PowerShell 5.1: without the handle ExitCode reads empty after the exit)
    $p
}

function Finish-Own($P, [string]$Log, [switch]$NoRedirect) {
    $code = $null
    try { $code = $P.ExitCode } catch {}
    if (-not $NoRedirect -and (Test-Path "$Log.err")) {
        $err = Get-Content "$Log.err" -Raw -ErrorAction SilentlyContinue
        if ($err) { Add-Content -Path $Log -Value $err }
        Remove-Item "$Log.err" -ErrorAction SilentlyContinue
    }
    $code
}

function Invoke-Own([string]$Exe, [string]$ArgLine, [int]$Timeout, [string]$Log, [string]$WorkDir = $Proj, [switch]$Tree, [switch]$NoRedirect) {
    # runs one process with a wall-clock timeout; returns @{ Exit; TimedOut; Secs }
    $t0 = Get-Date
    $Timeout = [math]::Max(1, [int]($Timeout * $TimeoutScale))
    $p = Start-Own $Exe $ArgLine $Log $WorkDir -NoRedirect:$NoRedirect
    $script:Running = $p
    $timedOut = -not $p.WaitForExit($Timeout * 1000)
    if ($timedOut) { Stop-Own $p -Tree:$Tree } else { $p.WaitForExit() }
    $script:Running = $null
    $code = Finish-Own $p $Log -NoRedirect:$NoRedirect
    @{ Exit = $code; TimedOut = $timedOut; Secs = ((Get-Date) - $t0).TotalSeconds; Timeout = $Timeout }
}

function Get-CrashFolders([string]$Saved = (Join-Path $Proj "Saved")) {
    $d = Join-Path $Saved "Crashes"
    if (Test-Path $d) { @(Get-ChildItem $d -Directory | ForEach-Object { $_.Name }) } else { @() }
}

function Find-Python {
    foreach ($c in @("python", "py")) {
        $cmd = Get-Command $c -ErrorAction SilentlyContinue
        if ($cmd) { return $cmd.Source }
    }
    $null
}

function First-Lines([string]$Path, [string]$Pattern, [int]$N = 3) {
    if (-not (Test-Path $Path)) { return "" }
    $m = @(Select-String -Path $Path -Pattern $Pattern -ErrorAction SilentlyContinue | Select-Object -First $N | ForEach-Object { $_.Line.Trim() })
    ($m -join " | ")
}

# ------------------------------------------------------------------------------------------------ which stages
$AllStages = @("build-sim", "simtests", "digest", "legacy", "determinism", "build-editor", "game", "crashes")
$SimTier   = @("build-sim", "simtests", "digest", "legacy", "determinism", "crashes")
$Tier = if ($Full) { "full" } elseif ($Quick) { "quick" } elseif ($Only -or $Modes) { "custom" } else { "sim" }
$Wanted = if ($Full -or $Quick) { $AllStages } else { $SimTier }
$OnlyL = @(Split-List $Only); $SkipL = @(Split-List $Skip); $ModeL = @(Split-List $Modes)
foreach ($s in ($OnlyL + $SkipL)) { if ($AllStages -notcontains $s) { Write-Output "unknown stage '$s' (stages: $($AllStages -join ', '))"; exit 2 } }
foreach ($m in $ModeL) { if (-not ($GameModes | Where-Object { $_.Name -eq $m })) { Write-Output "unknown mode '$m' (modes: $(($GameModes | ForEach-Object { $_.Name }) -join ', '))"; exit 2 } }
if ($OnlyL.Count) { $Wanted = @($AllStages | Where-Object { $OnlyL -contains $_ }) }
if ($ModeL.Count -and $Wanted -notcontains "game") { $Wanted = @($AllStages | Where-Object { $Wanted -contains $_ -or $_ -eq "game" }) }
$Wanted = @($Wanted | Where-Object { $SkipL -notcontains $_ })
$RunModes = @($GameModes | Where-Object { if ($ModeL.Count) { $ModeL -contains $_.Name } elseif ($Quick -and -not $Full) { Get-Prop $_ "Quick" $false } else { $_.On } })
$Fast = -not $Realtime
if ($Jobs -le 0) {
    # what memory allows: an editor game takes ~12 GB of RAM at its peak (-TagFast loads the whole capture draw at once;
    # measured 11.5-12.8 GB working set) - on a 32 GB PC with ~14-16 GB free, one at a time
    $Jobs = if ($Realtime) { 1 } else { [math]::Max(1, [math]::Min(3, [math]::Floor((Get-FreeMB) / 1024 / $GameFreeGB))) }
}
if ($Realtime) { $Jobs = 1 }

if (-not $DryRun) { New-Item -ItemType Directory -Force -Path $GateDir | Out-Null }
Write-Output ("TAG gate {0}{1} {2}  stages: {3}{4}" -f $Tier, $(if ($Realtime) { " (real time)" } else { " (fast, $Jobs game(s) at once)" }), $Stamp, ($Wanted -join ", "),
    $(if ($Wanted -contains "game") { "  modes: " + (($RunModes | ForEach-Object { $_.Name }) -join ", ") } else { "" }))
if (-not $DryRun) { Write-Output "logs: $GateDir" }
Write-Output ""

$Failed = @{}     # stage -> $true when it did not pass (later stages that need it are SKIPPED)
$GameRan = $false

# ---------------------------------------------------------------------------------------- background stages (fast way)
# a stage started now and judged later: @{ Stage; P; Log; T0; Timeout; Judge (scriptblock: $r -> adds the row) }
function Start-Bg([string]$Stage, [string]$Exe, [string]$ArgLine, [int]$Timeout, [string]$Log, [string]$WorkDir, [scriptblock]$Judge) {
    $p = Start-Own $Exe $ArgLine $Log $WorkDir
    $b = [pscustomobject]@{ Stage = $Stage; P = $p; Log = $Log; T0 = Get-Date; Timeout = [math]::Max(1, [int]($Timeout * $TimeoutScale)); Judge = $Judge; Kind = "stage" }
    [void]$script:Bg.Add($b)
    Write-Output ("  ({0} started beside the rest, pid {1})" -f $Stage, $p.Id)
}
function Wait-Bg([string]$Stage) {
    foreach ($b in @($script:Bg | Where-Object { $_.Kind -eq "stage" -and $_.Stage -eq $Stage })) {
        # (judged on its own run: it may have ended long before the game modes did)
        $left = $b.Timeout - ((Get-Date) - $b.T0).TotalSeconds
        $timedOut = -not $b.P.HasExited -and ($left -le 0 -or -not $b.P.WaitForExit([int]([math]::Max(0, $left) * 1000)))
        if ($timedOut) { Stop-Own $b.P } else { $b.P.WaitForExit() }
        $secs = if ($timedOut) { ((Get-Date) - $b.T0).TotalSeconds } else { try { ($b.P.ExitTime - $b.P.StartTime).TotalSeconds } catch { ((Get-Date) - $b.T0).TotalSeconds } }
        if (-not $timedOut -and $secs -gt $b.Timeout) { $timedOut = $true }
        $code = Finish-Own $b.P $b.Log
        $script:Bg.Remove($b)
        & $b.Judge @{ Exit = $code; TimedOut = $timedOut; Secs = $secs; Timeout = $b.Timeout } $b.Log
    }
}

$JudgeSimTests = {
    param($r, $log)
    $sum = First-Lines $log "\d+ passed, \d+ failed" 1
    if ($r.TimedOut) { Add-Row "simtests" "TIMEOUT" $r.Secs "over $($r.Timeout) s" $log; $Failed["simtests"] = $true }
    elseif ($r.Exit -ne 0) { Add-Row "simtests" "FAIL" $r.Secs ("exit $($r.Exit) $sum " + (First-Lines $log "^\s*FAIL" 3)) $log; $Failed["simtests"] = $true }
    else { Add-Row "simtests" "PASS" $r.Secs $sum $log }
}
$JudgeDigest = {
    param($r, $log)
    if ($r.TimedOut) { Add-Row "digest" "TIMEOUT" $r.Secs "over $($r.Timeout) s" $log; $Failed["digest"] = $true }
    elseif ($r.Exit -ne 0) {
        $what = switch ($r.Exit) { 1 { "mismatch" } 2 { "usage / no golden file" } 3 { "non-deterministic" } default { "exit $($r.Exit)" } }
        Add-Row "digest" "FAIL" $r.Secs ("$what (exit $($r.Exit)): " + (First-Lines $log "FAIL|NON-DETERMINISTIC|game \d+|golden|now|first" 4)) $log; $Failed["digest"] = $true
    }
    else { Add-Row "digest" "PASS" $r.Secs (First-Lines $log "SimDigest: PASS|PASS" 1) $log }
}

$JudgeLegacy = {
    param($r, $log)
    $sum = First-Lines $log "^legacy: \d+ passed" 1
    if ($r.TimedOut) { Add-Row "legacy" "TIMEOUT" $r.Secs "over $($r.Timeout) s" $log; $Failed["legacy"] = $true }
    elseif ($r.Exit -ne 0) { Add-Row "legacy" "FAIL" $r.Secs ("exit $($r.Exit) $sum " + (First-Lines $log "^\s*FAIL" 3)) $log; $Failed["legacy"] = $true }
    else { Add-Row "legacy" "PASS" $r.Secs $sum $log }
}
$JudgeDeterminism = {
    param($r, $log)
    $sum = First-Lines $log "^determinism:" 1
    if ($r.TimedOut) { Add-Row "determinism" "TIMEOUT" $r.Secs "over $($r.Timeout) s" $log; $Failed["determinism"] = $true }
    elseif ($r.Exit -ne 0) { Add-Row "determinism" "FAIL" $r.Secs ("exit $($r.Exit) $sum " + (First-Lines $log "first difference" 1)) $log; $Failed["determinism"] = $true }
    else { Add-Row "determinism" "PASS" $r.Secs $sum $log }
}

# ---------------------------------------------------------------------------------------- game modes
function Get-ModeArgs($m, [string]$Log, [string]$Suffix) {
    $a = "`"$UProject`" $GameCommon"
    if ($Fast) {
        $a += " $FastCommon"
        if (-not (Get-Prop $m "Draw" $false)) { $a += " -nullrhi" }
        if ($Suffix) { $a += " -saveddirsuffix=$Suffix" }
    }
    "$a $($m.Flags) -abslog=`"$Log`""
}

function Judge-Mode($m, $r, [string]$Log, [string[]]$NewCrash) {
    $stage = "game:" + $m.Name
    $res = @()
    if (Test-Path $Log) { $res = @(Select-String -Path $Log -Pattern $ResultRx | ForEach-Object { $_.Matches[0] }) }
    $pass = 0; $fail = 0
    foreach ($x in $res) { $pass += [int]$x.Groups[2].Value; $fail += [int]$x.Groups[3].Value }
    $tagTimeout = (Test-Path $Log) -and (Select-String -Path $Log -Pattern "TAG timeout" -Quiet)
    $why = @()
    if ($r.TimedOut) { $why += "gate timeout $($r.Timeout) s (stopped)" }
    if ($tagTimeout) { $why += "game logged TAG timeout" }
    if ($NewCrash.Count) { $why += "crash report " + ($NewCrash -join ", ") }
    if (-not $r.TimedOut -and $r.Exit -ne 0) { $why += "exit $($r.Exit)" }
    if (-not (Test-Path $Log)) { $why += "no log written" }
    elseif (-not $res.Count) { $why += "no 'TAG RESULT' line" }
    elseif ($fail -gt 0) { $why += "fail=$fail " + (First-Lines $Log "FAIL" 2) }
    elseif ($pass -eq 0) { $why += "pass=0 (nothing was checked)" }
    $detail = if ($res.Count) { "pass=$pass fail=$fail" } else { "" }
    if ($why.Count) {
        $verdict = if ($r.TimedOut -or $tagTimeout) { "TIMEOUT" } else { "FAIL" }
        Add-Row $stage $verdict $r.Secs (($detail, ($why -join "; ")) -join " ").Trim() $Log
    } else { Add-Row $stage "PASS" $r.Secs "$detail exit 0" $Log }
}

function Run-GameModesSerial {
    # the old way: one at a time, at real time, drawn, in the shared Saved folder
    foreach ($m in $RunModes) {
        $stage = "game:" + $m.Name
        $log = Join-Path $GateDir ($m.Name + ".log")
        $argLine = Get-ModeArgs $m $log ""
        $others = @(Get-OtherEditors)
        if ($DryRun) {
            Add-Row $stage "DRYRUN" 0 ("UnrealEditor.exe $argLine (timeout $($m.Timeout) s)" + $(if ($others.Count) { "  [would be BLOCKED now]" } else { "" }))
            continue
        }
        if ($others.Count) {
            Add-Row $stage "BLOCKED" 0 ("UnrealEditor.exe running (pid " + (($others | ForEach-Object { $_.ProcessId }) -join ", ") + "): close it first")
            continue
        }
        if (Get-Process -Name UnrealBuildTool -ErrorAction SilentlyContinue) {
            Write-Output "  (note: an UnrealBuildTool build is running; the game waits for it at TurnkeySupport and may time out)"
        }
        $before = @(Get-CrashFolders)
        $script:GameRan = $true
        $r = Invoke-Own $Editor $argLine $m.Timeout $log $Proj -NoRedirect
        $newCrash = @(Get-CrashFolders | Where-Object { $before -notcontains $_ })
        Judge-Mode $m $r $log $newCrash
    }
}

function Run-GameModesParallel {
    # units: a chain's modes in order (one saved folder), every other mode alone; the longest first
    $units = New-Object System.Collections.ArrayList
    $byChain = @{}
    foreach ($m in $RunModes) {
        $c = Get-Prop $m "Chain" ""
        if ($c) {
            if (-not $byChain.ContainsKey($c)) { $u = [pscustomobject]@{ Modes = (New-Object System.Collections.ArrayList); Est = 0 }; $byChain[$c] = $u; [void]$units.Add($u) }
            [void]$byChain[$c].Modes.Add($m); $byChain[$c].Est += $m.FastTimeout
        } else { $u = [pscustomobject]@{ Modes = (New-Object System.Collections.ArrayList); Est = $m.FastTimeout }; [void]$u.Modes.Add($m); [void]$units.Add($u) }
    }
    $order = @($units | Sort-Object -Property Est -Descending)
    $n = 0
    foreach ($u in $order) { $n++; $u | Add-Member -NotePropertyName Suffix -NotePropertyValue ("gate" + $n); $u | Add-Member -NotePropertyName Next -NotePropertyValue 0 }
    if ($DryRun) {
        foreach ($u in $order) { foreach ($m in $u.Modes) {
            $log = Join-Path $GateDir ($m.Name + ".log")
            Add-Row ("game:" + $m.Name) "DRYRUN" 0 ("UnrealEditor.exe " + (Get-ModeArgs $m $log $u.Suffix) + " (timeout $($m.FastTimeout) s)")
        } }
        return
    }
    $others = @(Get-OtherEditors)
    if ($others.Count) {
        foreach ($m in $RunModes) { Add-Row ("game:" + $m.Name) "BLOCKED" 0 ("UnrealEditor.exe running (pid " + (($others | ForEach-Object { $_.ProcessId }) -join ", ") + "): close it first") }
        return
    }
    $userCfg = Join-Path $Proj "Saved\Config\WindowsEditor"
    $queue = New-Object System.Collections.Queue
    foreach ($u in $order) { $queue.Enqueue($u) }
    $live = New-Object System.Collections.ArrayList     # @{ Unit; Mode; P; T0; Log; Timeout; Saved; Before }
    $lastStart = [datetime]::MinValue
    $script:GameRan = $true
    $startNext = {
        param($u)
        $m = $u.Modes[$u.Next]
        $log = Join-Path $GateDir ($m.Name + ".log")
        $saved = Join-Path $Proj ("Saved_" + $u.Suffix)
        if ($u.Next -eq 0) {
            # a fresh saved folder holding a copy of the user's settings
            if (Test-Path $saved) { Remove-Item -Recurse -Force $saved }
            New-Item -ItemType Directory -Force -Path (Join-Path $saved "Config") | Out-Null
            if (Test-Path $userCfg) { Copy-Item -Recurse -Force $userCfg (Join-Path $saved "Config\WindowsEditor") }
        }
        $p = Start-Own $Editor (Get-ModeArgs $m $log $u.Suffix) $log $Proj -NoRedirect
        $script:Bg.Add([pscustomobject]@{ Stage = "game:" + $m.Name; P = $p; Kind = "game" }) | Out-Null
        [pscustomobject]@{ Unit = $u; Mode = $m; P = $p; T0 = Get-Date; Log = $log; Saved = $saved; Before = @(Get-CrashFolders $saved); GlobalBefore = @(Get-CrashFolders);
            Timeout = [math]::Max(1, [int]($m.FastTimeout * $TimeoutScale)); FreeAtStart = (Get-FreeMB) }
    }
    while ($queue.Count -or $live.Count) {
        # start the next unit: a free slot, 15 s after the last start (the loads peak together otherwise), and the memory
        if ($queue.Count -and $live.Count -lt $Jobs -and ((Get-Date) - $lastStart).TotalSeconds -ge 15 -and ($live.Count -eq 0 -or (Get-FreeMB) -ge $GameFreeGB * 1024)) {
            $u = $queue.Dequeue()
            $x = & $startNext $u
            [void]$live.Add($x); $lastStart = Get-Date
            Write-Output ("  {0:HH:mm:ss} game:{1} started (pid {2}, {3} MB free, {4} running)" -f (Get-Date), $x.Mode.Name, $x.P.Id, $x.FreeAtStart, $live.Count)
        }
        foreach ($x in @($live)) {
            $el = ((Get-Date) - $x.T0).TotalSeconds
            $timedOut = $false
            if (-not $x.P.HasExited -and $el -gt $x.Timeout) { Stop-Own $x.P -Tree; $timedOut = $true }
            if (-not $x.P.HasExited) { continue }
            $code = Finish-Own $x.P $x.Log -NoRedirect
            foreach ($b in @($script:Bg | Where-Object { $_.Kind -eq "game" -and $_.P.Id -eq $x.P.Id })) { $script:Bg.Remove($b) }
            [void]$live.Remove($x)
            # its crash reports: in its own saved folder (moved to Saved\Crashes, where crashes.py and the register read)
            $newCrash = @(Get-CrashFolders $x.Saved | Where-Object { $x.Before -notcontains $_ })
            foreach ($c in $newCrash) {
                $dst = Join-Path $Proj "Saved\Crashes"
                New-Item -ItemType Directory -Force -Path $dst | Out-Null
                try { Move-Item -Force (Join-Path $x.Saved "Crashes\$c") (Join-Path $dst $c) } catch {}
            }
            Judge-Mode $x.Mode @{ Exit = $code; TimedOut = $timedOut; Secs = $el; Timeout = $x.Timeout } $x.Log $newCrash
            $u = $x.Unit
            $u.Next++
            if ($u.Next -lt $u.Modes.Count) {
                $y = & $startNext $u
                [void]$live.Add($y)
                Write-Output ("  {0:HH:mm:ss} game:{1} started after {2} (pid {3})" -f (Get-Date), $y.Mode.Name, $x.Mode.Name, $y.P.Id)
            }
            else { try { Remove-Item -Recurse -Force $x.Saved -ErrorAction Stop } catch { Write-Output "  (could not remove $($x.Saved): $($_.Exception.Message))" } }
        }
        Start-Sleep -Milliseconds 500
    }
}

try {
    # ---------------------------------------------------------------------------------------- build-sim
    if ($Wanted -contains "build-sim") {
        $bat = Join-Path $Tools "build_calibrate.bat"
        if (-not (Test-Path $bat)) { Add-Row "build-sim" "SKIPPED" 0 "no $bat" }
        elseif (-not (Test-Path $VcVars)) { Add-Row "build-sim" "SKIPPED" 0 "MSVC Build Tools not found ($VcVars)"; $Failed["build-sim"] = $true }
        elseif ($DryRun) { Add-Row "build-sim" "DRYRUN" 0 "cmd /c `"$bat`" (timeout $TBuildSim s)" }
        else {
            $log = Join-Path $GateDir "build-sim.log"
            $r = Invoke-Own "cmd.exe" "/d /c `"`"$bat`"`"" $TBuildSim $log $Tools -Tree
            if ($r.TimedOut) { Add-Row "build-sim" "TIMEOUT" $r.Secs "over $($r.Timeout) s" $log; $Failed["build-sim"] = $true }
            elseif ($r.Exit -ne 0) { Add-Row "build-sim" "FAIL" $r.Secs ("exit $($r.Exit): " + (First-Lines $log "error|not found")) $log; $Failed["build-sim"] = $true }
            else { Add-Row "build-sim" "PASS" $r.Secs "build_calibrate.bat" $log }
        }
    }

    # ---------------------------------------------------------------------------------------- simtests
    if ($Wanted -contains "simtests") {
        $exe = Join-Path $Tools "build\SimTests.exe"
        $sargs = if ($Fast) { $SimTestsFastArgs } else { "" }
        if ($Failed.ContainsKey("build-sim")) { Add-Row "simtests" "SKIPPED" 0 "sim build did not pass (the exe would be stale)" }
        elseif (-not (Test-Path $exe)) { Add-Row "simtests" "SKIPPED" 0 "no $exe (run build_calibrate.bat)" }
        elseif ($DryRun) { Add-Row "simtests" "DRYRUN" 0 "`"$exe`" $sargs (timeout $TSimTests s)" }
        elseif ($Fast) { Start-Bg "simtests" $exe $sargs $TSimTests (Join-Path $GateDir "simtests.log") $Tools $JudgeSimTests }
        else {
            $log = Join-Path $GateDir "simtests.log"
            $r = Invoke-Own $exe $sargs $TSimTests $log $Tools
            & $JudgeSimTests $r $log
        }
    }

    # ---------------------------------------------------------------------------------------- digest
    if ($Wanted -contains "digest") {
        $dargs = $DigestArgs
        if ($DigestGolden) { $dargs = $dargs.Replace("{golden}", "`"$DigestGolden`"").Replace("{golden_dir}", "`"" + (Split-Path $DigestGolden) + "`"") }
        $dargs = $dargs.Replace("{golden}", "").Replace("{golden_dir}", "").Trim()
        if ($Failed.ContainsKey("build-sim")) { Add-Row "digest" "SKIPPED" 0 "sim build did not pass (the exe would be stale)" }
        elseif (-not (Test-Path $DigestExe)) { Add-Row "digest" "SKIPPED" 0 "no $DigestExe yet (07 A3; built by build_calibrate.bat)" }
        elseif ($DigestGolden -and -not (Test-Path $DigestGolden)) { Add-Row "digest" "SKIPPED" 0 "no golden file $DigestGolden (bless one first)" }
        elseif ($DryRun) { Add-Row "digest" "DRYRUN" 0 "`"$DigestExe`" $dargs (timeout $TDigest s)" }
        elseif ($Fast) { Start-Bg "digest" $DigestExe $dargs $TDigest (Join-Path $GateDir "digest.log") $Tools $JudgeDigest }
        else {
            $log = Join-Path $GateDir "digest.log"
            $r = Invoke-Own $DigestExe $dargs $TDigest $log $Tools
            & $JudgeDigest $r $log
        }
    }

    # ---------------------------------------------------------------------------------------- legacy, determinism
    foreach ($st in @(@{ Name = "legacy"; Args = ""; T = $TLegacy; J = $JudgeLegacy }, @{ Name = "determinism"; Args = $DeterminismArgs; T = $TDeterminism; J = $JudgeDeterminism })) {
        if ($Wanted -notcontains $st.Name) { continue }
        if ($Failed.ContainsKey("build-sim")) { Add-Row $st.Name "SKIPPED" 0 "sim build did not pass (the exe would be stale)" }
        elseif (-not (Test-Path $ProofExe)) { Add-Row $st.Name "SKIPPED" 0 "no $ProofExe (run build_calibrate.bat)" }
        elseif ($DryRun) { Add-Row $st.Name "DRYRUN" 0 "`"$ProofExe`" $($st.Args) (timeout $($st.T) s)" }
        elseif ($Fast) { Start-Bg $st.Name $ProofExe $st.Args $st.T (Join-Path $GateDir ($st.Name + ".log")) $Tools $st.J }
        else {
            $log = Join-Path $GateDir ($st.Name + ".log")
            $r = Invoke-Own $ProofExe $st.Args $st.T $log $Tools
            & $st.J $r $log
        }
    }

    # ---------------------------------------------------------------------------------------- build-editor
    if ($Wanted -contains "build-editor") {
        $others = @(Get-OtherEditors)
        if (-not (Test-Path $BuildBat)) { Add-Row "build-editor" "SKIPPED" 0 "no $BuildBat"; $Failed["build-editor"] = $true }
        elseif ($others.Count -and -not $DryRun) {
            Add-Row "build-editor" "BLOCKED" 0 ("UnrealEditor.exe running (pid " + (($others | ForEach-Object { $_.ProcessId }) -join ", ") + "): close it first")
            $Failed["build-editor"] = $true
        }
        else {
            $line = "/d /c `"`"$BuildBat`" $BuildTarget -Project=`"$UProject`" $BuildExtra`""
            if ($DryRun) { Add-Row "build-editor" "DRYRUN" 0 ("cmd $line (timeout $TBuildEditor s)" + $(if ($others.Count) { "  [would be BLOCKED now: UnrealEditor.exe running]" } else { "" })) }
            else {
                $log = Join-Path $GateDir "build-editor.log"
                $r = Invoke-Own "cmd.exe" $line $TBuildEditor $log $Proj -Tree
                if ($r.TimedOut) { Add-Row "build-editor" "TIMEOUT" $r.Secs "over $($r.Timeout) s" $log; $Failed["build-editor"] = $true }
                elseif ($r.Exit -ne 0) { Add-Row "build-editor" "FAIL" $r.Secs ("exit $($r.Exit): " + (First-Lines $log "error |Live Coding|Result:" 3)) $log; $Failed["build-editor"] = $true }
                else { Add-Row "build-editor" "PASS" $r.Secs (First-Lines $log "Result:|Total execution time" 1) $log }
            }
        }
    }

    # ---------------------------------------------------------------------------------------- game modes
    if ($Wanted -contains "game") {
        if ($Failed.ContainsKey("build-editor")) { foreach ($m in $RunModes) { Add-Row ("game:" + $m.Name) "SKIPPED" 0 "editor build did not pass" } }
        elseif (-not (Test-Path $Editor)) { foreach ($m in $RunModes) { Add-Row ("game:" + $m.Name) "SKIPPED" 0 "no $Editor" } }
        elseif (-not (Test-Path $GameDll)) { foreach ($m in $RunModes) { Add-Row ("game:" + $m.Name) "SKIPPED" 0 "no $GameDll (build the editor target)" } }
        elseif ($Fast) { Run-GameModesParallel }
        else { Run-GameModesSerial }
    }

    # ---------------------------------------------------------------------------------------- the background stages' verdicts
    Wait-Bg "simtests"
    Wait-Bg "digest"
    Wait-Bg "legacy"
    Wait-Bg "determinism"

    # ---------------------------------------------------------------------------------------- crashes
    if ($Wanted -contains "crashes") {
        $py = Find-Python
        $script = Join-Path $PSScriptRoot "crashes.py"
        $cargs = "`"$script`" --quiet"
        if ($GameRan) { $cargs += " --fail-since `"" + $Start.ToString("yyyy-MM-dd HH:mm:ss") + "`"" }
        if (-not $py) { Add-Row "crashes" "SKIPPED" 0 "no python on PATH" }
        elseif (-not (Test-Path $script)) { Add-Row "crashes" "SKIPPED" 0 "no $script" }
        elseif ($DryRun) { Add-Row "crashes" "DRYRUN" 0 "$py $cargs (timeout $TCrashes s)" }
        else {
            $log = Join-Path $GateDir "crashes.log"
            $r = Invoke-Own $py $cargs $TCrashes $log $Proj
            $first = First-Lines $log "CRASH CHECK" 2
            if ($r.TimedOut) { Add-Row "crashes" "TIMEOUT" $r.Secs "over $($r.Timeout) s" $log }
            elseif ($r.Exit -eq 0) { Add-Row "crashes" "PASS" $r.Secs $first $log }
            else { Add-Row "crashes" "FAIL" $r.Secs ("exit $($r.Exit): $first") $log }
        }
    }
}
finally {
    if ($script:Running -and -not $script:Running.HasExited) {
        Write-Output "gate interrupted: stopping the process it started (pid $($script:Running.Id))"
        Stop-Own $script:Running -Tree
    }
    foreach ($b in @($script:Bg)) {
        if ($b.P -and -not $b.P.HasExited) { Write-Output "gate interrupted: stopping $($b.Stage) (pid $($b.P.Id))"; Stop-Own $b.P -Tree }
    }
}

# ------------------------------------------------------------------------------------------------ verdict
$StageOrder = @{ "build-sim" = 0; "simtests" = 1; "digest" = 2; "legacy" = 2.1; "determinism" = 2.2; "build-editor" = 3; "crashes" = 9999 }
$i = 0; foreach ($m in $GameModes) { $i++; $StageOrder["game:" + $m.Name] = 100 + $i }
$Sorted = @($Rows | Sort-Object -Property @{ Expression = { if ($StageOrder.ContainsKey($_.Stage)) { $StageOrder[$_.Stage] } else { 5000 } } })
$bad = @($Rows | Where-Object { $_.Result -in @("FAIL", "TIMEOUT", "BLOCKED") -or ($Strict -and $_.Result -eq "SKIPPED") })
Write-Output ""
Write-Output ("{0,-16} {1,-8} {2,6}  {3}" -f "STAGE", "RESULT", "TIME", "DETAIL")
foreach ($r in $Sorted) {
    $d = $r.Detail; if ($d.Length -gt 150) { $d = $d.Substring(0, 150) + "..." }
    Write-Output ("{0,-16} {1,-8} {2,5}s  {3}" -f $r.Stage, $r.Result, $r.Secs, $d)
}
$verdict = if ($DryRun) { "DRYRUN" } elseif ($bad.Count) { "FAIL" } else { "PASS" }
Write-Output ""
Write-Output ("GATE {0}: {1} stages, {2} failed, {3} skipped, {4:N0} s" -f $verdict, $Rows.Count, $bad.Count,
    @($Rows | Where-Object { $_.Result -eq "SKIPPED" }).Count, ((Get-Date) - $Start).TotalSeconds)
if (-not $DryRun) {
    $json = [pscustomobject]@{ stamp = $Stamp; tier = $Tier; mode = $(if ($Realtime) { "realtime" } else { "fast" }); jobs = $Jobs; verdict = $verdict;
        started = $Start.ToString("s"); seconds = [math]::Round(((Get-Date) - $Start).TotalSeconds, 0); stages = @($Sorted) }
    $json | ConvertTo-Json -Depth 4 | Out-File -FilePath (Join-Path $Proj "Saved\Gate\$Stamp.json") -Encoding utf8
}
if ($bad.Count -and -not $DryRun) { exit 1 }
exit 0
