# Runs the kr232 checks on the ARM64 host over ssh, including the compiler's
# suite and krdbg's own gate, and writes the resulting entry to the compiler's
# docs/arm64-test-log.md.
#
# The Linux host is the only place the ARM64 toolchain exists. The steps are the
# same in one command and it fails loudly: pull the checkouts, build the compiler
# and the emulator, then run every suite the repositories have.
#
# A successful run appends one entry to <family>/krcompiler/docs/arm64-test-log.md,
# in the format docs/arm64-tester.md section 5 fixes. A failed run appends nothing:
# the log holds tested revisions, and the exception names the suite that failed.
# The entry is left uncommitted for the operator, because the log is committed by
# the session that tested the revision.
#
# Usage: scripts/check-arm64.ps1 [-Target bitwhiz] [-Root ~/repos]
#                                [-NoLog] [-SimulateOutput <file>] [-LogPath <file>]
param(
    [string]$Target = 'bitwhiz',
    [string]$Root = '~/repos',
    # Print the entry instead of appending it.
    [switch]$NoLog,
    # Read the remote script's output from this file instead of running ssh. For
    # testing the entry formatter without an ARM64 host. A simulated run may only
    # write a log the caller named explicitly, never the repository's own log.
    [string]$SimulateOutput = '',
    # The log to append to. Defaults to the sibling krcompiler checkout.
    [string]$LogPath = ''
)
$ErrorActionPreference = 'Stop'
if ($SimulateOutput -and -not $NoLog -and -not $LogPath) {
    throw '-SimulateOutput is a test hook: pair it with -NoLog, or with an explicit -LogPath'
}
if (-not $LogPath) {
    $familyRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
    $LogPath = Join-Path (Join-Path $familyRoot 'krcompiler') 'docs/arm64-test-log.md'
}

$remote = @'
set -eu
ROOT="__ROOT__"
BUILD="$ROOT/kr232/build/arm64"

# Fast-forward only: a checkout with local work stops the run instead of having its
# branch rewritten under it, which is what `checkout -B` did.
pull() {
    git -C "$1" fetch origin -q
    git -C "$1" merge --ff-only -q "origin/$2"
}
pull "$ROOT/kr232" main
pull "$ROOT/krcompiler" master
pull "$ROOT/krdbg" main
# krdbg's two-adapter step builds kr216 as a subdirectory, so that checkout has to
# be current too: a stale one lacks the kr216::core target the adapter links, and
# the failure reads as a missing target rather than a stale tree.
pull "$ROOT/kr216" main

# The entry records what was run, not what the caller expected. The revision and
# the clock are read on the host that runs the tests, after the pulls, so the
# heading names the tree the suites actually measured.
HOSTNAME=$(uname -n)
ARCH=$(uname -m)
MODEL=$(tr -d '\0' </proc/device-tree/model 2>/dev/null || true)
OS=$(. /etc/os-release 2>/dev/null && printf '%s' "${PRETTY_NAME:-unknown}" || printf 'unknown')
STAMP=$(date -Iseconds)
BRANCH=$(git -C "$ROOT/krcompiler" rev-parse --abbrev-ref HEAD)
REV=$(git -C "$ROOT/krcompiler" rev-parse --short HEAD)
# Counts the reporter fills in; initialised so a suite that never runs cannot
# leave an unset variable behind under `set -u`.
kr232_total=0 kr232_skipped=0
krc_total=0 krc_skipped=0
krc_unit=''
kr16_total=0 kr16_skipped=0
krdbg_gate=FAIL fixtures_result=FAIL

# A clean host has no configured tree, so configure before building: the preset
# owns the generator and the Compiler choice.
(cd "$ROOT/krcompiler" && cmake --preset linux-clang-debug) >/tmp/krc-config.log 2>&1 \
    || { tail -15 /tmp/krc-config.log; exit 1; }
KRC="$ROOT/krcompiler/build/linux-clang-debug/host/bin/Debug"
cmake --build "$ROOT/krcompiler/build/linux-clang-debug" -j "$(nproc)" >/tmp/krc-build.log 2>&1 \
    || { tail -15 /tmp/krc-build.log; exit 1; }

# The debugger consumes the compiler as a package, so the tree this run just
# built is installed into one prefix and every later configure is pointed at it.
# Without that step the run tested whatever package the host happened to have, or
# failed with "Could not find krc-debug" and no way to see which tree it wanted.
cmake --install "$ROOT/krcompiler/build/linux-clang-debug" --prefix "$HOME/krc-debug" \
    >/tmp/krc-install.log 2>&1 || { tail -15 /tmp/krc-install.log; exit 1; }
