# Jurassic Park: Trespasser Recompiled v0.1.7 - Native 64-bit and Graphics Update

**v0.1.7 - Native 64-bit and Graphics Update.** Trespasser now runs as a native 64-bit program on Windows, draws much more of the world on the graphics card, keeps the ground stable as you move, and brings more Trespasser CE and custom level support.

**No game files are included.** You need your own legally obtained copy of *Jurassic Park: Trespasser*.

This is an update to [v0.1.6](https://github.com/saulob/jurassic-park-trespasser-recomp/blob/main/docs/RELEASE_NOTES_v0.1.6.md).

## Native Windows x64

- **A native 64-bit program** for all four supported game versions, with Direct3D 11, Vulkan and the software renderer.
- **Automatic upgrade from v0.1.6.** The launcher offers the update and keeps your installed game, saves, settings, custom levels and logs.
- **Requirements:** 64-bit Windows 10 version 1903 or later, or Windows 11.

## Graphics and Rendering

- **Objects drawn by the graphics card.** Trees, buildings, vehicles, crates, doors and other objects are drawn on the GPU with Direct3D 11 and Vulkan, using the game's own textures and lighting.
- **Stable, full-detail terrain.** The ground no longer changes shape or texture as you walk (Direct3D 11 and Vulkan).
- **Less terrain pop-in and flicker**, and objects and dinosaurs no longer show through hills.
- **World Detail Standard** keeps distant objects 3D for longer.
- **No more seeing through walls** right in front of the camera, and software-drawn objects no longer show through trees or hills.
- **Cleaner foliage**, without blue or cyan fringes or stray lines around palm leaves.
- **No more dark stripes or grid lines** on the ground.

## Performance

- **Much less processor work per frame**, especially in busy scenes, thanks to GPU drawing and faster replacements for the game's most demanding routines.
- **Faster Vulkan rendering.**
- **Quicker Alt+Tab:** the screen and textures are kept when you switch away and back.
- Performance optimizations are always on, with nothing to configure.

## Trespasser CE and Custom Levels

- **Fixed loading crashes** in custom levels.
- **Level menus and loading screens** use each package's own artwork, layout and text, and buttons respond where they are drawn.
- **Better objective navigation** on custom maps, including arrows for objectives beyond the minimap's range.
- **Dinosaurs can jump and die** as Trespasser CE level authors set them up.
- **More Trespasser CE AI activities** and **wood and sap impact particles** for levels that enable them.
- **A missing script no longer disables all of a level's scripts.**

## Gameplay and Controls

- **Launcher cheats.** Choose what each session starts with: Movement Speed, Jump Height, Invulnerability, Infinite Ammo, Freeze Dinosaurs, Super Health, Noclip, Stealth Mode and Fly / Free Camera. All are off by default.
- **Cheat console and level selection** shortcuts respond more reliably.
- **More accurate menu clicks** and smoother right-stick camera and cursor movement.
- **Window sizes** of 720, 900, 1080, 1440 and 2160 lines for your chosen aspect ratio.

## Stability and Compatibility

- **Fixed a rendering crash** reported at high resolutions ([#9](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/9), [#10](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/10)).
- **Fixed mouse buttons not moving the hand on Linux** ([#11](https://github.com/saulob/jurassic-park-trespasser-recomp/issues/11)), and very short clicks are no longer lost.
- **Fixed a possible crash when closing a Vulkan session** on Windows.

## Windows and Linux parity

- **Linux shares the native 64-bit foundation** of the Windows version and supports the same four game versions.
- **GPU-drawn objects and stable terrain** are also available on Linux through Vulkan.
- **Custom level, cheat and control improvements** apply to both platforms.
- The Linux AppImage, including Steam Deck use, remains **experimental**. It requires glibc 2.31 or newer.

## VirusTotal

- [Windows ZIP](https://www.virustotal.com/gui/file/00e670a9cb6c5d2ba4a44f43b892711891844af7d417d5a77a92bc322afb154f)
- [Linux AppImage](https://www.virustotal.com/gui/file/2934a0eedfa49009c06fc33e48413cd637da7420fb24e2fba3abed3550cc1e0f)
