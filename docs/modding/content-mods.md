# File mods (RomFS)

A file mod replaces files of the game. The game reads all of its data (models, textures, levels, texts, sounds) from its **RomFS**, which the build unpacks to `build\romfs`. A mod puts files with **the same relative path** into its `romfs\` folder; at start the mod's file wins.

## Layout

```
mods\
  bowser-cap\
    mod.json
    romfs\
      ObjectData\
        MarioCapBowser.szs        replaces build\romfs\ObjectData\MarioCapBowser.szs
      LocalizedData\USen\MessageData\SystemMessage.szs
```

The top folders of the RomFS:

| Folder | Contents |
|---|---|
| `ObjectData` | Models and animations (Mario, costumes, enemies, objects), mostly `.szs` (SARC + Yaz0) |
| `StageData` | Levels: `<Stage>Map.szs` (placements), `<Stage>Design.szs`, `<Stage>Sound.szs` |
| `LayoutData` | 2D interface (menus, HUD) |
| `LocalizedData` | Texts and localised pictures per language (`USen`, `Ger`, …) |
| `SystemData` | Kingdom list, game data tables |
| `SoundData` | Music and effects (`.bfstm`, `.bars`) |
| `EffectData` | Particle effects |
| `ShaderData` | Shader archives |
| `MovieData` | Videos |
| `EventData` | Cutscenes and events |

## mod.json

```json
{
  "id": "bowser-cap",
  "name": "Bowser cap for Mario",
  "version": "1.2.0",
  "author": "Your name",
  "license": "MIT",
  "description": "Replaces Cappy with Bowser's hat.",
  "tags": ["Skins"],
  "image": "https://… (optional, preview picture in the launcher)",
  "page": "https://gamebanana.com/mods/… (optional)"
}
```

Only `name` matters for the list. Without `mod.json` the launcher uses the folder name.

## Priorities

When two mods change the same file, the mod **further down** under **Mods → Installed** wins. The ▲▼ buttons change the order.

Files are not merged: two mods that both change `StageData\CapWorldHomeStageMap.szs` do not work together; only one of them takes effect.

## Mods from GameBanana

**Mods → Browse** lists the Odyssey mods on GameBanana (game id 6376). **Install** downloads the ZIP, looks for its `romfs` folder (or the folders `ObjectData`, `StageData`, …) and makes the mod `mods\gb-<id>-<name>\`.

Not installed:

- **Switch code mods** (`exefs`, `subsdk*`, `.nso`): Starlight mods with an IPS patch for your game version are converted for the PC when they are installed, see [Switch code mods](switch-code-mods.md). exlaunch mods and mods that replace `main` are not supported yet.
- **Archives that are not ZIPs** (`.7z`, `.rar`): download them on the mod page, unpack them and put the `romfs` folder into a new folder under `mods\` yourself (button "Open mods folder").

## Versions

The recompilation runs game version **1.0.0**. Most file mods work with every version. Mods made explicitly for 1.3.0 may contain files that 1.0.0 expects differently, above all in `SystemData` and levels with new objects. When a level mod crashes, that is usually why.

## Making file mods

The Odyssey community's tools work unchanged, because the files are the same as on the Switch:

- **SARC/Yaz0**: e.g. `SARC-Tool`, `Switch Toolbox`
- **Levels**: `Spotlight` (SMO level editor)
- **Models/textures**: `Switch Toolbox` (BFRES)
- **Texts**: `MSBT` editors

Always work on copies from `build\romfs` and put only the files you changed into your mod.

## Troubleshooting

- **The mod does nothing**: Is it on under **Installed**? Is a mod with the same file further down? Does the path match exactly, including case (`ObjectData`, not `objectdata`)?
- **Crash when a level loads**: the file does not fit version 1.0.0. Switch the mod off and try again.
- The launcher builds `build\romfs_mods` again only when the mod files change. To force it, delete that folder.
