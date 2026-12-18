# Builds and tests the four Windows legs - MSVC and clang-cl, each Guarded and Release - and records
# one verdict for the land to read. The last lines of the log are `ALL FOUR LEGS GREEN: True` or
# `False`, computed from every leg's build and test exit codes, and the landing step refuses
# without the True (docs/CLAUDE_ARCHITECT_BRIEF.md section 11: the land reads the verdict; it does
# not read you reading the verdict). A summary read by eye is not a gate.
#
# Run from the checkout root, with the two trees already configured (docs/BUILDING.md):
#
#   powershell -ExecutionPolicy Bypass -File scripts\four_legs.ps1 -Root $env:LOCALAPPDATA\keel-build-work -Log <file>
#
# Then land only through the verdict:
#
#   grep -q 'ALL FOUR LEGS GREEN: True' <file> || exit 1
#
# A run asked for less than the four legs - `-Trees` or `-Configs` narrowed to re-run one - ends
# `PARTIAL RUN - NOT A VERDICT` instead, and exits 3 if its legs passed, so it can serve a diagnosis
# and never a land.
#
# Never run two Ninja builds in one tree at the same time (the same brief, section 11), and do not
# edit sources while this runs: the legs would not be testing one tree. Better, pass -Worktree and
# the question does not arise - the gate checks HEAD out into a worktree of its own and builds there,
# so your checkout is yours while it runs. The tree check below then guards a directory nobody edits.
#
# The gate runs at normal priority however it was started: one started below normal raises itself
# first, because beside other gates at normal priority its tests starve (see "priority" below).
param(
    [string]$Root = "$env:LOCALAPPDATA\keel-build-work",
    [string]$Log = "",
    [string[]]$Trees = @("win-msvc", "win-clangcl"),
    [string[]]$Configs = @("Guarded", "Release"),
    # Who is gating, for the marker another session reads before it lands on main. The build root's
    # leaf is already one name per session (keel-build-work, keel-build-earthquake), so it needs no
    # second naming scheme to drift out of date.
    [string]$Session = "",
    # Gate a COMMIT in a worktree of the runner's own instead of the directory you are working in.
    #
    # The legs build the working tree, so a file edited while they run means the first legs tested
    # one thing and the last legs another. The tree check below detects that and voids the verdict -
    # and it has now fired four times in two days, three of them on the session that wrote it, once
    # while it was writing the paragraph about why the rule needs an instrument. A rule that depends
    # on remembering, in a directory you are actively working in, with a queue of ready work, fails
    # at about that rate. This removes the class instead of catching the instance: the gate checks
    # HEAD out into `$Root\gate-tree`, builds there, and nothing you do in your own checkout can
    # reach it. EARTHQUAKE's design.
    #
    # It gates a COMMIT, which is what a landing needs anyway, so it refuses a dirty tree rather than
    # silently testing something other than what you are looking at. Opt-in for now: the first run
    # reconfigures both build trees against the new source directory and so rebuilds everything once,
    # which is not a cost to impose on five other sessions without telling them.
    [switch]$Worktree,
    # The room, in GB, the drive holding the build trees must have for a gate to start. A gate from
    # cold writes about 10 GB: 6.6 for MSVC's two configurations and 3.1 for clang-cl's (measured
    # 2026-10-13 on the framework's gate trees).
    [double]$FloorGB = 15
)
if ($Session -eq "") { $Session = (Split-Path $Root -Leaf) }
$ErrorActionPreference = "Continue"
if (-not (Test-Path "scripts\win-env.cmd")) {
    Write-Error "run from the checkout root: scripts\win-env.cmd not found under $(Get-Location)"
    exit 2
}
if ($Root.Contains(" ")) {
    Write-Error "the build root must not contain a space (it is passed to cmd unquoted): $Root"
    exit 2
}
if ($Log -eq "") {
    $Log = Join-Path $Root ("legs-" + (Get-Date -Format "yyyyMMdd-HHmmss") + ".log")
}
function Record([string]$text) {
    $text | Out-File -FilePath $Log -Append -Encoding utf8
    Write-Host $text
}
# What else was running when a leg's tests failed. Four of A Moment In Time's gate runs died on
# 2026-09-20 with exit 1 at four different tests, no test reporting a failure and nothing in the
# Windows event log; this session then reproduced the same signature once, with a ctest left alive by
# a run it had killed. That hypothesis is refuted for their four - they had stopped nothing - and the
# live one is their cascade: a run that dies on its own leaves its ctest alive, and the survivor
# kills the next run in the same tree. Nobody has the one observation that would settle it, because
# it needs somebody watching at the moment of death. This is that observation, taken automatically:
# it costs nothing on a green run, and the next death carries its own evidence. A foreign ctest in
# this run's own build tree is the collision; an empty list kills the cascade too, and the cause is
# somewhere else entirely.
function RecordProcesses([string]$why) {
    Record "=== $why - what else was running (ctest, ninja, keel_*) ==="
    $found = $false
    foreach ($p in (Get-CimInstance Win32_Process -ErrorAction SilentlyContinue |
                    Where-Object { $_.Name -match '^(ctest|ninja|keel_.*|.*_tests)\.exe$' })) {
        $found = $true
        $line = $p.CommandLine
        if ($line -eq $null) { $line = "" }
        if ($line.Length -gt 200) { $line = $line.Substring(0, 200) + " ..." }
        $when = ""
        if ($p.CreationDate -ne $null) { $when = ([datetime]$p.CreationDate).ToString("HH:mm:ss") }
        Record ("  {0,-6} {1,-16} started {2}  {3}" -f $p.ProcessId, $p.Name, $when, $line)
    }
    if (-not $found) {
        Record "  nothing: no other ctest, ninja or test executable was running"
    }
}

