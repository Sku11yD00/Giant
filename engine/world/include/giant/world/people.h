// The people who live in the world (world::Place, PersonLook and Person in
// scene.h; living-world plan LW1): checking them, one at a time and
// together, and finding them by name or id. The limits are the ones the
// editor's commands and the scene's loading keep.
#pragma once

#include "giant/core/types.h"
#include "giant/world/scene.h"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace giant::world {

// What is wrong with one (its own fields alone), or nothing.
std::optional<std::string> check_place(const Place& place);
std::optional<std::string> check_person_look(const PersonLook& look);
std::optional<std::string> check_person(const Person& person);
// (A routine's named places need not be there: one whose place is gone stays where it is.)
std::optional<std::string> check_routine(const Routine& routine);
// A RoutineAt's word in files and commands (stay, home, place, tag), and back (none: not one).
const char* routine_at_name(RoutineAt at);
std::optional<RoutineAt> routine_at_named(std::string_view name);

// What is wrong among them all, or nothing: a place's, a look's or a
// routine's name had twice, a person's look, home or routine that is not there, an id had twice or
// not under `next_person_id` (but mods' people, whose ids are from
// k_mod_person_base on: `next_person_id` is never past that), more than the scene keeps. (Each one's own
// fields are check_place's, check_person_look's, check_routine's and
// check_person's: not looked at here.)
std::optional<std::string> check_people(std::span<const Place> places, std::span<const PersonLook> looks,
                                        std::span<const Routine> routines, std::span<const Person> people,
                                        PersonId next_person_id);

const Place* find_place(std::span<const Place> places, std::string_view name);
const PersonLook* find_person_look(std::span<const PersonLook> looks, std::string_view name);
// Which of a look's tints a person of that seed has (0 with none), and the material it is drawn
// with: the look's, in that base colour. The same wherever the person is drawn, near or far.
u32 person_tint(const PersonLook& look, u32 seed);
Material person_material(const PersonLook& look, u32 tint);
// (People are kept in the order made, ids rising: found by halving.)
const Person* find_person(std::span<const Person> people, PersonId id);
const Routine* find_routine(std::span<const Routine> routines, std::string_view name);

// What is wrong with a behaviour (its own fields alone), or nothing: its
// name, its states' names (each once), what each does, and its
// transitions (each to another state of it, with conditions that can be).
std::optional<std::string> check_behaviour(const Behaviour& behaviour);
// What is wrong among the behaviours and the people who have them, or
// nothing: more than a scene keeps, a name had twice, a person's
// behaviour that is not there. (Each one's own fields are
// check_behaviour's: not looked at here.)
std::optional<std::string> check_behaviours(std::span<const Behaviour> behaviours, std::span<const Person> people);
const Behaviour* find_behaviour(std::span<const Behaviour> behaviours, std::string_view name);
// A state of a behaviour by name (its place in `states`), or none.
std::optional<usize> behaviour_state_named(const Behaviour& behaviour, std::string_view name);
// A BehaviourWhen's word in files and commands (alarm_over, alarm_under,
// sensed, arrived, failed, after, hour), and back (none: not one).
const char* behaviour_when_name(BehaviourWhen when);
std::optional<BehaviourWhen> behaviour_when_named(std::string_view name);
// Whether a word is a kind of thing sensed (a `sensed` condition's):
// shot, impact, blast, splash, voice, other, sight (the senses' own
// words: a test holds the two together).
bool sensed_kind_ok(std::string_view kind);

// The entry of a routine (one that check_routine passes) that holds at
// `hour` (any finite hour: taken round the day): the last that has begun,
// or before the first begins, the last of all (held over midnight).
usize routine_entry_at(const Routine& routine, double hour);
// The hour (0 to under 24) the entry after `entry` (one of the routine's)
// begins: when that one ends. A routine's only entry never ends: this is
// its own `from` then.
float routine_entry_ends(const Routine& routine, usize entry);

// Whether `tag` may be a place's tag: 1 to k_max_tag_bytes of a-z, 0-9 and _.
bool place_tag_ok(std::string_view tag);

// --- Groups (scene.h Group) ---------------------------------------------------

// A person's seed given none: its id, well mixed (what create_people and spawns give).
u32 person_seed(PersonId id);
// What is wrong with a group (its own fields alone), or nothing: its name, colour, feelings (each
// -100 to 100, another group each once, never itself), its looks (1 or more), routines and
// behaviours (each once, weights over 0 to 1000) and its spawns (names each once, counts, places).
std::optional<std::string> check_group(const Group& group);
// What is wrong among the groups and what they name, or nothing: more than a scene keeps, a name
// had twice, a relation to a group, a look, routine or behaviour that is not there, a person's
// group that is not there. (Each one's own fields are check_group's: not looked at here.)
std::optional<std::string> check_groups(std::span<const Group> groups, std::span<const PersonLook> looks,
                                        std::span<const Routine> routines, std::span<const Behaviour> behaviours,
                                        std::span<const Person> people);
const Group* find_group(std::span<const Group> groups, std::string_view name);
// How `from` feels about `to` (-100 to 100): 100 for itself, what it lists, else 0 (and 0 when
// either is "" or `from` is not there). A scan by name: fine for rules and tools, not per pair of
// people every frame (build a table by group number for that). Not the same both ways unless set so.
float group_relation(std::span<const Group> groups, std::string_view from, std::string_view to);
// What a feeling means for what one does on meeting the other: at or under k_enemy_at an enemy
// (attacks on sight), over k_ally_over an ally (helps), else neutral (leaves it be).
enum class GroupStance : u8 { enemy, neutral, ally };
constexpr float k_enemy_at = -50.0f;
constexpr float k_ally_over = 20.0f;
constexpr GroupStance group_stance(float relation) {
    return relation <= k_enemy_at ? GroupStance::enemy : relation > k_ally_over ? GroupStance::ally : GroupStance::neutral;
}
// One of the shares by weight, from a roll (any u32: the same roll, the same one); null for none.
const GroupShare* pick_share(std::span<const GroupShare> shares, u32 roll);
// "<group> <number>", the group's name cut to fit k_max_name_bytes (never within a character).
std::string group_member_name(std::string_view group, u64 number);
// The people a spawn makes (`count` of them, ids from `first_id` rising, named from
// `first_number` on), or what is wrong (no place with its tag, too many, ids run out). Each
// member's look, routine and behaviour are picked by weight from its seed (person_seed of its
// id), so a member has them whatever else is made; where it stands from `seed` and its number
// (a disc of the spawn's radius about its centre, or in turn at each place with its tag, within
// 0.8 of the place's radius, its home that place, facing its way). `ground` (when given) says
// the ground's height at x, z for a spread in the open (none: the centre's height is kept); at
// tagged places the place's own height is kept. A group check_group refuses, or a member
// check_person would refuse (as past the world's edge), is an error. Radius 0 puts all on one spot.
std::variant<std::vector<Person>, std::string> group_spawn_people(const Group& group, const GroupSpawn& spawn,
                                                                  std::span<const Place> places, PersonId first_id,
                                                                  u64 first_number, u32 seed, u32 count,
                                                                  const std::function<std::optional<double>(double, double)>& ground = {});

} // namespace giant::world

