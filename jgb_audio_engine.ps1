param(
    [Parameter(Mandatory = $true)][string]$AudioDir,
    [Parameter(Mandatory = $true)][string]$QueuePath,
    [string]$SeeThroughPath = '',
    [int]$GamePid = 0,
    [switch]$SelfTest
)

$ErrorActionPreference = 'Stop'

$game = $null
if (-not $SelfTest) {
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
}

$csharp = @'
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;

public sealed class JgbPolyMixer : IDisposable
{
    private const int SampleRate = 48000;
    private const int Channels = 2;
    private const int BitsPerSample = 16;
    private const int BufferFrames = 384; // 8.0ms per buffer
    private const int BufferSamples = BufferFrames * Channels;
    private const int BufferBytes = BufferSamples * 2;
    private const int NumBuffers = 4;
    private const int MaxVoices = 16;
    private const int ReleaseSamples = 1536; // 16 ms at 48 kHz, stereo
    private const uint CALLBACK_EVENT = 0x00050000;
    private const uint WHDR_DONE = 0x00000001;
    private const uint WHDR_PREPARED = 0x00000002;
    private const int WAVE_MAPPER = -1;

    [StructLayout(LayoutKind.Sequential)]
    private struct WAVEFORMATEX
    {
        public ushort wFormatTag;
        public ushort nChannels;
        public uint nSamplesPerSec;
        public uint nAvgBytesPerSec;
        public ushort nBlockAlign;
        public ushort wBitsPerSample;
        public ushort cbSize;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct WAVEHDR
    {
        public IntPtr lpData;
        public uint dwBufferLength;
        public uint dwBytesRecorded;
        public IntPtr dwUser;
        public uint dwFlags;
        public uint dwLoops;
        public IntPtr lpNext;
        public IntPtr reserved;
    }

    [DllImport("winmm.dll")]
    private static extern int waveOutOpen(out IntPtr hWaveOut, int uDeviceID, ref WAVEFORMATEX lpFormat, IntPtr dwCallback, IntPtr dwInstance, uint fdwOpen);
    [DllImport("winmm.dll")]
    private static extern int waveOutPrepareHeader(IntPtr hWaveOut, IntPtr lpWaveOutHdr, int uSize);
    [DllImport("winmm.dll")]
    private static extern int waveOutUnprepareHeader(IntPtr hWaveOut, IntPtr lpWaveOutHdr, int uSize);
    [DllImport("winmm.dll")]
    private static extern int waveOutWrite(IntPtr hWaveOut, IntPtr lpWaveOutHdr, int uSize);
    [DllImport("winmm.dll")]
    private static extern int waveOutReset(IntPtr hWaveOut);
    [DllImport("winmm.dll")]
    private static extern int waveOutClose(IntPtr hWaveOut);

    private struct Voice
    {
        public bool Active;
        public string Cue;
        public short[] Samples;
        public int Pos;
        public int Release;
        public float Gain;
        public long Seq;
    }

