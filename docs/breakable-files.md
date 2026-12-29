# Pre-cut breakable files

A breakable building, wall, pillar or prop is cut in Blender (or Houdini,
or any tool that exports glTF with custom properties) and brought into
Giant as one `.glb` (or `.gltf`) per breakable thing. The step-by-step
Blender guide is the owner's "Pre-cut pieces in Blender" doc; this page is
the format the engine reads (`engine/geometry/include/giant/geometry/breakable.h`).

## The file

```
House                (an empty; extras: giant_breakable = 1, giant_material = "brick")
├── House_whole      (optional: the uncut mesh, drawn while it stands)
├── L1_left          (a first-level piece; extras: giant_material, giant_strength, giant_support)
├── L1_right         (extras: giant_anchor = 1)
│   ├── L1_right_col (optional: a simpler convex mesh for its collision)
│   ├── L2_right_a   (cut from L1_right)
│   └── L2_right_b
└── ...
```

- **Root**: any object whose extras (Blender: Custom Properties, exported
  with "Include > Custom Properties") have `giant_breakable` = 1. Only its
  children are read; the rest of the file is ignored. A file without such
  a root is an ordinary mesh file. The root's own place, turn and size are
  not kept (pieces are read relative to it): place and size the kit in Giant.
- **`<anything>_whole`**: the uncut look. Drawn while the placement stands;
  never solid. Optional (without it the first-level pieces are drawn
  standing).
- **`L1_` to `L4_`**: pieces, by level. An `L1_` piece is a child of the
  root; an `L2_` piece is a child of the `L1_` piece it was cut from, and so
  on. When a piece comes loose it comes apart into the pieces cut from it.
- **`<piece>_col`**: a convex mesh, child of its piece, used for collision
  instead of the piece's own points. Not drawn.
- **Cut faces** use a material whose name starts with `Inside` (for
  example `Inside_Concrete`), so the inside can look different. (A file
  the editor cuts itself needs none: it draws the inside by what the thing
  is made of.)

## Extras (Custom Properties)

| Property | Meaning | Default |
| --- | --- | --- |
| `giant_breakable` | 1 on the root | (required) |
| `giant_material` | concrete, brick, stone, wood, plaster, drywall, glass or metal: the piece's material `surface` in Giant (its weight, and its bullet, sound and dust behaviour) | its parent's, then the root's, else what its look says |
| `giant_strength` | the blow in N·s it takes to come loose | the kit's (1500), a glass piece 2% of it |
| `giant_support` | 1: it carries weight (a column, a beam, a load-bearing wall) | 0 |
| `giant_anchor` | 1: it stands as if on the ground whatever its height | 0 |

## Limits and problems

At most 2000 pieces a file, 64 children a piece, 2000 triangles a piece
and pieces at least 5 cm across; collision hulls keep at most 64 points.
`create_kit` with `from_file` lists every object that breaks a rule in its
result's `problems` (a name without a level, a level that does not follow
its parent's, an unknown material, too small, too many triangles, flat
with no depth, a name used twice in the file or with `| / \ #` in it) and
keeps what it can. A piece left out takes the pieces cut from it with it.

## The Blender add-on

`tools/blender/giant_breakable` does all of the above with two buttons. In
the Windows download it is `giant_breakable.zip`; from the repository, zip
the folder.

1. Blender 4.2 or newer: Edit > Preferences > Get Extensions, the arrow at
   the top right > Install from Disk, pick the zip.
2. Select a closed mesh. In the 3D view press N, open the **Giant** tab and
   press **Make Breakable**. It guesses what the mesh is made of from its
   materials (the panel says what), cuts it as that breaks (long splinters
   for wood, courses for brick, shards for glass), cuts each piece again a level
   down where that suits it, and names and tags everything. The panel at the
   bottom left (F9) changes it: **Made of**; **Pieces** (0: by its material);
   **Pieces under each** (-1: by its material, 0: no second level); **Seed**
   (another way to break); **Keep the uncut look**.
3. Press **Export Breakable .glb** (what was just made is selected; later, select
   any piece of it first), and give the file to `create_kit`.

It is cut as it looks and as big as it is: modifiers, scale and constraints are
counted in. Hollow buildings and ones of several closed parts are fine. The original
is hidden, not changed. An open or flat mesh is not cut, and it says what to do about
it. It makes no more pieces than Giant takes (2000 a file), and none that would be
smaller than about 5 cm, and says so when that is fewer than asked for. `tools/blender/test_giant_breakable.py` checks the
add-on (`pip install bpy`, then run it).

## In the engine

`create_kit {"name": ..., "from_file": "house.glb"}` makes a breakable kit
(`breakable: false` says otherwise) whose pieces are mesh pieces
`"house.glb|L1_left"` and so on; the result has `pieces`, `whole`,
`levels` (pieces per level 1 to 4) and `problems`. See
`docs/architecture.md`, "Pre-cut breakable files".

A file that is not pre-cut need not be: `create_kit` with `from_file` and
`breakable: true` cuts any still mesh file by what its material's name (or
its images', or its look) says it is made of: brick in courses, wood
splintering along its length, glass in shards from the middle, plaster
and drywall to crumbs, metal in a few pieces, the rest in chunks, each
piece cut again a level below. A file of over 300,000 triangles is not cut.
Concrete, stone, brick, plaster and drywall break with ragged edges by
themselves; a hand-cut file keeps its own.
Exported anew, it is cut again by itself when the scene loads. `surface`
says what it is made of when the guess is wrong; `cut: false` keeps it whole; `break_style`,
What is larger than a wall is cut into more (a house of 8 m into some 120 pieces, a
block of flats into 200, each in turn into its own). `cut_pieces`, `cut_under` and `cut_seed` choose otherwise.
It is cut in four ways (two when it is of hundreds of pieces) and each copy you place breaks by one of
them, so a row of the same wall does not break alike; `cut_ways` 1 to 8 says otherwise. Pre-cut by hand
only what must break a particular way (a hero wall, a door frame).
