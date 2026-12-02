---
version: 1
slug: "launcher"
primary_target: "launcher"
related_targets: []
---

# LCSLauncher

Scope: the native launcher (`launcher/`), every screen: Home (Jogo), Mods, Controles, Configurações, Sobre, setup steps, task/terminal, sheets and dialogs. Visitor mode: Operate.

Audience and job: release players with their own Android + iPad copies; first run points at the game files and compiles the port, later runs play, change settings and manage mods.

Constraints: no game art, sound or logo in git; Liberty City Stories material is read from the player's files at runtime, with an own-made fallback before setup. Fonts vendored (OFL) in `third_party/fonts`. PT-BR and English.

## Direction contract

THESIS: the launcher is the game's own front door, the same identity as the in-game GTA VI style menu in Liberty City Stories' colours; it refuses the borrowed Vice City sunset, pink and art deco it still wears.

OWN-WORLD: crimson dusk ground (#1B0B10 to #3C1520 to #7E2A34), skyline #13070A, panels #150B10, crimson #E5251E for the one action and the selection, white selection fill fading to translucent, dim #EDDADD, muted #BE9CA3; Oswald SemiBold upper-case for headings, tabs and buttons, Inter for text; slanted tab chips; crimson header rule.

STORY: the player sees Liberty City Stories, knows JOGAR is the thing to do, and finds setup, build, settings, mods and controls exactly where the Vice City Stories launcher keeps them; every action answers with the game's own menu sound.

FIRST VIEWPORT: library rail on the left (W.mkv mark, the LCS entry with its icon), tabs across the top, Home: Liberty City at dusk behind everything (Staunton's towers, the Callahan Bridge, the harbour), the LCS logo top left over JOGAR, Toni standing at the right, the six action buttons stacked on the right, the status line at the bottom.

FORM: pinned structure, the Vice City Stories launcher's organisation kept whole. seed: none (pinned) "Eu quero que seja organizado da mesma forma que o do VCS". Signature move: the dusk skyline of Liberty City, alive (windows, the bridge's lights, ferries), drawn by the launcher itself.

FINISH: unreviewed and undocumented is unfinished; this build ends with the finish review, the verdict, DESIGN.md, and every shipping raster carrying its provenance