    private readonly Dictionary<string, short[]> _bank = new Dictionary<string, short[]>(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, int> _variantCounter = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
    private readonly Voice[] _voices = new Voice[MaxVoices];
    private readonly object _lock = new object();
    private long _seqCounter = 0;
    private volatile bool _paused = false;
    private volatile float _masterVolume = 1.0f;
    private volatile bool _stop = false;
    private volatile bool _deviceOpen = false;
    private IntPtr _hWaveOut = IntPtr.Zero;
    private AutoResetEvent _event;
    private byte[][] _pcmBuffers;
    private GCHandle[] _pcmPins;
    private IntPtr[] _hdrPtrs;
    private Thread _thread;

    public int LoadedCount { get { return _bank.Count; } }
    public bool DeviceOpen { get { return _deviceOpen; } }

    public int LoadDirectory(string audioDir, string seeThroughPath)
    {
        if (!string.IsNullOrEmpty(audioDir) && Directory.Exists(audioDir))
        {
            foreach (string file in Directory.GetFiles(audioDir, "*.wav"))
            {
                string cue = Path.GetFileNameWithoutExtension(file);
                TryLoadWav(cue, file);
            }
        }
        if (!string.IsNullOrEmpty(seeThroughPath) && File.Exists(seeThroughPath))
        {
            TryLoadWav("seethrough", seeThroughPath);
        }
        return _bank.Count;
    }

    private bool TryLoadWav(string cue, string path)
    {
        try
        {
            byte[] raw = File.ReadAllBytes(path);
            if (raw.Length < 44) return false;
            if (raw[0] != 'R' || raw[1] != 'I' || raw[2] != 'F' || raw[3] != 'F') return false;
            ushort fmtTag = BitConverter.ToUInt16(raw, 20);
            ushort ch = BitConverter.ToUInt16(raw, 22);
            int sr = BitConverter.ToInt32(raw, 24);
            ushort bps = BitConverter.ToUInt16(raw, 34);
            if (fmtTag != 1 || bps != 16 || sr != SampleRate || (ch != 1 && ch != 2)) return false;

            int pos = 12;
            int dataOff = -1;
            int dataSize = 0;
            while (pos + 8 <= raw.Length)
            {
                int sz = BitConverter.ToInt32(raw, pos + 4);
                if (raw[pos] == 'd' && raw[pos + 1] == 'a' && raw[pos + 2] == 't' && raw[pos + 3] == 'a')
                {
                    dataOff = pos + 8;
                    dataSize = Math.Min(sz, raw.Length - dataOff);
                    break;
                }
                pos += 8 + sz + (sz & 1);
            }
            if (dataOff < 0 || dataSize < 4) return false;

            int srcSamples = dataSize / 2;
            short[] stereo;
            if (ch == 2)
            {
                stereo = new short[srcSamples];
                Buffer.BlockCopy(raw, dataOff, stereo, 0, srcSamples * 2);
            }
            else
            {
                stereo = new short[srcSamples * 2];
                for (int i = 0; i < srcSamples; i++)
                {
                    short s = BitConverter.ToInt16(raw, dataOff + i * 2);
                    stereo[2 * i] = s;
                    stereo[2 * i + 1] = s;
                }
            }
            _bank[cue] = stereo;
            return true;
        }
        catch
        {
            return false;
        }
    }

    public bool Start()
    {
        WAVEFORMATEX fmt = new WAVEFORMATEX
        {
            wFormatTag = 1,
            nChannels = Channels,
            nSamplesPerSec = SampleRate,
            wBitsPerSample = BitsPerSample,
            nBlockAlign = (ushort)(Channels * (BitsPerSample / 8)),
            nAvgBytesPerSec = (uint)(SampleRate * Channels * (BitsPerSample / 8)),
            cbSize = 0
        };
        _event = new AutoResetEvent(false);
        IntPtr evHandle = _event.SafeWaitHandle.DangerousGetHandle();
        int rc = waveOutOpen(out _hWaveOut, WAVE_MAPPER, ref fmt, evHandle, IntPtr.Zero, CALLBACK_EVENT);
        if (rc != 0 || _hWaveOut == IntPtr.Zero)
        {
            _deviceOpen = false;
            return false;
        }
        _deviceOpen = true;
        int hdrSize = Marshal.SizeOf(typeof(WAVEHDR));
        _pcmBuffers = new byte[NumBuffers][];
        _pcmPins = new GCHandle[NumBuffers];
        _hdrPtrs = new IntPtr[NumBuffers];
        for (int i = 0; i < NumBuffers; i++)
        {
            _pcmBuffers[i] = new byte[BufferBytes];
            _pcmPins[i] = GCHandle.Alloc(_pcmBuffers[i], GCHandleType.Pinned);
            WAVEHDR hdr = new WAVEHDR
            {
                lpData = _pcmPins[i].AddrOfPinnedObject(),
                dwBufferLength = BufferBytes,
                dwFlags = 0,
                dwLoops = 0
            };
            IntPtr ptr = Marshal.AllocHGlobal(hdrSize);
            Marshal.StructureToPtr(hdr, ptr, false);
            _hdrPtrs[i] = ptr;
            waveOutPrepareHeader(_hWaveOut, ptr, hdrSize);
            waveOutWrite(_hWaveOut, ptr, hdrSize);
        }
        _thread = new Thread(MixLoop);
        _thread.IsBackground = true;
        _thread.Priority = ThreadPriority.AboveNormal;
        _thread.Start();
        return true;
    }

    public void Play(string cue, float gain)
    {
        if (string.IsNullOrEmpty(cue)) return;
        if (gain <= 0f) return;
        if (gain > 1.8f) gain = 1.8f;

        short[] samples;
        string actualKey = cue;
        lock (_lock)
        {
            int next;
            _variantCounter.TryGetValue(cue, out next);
            if (next > 1 && _bank.ContainsKey(cue + "_v" + next))
                actualKey = cue + "_v" + next;
            else
                next = 1;
            _variantCounter[cue] = next + 1;
            if (!_bank.TryGetValue(actualKey, out samples))
            {
                if (!_bank.TryGetValue(cue, out samples)) return;
            }

            // Dedup identical cue triggered within 25ms (2400 stereo samples)
            int slot = -1;
            int oldestSlot = 0;
            long oldestSeq = long.MaxValue;
            for (int i = 0; i < MaxVoices; i++)
            {
                if (_voices[i].Active)
                {
                    if (_voices[i].Release == 0 && _voices[i].Cue == cue && _voices[i].Pos < 2400 && !cue.StartsWith("hit_", StringComparison.Ordinal))
                    {
                        return;
                    }
                    if (_voices[i].Seq < oldestSeq)
                    {
                        oldestSeq = _voices[i].Seq;
                        oldestSlot = i;
                    }
                }
                else if (slot < 0)
                {
                    slot = i;
                }
            }
            if (slot < 0) slot = oldestSlot;
            _voices[slot] = new Voice
            {
                Active = true,
                Cue = cue,
                Samples = samples,
                Pos = 0,
                Gain = gain,
                Release = 0,
                Seq = ++_seqCounter
            };
        }
    }

    public void StopCue(string cue)
    {
        if (string.IsNullOrEmpty(cue)) return;
        lock (_lock)
        {
            for (int i = 0; i < MaxVoices; i++)
            {
                if (_voices[i].Active && string.Equals(_voices[i].Cue, cue, StringComparison.OrdinalIgnoreCase))
                {
                    if (_voices[i].Release == 0) _voices[i].Release = ReleaseSamples;
                }
            }
        }
    }

    public void SetPaused(bool paused)
    {
        _paused = paused;
    }

    public void SetVolume(float volume)
    {
        if (float.IsNaN(volume) || float.IsInfinity(volume)) return;
        if (volume < 0f) volume = 0f;
        if (volume > 1.5f) volume = 1.5f;
        _masterVolume = volume;
    }

    private void MixLoop()
    {
        float[] mix = new float[BufferSamples];
        int hdrSize = Marshal.SizeOf(typeof(WAVEHDR));
        while (!_stop)
        {
            _event.WaitOne(20);
            if (_stop) break;
            for (int b = 0; b < NumBuffers; b++)
            {
                IntPtr ptr = _hdrPtrs[b];
                WAVEHDR hdr = (WAVEHDR)Marshal.PtrToStructure(ptr, typeof(WAVEHDR));
                if ((hdr.dwFlags & WHDR_DONE) == 0) continue;

                byte[] dst = _pcmBuffers[b];
                bool any = false;
                if (!_paused)
                {
                    Array.Clear(mix, 0, BufferSamples);
                    lock (_lock)
                    {
                        for (int v = 0; v < MaxVoices; v++)
                        {
                            if (!_voices[v].Active) continue;
                            short[] src = _voices[v].Samples;
                            int pos = _voices[v].Pos;
                            int rem = src.Length - pos;
                            if (rem <= 0)
                            {
                                _voices[v].Active = false;
                                _voices[v].Samples = null;
                                continue;
                            }
                            int take = rem < BufferSamples ? rem : BufferSamples;
                            float g = _voices[v].Gain * _masterVolume;
                            int release = _voices[v].Release;
                            if (release > 0)
                            {
                                take = Math.Min(take, release);
                                for (int i = 0; i < take; i++)
                                    mix[i] += src[pos + i] * g * (release - (i & ~1)) / ReleaseSamples;
                                _voices[v].Release -= take;
                            }
                            else
                            {
                                for (int i = 0; i < take; i++) mix[i] += src[pos + i] * g;
                            }
                            any = true;
                            pos += take;
                            if (pos >= src.Length || (release > 0 && _voices[v].Release == 0))
                            {
                                _voices[v].Active = false;
                                _voices[v].Samples = null;
                            }
                            else
                            {
                                _voices[v].Pos = pos;
                            }
                        }
                    }
                }

                if (!any)
                {
                    Array.Clear(dst, 0, BufferBytes);
                }
                else
                {
                    for (int i = 0; i < BufferSamples; i++)
                    {
                        float x = mix[i];
                        if (x > 26000f)
                        {
                            x = 26000f + 6000f * (float)Math.Tanh((x - 26000f) / 12000f);
                        }
                        else if (x < -26000f)
                        {
                            x = -26000f + 6000f * (float)Math.Tanh((x + 26000f) / 12000f);
                        }
                        int iv = (int)x;
                        if (iv > 32767) iv = 32767;
                        else if (iv < -32768) iv = -32768;
                        dst[2 * i] = (byte)(iv & 0xFF);
                        dst[2 * i + 1] = (byte)((iv >> 8) & 0xFF);
                    }
                }
                waveOutWrite(_hWaveOut, ptr, hdrSize);
            }
        }
    }

    public void Dispose()
    {
        _stop = true;
        if (_event != null) { try { _event.Set(); } catch {} }
        if (_thread != null && _thread.IsAlive) { try { _thread.Join(500); } catch {} }
        if (_hWaveOut != IntPtr.Zero)
        {
            int hdrSize = Marshal.SizeOf(typeof(WAVEHDR));
            try { waveOutReset(_hWaveOut); } catch {}
            if (_hdrPtrs != null)
            {
                for (int i = 0; i < _hdrPtrs.Length; i++)
                {
                    if (_hdrPtrs[i] != IntPtr.Zero)
                    {
                        try { waveOutUnprepareHeader(_hWaveOut, _hdrPtrs[i], hdrSize); } catch {}
                        Marshal.FreeHGlobal(_hdrPtrs[i]);
                        _hdrPtrs[i] = IntPtr.Zero;
                    }
                }
            }
            try { waveOutClose(_hWaveOut); } catch {}
            _hWaveOut = IntPtr.Zero;
        }
        if (_pcmPins != null)
        {
            for (int i = 0; i < _pcmPins.Length; i++)
            {
                if (_pcmPins[i].IsAllocated) _pcmPins[i].Free();
            }
        }
        if (_event != null) { try { _event.Dispose(); } catch {} _event = null; }
        _deviceOpen = false;
    }
}
'@

$mixer = $null
try {
    if (-not $SelfTest -and (!$game -or ![IO.File]::Exists($QueuePath))) { return }
    Add-Type -TypeDefinition $csharp -Language CSharp
    $mixer = New-Object JgbPolyMixer
    $loaded = $mixer.LoadDirectory($AudioDir, $SeeThroughPath)
    if ($loaded -le 0) { return }
    $opened = $mixer.Start()
    if ($SelfTest) {
        Write-Output ("JGB_AUDIO_SELFTEST loaded=" + $loaded + " deviceOpen=" + $opened)
        if ($opened) {
            $mixer.Play('staff_draw', 0.35)
            [Threading.Thread]::Sleep(60)
            $mixer.Play('hit_light', 0.25)
            [Threading.Thread]::Sleep(180)
        }
        return
    }
    if (-not $opened) { return }

    [long]$offset = 0
    $partial = ''
    $checkCounter = 0
    $inv = [Globalization.CultureInfo]::InvariantCulture

    while ($true) {
        $checkCounter++
        if ($checkCounter -ge 40) {
            $checkCounter = 0
            if ($game.HasExited) { break }
        }
        try {
            $fs = [IO.File]::Open($QueuePath, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
            try {
                if ($fs.Length -lt $offset) { $offset = 0; $partial = '' }
                if ($fs.Length -gt $offset) {
                    $fs.Seek($offset, [IO.SeekOrigin]::Begin) | Out-Null
                    $bytes = New-Object byte[] ($fs.Length - $offset)
                    $read = $fs.Read($bytes, 0, $bytes.Length)
                    $offset += $read
                    $chunk = $partial + [Text.Encoding]::ASCII.GetString($bytes, 0, $read)
                    $lines = $chunk -split "`n"
                    if ($chunk.EndsWith("`n")) {
                        $partial = ''
                    } else {
                        $partial = $lines[$lines.Length - 1]
                        $lines = if ($lines.Length -gt 1) { $lines[0..($lines.Length - 2)] } else { @() }
                    }
                    foreach ($rawLine in $lines) {
                        $line = $rawLine.Trim()
                        if ($line.Length -eq 0) { continue }
                        if ($line -eq 'EXIT') { return }
                        if ($line -match '^\d+$') {
                            $mixer.Play('seethrough', 1.0)
                            continue
                        }
                        $parts = $line -split ' '
                        $cmd = $parts[0]
                        if ($cmd -eq 'P' -and $parts.Length -ge 2) {
                            [float]$gain = 1.0
                            if ($parts.Length -ge 3) {
                                [void][Single]::TryParse($parts[2], [Globalization.NumberStyles]::Float, $inv, [ref]$gain)
                            }
                            $mixer.Play($parts[1], $gain)
                        } elseif ($cmd -eq 'S' -and $parts.Length -ge 2) {
                            $mixer.StopCue($parts[1])
                        } elseif ($cmd -eq 'M' -and $parts.Length -ge 2) {
                            $mixer.SetPaused($parts[1] -eq '1')
                        } elseif ($cmd -eq 'V' -and $parts.Length -ge 2) {
                            [float]$vol = 1.0
                            if ([Single]::TryParse($parts[1], [Globalization.NumberStyles]::Float, $inv, [ref]$vol)) {
                                $mixer.SetVolume($vol)
                            }
                        }
                    }
                }
            } finally {
                $fs.Dispose()
            }
        } catch [IO.IOException] {}
        [Threading.Thread]::Sleep(4)
    }
} finally {
    if ($mixer) { $mixer.Dispose() }
    if (-not $SelfTest -and $QueuePath) {
        Remove-Item -LiteralPath $QueuePath -ErrorAction SilentlyContinue
    }
}
