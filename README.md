# Rawa Rontok Ultimate - source experimental

Build: Windows x86, Visual Studio 2022, CMake, Git, internet for FetchContent.
Run `build.bat` or push to GitHub and run the build workflow. Copy the resulting ASI and `RawaRontok` folder into GTA SA 1.0 US with an ASI loader. Menu: Ctrl+K.

## Implemented in source
- Orange/red GUI, color controls, quality, speed, intensity, scale and duration.
- Bone-based character glow, small orbiting skeletons, alternating foot traces.
- Experimental weapon aura samples actual weapon atomic geometry vertices (not a category-length approximation). If the expected RW layout is unavailable it silently draws nothing.
- Original victim skin rendering with frozen pose and temporary rotation/translation while the ped is still allocated. Pool generation checks prevent using recycled victims.
- Smoother procedural radial glow and particle quality budget.

## Important limitations
- No Windows build or in-game test was possible here. Memory offsets and RW structures are specific to GTA SA 1.0 US and must be verified in game. The hook order with SA-MP is not validated.
- No independent cloned ped/clump. Once SA-MP deletes the victim, only procedural effect remains; the original skin cannot continue rendering.
- No HD PNG/TXD textures or bloom shader. Glow is higher-resolution procedural geometry, not a texture replacement.
- Fire footsteps use ankle positions and a small vertical offset, not ground collision raycasts.
- Existing death attribution is heuristic and may produce false positives in SA-MP.
- Use only where server rules allow cosmetic ASI mods.
