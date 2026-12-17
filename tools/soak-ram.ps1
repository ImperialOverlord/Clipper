# Clipper 1.48.8 - RAM soak check (requirement: flat memory while minimized with the buffer off)
# 1. Start Clipper, turn the replay buffer OFF from the tray menu, close Clipper to the tray.
# 2. Run:  powershell -ExecutionPolicy Bypass -File soak-ram.ps1 -Minutes 30
# Samples Task Manager's "Memory" column (private working set) of Clipper and its engine every 10 s.
param([int]$Minutes = 30, [int]$Every = 10)
$names = 'Clipper', 'ClipperEngine'
function Sample {
    $o = [ordered]@{ t = (Get-Date) }
    foreach ($n in $names) {
        $c = Get-Counter "\Process($n)\Working Set - Private" -ErrorAction SilentlyContinue
        $o[$n] = if ($c) { [math]::Round(($c.CounterSamples | Measure-Object CookedValue -Sum).Sum / 1MB, 2) } else { 0 }
    }
    [pscustomobject]$o
}
$rows = @()
$end = (Get-Date).AddMinutes($Minutes)
while ((Get-Date) -lt $end) {
    $s = Sample; $rows += $s
    "{0:HH:mm:ss}  Clipper {1,7:N2} MB   engine {2,7:N2} MB" -f $s.t, $s.Clipper, $s.ClipperEngine
    Start-Sleep -Seconds $Every
}
# growth per hour from a least-squares line through the second half (after the first trims settle)
$h = $rows | Select-Object -Skip ([int]($rows.Count / 2))
foreach ($n in $names) {
    $x = $h | ForEach-Object { ($_.t - $h[0].t).TotalHours }; $y = $h | ForEach-Object { $_.$n }
    $mx = ($x | Measure-Object -Average).Average; $my = ($y | Measure-Object -Average).Average
    $num = 0; $den = 0
    for ($i = 0; $i -lt $x.Count; $i++) { $num += ($x[$i] - $mx) * ($y[$i] - $my); $den += [math]::Pow($x[$i] - $mx, 2) }
    $slope = if ($den) { $num / $den } else { 0 }
    $verdict = if ($slope -lt 1) { 'FLAT' } else { 'GROWING' }
    "{0,-14} last {1,6:N2} MB   max {2,6:N2} MB   trend {3,6:N2} MB/hour   {4}" -f $n, $y[-1], ($y | Measure-Object -Maximum).Maximum, $slope, $verdict
}