export CMAKE_PREFIX_PATH="$HOME/krc-debug${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
# The krdbg gate builds kr232 as a subproject, and that needs krc and krld on
# PATH to build the guest fixtures; the install just put them here.
export PATH="$HOME/krc-debug/bin:$PATH"

# `--fresh` discards the cache: a directory reused between runs keeps any setting a
# previous run put there, and a stale KR232_WARNINGS_AS_ERRORS=OFF would relax the
# build without saying so.
cmake --fresh -S "$ROOT/kr232" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
    -DKR232_BUILD_KERNEL=ON -DKR232_KRC="$KRC/krc" -DKR232_KRLD="$KRC/krld" \
    -DKR232_KRC_PREFIX="$HOME/krc-debug" >/tmp/kr232-config.log 2>&1 \
    || { tail -15 /tmp/kr232-config.log; exit 1; }
cmake --build "$BUILD" -j "$(nproc)" >/tmp/kr232-build.log 2>&1 \
    || { tail -15 /tmp/kr232-build.log; exit 1; }

# CMakeLists.txt fails the configure when KR232_BUILD_KERNEL is on and the compiler
# is missing, so the rows that need one cannot vanish silently. This counts them
# anyway: a row that stops being registered for any other reason is exactly the
# failure this gate exists to catch, and ctest reports success either way.
ROWS=$(ctest --test-dir "$BUILD" -N 2>/dev/null | grep -cE '^ *Test +#' || true)
if [ "$ROWS" -ne 19 ]; then
    echo "kr232 registered $ROWS rows, expected 19; a missing row reports success"
    ctest --test-dir "$BUILD" -N 2>&1 | grep -E 'Test +#' || true
    exit 1
fi
echo "kr232 rows registered: $ROWS"

# The compiler's run rows execute guest images in a kr32 emulator, and they were
# executing the copied binary in the compiler tree -- older than the image names,
# so it loaded nothing and every run row reported "expected exit 42, got 0". Build
# kr32 from its own current source and point the rows at that binary.
pull "$ROOT/kr32" main
KR32_BUILD="$ROOT/kr32/build/arm64-gate"
cmake --fresh -S "$ROOT/kr32" -B "$KR32_BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Debug >/tmp/kr32-config.log 2>&1 \
    || { tail -15 /tmp/kr32-config.log; exit 1; }
cmake --build "$KR32_BUILD" -j "$(nproc)" >/tmp/kr32-build.log 2>&1 \
    || { tail -15 /tmp/kr32-build.log; exit 1; }
[ -x "$KR32_BUILD/kr32" ] || { echo "kr32 was not built at $KR32_BUILD/kr32"; exit 1; }

cmake -S "$ROOT/krcompiler" -B "$ROOT/krcompiler/build/linux-clang-debug" \
    -DKRC_KR232_VM="$BUILD/kr232" -DKRC_KR32_VM="$KR32_BUILD/kr32" >/dev/null 2>&1

# Each suite reports and a failure is remembered: passing ctest output through
# grep would replace ctest's status with grep's, which is how a failing suite
# printed PASS once. A passing report also leaves its registered row count and
# its skipped-row count in `total`/`skipped` for the log entry.
failed=0
report() {
    total=0
    skipped=0
    # A suite that registered nothing prints neither a failure nor a count worth
    # trusting, so it is named rather than read as a pass.
    if grep -qE "No tests were found|out of 0" "$1"; then
        echo "   the suite ran no tests"
        cat "$1"
        failed=1
        return
    fi
    # A disabled test is a hole, not a pass: ctest prints "***Not Run (Disabled)"
    # beside "100% tests passed" and exits 0.
    if grep -qE "Not Run|Disabled" "$1"; then
        echo "   tests were not run"
        grep -E "Not Run|Disabled" "$1"
        failed=1
        return
    fi
    if grep -qE "100% tests passed" "$1"; then
        grep -E "tests passed" "$1"
        total=$(sed -n 's/.*out of \([0-9][0-9]*\).*/\1/p' "$1" | tail -1)
        skipped=$(grep -cE "Skipped" "$1" || true)
        if [ "$skipped" -gt 0 ]; then
            echo "   note: $skipped test(s) skipped, named in the log"
        fi
    else
        cat "$1"
        failed=1
    fi
}

echo "== kr232 (kernel rows)"
ctest --test-dir "$BUILD" --output-on-failure --no-tests=error >/tmp/kr232-rows.log 2>&1 || true
report /tmp/kr232-rows.log
kr232_total=$total
kr232_skipped=$skipped

