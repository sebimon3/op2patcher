# op2patcher
> [!CAUTION]
> This is entirely vibecoded. There will almost certainly be issues and inconsistencies, and the code might be bad or nonsensical. It works for my purposes and is mostly just made for fun and to add QoL to my own playthrough. If you notice any glaring issues, please let me know.


Launcher for the S.T.A.L.K.E.R mod ОП-2 (Объединённый пак 2, Cumulative Pack 2) that contains various patches, fixes and adjustments to core gameplay elements and behaviour.

# Installation
1. Ensure you are using Build 2.2 15.03.2023 of the game. Infiltrator DLC is supported as it does not alter the Engine.
2. Download latest release .zip
3. Put op2_launcher.exe, op2launcher.dll and patches.json into your games bin directory.
4. Start the launcher and launch the game through it. All of the features of the launcher do not modify your game files and can only be used by launching the game through the launcher.

# Usage

Simply enable the patches/features you would like to use and enjoy. The UI should hopefully explain most things.

Do note that while all features have been tested to work, they have not been tested to not break your game across all of the wonderfully ridiculous stuff in this mod. 

While none of the features modify your saved game in any way (You can revert to playing the game without the launcher at any time), enabling some features may randomly break the game or make parts of the game either easier or impossible.

To use the Wiki starting from 0.8.0, you will need to download the separate release asset containing the CEF runtime. Put the wiki folder next to op2_launcher.exe. This is about 300MB when unzipped and not required if you do not intend on using that feature.

# Build
Requires: msvc, cmake 4.2+

Run `.\scripts\build.ps1`

# Known issues

There is currently a glitch that happens at random which causes a random anomaly in the level to have enlarged, glitched and flickering textures when using Dynamic FOV. I cannot for the life of me figure out what is causing it.