# How busy the machine was outside a leg's own tree when its tests failed: other runs' ctests,
# builds and links, counted by name. It goes into the verdict line, because a test that waits on
# another thread can fail for load alone, and a red verdict that says nothing about load reads as
# code. On 2026-10-13 a stream-cache test failed one exact count with five gates in flight, 860
# times slower than alone, and nearly cost COLLISION an hour (its report; the test is fixed since).
# Whether a command line names something inside $dir. ctest starts each test by the path CMake recorded,
# which is written with forward slashes, and a root may be typed in another letter case than the one a
# process was started with. Compared exactly, as it was until 2026-11-11, a test left running by a killed
# ctest did not count as live in its own tree, and a retry could go ahead beside it (found by reading in
# the framework review of that date; checked on strings, not on a live orphan).
function NamesTree([string]$commandLine, [string]$dir) {
    if ([string]::IsNullOrEmpty($commandLine) -or [string]::IsNullOrEmpty($dir)) { return $false }
    return $commandLine.Replace('/', '\').IndexOf($dir.Replace('/', '\'), [System.StringComparison]::OrdinalIgnoreCase) -ge 0
}

function LoadBeside([string]$dir) {
    $others = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue |
                Where-Object { $_.Name -match '^(ctest|ninja|cl|clang-cl|link|lld-link)\.exe$' -and
                               -not (NamesTree $_.CommandLine $dir) })
    return (($others | Group-Object Name | Sort-Object Count -Descending | ForEach-Object { "$($_.Count) $($_.Name)" }) -join ", ")
}

# Which compiler a build tree was configured with, from its CMakeCache.txt: "cl", "clang-cl", or ""
# for a tree that is not configured. A preset's cache holds the bare name, a gate tree's the full path.
function CompilerOf([string]$dir) {
    $line = Select-String -LiteralPath (Join-Path $dir "CMakeCache.txt") -Pattern '^CMAKE_CXX_COMPILER:\w+=(.+)$' -ErrorAction SilentlyContinue |
            Select-Object -First 1
    if ($null -eq $line) { return "" }
    return [System.IO.Path]::GetFileNameWithoutExtension($line.Matches[0].Groups[1].Value.Trim()).ToLowerInvariant()
}

# Did a tree's configure FINISH? CMakeCache.txt is written early in configuring, and Ninja Multi-Config
# writes its build-<config>.ninja files only when generation completes. Under load a configure can die
# inside CMake's own compiler check (C1041, a program database it could not open) after the cache is
# written. The cache alone passed the check this replaced, so that tree was never configured again,
# and both its legs failed in five seconds with "ninja: error: loading 'build-Guarded.ninja'", which
# reads like a build fault (the framework session's gate in keel-build-kit, 2026-10-14). A tree made by
# another generator is taken on its cache alone.
function ConfigureFinished([string]$dir) {
    $cache = Join-Path $dir "CMakeCache.txt"
    if (-not (Test-Path -LiteralPath $cache)) { return $false }
    $generator = Select-String -LiteralPath $cache -Pattern '^CMAKE_GENERATOR:\w+=(.+)$' -ErrorAction SilentlyContinue |
                 Select-Object -First 1
    if ($null -eq $generator -or $generator.Matches[0].Groups[1].Value.Trim() -ne "Ninja Multi-Config") { return $true }
    foreach ($c in $Configs) {
        if (-not (Test-Path -LiteralPath (Join-Path $dir "build-$c.ninja"))) { return $false }
    }
    return $true
}

