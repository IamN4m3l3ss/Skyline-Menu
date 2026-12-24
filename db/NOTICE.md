# Native database sources

The scripts that make these lists are not part of this repository.

`natives.json` is made from:

- **VISE** (https://github.com/letilav0/VISE), via the VantaGTA6/natives catalog
  (https://github.com/VantaGTA6/natives): native names, 64-bit hashes, handler RVAs and compact signatures.
  MIT License, Copyright (c) 2026 letilav0; catalog MIT License, Copyright (c) 2026 VantaGTA6.
- **openRAGE-org/gta6-natives** (https://github.com/openRAGE-org/gta6-natives): argument/return slot counts as the
  game's scripts use them. Data released under CC0 1.0.

Skyline checks the running game against the build identity in the file before using any address from it.

`vehicles.json` is made from VISE's
`asset list` (model names from the game's vehicles.tsv, display names, categories),
MIT License, Copyright (c) 2026 letilav0. Model hashes are recomputed and must match.

`weapons.json` is made from VISE's `kWeaponCatalog`
(plugins/vise-menu/src/trainer.cpp: weapon keys, display names, categories, default ammo), MIT License,
Copyright (c) 2026 letilav0.

`vehicle-parts.txt` (the names of vehicle parts and of the slots they go in) is made from **Kerosene**'s
data/vehicle_parts.txt, MIT License, Copyright (c) ACDevkit and the Kerosene contributors. Names it has only a
number for, or none, are worked out from the game's own data. How parts are fitted and
taken off follows Kerosene too.
