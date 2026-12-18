# Ruyi Jingu Bang (如意金箍棒) - Wukong Weapon and Moveset Overhaul

An unofficial, free fan mod for **Phantom Blade Zero** (Steam, tested on build 26936481). It rebuilds the main weapon `GuiTouBlade` (红妆鬼斩) as Black Myth: Wukong's Ruyi Jingu Bang: a full staff moveset, True See-Through (F) with the Skyfall Strike follow-up, Phoenix Thrust, a mobile charged smash, the Havoc in Heaven ultimate (Q), 234 Wukong sounds and crimson lightning VFX, with a bilingual in-game Settings toggle.

**Mod page (description, images, posts):** https://www.nexusmods.com/phantombladezero/mods/2054

## Downloads

The All-in-One archive is attached to the [Releases](../../releases) page. The other archives are on the Nexus page.

| Archive | What it is | Where |
| --- | --- | --- |
| `JinGuBang_PBZ_V1.2_AllInOne_With_UE4SS.zip` | Everything for a first install: the UE4SS runtime and the complete mod. | Here under Releases, and on Nexus. |
| `JinGuBang_PBZ_V1.2_MainMod.zip` | The mod only, for a game folder that already has a compatible UE4SS runtime. | Nexus. |
| `JinGuBang_PBZ_V1.2_MainMod_NoWukongAudio.zip` | The mod without the Wukong sound files and sound engine: the staff uses the game's own sounds. Needs a UE4SS runtime that is already installed. | Nexus. |

Check a download against `SHA256SUMS.txt`, which is attached to the release. Current version 1.2:

```
b92383b59415be7b633e47a47880cb826d62300928301e1dcbbd47ff1a734111  JinGuBang_PBZ_V1.2_AllInOne_With_UE4SS.zip
41683276adeeb64c3d570002a7f0e1637b301ae3835829586fdd28c492b1c076  JinGuBang_PBZ_V1.2_MainMod.zip
460e29743fa60b5e4d6fa009afe2a2b33f3d23d66d80cd3e101681d966d54a79  JinGuBang_PBZ_V1.2_MainMod_NoWukongAudio.zip
```

## Install (Steam)

1. Exit the game completely and back up your saves.
2. Open the PBZ root directory (Steam -> Manage -> Browse local files, usually `...\steamapps\common\PBZ`).
3. Extract the archive directly into the PBZ root directory (not into `Binaries\Win64`).
4. Launch the game from Steam and equip "Ruyi Jingu Bang" (the GuiTouBlade slot).

Upgrading from 1.1: extract the package over the game folder. Each archive carries the full readme of the mod (`README_CN_EN.txt`, English and Chinese).

## Uninstall

Exit the game and remove only:

```
ProjectPBZ\Content\Paks\~mods\z_JinGuBangHunIKFull_P.{pak,ucas,utoc}
ProjectPBZ\Content\Paks\~mods\z_JinGuBangHandOff_P.{pak,ucas,utoc}
ProjectPBZ\Content\Paks\~mods\z_JinGuBangWukongVFX_P.{pak,ucas,utoc}
platform\steam\ue4ss\Mods\JinGuBangPilotProbe\
```

## Source of the parts that are not plain text

The mod's logic is Lua scripts, shipped as source inside every archive. Three other things are in the archives:

- `jgb_audio_native.dll`, the in-process sound mixer. Its complete source is one file, [`jgb_audio_native.cpp`](jgb_audio_native.cpp); how it is built is in [`BUILD-jgb_audio_native.md`](BUILD-jgb_audio_native.md). It exports one function and imports only `KERNEL32.dll` and `WINMM.dll`.
- `jgb_audio_engine.ps1` and `seethrough_audio.ps1`, the fallback sound engine the mod starts when that library is missing. Identical copies are in this repository.
- The UE4SS runtime in the All-in-One archive (`dwmapi.dll`, `UE4SS.dll` and its settings) comes from RE-UE4SS, an open-source project under the MIT license: https://github.com/UE4SS-RE/RE-UE4SS

## Credits

- Ruyi Jingu Bang assets and combat inspiration belong to Game Science (Black Myth: Wukong).
- Phantom Blade Zero and its framework belong to S-GAME.
- The Lua code was written with AI assistance (OpenAI Codex) from the author's designs and playtesting.
- Unofficial, free, non-commercial fan mod. No paid redistribution. Provided as is; back up your saves.

## 中文说明

《影之刃零》的非官方免费同人 Mod：把主武器「红妆鬼斩」重制为《黑神话：悟空》的如意金箍棒，包含完整棍法、识破（F）与斩棍式追击、凤凰穿云刺、移动蓄力重劈、大闹天宫大招（Q）、234 条悟空音效与赤红闪电特效，并带中英双语的游戏内设置开关。

- 下载：本仓库的 Releases 页面，或 [N 网模组页面](https://www.nexusmods.com/phantombladezero/mods/2054)。
- 安装：完全退出游戏并备份存档，把压缩包直接解压合并到游戏根目录 `...\steamapps\common\PBZ`（不是 `Binaries\Win64`），进游戏后装备「如意金箍棒」。
- 不带悟空音效的版本：招式相同，武器使用游戏原版音效，需要已安装 UE4SS。
- 校验：下载后可用 Releases 附件 `SHA256SUMS.txt` 核对文件。
- 源码：模组逻辑是 Lua 脚本，压缩包内即为源码；音频组件 `jgb_audio_native.dll` 的完整源码 `jgb_audio_native.cpp` 与编译步骤 `BUILD-jgb_audio_native.md` 在本仓库根目录。
- 如意金箍棒素材与动作灵感源自游戏科学《黑神话：悟空》；《影之刃零》及其框架归 S-GAME 所有。非官方、免费、非商业同人 Mod，禁止付费转载。
