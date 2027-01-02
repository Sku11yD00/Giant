# Blockouts in Blender

A blockout made in the editor goes to Blender at its true size, the pieces are
modelled there, and they come back to the same spots. The add-on
`tools/blender/giant_blockout` does the Blender half. In the Windows download it
is `giant_blockout.zip`; from the repository, zip the folder's contents.

## Once: install it

Blender 4.2 or newer: Edit > Preferences > Get Extensions, the arrow at the top
right > Install from Disk, pick `giant_blockout.zip`. Its buttons are in the 3D
view: press N, open the **Giant** tab.

## Every time

1. In Giant: File > Blockout for Blender > **Export the blockout to Blender**
   (`export_blockout`; `exports/blockout.glb`).
2. In Blender: **Import Blockout**, pick that file. Every block is an object of
   its own with its name, in metres. Its faces are whole quads, so loop cuts run
   round them, and each has the colour you gave it in Giant, in Solid view too.
3. Model. Any of these:
   - change a block itself;
   - select blocks and press **Make Pieces from Blocks**: you model on copies, the
     blocks are hidden and stay as they were;
   - add meshes of your own. To tell Giant which blocks one stands for, select the
     blocks, then your piece last, and press **Set Blocks It Replaces**.
4. **Send Pieces to Giant**. What you made or changed goes, as it is shown; blocks
   you left alone do not. **Send Only the Selected** sends just those.
5. In Giant: **Bring back pieces made in Blender** (`import_blockout_pieces`), beside
   the export. Each stands where it stood in Blender and is solid in its new shape;
   the blocks it replaces are hidden, and nothing bumps into them.

Steps 3 to 5 can be done again and again: a piece sent before is updated where it
is, even if you renamed it. Import the blockout again after changing it in Giant:
blocks you have not worked on are updated, ones you have stay yours.

## Good to know

- **Colours.** A colour is a material (`Blockout_RRGGBB`), and is also baked into
  the colour attribute `Face Colour`. Give a face another of these materials and
  press **Refresh Grid and Colours** to bake it again.
- **The grid** is one metre a square. Where pulling a face stretched it, sending (or
  **Refresh Grid and Colours**) lays it again in metres. Your own materials keep the
  UVs you gave them.
- **Modifiers, scale and mirroring** are worked into what is sent; nothing in your
  file is applied. Curves and text go as meshes.
- **Linked copies** (Alt+D) and collection instances share one file, so Giant draws
  a hundred equal pillars as cheaply as it can. Ordinary copies (Shift+D) are each a
  file of their own.
- **Joining** (Ctrl+J) blocks or pieces is fine: the piece replaces all the blocks its
  faces came from. A copy of a block replaces none unless you say so.
- **Not sent**: hidden objects, helpers (not rendered, or drawn as wires, as boolean
  cutters are), breakables (they have their own export, `docs/breakable-files.md`),
  and Blender's starting cube, which importing hides.
- **Deleted pieces** go from Giant too, the next time pieces are brought back. Hidden
  ones stay there as they were.
- **Several .blend files** can work on one blockout: import it into each. Do not make
  the second with Save As: both would then count as the same work, and a piece only
  one of them has would go from Giant when the other sends.
- At most 32 materials on one piece, and 10,000 pieces at a time.

## The files

Sent pieces are in `blockout_pieces` beside the blockout: a `.glb` for each
different mesh (at zero, Y up, metres) and `giant_pieces.json`, written last:

```json
{"giant_pieces": 1, "units": "metres", "up": "y", "origin": [100, 0, -40],
 "pieces": [{"name": "Arch", "file": "Arch.glb", "position": [3, 0, 1.5],
             "rotation": [0, 0, 0, 1], "scale": [1, 1, 1], "replaces": [12, 15]}],
 "gone": ["OldWall.glb"]}
```

`origin` is the blockout's own, in the scene's metres; `position` is from there.
`replaces` is a number or a list, or is left out. `gone` names the files of pieces
sent before and deleted since. `giant_files.json` is the add-on's own: which .blend
each file there belongs to.

`tools/blender/test_giant_blockout.py` checks the add-on (`pip install bpy`, then run
it, with any `.glb` of `export_blockout` to try that one too).
