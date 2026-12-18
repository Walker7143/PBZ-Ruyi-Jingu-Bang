param(
    [Parameter(Mandatory = $true)][string]$AudioPath,
    [Parameter(Mandatory = $true)][string]$SignalPath,
    [int]$GamePid = 0
)

$ErrorActionPreference = 'Stop'
$source = 'PBZ.JGBSeeThrough.Cue'
$game = $null
if ($GamePid -gt 0) {
    $game = Get-Process -Id $GamePid -ErrorAction SilentlyContinue
}
if (!$game) {
    $gamePath = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..\..\PBZ.exe'))
    $game = Get-Process -Name PBZ -ErrorAction SilentlyContinue |
        Where-Object { try { $_.Path -eq $gamePath } catch { $false } } | Select-Object -First 1
}
if (!$game) {
    $game = Get-Process -Name PBZ -ErrorAction SilentlyContinue | Select-Object -First 1
}
$watcher = $null
$opened = $false

function Invoke-JgbMci([string]$Command) {
    [JgbSeeThroughAudio]::Send($Command, [IntPtr]::Zero, 0, [IntPtr]::Zero)
}

try {
    if (!$game -or ![IO.File]::Exists($AudioPath) -or ![IO.File]::Exists($SignalPath)) { return }

    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class JgbSeeThroughAudio
{
    [DllImport("winmm.dll", EntryPoint = "mciSendStringW", CharSet = CharSet.Unicode, ExactSpelling = true)]
    public static extern uint Send(string command, IntPtr buffer, uint length, IntPtr callback);
}
'@

    $result = Invoke-JgbMci ('open "' + $AudioPath + '" type waveaudio alias pbzJgbSeeThrough')
    if ($result -ne 0) {
        $result = Invoke-JgbMci ('open "' + $AudioPath + '" alias pbzJgbSeeThrough')
    }
    if ($result -ne 0) { throw "Could not open See-Through audio (WinMM error $result)." }
    $opened = $true

    $watcher = New-Object IO.FileSystemWatcher ([IO.Path]::GetDirectoryName($SignalPath)), ([IO.Path]::GetFileName($SignalPath))
    $watcher.NotifyFilter = [IO.NotifyFilters]::LastWrite
    $null = Register-ObjectEvent -InputObject $watcher -EventName Changed -SourceIdentifier $source
    $watcher.EnableRaisingEvents = $true
    $lastCue = "0`n"

    while (!$game.HasExited) {
        $cue = $null
        try {
            $stream = [IO.File]::Open($SignalPath, 'Open', 'Read', 'ReadWrite')
            try {
                $reader = New-Object IO.StreamReader $stream
                $cue = $reader.ReadToEnd()
            } finally {
                $stream.Dispose()
            }
        } catch [IO.IOException] {}
        if ($cue -match '\AEXIT') { break }
        if ($cue -match '\A[0-9]+\r?\n\z' -and $cue -ne $lastCue) {
            $lastCue = $cue
            $null = Invoke-JgbMci 'play pbzJgbSeeThrough from 0'
        }

        $event = Wait-Event -SourceIdentifier $source -Timeout 1
        if ($event) { Remove-Event -EventIdentifier $event.EventIdentifier }
    }
} finally {
    if ($watcher) {
        Unregister-Event -SourceIdentifier $source -ErrorAction SilentlyContinue
        $watcher.Dispose()
    }
    if ($opened) { $null = Invoke-JgbMci 'close pbzJgbSeeThrough' }
    Remove-Item -LiteralPath $SignalPath -ErrorAction SilentlyContinue
}
