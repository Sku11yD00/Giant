// A skinned character's two cards in the Details panel (details_cards.h).
//
// Animation: the clip it plays (saved), its speed, matching its movement by itself, the
// animation files added to its model, trying clips and blends in the view, and saying a line
// with its lips moving.
// Body: going limp and getting up, a giant's limbs as solid bodies, and the hit zones of its
// model. (How shots and blasts drop characters is for everyone: a panel's, not a card's.)
//
// Everything changes through commands. A number dragged is set when it is let go: starting a clip
// over, or making a giant's bodies again, on every frame of a drag would show nothing useful.
#pragma once

#include "../editor_commands.h"

#include "giant/ai/commands.h"

#include <string>
#include <string_view>
#include <vector>

namespace giant::editor {

// Adds both cards to `state.details_cards` (false: one was there already).
bool register_animation_cards(ai::CommandRegistry& commands, EditorState& state);

// Words typed with commas between them, each trimmed; empty ones and repeats left out.
std::vector<std::string> words_of(std::string_view typed);
// And back ("spine, chest").
std::string words_line(const std::vector<std::string>& words);
// The name a sound file is loaded under: its file name without the ending, 64 bytes at most (never
// cut inside a letter), numbered on when one of `taken` has it ("" for a path that names no file).
std::string sound_name_for(std::string_view path, const std::vector<std::string>& taken);
// What the Animation card says of the foot soles found in a character's file (get_animation's `soles`).
std::string soles_line(usize soles);

} // namespace giant::editor
