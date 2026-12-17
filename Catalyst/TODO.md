# Catalyst Engine — Missing Systems

Grouped by how much each gap blocks shipping an actual game. See the engine review this list came from for file references.

## Critical — stubbed or absent, blocks most games

- [ ] **Audio** — API surface exists (`CatalystAPI.h`) but every call (`playOneShot2D/3D`, `stopAudio`, volume/pitch) is a `DebugLog` stub in `DXRenderer.cpp`. No mixer, no decoding (wav/ogg), no spatialization.
- [ ] **Skeletal animation** — `SetAnimationState`/`TriggerAnimation` just write a string onto `GameObject`. No skeleton, bone weights, or skinning; the FBX importer only parses static meshes.
- [ ] **Gamepad/controller input** — `InputManager` is keyboard + mouse only, no XInput.
- [ ] **Editor undo/redo** — no undo system anywhere; every edit is permanent.

## Important — present but too primitive to scale

- [ ] **Physics** — hand-rolled sphere/box impulse solver in `PhysicsSystem.cpp`, O(n²) broadphase, no capsule/mesh/convex colliders, no joints/constraints, no sleeping bodies/islands.
- [x] **Asset referencing** — files under `Assets/` now get a GUID in a `.catalystmeta` sidecar (`Scene/AssetDatabase`). Scenes (mesh, material, blueprint, texture overrides) and materials (texture links) save GUIDs and resolve them first on load. Tests: `Tests/RunAssetDatabaseTests.ps1`.
  - [ ] Still path-only: mesh paths inside blueprint components (`BlueprintRuntimeComponent::assetPath`) and UI XML/blueprint widget asset paths.

## Not present at all

- [ ] Particle / VFX system
- [ ] Terrain system and large-world streaming / foliage scattering
- [ ] Navigation / pathfinding (navmesh, A*) for AI-driven characters
- [ ] Profiling tools — no GPU timestamp queries, no CPU frame profiler/overlay
- [ ] Networking
- [ ] General automated test coverage — `Tests/` currently only covers lighting shader math

## Structural / in progress

- [ ] Finish the CMake migration — `CMakeLists.txt` currently mirrors only the editor target; `CatalystPlayer`, `Catalyst.Native`, and the C# Launcher are still MSBuild-only.
