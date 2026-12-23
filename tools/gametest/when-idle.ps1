# HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
# Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
# the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

# Runs the in-game tests once nobody has touched the PC for a while: they start the game, bring it to
# the front and press keys, which must never happen to someone who is using the machine.
#   powershell -File tools\gametest\when-idle.ps1 -Game "<HITMAN 3 folder>" [-IdleMinutes 10] [-WaitMinutes 120] smoke bodies
# Exit code 3: it was never idle for that long.
param(
    [Parameter(Mandatory)][string]$Game,
    [double]$IdleMinutes = 10,
    [double]$WaitMinutes = 120,
    [Parameter(ValueFromRemainingArguments)][string[]]$Scenarios
)

Add-Type @'
using System; using System.Runtime.InteropServices;
public static class CoopIdle {
    [StructLayout(LayoutKind.Sequential)] struct Info { public uint size; public uint time; }
    [DllImport("user32.dll")] static extern bool GetLastInputInfo(ref Info info);
    public static double Seconds() {
        var i = new Info(); i.size = 8; GetLastInputInfo(ref i);
        return unchecked((uint)Environment.TickCount - i.time) / 1000.0;
    }
}
'@

$Until = (Get-Date).AddMinutes($WaitMinutes)

while ([CoopIdle]::Seconds() -lt $IdleMinutes * 60) {
    if ((Get-Date) -gt $Until) { "Never idle for $IdleMinutes minutes: nothing was run."; exit 3 }
    Start-Sleep -Seconds 10
}

if (Get-Process HITMAN3 -ErrorAction SilentlyContinue) { "The game is already running: nothing was run."; exit 4 }

"Idle for {0:N0} minutes, starting: {1}" -f ([CoopIdle]::Seconds() / 60), ($Scenarios -join ' ')
$env:COOP_STOP_ON_INPUT = '1' # and stops if somebody comes back
& python -I (Join-Path $PSScriptRoot 'gametest.py') --game $Game @Scenarios
exit $LASTEXITCODE
