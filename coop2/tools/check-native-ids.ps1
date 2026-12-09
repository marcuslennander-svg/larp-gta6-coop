# Compares every native id in the C++ core (coop2\core\src\rage\natives.h) with the
# verified list in the Rust mod (tools\coop-src\crates\coop-mod\src\natives.rs).
# Exit code 1 if a name has a different id, or the C++ side has a name Rust doesn't.
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$cpp = Join-Path $root 'core\src\rage\natives.h'
$rs = Join-Path (Split-Path -Parent $root) 'tools\coop-src\crates\coop-mod\src\natives.rs'

function Get-Ids([string]$path, [string]$pattern) {
    $ids = @{}
    foreach ($m in (Select-String -Path $path -Pattern $pattern)) {
        $name = $m.Matches[0].Groups[1].Value
        $hex = ($m.Matches[0].Groups[2].Value -replace '_', '').ToUpper()
        $ids[$name] = $hex
    }
    $ids
}

$c = Get-Ids $cpp 'constexpr uint64_t (\w+)\s*=\s*0x([0-9A-Fa-f]+);'
$r = Get-Ids $rs 'pub const (\w+): u64 = 0x([0-9A-Fa-f_]+);'
# C++-only ids: not in natives.rs, each verified for the C++ core by disassembly of 1.0.2.1 and
# in game (see the comment above them in natives.h). Listed here so a typo still fails.
$cppOnly = @{
    'SET_PED_DENSITY_MULTIPLIER_THIS_FRAME'            = '20E10293D13ADD21'
    'SET_SCENARIO_PED_DENSITY_MULTIPLIER_A_THIS_FRAME' = '1DF591DA54F2AAC0'
    'SET_SCENARIO_PED_DENSITY_MULTIPLIER_B_THIS_FRAME' = '5E3FC76785AA9EBC'
    'SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME'        = '03D84ECC9F9C8B14'
    'SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME' = '6F1E15F3E06E2BBB'
    'SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME' = 'C729E2B501205689'
}
$bad = 0
foreach ($name in ($c.Keys | Sort-Object)) {
    if ($cppOnly.ContainsKey($name)) {
        if ($cppOnly[$name] -ne $c[$name]) { "C++-ONLY MISMATCH: $name  0x$($c[$name])  listed 0x$($cppOnly[$name])"; $bad++ }
        elseif ($r.ContainsKey($name) -and $r[$name] -ne $c[$name]) { "MISMATCH:    $name  C++ 0x$($c[$name])  Rust 0x$($r[$name])"; $bad++ }
    }
    elseif (-not $r.ContainsKey($name)) { "NOT IN RUST: $name = 0x$($c[$name])"; $bad++ }
    elseif ($r[$name] -ne $c[$name]) { "MISMATCH:    $name  C++ 0x$($c[$name])  Rust 0x$($r[$name])"; $bad++ }
}
foreach ($name in ($r.Keys | Sort-Object)) { if (-not $c.ContainsKey($name)) { "missing in C++ (ok if unused): $name" } }
"$($c.Count) C++ ids checked against $($r.Count) Rust ids ($($cppOnly.Count) C++-only): $bad problem(s)"
if ($bad) { exit 1 }