# EACH LEG NAMES ITS OWN CTEST (backlog row 99, EARTHQUAKE's ask of 2026-09-20). The list above says who
# was around when a leg died, which is circumstantial: that evening a session read another's probe in
# its own list and moved on, and an hour later the probe turned out to have killed two of its legs by
# matching ctest.exe on name across the whole machine. With the leg's own ctest PID in its header line,
# a list naming that PID is attribution, and a log that ends with no verdict can be audited.
#
# ctest is a grandchild (this shell -> cmd -> win-env.cmd -> ctest), so it is started the way `cmd /c`
# started it - the same command line, stderr folded into stdout inside cmd - but as a process this script
# can see, and its ctest is found by PARENT, never by name, a moment after cmd starts it. The output goes
# to a file and is read back with the console's encoding, which is how PowerShell decoded the piped
# output before, so the log's lines are what they were. Returns the lines and ctest's exit code.
function RunCtest([string]$dir, [string]$cfg, [string]$header) {
    $out = Join-Path $Root ("ctest-output-" + [guid]::NewGuid().ToString("N") + ".txt")
    # --no-tests=error: a tree with no test registered - a cache with KEEL_BUILD_TESTS off, a configure that
    # lost its tests - makes ctest print "No tests were found!!!" and exit 0, which read as a green leg.
    $cmd = Start-Process -FilePath "cmd.exe" -ArgumentList "/c", "scripts\win-env.cmd ctest --test-dir $dir -C $cfg --output-on-failure --no-tests=error 2>&1" `
        -WorkingDirectory (Get-Location).ProviderPath -NoNewWindow -PassThru -RedirectStandardOutput $out
    $null = $cmd.Handle # without a handle taken while it runs, ExitCode reads empty once it has gone
    # A ctest orphaned by a killed run still names its dead cmd as parent, and Windows may give that PID to
    # this cmd: only a ctest created after this cmd started is its child.
    $started = $cmd.StartTime
    $ctestPid = $null
    while ($null -eq $ctestPid -and -not $cmd.HasExited) {
        $child = Get-CimInstance Win32_Process -Filter "ParentProcessId = $($cmd.Id) AND Name = 'ctest.exe'" -ErrorAction SilentlyContinue |
                 Where-Object { $null -ne $_.CreationDate -and $_.CreationDate -ge $started } | Select-Object -First 1
        if ($null -ne $child) { $ctestPid = $child.ProcessId } else { Start-Sleep -Milliseconds 100 }
    }
    if ($null -ne $ctestPid) {
        Record "$header (ctest pid $ctestPid) ==="
    } else {
        Record "$header (ctest not seen: its cmd, pid $($cmd.Id), ended first) ==="
    }
    $cmd.WaitForExit()
    $lines = @()
    if (Test-Path -LiteralPath $out) {
        $lines = [System.IO.File]::ReadAllLines($out, [Console]::OutputEncoding)
        Remove-Item -LiteralPath $out -Force -ErrorAction SilentlyContinue
    }
    return @{ Out = $lines; Exit = $cmd.ExitCode }
}

# DID THE MACHINE SLEEP DURING THIS LEG? The fourth death signature, and the first one that is not a
# kill. On 2026-09-21 this machine entered Modern Standby at 10:37:49 and the clock jumped back at
# 14:51:07 - 15,197 seconds - and three sessions each lost a leg to it. ctest measures WALL time, so
# a suspended machine accrues timeout while nothing runs: the leg in flight is killed for taking
# 15,210 s (here), 15,603 s (Bad Memory) or whatever its share was, and the other three legs take two
# minutes each. Worse, it defeats the two-signal rule below exactly: ctest reports a Timeout the way
# it reports any other failure, printing its summary and exiting 8, which is the signature of REAL
# failures. Without this it reads as "your tests are broken".
#
# The reason matters and is printed. Bad Memory's log said "Sleep Reason: Battery" - a power policy
# on DC, not an idle timer, so it fires on a machine that is busy and a keep-awake hold aimed at
# idleness need not cover it.
function SuspendsBetween([datetime]$from, [datetime]$to) {
    $found = @()
    # POWER-TROUBLESHOOTER EVENT 1 IS THE AUTHORITY, NOT KERNEL-POWER 42/107, and that is UnReal
    # Reverb's correction (2026-09-21) after they nearly recorded the wrong duration from the obvious
    # place. Today's four-hour standby contains a FOURTEEN-SECOND 42/107 pair - a momentary wake
    # inside the sleep - so reading those events as a sleep and its wake gives fourteen seconds for a
    # suspend of 4 h 13 m. Event 1 carries the Sleep Time and the Wake Time of the whole episode and
    # is written once, on resume.
    try {
        $resumes = Get-WinEvent -FilterHashtable @{LogName = "System";
                                                   ProviderName = "Microsoft-Windows-Power-Troubleshooter";
                                                   Id = 1; StartTime = $from; EndTime = $to} -ErrorAction Stop
        foreach ($e in $resumes) {
            # Windows writes those timestamps with a LEFT-TO-RIGHT MARK between every component, so
            # "2026-09-21T15:37:27Z" arrives with invisible characters through it and TryParse refuses
            # it. Stripping everything outside printable ASCII is what makes the duration parse; the
            # first version of this printed the resume with no duration at all and looked correct.
            $message = ($e.Message -replace "[^\x20-\x7E\r\n]", "")
            $slept = [datetime]::MinValue
            $woke = [datetime]::MinValue
            $span = ""
            if ($message -match "Sleep Time:\s*(\S+)" -and [datetime]::TryParse($Matches[1], [ref]$slept) -and
                $message -match "Wake Time:\s*(\S+)" -and [datetime]::TryParse($Matches[1], [ref]$woke)) {
                $span = " after {0:N0} s down" -f ($woke - $slept).TotalSeconds
            }
            $source = "unstated"
            if ($message -match "Wake Source:\s*(.+)") { $source = $Matches[1].Trim() }
            $found += ("{0:HH:mm:ss} resumed from sleep{1}, wake source: {2}" -f $e.TimeCreated, $span, $source)
        }
    } catch {
        # No matching events is an exception from Get-WinEvent, not an error: the machine stayed up.
    }
    # Kept as a second signal rather than dropped: a leg can begin inside a suspend and end after it,
    # in which case the resume above is what fires, but a leg that STARTS before a sleep and is killed
    # while the machine is still down never sees a resume at all. Event 42 carries the reason, which is
    # the part that changes what anyone does about it - "Battery" is a power policy on DC and fires on
    # a busy machine, not an idle timer waiting for quiet.
    try {
        $sleeps = Get-WinEvent -FilterHashtable @{LogName = "System"; ProviderName = "Microsoft-Windows-Kernel-Power";
                                                  Id = 42; StartTime = $from; EndTime = $to} -ErrorAction Stop
        foreach ($e in $sleeps) {
            $reason = "unstated"
            if ($e.Message -match "Sleep Reason:\s*(.+)") { $reason = $Matches[1].Trim() }
            $found += ("{0:HH:mm:ss} entering sleep, reason: {1}" -f $e.TimeCreated, $reason)
        }
    } catch {
    }
    return $found
}
$started = Get-Date
"start $($started.ToString('yyyy-MM-dd HH:mm:ss'))" | Out-File -FilePath $Log -Encoding utf8
# PRIORITY. Windows runs a ready thread of lower priority only when no higher one is ready, or when it
# has starved it for seconds, so a gate started below normal (`start /belownormal`, or from a shell that
# was) beside gates at normal priority gets slowdowns of tens of times, not a share. On 2026-10-14 the
# framework session's gate on ad004520 ran that way beside three others: on its clang-cl legs
# keel_visual_showcase_colour_vision_concepts (median 7 s over 258 gate passes) timed out past 300 s
# on both, and keel_cli_tests passed in 1257 s (median 23 s). The same commit at normal priority went
# green, that check taking 20 to 33 s. Every process a leg starts inherits a below-normal class, so the
# runner raises its own before it starts any; normal or above is left as it is.
$self = Get-Process -Id $PID
$priorityAtStart = $self.PriorityClass
if ($priorityAtStart -eq [System.Diagnostics.ProcessPriorityClass]::BelowNormal -or
    $priorityAtStart -eq [System.Diagnostics.ProcessPriorityClass]::Idle) {
    try {
        $self.PriorityClass = [System.Diagnostics.ProcessPriorityClass]::Normal
        Record "priority: started $priorityAtStart, raised to Normal, which every leg's builds and tests inherit"
    } catch {
        Record "priority: started $priorityAtStart and could NOT be raised ($($_.Exception.Message)): beside other gates, read a timing failure as load"
    }
} else {
    Record "priority: $priorityAtStart"
}
# PROCESSORS. One core of the owner's machine crashes what runs on it (logical processors 8 and 9, found
# 2026-11-13: docs/reviews/2026-11-12-review-follow-up.md, section 7). The processors a machine's runs stay
# off are named once, machine-wide, in the verification ledger (`python scripts/verify.py machine --avoid 8,9`
# writes .git/keel-verify/machine.json in the common git directory). The gate leaves them out of its own
# affinity before it starts anything, so every build and test it starts inherits that. Without the file, or
# on a machine that names none, nothing changes.
$avoided = @()
try {
    $common = (& git rev-parse --git-common-dir 2>$null)
    if ($common) {
        if (-not [System.IO.Path]::IsPathRooted($common)) { $common = Join-Path (Get-Location) $common }
        $machineFile = Join-Path $common "keel-verify\machine.json"
        if (Test-Path -LiteralPath $machineFile) {
            $machine = Get-Content -LiteralPath $machineFile -Raw | ConvertFrom-Json
            if ($machine.avoid_processors) { $avoided = @($machine.avoid_processors | ForEach-Object { [int]$_ }) }
        }
    }
} catch {
    Record "processors: the machine file could not be read ($($_.Exception.Message)): every processor is used"
}
if ($avoided.Count -gt 0) {
    $count = [Environment]::ProcessorCount
    [int64]$mask = 0
    for ($i = 0; $i -lt $count -and $i -lt 63; $i++) {
        if ($avoided -notcontains $i) { $mask = $mask -bor ([int64]1 -shl $i) }
    }
    try {
        $self.ProcessorAffinity = [IntPtr]$mask
        Record ("processors: staying off {0} (the machine's file), affinity 0x{1:X}, which every leg inherits" -f ($avoided -join ", "), $mask)
    } catch {
        Record "processors: could NOT stay off $($avoided -join ', ') ($($_.Exception.Message)): a crash on them is the machine's"
    }
}
# Room on the drive the build trees live on. On 2026-10-13 C: reached zero at 14:50 with three gates
# and a fault run in flight. COLLISION's gate, clean through MSVC Guarded's 108 tests, died when this
# script could no longer write its own log, so the log stopped mid-leg with no verdict and no reason.
# That reads like a flaky build and costs the next session an hour on the wrong question (COLLISION's
# report). So a gate refuses to start without room, stops with the reason written before a leg
# when the drive is nearly full, and records the room it started and ended with.
$driveRoot = [System.IO.Path]::GetPathRoot($Root)
function FreeGB { [math]::Round(([System.IO.DriveInfo]::new($driveRoot)).AvailableFreeSpace / 1GB, 1) }
$freeAtStart = FreeGB
Record "free on $driveRoot at the start: $freeAtStart GB"
if ($freeAtStart -lt $FloorGB) {
    Record "=== refused: $freeAtStart GB free on $driveRoot, under the $FloorGB GB a gate from cold can write. Wait for the gates in flight (scripts\gates.ps1) or free some ==="
    Record "ALL FOUR LEGS GREEN: False (not run: the disk had no room)"
    exit 2
}
$diskStop = ""
# The moment the tree under test stopped being written to by this run. The same as $started for
# an ordinary gate, and LATER for a worktree gate, because `git worktree add` writes every
# tracked file as it creates the checkout. The tree check at the end compares against this and
# not against the start: on the first -Worktree run it read 2775 files written after the run
# began, said VERDICT VOID, and was right to - the baseline was the wrong one.
$treeReady = $started
# The gate's own worktree: HEAD, checked out where nobody is working.
$gateCommit = ""
if ($Worktree) {
    $dirty = (& git status --porcelain)
    if ($LASTEXITCODE -ne 0) {
        Write-Error "-Worktree needs a git checkout"
        exit 2
    }
    if ($dirty) {
        # Refusing is the point: a worktree gate tests a COMMIT, and quietly gating something other
        # than what is in front of you is a worse failure than the one this flag exists to prevent.
        Write-Error "-Worktree gates HEAD and your tree is dirty: commit or revert first, or run without -Worktree.`n$dirty"
        exit 2
    }
    $gateCommit = (& git rev-parse HEAD).Trim()
    # The branch is read HERE, in your checkout, and not later from the gate worktree - that one is
    # detached, so asking it gives the literal string "HEAD". The marker exists to tell another
    # session whose gate is in flight, and "HEAD @ 735beef" identifies nobody: two sessions read that
    # row within an hour of -Worktree existing and both mentioned it.
    $gateBranch = (& git rev-parse --abbrev-ref HEAD 2>$null)
    $gateTree = Join-Path $Root "gate-tree"
    if (Test-Path (Join-Path $gateTree ".git")) {
        # Reuse it: the build trees stay warm and only the changed sources rebuild.
        & git -C $gateTree checkout --detach --force $gateCommit 2>&1 | Out-Null
        & git -C $gateTree clean -qfdx -e build 2>&1 | Out-Null
    } else {
        if (Test-Path $gateTree) { Remove-Item -LiteralPath $gateTree -Recurse -Force }
        & git worktree add --detach $gateTree $gateCommit 2>&1 | Out-Null
    }
    if (-not (Test-Path (Join-Path $gateTree "scripts\win-env.cmd"))) {
        Write-Error "could not prepare the gate worktree at $gateTree"
        exit 2
    }
    # The verdict names $gateCommit, so the worktree must BE $gateCommit, with nothing else in it. Until
    # 2026-11-11 the checkout's exit code was never read: a checkout that failed - a file a late test
    # of the last gate still held, an index.lock - left the previous commit in place, the legs built
    # and passed that, and the verdict named the new one (found in the framework review of that date).
    # Asked of git itself rather than of an exit code, so that it holds however the tree got here.
    $gateHead = (& git -C $gateTree rev-parse HEAD 2>$null)
    $gateDirt = @(& git -C $gateTree status --porcelain 2>$null)
    if ($LASTEXITCODE -ne 0 -or "$gateHead".Trim() -ne $gateCommit -or $gateDirt.Count -ne 0) {
        Record "=== the gate worktree $gateTree is not $gateCommit with a clean tree: it is at '$("$gateHead".Trim())' with $($gateDirt.Count) changed or stray file(s) ==="
        foreach ($line in ($gateDirt | Select-Object -First 10)) { Record "  $line" }
        Record "ALL FOUR LEGS GREEN: False (not run: the gate worktree could not be put at $gateCommit)"
        exit 2
    }
    Set-Location $gateTree
    # Build trees of the runner's own. A build directory remembers the source directory it was
    # configured against, so pointing the legs at the gate worktree means configuring trees for it -
    # otherwise `cmake --build` would go on building the checkout this flag exists to stay out of.
    # They live beside the ordinary ones and stay warm between runs.
    $configured = @()
    foreach ($t in $Trees) {
        $gateDirName = "gate-$t"
        $gateBuild = Join-Path $Root $gateDirName
        if (-not (ConfigureFinished $gateBuild)) {
            $compiler = $(if ($t -eq 'win-clangcl') { 'clang-cl' } else { 'cl' })
            $configureExit = -1
            foreach ($attempt in 1, 2) {
                if ($attempt -eq 2) {
                    # Once more from an empty directory: a configure that died partway leaves a cache
                    # and a half-written CMakeFiles that the next configure would trust.
                    Record "=== the configure of $gateBuild did not finish (cmake exit $configureExit): once more from an empty directory ==="
                    Remove-Item -LiteralPath $gateBuild -Recurse -Force -ErrorAction SilentlyContinue
                }
                cmd /c "scripts\win-env.cmd cmake -S . -B $gateBuild -G ""Ninja Multi-Config"" -DCMAKE_C_COMPILER=$compiler -DCMAKE_CXX_COMPILER=$compiler 2>&1" | Out-File -FilePath $Log -Append -Encoding utf8
                $configureExit = $LASTEXITCODE
                if ($configureExit -eq 0 -and (ConfigureFinished $gateBuild)) { break }
            }
            if ($configureExit -ne 0 -or -not (ConfigureFinished $gateBuild)) {
                Record "=== could not configure the gate build tree $gateBuild (cmake exit $configureExit, twice) ==="
                Record "ALL FOUR LEGS GREEN: False (not run: the gate build tree $gateDirName could not be configured)"
                exit 2
            }
        }
        $configured += $gateDirName
    }
    $Trees = $configured
    # Everything this run writes into the gate worktree has now been written.
    $treeReady = Get-Date
    Record "gate worktree ready at $($treeReady.ToString('HH:mm:ss')): $gateTree at $gateCommit"
}
# Does this run cover the four legs? -Trees and -Configs choose the legs, and until 2026-10-13 a run
# narrowed to one ended with the same "ALL FOUR LEGS GREEN: True" a land checks for, so the cheap
# re-run after a failure - exactly when somebody reaches for it - read as a licence to land
# (COLLISION's finding). Coverage is what the run was ASKED for, counted by each tree's compiler and
# not by its name, since sessions name their trees their own way. A tree that is not configured
# leaves the run full and red, as before: it was asked for and could not run.
$compilerOf = @($Trees | ForEach-Object { CompilerOf (Join-Path $Root $_) })
$unconfigured = @($compilerOf | Where-Object { $_ -eq "" }).Count
$partial = -not (($Configs -contains "Guarded") -and ($Configs -contains "Release") -and
                 ($unconfigured -gt 0 -or (($compilerOf -contains "cl") -and ($compilerOf -contains "clang-cl"))))