echo "== krcompiler (whole suite)"
ctest --test-dir "$ROOT/krcompiler/build/linux-clang-debug" --no-tests=error \
    >/tmp/krc-rows.log 2>&1 || true
report /tmp/krc-rows.log
krc_total=$total
krc_skipped=$skipped

echo "== krc_tests"
"$ROOT/krcompiler/build/linux-clang-debug/host/bin/Debug/krc_tests" >/tmp/krc-tests.log 2>&1 || failed=1
krc_unit=$(grep -E "assertions:" /tmp/krc-tests.log || true)
echo "$krc_unit"

echo "== kr16 (whole suite)"
pull "$ROOT/kr16" main
KR16_BUILD="$ROOT/kr16/build/arm64-gate"
cmake --fresh -S "$ROOT/kr16" -B "$KR16_BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
    -DKR16_KRC_PREFIX="$HOME/krc-debug" >/tmp/kr16-config.log 2>&1 \
    || { tail -15 /tmp/kr16-config.log; exit 1; }
cmake --build "$KR16_BUILD" -j "$(nproc)" >/tmp/kr16-build.log 2>&1 \
    || { tail -15 /tmp/kr16-build.log; exit 1; }
# Linux registers 66 rows: the Windows policy rows are not built here, and
# kr16.cforu.over-budget skips by design.
ROWS=$(ctest --test-dir "$KR16_BUILD" -N 2>/dev/null | grep -cE '^ *Test +#' || true)
if [ "$ROWS" -ne 66 ]; then
    echo "kr16 registered $ROWS rows, expected 66; a missing row reports success"
    ctest --test-dir "$KR16_BUILD" -N 2>&1 | grep -E 'Test +#' || true
    exit 1
fi
echo "kr16 rows registered: $ROWS"
ctest --test-dir "$KR16_BUILD" --output-on-failure --no-tests=error >/tmp/kr16-rows.log 2>&1 || true
report /tmp/kr16-rows.log
kr16_total=$total
kr16_skipped=$skipped
echo "== krdbg gate"
if bash "$ROOT/krdbg/scripts/gate-linux.sh" --arch arm64 >/tmp/krdbg-gate.log 2>&1; then
    grep -E "GATE LINUX" /tmp/krdbg-gate.log
    krdbg_gate=PASS
else
    tail -20 /tmp/krdbg-gate.log
    failed=1
fi

echo "== krdbg fixture drift"
cmake --fresh -S "$ROOT/krdbg" -B "$ROOT/krdbg/build/fixtures" \
    -DKRDBG_KR232_KRC="$KRC/krc" -DKRDBG_KR232_KRLD="$KRC/krld" \
    -DKRDBG_KRCOMPILER_ROOT="$ROOT/krcompiler" -DKRDBG_KR232_ROOT="$ROOT/kr232" >/dev/null 2>&1
# The row is asserted by name, not by count: this project registers other tests
# too, and counting them made a healthy tree fail the gate.
if ! ctest --test-dir "$ROOT/krdbg/build/fixtures" -N 2>/dev/null | grep -q krdbg_kr232_fixtures_match_source; then
    echo "the krdbg fixture-drift row is not registered"
    ctest --test-dir "$ROOT/krdbg/build/fixtures" -N 2>&1 | grep -E 'Test +#' || true
    exit 1
fi
ctest --test-dir "$ROOT/krdbg/build/fixtures" -R fixtures --no-tests=error \
    >/tmp/krdbg-fixtures.log 2>&1 || true
report /tmp/krdbg-fixtures.log
fixtures_result=PASS

if [ "$failed" -ne 0 ]; then
    echo "ARM64 CHECKS: FAIL"
    exit 1
fi
echo "ARM64 CHECKS: PASS"
# One line per fact the log entry records, one key=value per line so a value that
# contains a space (the machine model, the OS name) survives the pipe intact.
# They are printed only after the PASS line, so the caller can tell a completed
# run from a failed one by their absence and never writes an entry for a run that
# did not finish.
echo "ARM64-META branch=$BRANCH"
echo "ARM64-META rev=$REV"
echo "ARM64-META date=$STAMP"
echo "ARM64-META host=$HOSTNAME"
echo "ARM64-META arch=$ARCH"
echo "ARM64-META model=$MODEL"
echo "ARM64-META os=$OS"
echo "ARM64-COUNT kr232=$kr232_total"
echo "ARM64-COUNT krcompiler=$krc_total"
echo "ARM64-COUNT kr16=$kr16_total"
echo "ARM64-UNIT $krc_unit"
echo "ARM64-SKIP kr232=$kr232_skipped"
echo "ARM64-SKIP krcompiler=$krc_skipped"
echo "ARM64-SKIP kr16=$kr16_skipped"
echo "ARM64-KRDBG gate=$krdbg_gate fixtures=$fixtures_result"
'@

