# Pictures built into the renderer

- `water_foam_sea.r8`, `water_foam_river.r8`: what the water's foam is drawn through
  (`RenderSettings::water_foam_pictures`, renderer.cpp's `foam_pictures`). 512 x 512 samples of one byte each, rows
  from the top, white foam on black, tiling. The sea's is the lace thinning foam leaves; the river's is white
  water, its streaks running down the picture. Made by the project's owner with a picture generator for this
  engine, scaled down from 2048 x 2048 and their edges eased together.
