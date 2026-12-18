# Which four-leg gates are running on this machine right now - the question to ask before landing on
# `main`, and the one the landing rule could not answer until 2026-09-20.
#
#   powershell -ExecutionPolicy Bypass -File scripts\gates.ps1
#
# Exit code 0: no gate a land can void, land away. Exit code 1: at least one live gate building a
# CHECKOUT somebody lives in, listed with the session, how long it has been running and the commit it
# is testing. A -Worktree gate is listed too but does not set the exit code: it builds a private
# checkout detached at one commit, which a fast-forward of main never touches, so its verdict stays
# true of that commit whatever lands. What a land does cost it is its NEXT step - if that commit was
# meant to land, main has moved under it and it needs a rebase and another gate - so the line says
# so, and telling that session is still the courteous thing. Until 2026-09-23 this script left the
# marker's worktree field out and told everybody to wait: EARTHQUAKE held a land behind A Moment In
# Time's -Worktree gate, which no land could have voided (Moment's report, which changed this).
#
# The exit code answers "will my land void a recorded verdict" and NOT "is the machine free" - it also prints whether anything is
# building, which is a different question with a different answer (see the note further down). Pass
# -Busy to fold that into the exit code, which is what a "wait until the machine is quiet" loop wants:
#
#   until powershell -ExecutionPolicy Bypass -File scripts\gates.ps1 -Quiet -Busy; do sleep 30; done A fast-forward rewrites every
# file that differs between the two commits, whoever owns them, so landing during somebody else's
# gate voids it however careful you were about paths (docs/CLAUDE_ARCHITECT_BRIEF.md section 11).
#
# Markers are written by scripts\four_legs.ps1 into the git COMMON directory, which every worktree on
# this machine shares. A marker whose process is gone is STALE - a killed run, a crashed shell - and
# is reported as such and ignored, which is the whole reason the PID is in the file: a lock nobody
# can verify is a lock everybody eventually ignores.
param(
    [switch]$Quiet,   # print nothing; the exit code is the answer
    [switch]$Prune,   # delete stale markers rather than only naming them
    # PowerShell variable names are case-insensitive, so the list of live compilers below is
    # $building and not $busy: assigning an array to $busy assigns it to THIS switch, which the
    # runtime refuses with a type error rather than doing something quiet and wrong.
    [switch]$Busy,    # a machine that is compiling or testing counts as not free, marker or no marker
    # Below this many GB free on the drive holding the build trees, the report says DISK LOW. A gate
    # from cold writes about 10 GB and scripts\four_legs.ps1 refuses to start under 15, so two
    # starting at once need about 25.
    [double]$RoomGB = 25
)
$ErrorActionPreference = "Continue"
# Room for a gate is a third question, beside "is anyone gating" and "is anything building". On
# 2026-10-13 C: reached zero at 14:50 and killed COLLISION's clean gate mid-leg, which read like a
# flaky build. Printed only: the exit code still answers the landing question alone.
$driveRoot = [System.IO.Path]::GetPathRoot($env:LOCALAPPDATA)
$freeGB = [math]::Round(([System.IO.DriveInfo]::new($driveRoot)).AvailableFreeSpace / 1GB, 1)
function SayRoom {
    if ($freeGB -lt $RoomGB) {
        Write-Host "DISK LOW: $freeGB GB free on $driveRoot - a gate from cold writes about 10 GB, and four_legs.ps1 refuses to start under 15"
    } else {
        Write-Host "$freeGB GB free on $driveRoot"
    }
}
$common = (& git rev-parse --git-common-dir 2>$null)
if ($LASTEXITCODE -ne 0 -or -not $common) {
    if (-not $Quiet) { Write-Host "not a git checkout: run this from a Keel worktree" }
    exit 2
}
$building = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue |
          Where-Object { $_.Name -match '^(ctest|ninja|cl|clang-cl|link|lld-link)\.exe$' })