if ($partial) {
    Record "a partial run of $($Trees -join ', ') x $($Configs -join ', '): it ends with no verdict, whatever its legs do"
}
$green = $true
# A gate in flight, announced where another session can see it before it lands.
#
# The tree check below DETECTS a tree that moved; this is the other half, which is avoidance. On
# 2026-09-20 this session landed two framework commits at 17:27:40, between EARTHQUAKE's third and
# fourth legs, and voided a gate of theirs that had passed all four. Both sessions had followed the
# landing rule exactly: it asks whether any path you are landing has UNCOMMITTED changes in the main
# checkout, and theirs were all under products/ while ours were all framework paths, so the answer
# was a clean yes. **A fast-forward rewrites every file that differs between the two commits, whoever
# owns them**, so path ownership says nothing at all about whether a gate is running. Two sessions
# can both be right and still produce a worthless green (EARTHQUAKE's analysis, and their proposal).
#
# The marker goes in the git COMMON directory, which every worktree on this machine shares by
# construction: not in the tree (it would show up as an untracked file in everybody's status), not in
# a build root (each session has its own), and not in a folder the owner opens. It carries a PID, so
# a marker left behind by a killed run is not a lock anybody has to guess about - scripts\gates.ps1
# checks whether that process is alive and says so.
#
# The marker carries the PID **and that process's start time**, because Windows recycles PIDs
# aggressively: a killed run leaves its marker, an unrelated process is later given that number, and
# the marker then reads LIVE forever and blocks every land until somebody prunes by hand - a lock
# people learn to ignore, which is worse than no lock. The pair identifies a process uniquely for as
# long as the machine is up, which is longer than any gate. EARTHQUAKE found this, and found it in
# the fault injection rather than in the code: the "live" case I injected used my own shell's PID,
# which is a process that is alive and did NOT write the marker - the recycled-PID failure exactly,
# read as a pass. One signal was ambiguous; two are not.
$gateMarker = ""
$common = (& git rev-parse --git-common-dir 2>$null)
if ($LASTEXITCODE -eq 0 -and $common) {
    $gateDir = Join-Path (Resolve-Path $common).Path "keel-gates"
    if (-not (Test-Path $gateDir)) { New-Item -ItemType Directory -Path $gateDir | Out-Null }
    # Stale markers from runs that were killed go now, so nobody meets one at midnight and wonders.
    & powershell -ExecutionPolicy Bypass -File "scripts\gates.ps1" -Prune -Quiet | Out-Null
    $gateMarker = Join-Path $gateDir ("{0}-{1}.gate" -f $Session, $PID)
    @(
        "session   = $Session"
        "pid       = $PID"
        "pidStart  = $((Get-Process -Id $PID).StartTime.ToString('o'))"
        "started   = $($started.ToString('yyyy-MM-dd HH:mm:ss'))"
        "repo      = $((Get-Location).Path)"
        "branch    = $(if ($gateBranch) { $gateBranch } else { & git rev-parse --abbrev-ref HEAD 2>$null })"
        "commit    = $(& git rev-parse --short HEAD 2>$null)"
        "worktree  = $(if ($Worktree) { "yes, gating $gateCommit" } else { "no, gating the working tree" })"
        "buildRoot = $Root"
        "log       = $Log"
    ) | Out-File -FilePath $gateMarker -Encoding utf8
    Record "gate marker: $gateMarker (delete it if this run is killed)"
}
# Which leg, if any, was run a second time after being terminated rather than failing. At most one
# per gate: a machine killing two legs of one run is not a flake to paper over, it is a fault to
# report. It goes in the verdict line as well as the log, because the verdict line is the only one
# the land reads and the only one a person reliably reads, and a verdict that hides its own caveat
# four hundred lines above itself is the same animal as a document that quietly changes a number.
$retried = ""
# Which leg, if any, the machine slept through. Kept apart from $retried because they are
# different facts: one says a run was interrupted and tried again, the other says every
# wall-clock number in this log covers a period when nothing was running.
$suspended = ""
# Each leg whose tests failed while other runs were building or testing, with what was running.
$loaded = @()
foreach ($tree in $Trees) {
    if ($diskStop -ne "") { break }
    $dir = Join-Path $Root $tree
    if (-not (Test-Path (Join-Path $dir "CMakeCache.txt"))) {
        Record "=== $tree is not configured under $Root ==="
        $green = $false
        continue
    }
    if (-not (ConfigureFinished $dir)) {
        Record "=== $tree's last configure did not finish (no build-<config>.ninja for $($Configs -join ', ')): configure it again, from an empty directory if that fails ==="
        $green = $false
        continue
    }
    foreach ($cfg in $Configs) {
        $free = FreeGB
        if ($free -lt 3) {
            # Stopped while the log can still be written, rather than dying in the next build.
            $diskStop = "$tree $cfg"
            Record "=== STOPPED before $tree $($cfg): $free GB free on $driveRoot ==="
            $green = $false
            break
        }
        Record "=== BUILD $tree $cfg $(Get-Date -Format HH:mm:ss) ==="
        Record "free on $driveRoot`: $free GB"
        cmd /c "scripts\win-env.cmd cmake --build $dir --config $cfg 2>&1" | Out-File -FilePath $Log -Append -Encoding utf8
        $buildExit = $LASTEXITCODE
        Record "build exit $buildExit"
        if ($buildExit -ne 0) {
            # A build fails loudly - ninja prints FAILED: and the compiler's diagnostic - so a build
            # that exits non-zero with NO such line was killed rather than broken. That happened here
            # on 2026-09-20 at step 101 of 108, with another session compiling in its own tree at the
            # same time, and the remaining 7 steps then built clean on their own. Same list as for a
            # failed test leg, for the same reason.
            RecordProcesses "$tree $cfg build exited $buildExit"
        }
        $testExit = -1
        if ($buildExit -eq 0) {
            $testStart = Get-Date
            $run = RunCtest $dir $cfg "=== TEST $tree $cfg $($testStart.ToString('HH:mm:ss'))"
            $testOut = $run.Out
            $testExit = $run.Exit
            $testOut | Out-File -FilePath $Log -Append -Encoding utf8
            Record "test exit $testExit"
            # Printed on a GREEN leg too: a suspend inflates every wall-clock number in this log, so a
            # run that slept and passed is still a run whose timings mean nothing.
            $slept = @(SuspendsBetween $testStart (Get-Date))
            if ($slept.Count -gt 0) {
                $suspended = "$tree $cfg"
                Record "THE MACHINE SLEPT DURING THIS LEG: $($slept -join '; ')"
            }
            if ($testExit -ne 0) {
                RecordProcesses "$tree $cfg tests exited $testExit"
                $load = LoadBeside $dir
                if ($load -ne "") {
                    $loaded += "$tree $cfg beside $load"
                }
                # HOW A DEAD LEG IS READ, three signals, none of them guessed at:
                #
                #   no summary + exit not 8    ctest was terminated; the runner lived. Retry once.
                #   summary + exit 8           real failures, including a test that aborted or
                #                              segfaulted - ctest names those, prints its list and
                #                              carries on. Leave it red.
                #   no "test exit" line at all the RUNNER died too, so this code never ran: a
                #                              tree-kill, or a crash of the whole shell. Nothing is
                #                              left to retry with. EARTHQUAKE's signal, which
                #                              classified ten of their logs and all of mine.
                #
                # Was this run TERMINATED rather than failing? Two independent signals have to agree,
                # both measured by EARTHQUAKE on a throwaway project rather than assumed: a genuine
                # failure - including a test that aborts or segfaults - is REPORTED by ctest, which
                # prints its summary and its FAILED list and carries on to the next test, and exits
                # 8; a killed ctest stops mid-line with no summary at all, and the cmd wrapper
                # returns 1. So: no summary AND an exit that is not 8. Either alone could be fooled;
                # both together is a much harder thing to fool, and if they ever disagree the run is
                # left red and says so rather than guessing.
                $summary = ($testOut | Select-String -Pattern "tests passed,|tests failed out of|The following tests FAILED" -Quiet) -eq $true
                $timedOut = ($testOut | Select-String -Pattern "\*\*\*Timeout" -Quiet) -eq $true
                if ($slept.Count -gt 0 -and $timedOut -and -not $retried) {
                    # A timeout measured across a suspend is not a slow test, and this is the one
                    # case where the two signals below are both present and both wrong.
                    $foreign = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue |
                                 Where-Object { NamesTree $_.CommandLine $dir })
                    if ($foreign.Count -gt 0) {
                        Record "NOT retrying after the suspend: $($foreign.Count) process(es) are live in $dir"
                    } else {
                        Record "=== RETRY ${tree} ${cfg}: the machine slept during this leg and a test timed out, which is the clock and not the code ==="
                        $retried = "$tree $cfg, after the machine slept"
                        $run = RunCtest $dir $cfg "=== TEST $tree $cfg $(Get-Date -Format HH:mm:ss), retry after a suspend"
                        $run.Out | Out-File -FilePath $Log -Append -Encoding utf8
                        $testExit = $run.Exit
                        Record "test exit $testExit (retry after a suspend)"
                    }
                } elseif ($summary -and $testExit -ne 8) {
                    Record "the run printed a summary but exited $testExit rather than 8: left red, because the two signals disagree"
                } elseif (-not $summary -and $testExit -ne 8 -and -not $retried) {
                    # Do not retry blind. If anything is live in this build root, a retry both
                    # collides with it and hides the collision - and if somebody KILLED this gate on
                    # purpose, retrying resurrects a run they stopped and may start a second build in
                    # a tree where its replacement is already going. Both are EARTHQUAKE's
                    # objections, and this is the condition that answers them.
                    $foreign = @(Get-CimInstance Win32_Process -ErrorAction SilentlyContinue |
                                 Where-Object { NamesTree $_.CommandLine $dir })
                    if ($foreign.Count -gt 0) {
                        Record "NOT retrying: $($foreign.Count) process(es) are live in $dir - a retry would collide with them and hide it"
                    } else {
                        Record "=== RETRY ${tree} ${cfg}: no ctest summary and exit $testExit, so the run was terminated rather than failing ==="
                        $retried = "$tree $cfg"
                        # CHEAPER AND QUIETER ARE NOT THE SAME GOOD THING (EARTHQUAKE's objection to
                        # this feature, which is the best argument against it and is why this line
                        # exists). Four deaths cost this session twelve minutes each, which is why it
                        # went and looked at every one - and that is where the three signals above
                        # came from. At three minutes and a green verdict nobody investigates, so the
                        # instrument that survives the problem is also what stops anyone measuring
                        # it. A verdict line carries one run; a rate needs a file that accumulates.
                        # In a fortnight this answers "twice one evening and never since" or "every
                        # third run and always msvc Release" without anyone having had to be paying
                        # attention.
                        $rates = Join-Path (Split-Path $Log -Parent) "gate-retries.tsv"
                        if (-not (Test-Path $rates)) {
                            "when`tleg`texit`tothers_live`tlog" | Out-File -FilePath $rates -Encoding utf8
                        }
                        "$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')`t$tree $cfg`t$testExit`t$($foreign.Count)`t$(Split-Path $Log -Leaf)" |
                            Out-File -FilePath $rates -Append -Encoding utf8
                        $run = RunCtest $dir $cfg "=== TEST $tree $cfg $(Get-Date -Format HH:mm:ss), retry"
                        $testOut = $run.Out
                        $testExit = $run.Exit
                        $testOut | Out-File -FilePath $Log -Append -Encoding utf8
                        Record "test exit $testExit (retry)"
                        if ($testExit -ne 0) {
                            RecordProcesses "$tree $cfg retry exited $testExit"
                        }
                    }
                }
            }
        } else {
            Record "test skipped: the build failed"
        }
        if (($buildExit -ne 0) -or ($testExit -ne 0)) {
            $green = $false
        }
    }
}
# Did the tree hold still while the legs ran? A verdict is about one tree or it is about nothing:
# the legs build the WORKING TREE, not a commit, so a source edited mid-run means the first legs
# tested one thing and the last legs tested another, and the line below would then be true of
# neither. The header has said "do not edit sources while this runs" since the runner was written,
# and on 2026-09-20 this session did it anyway, an hour after telling another session that a rule
# nobody re-reads goes quiet. EARTHQUAKE wrote this check that afternoon, ran it against a live gate
# and against a dirty log, and offered it rather than committing it, since scripts/ is not theirs.
#
# It compares every TRACKED file's write time against the moment the tree under test was ready -
# the run's own start for an ordinary gate, and the end of the worktree checkout for a -Worktree one,
# because creating a worktree writes every tracked file in it. Not the wall clock, so the window is
# exactly the run however long the machine queued or however slowly it built, and so the same check
# works on a log from hours ago. The first -Worktree run read 2775 files written after the start and
# voided a verdict whose four legs were green: the check was right and its baseline was wrong. A checkout or a
# branch switch mid-run looks like an edit, which is right: both invalidate the verdict. A file
# written and then REVERTED inside the window is caught too, measured rather than assumed - the
# revert moves the timestamp as surely as the edit did, so both an edit and its undo are visible.
# What it cannot see is a change that preserves the timestamp: an archive extracted over the tree, or
# a tool that restores mtimes. Catching that needs a tree hash at the start, and that case is not
# worth the cost.
#
# THE RETRY ABOVE DEPENDS ON THIS CHECK and the two are not independent: a killed leg and its retry
# could test different trees, which is the whole hazard, and this is what refuses that verdict. If
# anyone ever removes or disables the tree check, the retry becomes a way to splice two trees into
# one verdict without saying so, and it must go with it (EARTHQUAKE's first condition).
#
# EARTHQUAKE measured whether an ordinary run writes into the tracked tree at all: three builds and
# 237 test executions, nothing written. A run that rewrites its own reference renders
# (KEEL_UPDATE_REFERENCES=1) will void itself, and that is correct rather than a false positive -
# updating references is not a gate run, it is a separate operation that happens before one.
#
# IT WATCHES UNTRACKED FILES TOO, and it did not until 2026-09-21. `git ls-files` lists tracked files
# only, so a NEW file added mid-run was invisible - and not hypothetically: UnReal Reverb's own
# hand-rolled gate used `git diff` for this and could not see `products/unreal/bench/`, a directory it
# was compiling on all four legs. In -Worktree mode the hole is closed anyway, because a dirty tree is
# refused before the run starts; in the ordinary mode, which is what most sessions still use, a new
# source file is exactly the kind of change that alters what the later legs build.
$moved = @()
$watched = 0
$untracked = 0
foreach ($file in (& git ls-files --cached --others --exclude-standard)) {
    $watched++
    $item = Get-Item -LiteralPath $file -ErrorAction SilentlyContinue
    if (($item -ne $null) -and ($item.LastWriteTime -gt $treeReady)) {
        $moved += [pscustomobject]@{ When = $item.LastWriteTime; Path = $file }
    }
}
$untracked = @(& git ls-files --others --exclude-standard).Count
# A verdict about a tree says which files it looked at: a check that hashed the wrong set reads
# exactly like one that hashed the right one (UnReal Reverb, 2026-09-23 - their own gate printed two
# equal fingerprints while blind to a directory it was compiling).
Record "tree check: $watched files watched, $untracked of them untracked"
if ($moved.Count -eq 0) {
    Record "tree unchanged during the run: the verdict is about one tree"
} elseif ($green) {
    # The only case that changes an outcome, and the reason the check exists.
    Record "=== VERDICT VOID: $($moved.Count) tracked file(s) written after the run began ==="
    foreach ($m in ($moved | Sort-Object When | Select-Object -First 20)) {
        Record ("  {0:HH:mm:ss}  {1}" -f $m.When, $m.Path)
    }
    Record "the legs did not test one tree, so this run proves nothing: commit or revert, then run it again"
    $green = $false
} else {
    # Already red. Print the same list, but do not let it be read as the cause: a build that died
    # partway can leave a file behind that a clean run never produces, and somebody meeting this at
    # midnight should not go hunting for an editor (EARTHQUAKE's question, which changed this).
    Record "=== note: $($moved.Count) tracked file(s) were written after the run began ==="
    foreach ($m in ($moved | Sort-Object When | Select-Object -First 20)) {
        Record ("  {0:HH:mm:ss}  {1}" -f $m.When, $m.Path)
    }
    Record "this run was already failing, so the list is information rather than the cause"
}
$caveats = @()
if ($retried -ne "") { $caveats += "$retried was retried after an interrupted run" }
if ($suspended -ne "") { $caveats += "THE MACHINE SLEPT during $suspended, so every duration in this log is wall time across a suspend" }
if ($diskStop -ne "") { $caveats += "THE DISK WAS NEARLY FULL before $diskStop, so the legs from there were not run: read this as disk, not code" }
if (-not $green -and $loaded.Count -gt 0) {
    $caveats += "OTHER RUNS WERE BUILDING OR TESTING when tests failed ($($loaded -join '; ')): read a failure that depends on timing as load before code"
}
Record "free on $driveRoot at the end: $(FreeGB) GB (at the start: $freeAtStart GB)"
$said = ""
if ($caveats.Count -gt 0) {
    $said = " ($($caveats -join '; '))"
}
if ($partial) {
    Record "PARTIAL RUN - NOT A VERDICT ($($Trees -join ', ') x $($Configs -join ', ')): its legs were $(if ($green) { 'green' } else { 'NOT all green' })$said"
} else {
    Record "ALL FOUR LEGS GREEN: $green$said"
}
Record "end $(Get-Date -Format HH:mm:ss)"
if ($gateMarker -ne "" -and (Test-Path $gateMarker)) {
    Remove-Item -LiteralPath $gateMarker -Force -ErrorAction SilentlyContinue
}
if (-not $green) { exit 1 } elseif ($partial) { exit 3 } else { exit 0 }