$script = $remote.Replace('__ROOT__', $Root.Replace('~', '$HOME'))
# Sent as a file rather than an argument: a remote shell re-parses an argument
# and a parenthesis in an echo breaks it.
$local = Join-Path ([System.IO.Path]::GetTempPath()) 'kr232-arm64-check.sh'
[System.IO.File]::WriteAllText($local, $script.Replace("`r`n", "`n"))
if ($SimulateOutput) {
    $output = @(Get-Content -LiteralPath $SimulateOutput)
} else {
    scp $local "${Target}:/tmp/kr232-arm64-check.sh" | Out-Null
    $output = ssh $Target 'bash /tmp/kr232-arm64-check.sh' 2>&1
}
$output | ForEach-Object { Write-Output $_ }
if (-not ($output -match 'ARM64 CHECKS: PASS')) {
    throw "the ARM64 checks did not finish: $($output | Select-Object -Last 5)"
}

# A run that printed PASS but no metadata line is a script that changed under the
# caller (the host pulls origin/master, so the inline script and the pulled trees
# can disagree). Refusing to invent a heading is cheaper than a log entry naming
# the wrong revision.
$meta = @{}
foreach ($line in @($output | Where-Object { $_ -like 'ARM64-META *' })) {
    $pair = $line.Substring('ARM64-META '.Length) -split '=', 2
    if ($pair.Count -eq 2) { $meta[$pair[0]] = $pair[1] }
}
foreach ($required in @('branch', 'rev', 'date')) {
    if (-not $meta[$required]) { throw "the ARM64 run's metadata has no $required; refusing to write a log entry" }
}
$counts = @{}
foreach ($line in @($output | Where-Object { $_ -like 'ARM64-COUNT *' })) {
    $pair = $line.Substring('ARM64-COUNT '.Length) -split '=', 2
    if ($pair.Count -eq 2) { $counts[$pair[0]] = $pair[1] }
}
foreach ($required in @('kr232', 'krcompiler', 'kr16')) {
    if (-not $counts[$required]) { throw "the ARM64 run's row counts have no $required; refusing to write a log entry" }
}
$unitLine = $output | Where-Object { $_ -like 'ARM64-UNIT *' } | Select-Object -First 1
$skips = @{}
foreach ($line in @($output | Where-Object { $_ -like 'ARM64-SKIP *' })) {
    $pair = $line.Substring('ARM64-SKIP '.Length) -split '=', 2
    if ($pair.Count -eq 2) { $skips[$pair[0]] = $pair[1] }
}
$krdbgLine = $output | Where-Object { $_ -like 'ARM64-KRDBG *' } | Select-Object -First 1
if (-not $krdbgLine -or $krdbgLine -notmatch 'gate=PASS' -or $krdbgLine -notmatch 'fixtures=PASS') {
    throw 'the ARM64 run printed PASS but not the krdbg results; refusing to write a log entry'
}

$branch = $meta['branch']
$rev = $meta['rev']
$stamp = $meta['date']

# The entry format is docs/arm64-tester.md section 5. Range and Docs-only are
# derived from the previous entry for the same branch when both revisions are in
# the local checkout; otherwise the line says so rather than guessing.
$logDir = Split-Path -Parent $LogPath
$logRoot = Split-Path -Parent $logDir
$priorSha = $null
if (Test-Path -LiteralPath $LogPath) {
    $headings = Select-String -LiteralPath $LogPath -Pattern '^## \S+ — (\S+) @ ([0-9a-f]+)' |
        ForEach-Object { $_.Matches[0] }
    $sameBranch = @($headings | Where-Object { $_.Groups[1].Value -eq $branch })
    if ($sameBranch.Count -gt 0) { $priorSha = $sameBranch[-1].Groups[2].Value }
}
$range = 'first run'
$docsOnly = 'unverified (first logged revision for this branch)'
if ($priorSha) {
    $lastHere = git -C $logRoot rev-parse --verify --quiet "$priorSha^{commit}" 2>$null
    $lastCode = $LASTEXITCODE
    $newHere = git -C $logRoot rev-parse --verify --quiet "$rev^{commit}" 2>$null
    $newCode = $LASTEXITCODE
    if ($lastCode -eq 0 -and $newCode -eq 0 -and $lastHere -and $newHere) {
        $range = "$priorSha..$rev"
        $count = git -C $logRoot rev-list --count "$priorSha..$rev" 2>$null
        $countCode = $LASTEXITCODE
        if ($countCode -eq 0 -and $count) {
            $range += if ("$count" -eq '1') { ', 1 commit' } else { ", $count commits" }
            $null = git -C $logRoot merge-base --is-ancestor $priorSha $rev 2>$null
            if ($LASTEXITCODE -ne 0) { $range += ' (history rewritten)' }
        } else {
            $range += ', commit count unverified (history rewritten or not fetched)'
        }
        $changed = @(git -C $logRoot diff --name-only "$priorSha..$rev" 2>$null)
        if ($LASTEXITCODE -eq 0 -and $changed.Count -gt 0) {
            $nonDocs = @($changed | Where-Object { $_ -and ($_ -notmatch '\.md$') -and ($_ -notmatch '^docs/') -and ($_ -notmatch '^\.agents/') })
            $docsOnly = if ($nonDocs.Count -eq 0) { 'yes' } else { 'no' }
        } else {
            $docsOnly = 'unverified (no changed paths)'
        }
    } else {
        $range = "$priorSha..$rev, commit count unverified (revisions not fetched locally)"
        $docsOnly = 'unverified (revisions not fetched locally)'
    }
}