$gateDir = Join-Path (Resolve-Path $common).Path "keel-gates"
if (-not (Test-Path $gateDir)) {
    if (-not $Quiet) { Write-Host "no gate is running (no markers)"; SayRoom }
    if ($Busy -and $building.Count -gt 0) { exit 1 }
    exit 0
}
$live = 0        # checkout gates: a land moves the tree they are building
$sheltered = 0   # -Worktree gates: a land cannot reach them
$stale = 0
foreach ($file in (Get-ChildItem -LiteralPath $gateDir -Filter *.gate -ErrorAction SilentlyContinue)) {
    $fields = @{}
    foreach ($line in (Get-Content -LiteralPath $file.FullName -ErrorAction SilentlyContinue)) {
        $parts = $line -split '=', 2
        if ($parts.Count -eq 2) { $fields[$parts[0].Trim()] = $parts[1].Trim() }
    }
    # A PID alone does not identify a process: Windows recycles numbers, so a marker left by a killed
    # run can be adopted by whatever is given that PID next and then reads LIVE for ever. The pair
    # (PID, start time) is unique for as long as the machine is up - a recycled PID always started
    # later - and a marker with no start time is from a runner older than this check and is not
    # trusted to hold anybody up.
    $processId = 0
    [void][int]::TryParse($fields['pid'], [ref]$processId)
    $alive = $false
    $reason = "pid $($fields['pid']) is gone - a killed run"
    if ($processId -gt 0) {
        $process = Get-Process -Id $processId -ErrorAction SilentlyContinue
        if ($null -ne $process) {
            $recorded = [datetime]::MinValue
            if (-not $fields.ContainsKey('pidStart') -or -not [datetime]::TryParse($fields['pidStart'], [ref]$recorded)) {
                $reason = "pid $($fields['pid']) is alive but the marker records no start time - an old runner wrote it"
            } elseif ([math]::Abs(($process.StartTime - $recorded).TotalSeconds) -gt 1) {
                $reason = "pid $($fields['pid']) belongs to a process that started at " +
                          "$($process.StartTime.ToString('HH:mm:ss')), not $($recorded.ToString('HH:mm:ss')) - the number was recycled"
            } else {
                $alive = $true
            }
        }
    }
    if ($alive) {
        # A marker without the field is from a runner older than -Worktree, which only gated checkouts.
        $private = ($fields.ContainsKey('worktree') -and $fields['worktree'] -like 'yes*')
        if ($private) { $sheltered++ } else { $live++ }
        if (-not $Quiet) {
            $minutes = ""
            $when = [datetime]::MinValue
            if ([datetime]::TryParse($fields['started'], [ref]$when)) {
                $minutes = " ({0:N0} min ago)" -f ((Get-Date) - $when).TotalMinutes
            }
            $priority = "priority unknown"
            try { $priority = "$($process.PriorityClass) priority" } catch { }
            Write-Host ("LIVE  {0}  pid {1}  started {2}{3}  {4} @ {5}  {6}" -f $fields['session'], $fields['pid'],
                                                                              $fields['started'], $minutes,
                                                                              $fields['branch'], $fields['commit'], $priority)
            # A gate below normal starves beside gates at normal priority, and its red verdicts then read
            # as code (four_legs.ps1, "PRIORITY"). Its own runner raises itself since 2026-10-14; a
            # session gating with an older copy, or with ctest by hand, does not.
            if ($priority -match '^(BelowNormal|Idle) ') {
                Write-Host "      BELOW NORMAL: beside gates at normal priority its tests starve; its red verdicts are load until a normal-priority run says otherwise"
            }
            if ($private) {
                Write-Host "      -Worktree: its own checkout at that commit, which a land cannot move; if that commit was meant to land, main moving means a rebase and another gate"
            } elseif ($fields.ContainsKey('worktree')) {
                Write-Host "      building a checkout somebody lives in: a land moves its tree and voids the run"
            } else {
                Write-Host "      no worktree field - an older runner, which only built checkouts: a land voids the run"
            }
            Write-Host ("      log: {0}" -f $fields['log'])
        }
    } else {
        $stale++
        if ($Prune) {
            Remove-Item -LiteralPath $file.FullName -Force -ErrorAction SilentlyContinue
        } elseif (-not $Quiet) {
            Write-Host ("stale {0}  {1}; -Prune deletes it" -f $fields['session'], $reason)
        }
    }
}
# A MARKER ONLY SEES A GATE LAUNCHED BY THIS RUNNER. A session building by hand, running ctest
# directly, or gating with a copy of four_legs.ps1 from before the markers existed is invisible here -
# so "no gate is running" answers "will my land void a recorded verdict", and NOT "is the machine
# free". On 2026-09-21 at 15:46 this script said no gate was running while the machine sat at 100 %
# with two ctests, three ninjas and fifteen compilers alive. Both answers are printed, because the
# second is the one that decides whether to start a heavy build.
if (-not $Quiet) {
    if ($live -eq 0 -and $sheltered -eq 0) {
        Write-Host "no gate is running: landing on main will not void anybody's verdict"
    } elseif ($live -eq 0) {
        Write-Host "$sheltered -Worktree gate(s) in flight and none a land can void: land, and tell them if their commit was meant to land next"
    } else {
        Write-Host "$live gate(s) in flight on a checkout: wait, or tell that session before you land"
        if ($sheltered -gt 0) { Write-Host "(and $sheltered -Worktree gate(s), which a land cannot void)" }
    }
    if ($stale -gt 0 -and -not $Prune) { Write-Host "$stale stale marker(s)" }
    if ($building.Count -gt 0) {
        $names = ($building | Group-Object Name | ForEach-Object { "$($_.Count) $($_.Name)" }) -join ", "
        Write-Host "the machine is BUSY even so: $names - somebody is building without a marker"
    } else {
        Write-Host "and nothing is building: the machine is idle"
    }
    SayRoom
}
if ($live -gt 0 -or ($Busy -and $building.Count -gt 0)) { exit 1 } else { exit 0 }
