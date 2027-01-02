#include "setting_tips.h"

#include "look.h"

#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <string>
#include <unordered_map>
#include <utility>

namespace giant::editor {

namespace {

struct Tip {
    std::string_view key; // "Panel/Label", or "Label" for every panel
    std::string_view text;
};

constexpr Tip k_tips[] = {
    // Details
    {"Details/Name", "What it is called in the Outliner. Press Enter to keep it."},
    {"Details/Position", "Where it stands: metres along X (red), Y (up) and Z. Drag sideways, or double-click to type."},
    {"Details/Rotation", "How it is turned, in degrees: pitch, yaw and roll."},
    {"Details/Scale", "How big it is along each of its own axes. 1 is the size it was made."},
    {"Details/Shape", "What it is: a simple shape, a model from a file, a kit of pieces, a decal, cloth or rope."},
    {"Details/Kit", "Which of the scene's kits it is drawn as. Selected to kit in the Outliner makes one."},
    {"Stamp", "The pattern a decal prints on what is behind it."},
    {"Opacity", "How solid the decal is: 0 cannot be seen, 1 covers what is under it."},
    {"Softness", "How softly the decal's edges fade."},
    {"Seed", "Another number gives another variation of the same pattern."},
    {"Hole depth", "How deep the hole looks, metres."},
    {"Details/Width", "Metres across."},
    {"Details/Height", "Metres from top to bottom."},
    {"Held by", "Which edge or corners hold the cloth up. The rest hangs free."},
    {"Weight", "Heavier swings slower and is moved less by wind."},
    {"Stiffness", "How little it bends: 0 hangs like silk, 1 like canvas."},
    {"Other end", "Where the rope's far end is, metres."},
    {"Other end held", "On: both ends are held, so it hangs in a curve. Off: the far end swings free."},
    {"Slack", "How much longer the rope is than the straight way between its ends. 1 is pulled straight."},
    {"Thickness", "Metres across."},
    {"Drawn as", "What it looks like: a rope or a chain."},
    {"Details/Reload", "Reads the file again, after changing it in another program."},
    {"Base colour", "The surface's own colour, before any light."},
    {"Roughness", "0 is a polished mirror, 1 is chalk."},
    {"Metallic", "1 for bare metal, 0 for everything else: paint, wood, stone, skin."},
    {"Emissive", "Light the surface gives off by itself: a screen, a sign, embers."},
    {"Glass bends", "How far it bends what is seen through it: 0 not at all, 0.05 a window pane, 0.5 a bottle."},
    {"Glass tint", "The colour it gives what is seen through it: white is clear, green a bottle, grey smoked glass."},
    {"Coating", "A reflective film on the glass: 0 bare glass, 0.3 an office tower's glazing, 1 nearly a mirror from outside. What it mirrors it does not let through."},
    {"Visible", "Off: not drawn and not solid, but kept."},
    {"Mirror", "It shows a true reflection of the scene. Each mirror in view costs a second drawing of it."},
    {"Mirror faces", "Which of its sides is the mirror."},
    {"Mirror size", "How wide and high the mirror is on that side, metres."},
    {"Mirror offset", "Where on that side the mirror is, metres from the middle."},
    {"Gives light", "Makes it a lamp: light goes out from it."},
    {"Details/Light", "The kind of lamp: a point shines all round, a spot in a cone, a panel from a flat face."},
    {"Light colour", "The colour of the light it gives."},
    {"Intensity", "How bright the lamp is."},
    {"Range", "Metres the light reaches. A shorter range costs less."},
    {"Light offset", "Where the light stands from the thing's middle, metres."},
    {"Inner cone", "Degrees from the middle of the beam that are fully bright."},
    {"Outer cone", "Degrees from the middle of the beam to where the light ends. Between the two it fades."},
    {"Bulb size", "A bigger bulb casts softer shadows and leaves a bigger glint."},
    {"Panel size", "How wide and high the shining panel is, metres."},
    {"Casts shadows", "Whether this lamp's light is blocked by what stands in it."},
    {"Shadow start", "Metres from the lamp before anything casts a shadow: keeps the lamp's own housing from blocking it."},
    {"Body", "How physics treats it: fixed in place, moved by forces, or not solid."},
    {"Tie to what it is at", "Ties this end of the rope to the thing it touches: it moves with it from then on."},
    {"Untie", "Lets this end of the rope go."},
    {"Where on it", "Where on the thing this end is tied, in metres from its middle."},
    {"Swings", "It hangs and swings, like a sign or a lamp on a chain."},
    {"Hangs below", "Metres it hangs under what holds it."},
    {"Hinge", "What it swings about. Free: every way, like a lantern on a chain. X: to and fro only, like a sign on two hooks."},
    {"Swing weight", "Heavier swings slower and is pushed about less."},
    {"Swing limit", "Degrees it can swing from rest."},
    {"Effect", "Particles that come from it: smoke, fire, sparks, dust."},
    {"Details/##effect", "Which effect it plays."},
    {"Wears hair", "Strands of hair or fur grow from its surface."},
    {"Groom file", "A hair file (.abc or .hair) made in another program. Empty: hair grown here by the settings below."},
    {"File axes", "Which way is up in the file, if the hair arrives lying down."},
    {"Hair from its file", "Uses the hair that came inside this model's own file. A groom file above is worn instead of it."},
    {"Hair joint", "The bone the hair follows, usually the head."},
    {"Strands", "How many hairs. More looks thicker and costs more."},
    {"Grows from the top", "How much of its height grows hair, from the top down: 0.5 the upper half, 1 all of it."},
    {"Hair length", "How long the hair is, in metres."},
    {"File units (m)", "How many metres one unit in the groom file is: 0.01 for a file in centimetres."},
    {"Droop", "How much the hair falls under its own weight."},
    {"Curl radius", "How wide its curls are, metres. 0 is straight."},
    {"Curl turns", "How many times a hair curls along its length."},
    {"Frizz", "How unruly single hairs are: 0 all in order."},
    {"Clump", "How far hairs gather into locks: 0 each by itself."},
    {"Darkness", "The natural hair colour: 0 white blond, 1 black."},
    {"Redness", "How red the natural colour is: 0 none, 1 ginger."},
    {"Dye", "A colour over the natural one. White is no dye."},
    {"Hair roughness", "0.05 is wet and shiny, 1 is dull."},
    {"Hair moves", "It swings with movement and wind."},
    {"Hair stiffness", "How quickly it springs back to its shape. 0 lets it hang."},
    {"Hair damping", "How soon it stops swinging."},

    // Outliner
    {"Outliner/##outliner_filter", "Type part of a name to see only the things called that."},
    {"Selected to kit", "Turns the picked thing into a kit: a set of pieces drawn very cheaply however often it is placed."},
    {"Selected to prefab", "Saves the picked thing as a prefab: place it many times, change it once, and every copy follows."},
    {"Apply to all", "Gives this copy's changes to every copy of the prefab."},
    {"Outliner/Revert", "Drops this copy's own changes: back to how the prefab is."},
    {"Unpack", "Cuts the link: this copy becomes a thing of its own, and prefab changes no longer reach it."},

    // The toolbar's Add menu and Save as
    {"##toolbar/Add", "Loads the file and puts it in front of the camera."},
    {"##mesh_path", "A model file in the working folder. Dropping a file on the window brings it in too."},
    {"Save as a new world/##folder", "The new world's own folder. It is made if it is not there."},
    {"Save as a new world/Save", "Makes the world and keeps the scene in it."},
    {"Save as a new world/Cancel", "Nothing is saved."},

    // Lighting
    {"Sun height", "Degrees over the horizon: 0 at sunrise, 90 straight above, under 0 is night."},
    {"Sun direction", "The way the sunlight comes from, degrees round the compass."},
    {"Sun colour", "White at noon, warmer toward evening. The clock sets it by itself when it places the sun."},
    {"Sun strength", "How bright the sun is. About 3 to 6 is a clear day."},
    {"Sky colour", "The light that comes from the sky all round: it fills the shadows."},
    {"Ground bounce", "The light that comes back up off the ground."},
    {"Ambient", "How strong the sky's and the ground's light are together."},
    {"Lighting/Exposure", "How bright the whole picture is, as a camera's exposure."},
    {"Clock places the sun and moon", "On: the time of day moves the sun and moon. Off: set the sun by hand above."},
    {"Hour", "The time of day, 0 to 24."},
    {"Day of year", "1 to 365: the season decides how high the sun climbs."},
    {"Seasons", "How far leaves and grass turn with the day of the year. 0 keeps them green all year. Near the equator (within 15 degrees) they stay green by the date, whatever this says."},
    {"Leaves as of day", "Holds leaves and grass at one day of the year, whatever the date, the latitude or the clock: 290 is high autumn, 320 half bare, 350 bare. 0 follows the date (half a year on south of the equator)."},
    {"Latitude", "How far north or south the world lies: 0 the equator, 90 the pole."},
    {"North", "Which way north is, degrees."},
    {"Speed in play", "How many times faster than real time the day passes while playing. 0 stops it."},
    {"Scatter graph/Preset", "Which kind of place to add: its layers come ready-made."},
    {"Cloud cover", "How much of the sky is covered: 0 clear, 1 overcast."},
    {"Cloud density", "How thick the clouds are: thin ones let the sun through."},
    {"High clouds", "Thin, streaky clouds very high up."},
    {"Rainbow", "How strong a rainbow is when the sun is low behind you and rain is ahead."},
    {"Aurora", "Northern lights in the night sky."},
    {"Cloud base", "How high the clouds' undersides are."},
    {"Cloud thickness", "How tall the clouds are, from underside to top."},
    {"Cloud size", "How big single clouds are."},
    {"Wind direction", "The way the wind blows, degrees round the compass."},
    {"Wind speed", "How hard the wind blows: it moves trees, grass, cloth, hair, rain and waves."},
    {"Rain / snow", "How hard it rains. When it is cold enough it snows instead."},
    {"Storms", "How many thunderstorms stand round the horizon, with lightning. 0: none."},
    {"Changes", "How much the weather changes by itself as you play."},
    {"Ground level", "The height the weather counts as the ground, for fog and clouds."},
    {"Ground wet", "How wet the ground is now. Rain wets it and it dries by itself."},
    {"Snow lying", "How much snow lies on the ground now."},
    {"Ice", "How much ice there is on still water now."},
    {"Sea ice", "How much ice floats on the sea now."},
    {"Fog", "How thick the fog is."},
    {"Fog height", "How high over the ground the fog reaches before it thins out."},
    {"Haze", "Fine haze that softens far things."},
    {"Extreme cold", "Arctic cold: water freezes over, breath and frost show, ice forms at sea."},
    {"Temperature", "How warm the air is. Below freezing, rain falls as snow and water starts to freeze."},
    {"Clear weather", "Takes the weather away: no clouds, rain or fog, only the plain sky colours above. For a clear sky pick the clear preset."},

    // Picture
    {"White point", "How bright a light must be to become pure white. Higher keeps more detail in bright places."},
    {"Contrast", "How far dark and light are apart."},
    {"Saturation", "How strong the colours are: 0 is grey, 1 as they are."},
    {"Shade depth", "How much PBR Neutral darkens dim places and strengthens their colours. 1: its own curve; 0: not at all, and all a little lighter. Other tone mappers have their own."},
    {"Exposure compensation", "Brighter or darker than the automatic exposure, in stops: +1 is twice as bright."},
    {"Bloom", "Bright things glow a little into what is round them, as in a camera's lens."},
    {"##bloom_strength", "How strong that glow is."},
    {"Local exposure", "As your eyes do: a bright window or doorway seen from inside is brought down and a dark corner up, each by itself, so both show. Detail inside each stays."},
    {"Bright places down", "How much a place brighter than the rest is brought down: 0 none, 1 all the way to middle grey."},
    {"Dark places up", "How much a place darker than the rest is brought up: 0 none, 1 all the way to middle grey."},
    {"Set the peak myself", "On: say how bright your HDR screen can go. Off: the screen says it by itself."},
    {"Peak (nits)", "The brightest your HDR screen can show. Its manual or its Windows HDR settings say it."},
    {"Picture/Temperature", "The white balance: to the left cool and blue, to the right warm."},
    {"Tint", "The white balance's other way: green to magenta."},
    {"Vignette", "Darkens the picture's corners."},
    {"Vignette start", "How far from the middle the darkening begins."},
    {"Film grain", "Fine moving grain, as on film."},
    {"Colour-blind filter", "Pushes apart the colours that eyes with this kind of colour blindness mix up."},
    {"Filter strength", "How far they are pushed apart."},
    {"Depth of field", "Only what is at the focus is sharp; nearer and farther things blur, as in a camera."},
    {"Focus", "Metres from the camera to what is sharp."},
    {"Sharp either side", "Metres nearer and farther than the focus that stay sharp too."},
    {"Picture/Falloff", "Metres over which it goes from sharp to fully blurred."},
    {"Lift (darks)", "Tints or brightens the dark parts: red, green, blue."},
    {"Gamma (middle)", "Tints or brightens the middle tones: red, green, blue."},
    {"Gain (all)", "Tints or brightens everything, the bright parts most: red, green, blue."},
    {"Blur", "How strongly what is out of focus blurs."},
    {"Reset look", "Puts tone, bloom, colours, vignette and grain back as they came, and depth of field off. HDR and the colour-blind filter stay. Undo does not bring the old look back."},

    // Terrain
    {"Sculpt or paint (left mouse in the viewport)", "Turns the brush on: drag over the ground to change it. Turn it off to pick things again."},
    {"Terrain/Raise", "The brush lifts the ground."},
    {"Terrain/Lower", "The brush digs the ground down."},
    {"Terrain/Smooth", "The brush evens out bumps."},
    {"Terrain/Flatten", "The brush brings the ground to one height."},
    {"Terrain/Paint", "The brush paints a ground layer: grass, dirt, rock."},
    {"Terrain/Hole", "The brush cuts a hole in the ground, for a cave or a cellar."},
    {"Terrain/Fill", "The brush closes holes again."},
    {"Terrain/Erase", "The brush takes painted layers away."},
    {"Terrain/Layer", "Which ground layer the brush paints."},
    {"Radius (m)", "Metres from the brush's middle to its edge."},
    {"Strength", "How much one pass of the brush changes."},
    {"Strength (m a dab)", "Metres one dab of the brush lifts or digs."},
    {"Falloff", "0: as strong at its edge as in its middle. 1: softest at the edge."},
    {"To the ground where the stroke starts", "Flattens to the height under the pointer as you press. Off: to the height below."},
    {"Terrain/Height (m)", "The height the brush flattens to, how high the hills are, or the heights this layer grows between."},
    {"Terrain/Remove", "Takes it out. Undo brings it back."},
    {"Colour", "Its own colour, before any light."},
    {"Tiling (m)", "Metres one repeat of its texture covers. Smaller is finer."},
    {"Far tiling (x)", "Far off the texture is drawn this many times bigger, which hides its repeats."},
    {"Patches near by", "Mixes two sizes and turns of the texture near the camera, which hides its repeats."},
    {"Terrain/Ground", "What it is underfoot: decides footprints, dust, sounds and how it takes rain."},
    {"Relief (m)", "How deep its stones and cracks stand out up close."},
    {"Slope (deg)", "It lies only where the ground is this steep: from, to."},
    {"Slope blend", "Degrees over which it fades in at those limits."},
    {"Height blend", "Metres over which it fades in at the height limits."},
    {"+ Layer", "Adds a ground layer over the others: a colour, or a scan."},
    {"##scan", "The folder of a ground scan: its colour, normal and height pictures."},
    {"+ From scan", "Adds a layer made of that scan."},
    {"Give up", "Stops the work on the ground recipe. The ground stays as it was."},
    {"Terrain/##on", "Whether this step of the recipe counts."},
    {"Terrain/Up", "Runs this step earlier."},
    {"Terrain/Down", "Runs this step later."},
    {"Read the map again", "Reads the height map file again, after changing it in another program."},
    {"Terrain/Layers", "How many finer waves of noise are added: more is rougher."},
    {"Ridged", "Sharp ridges in place of round hills."},
    {"Another seed", "The same kind of hills, otherwise laid out."},
    {"Terrain/Strength", "How much of this step is felt: 0 none of it, 1 all."},
    {"Falloff (m)", "Metres over which this step fades out at its edges."},
    {"Black at (m)", "The height the map's black stands for."},
    {"White at (m)", "The height the map's white stands for."},
    {"Terrain/Size (m)", "Metres from one hilltop to the next, or across the stamp."},
    {"Step height (m)", "How tall one step is."},
    {"Sharpness", "0 gives soft steps, 1 steps with hard edges."},
    {"Raise (m)", "Metres the ground goes up. Below 0 it goes down."},
    {"Water depth (m)", "How deep the water that cuts this bed runs."},
    {"Worn dip (m)", "How deep feet have worn the trail's middle."},
    {"Wear", "How worn the road is: 0 new, 1 cracked and patched."},
    {"Soft edge", "How softly the road's edge meets the ground."},
    {"Rain (drops a square metre)", "How much rain wears at the ground. More takes longer to work out."},
    {"Unbake", "The path follows the rules again."},
    {"Other drops", "The same rain falling otherwise: other gullies."},
    {"Everywhere", "This step works on the whole ground."},
    {"Only round the camera (128 m)", "This step works only in a square round where you stand."},
    {"Terrain/Width (m)", "How wide the path is."},
    {"Paint layer", "The ground layer painted along what you draw."},
    {"Finish", "Lays the path through the points. Enter does it too."},
    {"Take a point back", "Removes the last point. Backspace does it too."},
    {"Terrain/Drop", "Throws the points away and lays nothing."},
    {"+ Noise", "Adds rolling hills."},
    {"+ Terrace", "Adds steps, as on rice fields and mesas."},
    {"+ Raise", "Lifts or lowers the ground."},
    {"+ Erode", "Lets rain wear gullies and valleys into the ground."},
    {"+ Flatten", "Brings the ground to one height."},
    {"##map", "A height map: a grey picture where white is high. PNG, R16, RAW or PGM."},
    {"+ Import", "The ground takes the map's heights, over a square kilometre round the camera."},
    {"+ Stamp", "The map's heights are added to the ground already there."},
    {"Amount", "How much of it there is."},
    {"Terrain/Falloff (m)", "Metres over which it fades out at its edges."},

    // Scatter
    {"Limit draw distance", "On: plants are drawn only this near. Off: as far as they can be seen."},
    {"Draw distance (m)", "Metres to the farthest plant drawn."},
    {"Spacing (m)", "Metres between plants. Closer costs more."},
    {"Keep off trails and roads", "None grow on paths and roads."},
    {"Keep out of water", "None grow in lakes, rivers and the sea."},
    {"Scatter/Reach (m)", "Metres round the camera this dense cover is grown."},
    {"Density", "How many of the possible spots have one: 1 all of them."},
    {"Steepest (deg)", "None grow where the ground is steeper than this."},
    {"Edit graph", "Opens the graph that places this layer."},
    {"Graph...", "Places this layer by a graph of rules in place of the settings here."},
    {"Brush: on", "The scatter brush is on for this layer. Click to put it away."},
    {"Brush: off", "Paint more of this layer, or erase some, with the mouse in the viewport."},

    // Water
    {"Live water (edits flow, then bake)", "Water really flows where you dig, and settles. When still it is kept as a plain lake or river."},

    // People
    {"##people_filter", "Type a name, a look, a home, a routine, a behaviour or a number."},
    {"People/Alarmed", "Only those something has frightened."},
    {"People/Travelling", "Only those on their way somewhere."},
    {"Stop following", "The camera stays where it is."},
    {"People/Follow", "The camera goes with this person."},
    {"People/Distance (m)", "How far behind them the camera stays."},

    // Chat
    {"Chat/Stop", "Stops Claude's answer and what it is doing."},
    {"Chat/Clear", "Forgets this conversation and starts a new one."},
    {"Chat/Details", "Shows each command Claude ran and what it said."},
    {"##chat_input", "Ask for anything: build, change, find, explain. Enter sends, Shift+Enter starts a new line."},
    {"Send", "Sends what you wrote to Claude."},

    // Log
    {"Log/##level", "Shows only messages this important or more."},
    {"Log/##filter", "Shows only lines with these words."},
    {"Log/Follow", "Keeps the newest line in sight."},
    {"Log/Clear", "Empties this list. Nothing is lost: only what is shown."},

    // Engine
    {"Engine/View", "Shows how the picture is made, to look for what is wrong: clusters, detail levels, triangles, voxels, or the light alone."},
    {"LOD error (px)", "How many pixels a simplified model may be off by. Higher is faster and coarser."},
    {"Supersampling", "Draws the picture bigger than the screen and shrinks it: smoothest, and the most costly."},
    {"Multisampling (samples on edges)", "Smooths the edges of things without blurring the picture."},
    {"Samples on an edge", "8 is smoother than 4 and costs a little more."},
    {"Surfaces shaded on an edge", "How many different things are coloured in one edge pixel. More is smoother in leaves and hair."},
    {"Hair cards in layers (one surface)", "Hair cards are blended in layers: softer hair, at some cost."},
    {"GPU culling", "The graphics card itself decides what is in view. Leave it on."},
    {"Occlusion culling", "What stands behind something else is not drawn. Leave it on."},
    {"Mesh shaders", "The newer, faster way to draw models. Off uses the older one."},
    {"Anti-aliasing (SMAA)", "Smooths jagged edges in the finished picture."},
    {"Specular anti-aliasing", "Stops tiny glints from sparkling as you move."},
    {"Voxel world", "The coarse copy of the world that bounce light and reflections are worked out in."},
    {"Voxel far field", "Draws very far things from that coarse copy."},
    {"Far field from (m)", "Metres from the camera where that begins."},
    {"Sun shadows", "Whether the sun casts shadows."},
    {"Shadow pages a frame", "How much of the shadow map is drawn anew each frame. More follows movement sooner and costs more."},
    {"Global illumination", "Light bounces off walls and ground and lights what is round them."},
    {"GI bricks a frame", "How much bounce light is worked out each frame. More settles sooner and costs more."},
    {"Reflections", "Shiny surfaces show what is round them."},
    {"Screen-space reflections", "Sharp reflections of what is in the picture already."},
    {"Blurry reflections on rougher surfaces", "Satin and worn surfaces reflect softly in place of not at all."},
    {"Back walls of glass cups", "A cup, bottle or vase shows its far wall through its near one. Off at Medium and Low graphics."},
    {"Windows mirror the street", "Large flat panes of glass show a true, sharp image of what is in front of them. Medium and Low graphics turn it off."},
    {"Glass mirrors by itself", "This pane shows a true image of what is in front of it. Off: soft reflections only."},
    {"Ambient occlusion", "Corners and creases are a little darker, as in life."},
    {"Contact shadows", "Fine shadows where small things touch the ground."},
    {"Shadow softness", "How soft the sun's shadows get away from what casts them. 1 is the real sun."},
    {"Mirrors", "Whether mirrors show the scene."},
    {"Mirror image size", "How sharp mirror images are: 1 as sharp as the screen, less is cheaper."},
    {"Mirror distance", "Mirrors farther than this show a cheaper reflection."},
    {"Mirror sees", "How far into the scene a mirror shows. 0: all of it."},
    {"Water mirrors the world", "Calm water shows a true mirror image."},
    {"Water mirror size", "How sharp that image is."},
    {"Water mirror distance", "Water farther than this shows a cheaper reflection."},
    {"Water mirror sees", "How far into the scene water shows. 0: all of it."},
    {"See-through glass", "Glass is really seen through. Off: drawn solid."},
    {"Light shafts and lamps in fog", "Sunbeams and lamps light up fog and dust in the air."},
    {"Shafts reach", "Metres from the camera those beams are drawn."},
    {"Dust in the air", "How much there is in clear air for light to show in."},
    {"Characters shade the light round them", "People darken the ground and walls close to them, softly."},
    {"Glowing things light up", "Screens, signs, lava: what glows lights what is round it, with no lamp to place."},
    {"Lights what is near", "What this gives off lights what is round it. Off: it glows itself alone."},
    {"Glow brightness", "How bright it glows, its colour kept. Over 1 it blooms; a lit sign is about 2 to 10. 0 is off."},
    {"Glow moves", "Its glow changes by itself: flickers like a failing tube (each thing its own way), pulses slowly, or blinks."},
    {"Glow dips", "How far down it goes: 1 goes out, 0.3 is a slight waver."},
    {"Glow speed", "1: a pulse takes 2 seconds, a blink 1."},
    {"Glows only at night", "Comes on at dusk and goes off at dawn, with the street's lamps. For signs and windows."},
    {"Characters in the bounce light", "People block and give bounce light, as walls do."},
    {"Near bounce", "Things close together light each other: a red rug tints the wall beside it."},
    {"Near bounce strength", "How much of that light is added. 1: as real."},
    {"Skin light spreads under its surface", "Light goes a little way into skin, so it does not look like plastic."},
    {"Skin relief near the camera", "Pores and wrinkles are real bumps up close."},
    {"Engine/Water", "Whether water is drawn at all."},
    {"Engine/Reload", "Reads the scripts again after a change."},
    {"Engine/Restart", "Starts the scripts from the beginning."},
    {"Engine/Unload", "Stops the scripts and lets them go."},

    // Timeline
    {"##cutscene", "Which cutscene is shown."},
    {"##new_name", "The new cutscene's name."},
    {"Timeline/New", "Makes an empty cutscene of that name."},
    {"Timeline/Remove", "Takes this cutscene away. Undo brings it back."},
    {"Timeline/Play", "Plays the cutscene. Space does it too."},
    {"Timeline/Pause", "Holds it where it is. Space does it too."},
    {"Timeline/Stop", "Stops it and gives the camera back."},
    {"Timeline/Step", "Moves on one frame."},
    {"Timeline/Preview", "The viewport shows the cutscene at the playhead."},
    {"Timeline/Speed", "How fast it is played here: 1 as it is, 0.5 half as fast."},
    {"Timeline/End", "What happens at its end: it stops, holds its last picture, or goes round."},
    {"Key camera here", "Keeps the view as it is now as a camera key at the playhead."},
    {"Key selected entity", "Keeps the picked thing's place as a key at the playhead."},
    {"Timeline/Delete", "Takes the picked keys away."},
    {"Timeline/Fit", "Shows the whole cutscene."},
    {"fps", "Frames a second the ruler counts in, and keys snap to."},
    {"Add event", "Adds a clip or a sound at the playhead."},
    {"Go to", "Moves the playhead to it."},
    {"Look at selected", "From this key on the camera looks at the picked thing."},
    {"Own view", "From this key on the camera looks where you turned it."},
    {"Clear look", "This key says nothing of where the camera looks."},
    {"Ease", "How the move into this key goes: even, or gently starting and stopping."},
    {"Export...", "Writes the cutscene as a video or as pictures."},
    {"Timeline/Clip", "The event plays one of a character's animations."},
    {"Timeline/Sound", "The event plays a sound."},
    {"Timeline/Loop", "It goes round until it is stopped."},
    {"Said by the selected entity", "The sound comes from the picked character. Off: from where the view is."},
    {"Loudness", "How loud it is a metre away."},
    {"Timeline/Folder", "Where the files are written."},
    {"Video (ffmpeg)", "Writes one video file. ffmpeg must be installed."},
    {"Keep PNG frames", "Keeps every frame as a picture too."},
    {"Settle", "Waits until the light has settled before the first frame."},
    {"Timeline/Cancel", "Stops the export."},
    {"Timeline/Export", "Starts writing it. You can go on working."},
    {"Timeline/Close", "Closes this and exports nothing."},
    {"Timeline/Add", "Puts the event at the playhead."},
    {"##names", "The clips or sounds there are to pick from."},

    // Scatter graph
    {"Add a biome...", "Adds a set of layers at once: a pine wood, a meadow, a shore."},
    {"Scatter graph/Layer", "Which scatter layer's graph is shown."},
    {"Place it by a graph", "This layer follows a graph of rules from now on."},
    {"Its own rules again", "Drops the graph: back to the settings in the Scatter panel."},
    {"Scatter graph/Graph", "Which shared graph is shown."},
    {"Scatter graph/Remove", "Takes this shared graph away."},
    {"New graph", "Makes a shared graph that several layers can run."},
    {"Scatter graph/Id", "The box's name in the graph."},
    {"Paint with the brush", "Puts this paint box in your hand: drag in the viewport."},
    {"Clear its dabs", "Forgets what was painted for this box."},
    {"From x, z", "One corner of its area, metres."},
    {"To x, z", "The other corner, metres."},
    {"Keep those outside", "Keeps the points outside the area in place of those in it."},
    {"Scatter graph/Count", "How many it makes."},
    {"Caller's input", "Which of the inputs given to this graph it reads."},
    {"Scatter graph/Runs", "The shared graph this box runs."},
    {"Edit that graph", "Opens the shared graph."},
    {"Set as output", "What this box gives is what is planted."},
    {"Delete node", "Takes this box away."},
    {"Scatter graph/Seed", "Another number gives another layout by the same rules."},
    {"Jitter", "How far points are moved off their even grid: 0 rows, 1 fully scattered."},
    {"Scatter graph/Size (m)", "Metres across one patch of the noise."},
    {"Scatter graph/Amount", "How strongly it thins the points out."},
    {"Scatter graph/Share", "The part of the points kept: 0.5 is every other one."},
    {"Min, max", "Points are kept between these two."},
    {"Min, max (m)", "Points are kept between these two, metres."},
    {"Min, max (deg)", "Points are kept where the ground slopes between these two."},
    {"Scatter graph/Scale", "The smallest and the biggest size, picked at random between."},
    {"Turn (deg)", "How far each is turned round, picked at random between."},
    {"Sink (m)", "Metres each goes into the ground, so none floats on a slope."},
    {"Scatter graph/Distance (m)", "Metres kept between points."},
    {"Keep the", "Which of two that are too close stays."},
    {"Scatter graph/To", "What the distance is measured to: a path, water, a thing."},
    {"Only (name)", "Only those with this in their name. Empty: all of them."},
    {"Fade (m)", "Metres over which it thins out at its edge."},
    {"Offset (m)", "Metres to the side of the line."},
    {"Sides", "Which side of the line they stand on."},
    {"Scatter graph/Tag", "Only things with this tag."},
    {"Scatter graph/Add", "Adds the biome's layers. Undo takes them away again."},
    {"Scatter graph/Cancel", "Nothing is added."},
    {"Scatter graph/##new", "The new graph's name."},
    {"Scatter graph/x", "Cuts this wire."},
    {"Scatter graph/Paint", "The brush plants more."},
    {"Scatter graph/Erase", "The brush takes plants away."},
    {"Scatter graph/Restore", "What was erased by hand grows back under the brush."},
    {"Prefix", "Put before the new layers' names."},
    {"Brush (left mouse in the viewport)", "Turns the scatter brush on."},
    {"Brushes", "Which layer the brush works on."},
    {"Paint node", "Which paint box the brush paints for."},
    {"Clear erased", "What was erased by hand grows back."},

    // Assets
    {"Assets/All", "Shows every folder again."},
    {"##asset_search", "Type part of a file's name."},
    {"##asset_type", "Shows only one kind of file."},
    {"Sub-folders", "Shows what is in the folders inside this one too."},
    {"Assets/List", "Shows names in a list."},
    {"Assets/Tiles", "Shows pictures."},
    {"Assets/Preview", "Shows the picked file bigger, with what is known of it."},
    {"##tile_size", "How big the pictures are. Ctrl and the mouse wheel do it too."},
    {"Look again", "Looks through the working folder for new and changed files."},
    {"Star", "Marks it as a favourite: Favourites shows them alone."},
    {"Unstar", "No longer a favourite."},
    {"Tags...", "Words to find it by."},
    {"Rename...", "Gives the file another name. The open world follows it; other worlds still name the old one."},
    {"Show in Explorer", "Opens its folder in Windows."},
    {"Assets/##name", "The new name. Enter keeps it."},
    {"Assets/Rename", "Gives it this name."},
    {"Make it", "Makes the folder."},
    {"##tag", "A word to find it by. Enter adds it."},

    // The forms made from commands (ui/command_form.h), where the command says nothing of the field itself
    {"form/Name", "What commands, triggers and scripts call it."},
    {"form/Position", "Where it is: metres along X, Y (up) and Z."},
    {"form/Size", "Metres along each side."},
    {"form/Rotation", "How it is turned, in degrees."},
    {"form/Enabled", "Off: kept, but it does nothing."},
    {"form/Shape", "A box or a ball."},
    {"form/Id", "Which thing in the scene."},
    {"form/Seconds", "How long it takes."},

    // Profiler
    {"Profiler/Pause", "Holds the bars still to look at them."},
    {"Profiler/Resume", "Goes on recording."},
    {"Profiler/Clear", "Forgets the frames recorded so far."},
    {"Save trace", "Writes the frames to a file a trace viewer opens."},
};

const std::unordered_map<std::string_view, std::string_view>& table() {
    static const std::unordered_map<std::string_view, std::string_view> t = [] {
        std::unordered_map<std::string_view, std::string_view> map;
        map.reserve(std::size(k_tips) * 2);
        for (const Tip& tip : k_tips) map.emplace(tip.key, tip.text);
        return map;
    }();
    return t;
}

// The label's words: up to its "##" (one that is only an id is kept whole).
std::string_view words_of(std::string_view label) {
    const usize at = label.find("##");
    return at == 0 || at == std::string_view::npos ? label : label.substr(0, at);
}

// The control under the pointer this frame, and its text.
struct Noted {
    int frame = -1;
    std::string_view text;
    std::string title;
};
Noted g_noted;
std::string_view g_tip_panel; // (set_tip_panel)

void note(std::string_view text, std::string_view label) {
    g_noted.frame = ::ImGui::GetFrameCount();
    g_noted.text = text;
    const std::string_view words = words_of(label);
    g_noted.title = words.starts_with("##") ? std::string() : std::string(words);
}

} // namespace

std::string_view setting_tip(std::string_view panel, std::string_view label) {
    const std::string_view words = words_of(label);
    if (words.empty()) return {};
    const auto& t = table();
    std::string key;
    key.reserve(panel.size() + 1 + words.size());
    key.append(panel).append("/").append(words);
    if (const auto it = t.find(key); it != t.end()) return it->second;
    if (const auto it = t.find(words); it != t.end()) return it->second;
    return {};
}

std::string_view setting_tip_key(int index) { return k_tips[index].key; }
int setting_tip_count() { return static_cast<int>(std::size(k_tips)); }

void note_control(const char* label) {
    // (Nearly every control of a frame ends here: nothing is looked up until the pointer rests on one.)
    if (!::ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    const ImGuiWindow* window = ::ImGui::GetCurrentWindowRead();
    std::string_view panel;
    if (!g_tip_panel.empty()) {
        const auto it = table().find(std::string(g_tip_panel) + "/" + std::string(words_of(label)));
        if (it != table().end()) note(it->second, label);
        return;
    }
    if (window != nullptr && window->RootWindow != nullptr) {
        // (A menu's own name is an id: it counts as the panel it was opened from.)
        panel = window->RootWindow->Name;
        if (panel.starts_with("##") && window->RootWindowPopupTree != nullptr) panel = window->RootWindowPopupTree->Name;
        panel = words_of(panel);
    }
    const std::string_view text = setting_tip(panel, label);
    if (text.empty()) return;
    note(text, label);
}

std::string_view set_tip_panel(std::string_view panel) { return std::exchange(g_tip_panel, panel); }

void begin_box_border() {
    ::ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ::ImGui::PushStyleColor(ImGuiCol_Border, look().text3);
}
void end_box_border() {
    ::ImGui::PopStyleColor();
    ::ImGui::PopStyleVar();
}

void draw_noted_tip() {
    if (g_noted.frame != ::ImGui::GetFrameCount()) return;
    // (A control with an item_help of its own, or a tooltip of any other kind, has shown it.)
    const ImGuiContext& g = *::ImGui::GetCurrentContext();
    if (g.TooltipPreviousWindow != nullptr && g.TooltipPreviousWindow->LastFrameActive == g.FrameCount) return;
    help_tooltip(g_noted.title, g_noted.text, {});
}

} // namespace giant::editor