$hostText = $meta['host']
if (-not $hostText) { $hostText = $Target }
$detail = @($meta['model'], $meta['os'], $meta['arch']) | Where-Object { $_ }
if ($detail.Count -gt 0) { $hostText += " ($($detail -join ', '))" }

# The suite names the runner was asked to exercise; a skip that is not zero is
# named on its own line so a reader does not have to add the Test line up.
$skippedParts = @()
foreach ($suite in @('kr232', 'krcompiler', 'kr16')) {
    if ($skips[$suite] -and $skips[$suite] -ne '0') { $skippedParts += "$suite $($skips[$suite])" }
}
$skippedText = if ($skippedParts.Count -eq 0) { 'none' } else { $skippedParts -join ', ' }
# The log's Unit line is the assertion count and the failure count, not doctest's
# whole summary: a reader compares numbers across revisions.
$unitText = 'not reported'
if ($unitLine) {
    $unitRaw = $unitLine.Substring('ARM64-UNIT '.Length)
    $unitText = if ($unitRaw -match 'assertions:\s*(\d+)' ) {
        $assertions = $matches[1]
        if ($unitRaw -match '(\d+) failed') { "$assertions assertions, $($matches[1]) failed" }
        else { "unverified: $unitRaw" }
    } else { "unverified: $unitRaw" }
}
$kr16Skipped = if ($skips['kr16']) { $skips['kr16'] } else { '0' }
$krcCount = $counts['krcompiler']
$kr232Count = $counts['kr232']
$kr16Count = $counts['kr16']

$entry = @(
    "## $stamp — $branch @ $rev",
    '',
    "- Host: $hostText",
    "- Range: $range",
    "- Docs-only: $docsOnly",
    '- Configure/Build: linux-clang-debug — ok (part of the check-arm64 sequence; not separately timed)',
    "- Test: linux-clang-debug — compiler $krcCount/$krcCount; kr232 $kr232Count/$kr232Count; kr16 $kr16Count rows with $kr16Skipped by-design skips; krdbg gate and fixture drift PASS",
    "- Unit: ``krc_tests`` $unitText",
    "- Skipped: $skippedText",
    '- Unverified: Windows and x64 rows; the family gate''s Windows row count (this run is the ARM64 host only)',
    '- Next: nothing pending',
    ''
) -join "`n"

if ($NoLog) {
    Write-Output ''
    Write-Output $entry
    Write-Output "arm64: -NoLog given; $LogPath was not modified"
} else {
    $existing = if (Test-Path -LiteralPath $LogPath) { [System.IO.File]::ReadAllText($LogPath) } else { '' }
    # Entries are separated by one blank line. The working-tree log has mixed
    # line endings from earlier writers, so both spellings are accepted here; the
    # appended text uses LF and the VCS normalises the file.
    $prefix = if ($existing.Length -eq 0) { '' }
              elseif ($existing -match "(?s)\r?\n\r?\n$") { '' }
              elseif ($existing -match "\r?\n$") { "`n" }
              else { "`n`n" }
    [System.IO.File]::AppendAllText($LogPath, $prefix + $entry,
        (New-Object System.Text.UTF8Encoding($false)))
    Write-Host "arm64: appended the entry to $LogPath"
    Write-Output ''
    Write-Output $entry
    Write-Output "arm64: commit $LogPath with the run it records"
}
