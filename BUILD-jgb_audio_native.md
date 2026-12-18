# Building `jgb_audio_native.dll`

The library is built from one C++ file with the Microsoft C++ compiler. Visual Studio 2022 Build Tools were used.

```
:: In an "x64 Native Tools Command Prompt for VS 2022", or after calling
:: "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
cl /nologo /O2 /MT /LD /EHsc /W3 /utf-8 jgb_audio_native.cpp winmm.lib
```

The result is `jgb_audio_native.dll`, next to the source.

## What the library is

- A 16-voice, 48 kHz stereo WAV mixer that runs inside the game process. It is loaded by the mod's Lua with `package.loadlib` and exports one function, `jgb_audio_start`.
- It imports only `KERNEL32.dll` and `WINMM.dll`; the C runtime is linked statically, so nothing else has to be installed.
- It reads a queue file that the mod creates in the `%TEMP%` folder and writes sound cues into, and plays WAV files from the mod's `audio` folder with waveOut. It writes nothing but a small ready file next to that queue. The source contains no network, registry or process-launch code.
- It runs as threads inside the game process and stops when the game ends.

Built this way on 2026-12-18, the library has the same size (196,096 bytes), the same export, the same imports and the same section layout as the one in the V1.2 archives.

## The PowerShell scripts

`jgb_audio_engine.ps1` and `seethrough_audio.ps1` are the fallback sound engine: the mod's Lua starts one of them through PowerShell when the library is missing. They are shipped as they are, and the copies in this repository are identical to the ones in the archives.
