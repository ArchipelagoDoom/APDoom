//
// Copyright(C) 2023 David St-Louis
// Copyright(C) 2025 Kay "Kaito" Sinclaire
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//

//
// Primary source file for interfacing with Archipelago.
//

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#ifdef _MSC_VER
#include <direct.h>
#endif
#else
#include <sys/types.h>
#include <sys/stat.h>
#endif


#include "apdoom.h"
#include "Archipelago.h"
#include <json/json.h>
#include <algorithm>
#include <filesystem>
#include <memory.h>
#include <stdarg.h>
#include <chrono>
#include <thread>
#include <vector>
#include <fstream>
#include <sstream>
#include <set>
#include <list>
#include <unordered_map>
#include <utility>

#include "local.hpp"
#include "apzip.h"


static Json::Value AP_ReadJson(const char *data, size_t size)
{
	static Json::CharReaderBuilder builder;
	std::unique_ptr<Json::CharReader> reader(builder.newCharReader());

	Json::Value json;
	reader->parse(data, data+size, &json, NULL);
	return json;
}


static Json::Value AP_ReadJson(const std::string &data)
{
	return AP_ReadJson(data.data(), data.size());
}


static Json::Value AP_ReadObfuscatedJson(const char *data, size_t size)
{
	if (size <= 4)
		return Json::nullValue;

	// As stated in id1Common, this isn't meant to be truly secure.
	// It's meant to stop the casual nosy person from seeing things by poking around.
	uint8_t state[4] = {0x44, 0x4F, 0x4F, 0x4D};
	char *decoded = new char[size];
	char *out_p = decoded;

	// Retrieve the key (random starting state) using known plaintext.
	for (size_t i = 0; i < 4; ++i)
		state[i] ^= data[i];
	// Now reverse our bit of XORing.
	for (size_t i = 0; i < size; ++i)
	{
		*out_p = (*data++ ^ state[i&3]);
		state[i&3] += *out_p++;
	}

	Json::Value result = AP_ReadJson(decoded+4, size-4);
	delete[] decoded;
	return result;
}


static std::string AP_DumpJson(const Json::Value &value)
{
	Json::FastWriter writer;
	return writer.write(value);
}

ap_game_t ap_base_game; // doom, doom2, or heretic (see local.hpp)

const ap_worldinfo_t *ap_world_info;
ap_gameinfo_t ap_game_info;
ap_state_t ap_state;
int ap_is_in_game = 0;
int ap_episode_count = -1;

#ifdef BACKWARDS_COMPATIBILITY_1_2_0
int ap_backwards_compatibility = false; // Pretending to be 1.2.0
#endif

ap_gamemode_t ap_game_mode; // Type of game: Online, offline, practice... (see apdoom.h)
int ap_race_mode = false; // Server reports this is a race, not casual.
int ap_debug_mode = false; // -apdebug: Give extra info, if practice mode then enable some extra tools.
int64_t initial_timestamp = 0; // Time that the seed was started.

int ap_countdown_timer = -1; // Last countdown number given by the server.
static int ap_countdown_display = 0; // Time (updates) needed to clear the timer.

static bool detected_old_apworld = false;
static int ap_weapon_count = -1;
static int ap_ammo_count = -1;
static int ap_powerup_count = -1;
static int ap_inventory_count = -1;
static int max_map_count = -1;
static ap_settings_t ap_settings;
static AP_RoomInfo ap_room_info;
static std::vector<int64_t> ap_item_queue; // We queue when we're in the menu.
static bool ap_was_connected = false; // Got connected at least once. That means the state is valid
static std::set<int64_t> ap_progressive_locations; // Location IDs known to have advancement (progression) items
static std::set<int64_t> suppressed_locations; // Locations that don't exist in current multiworld (checksanity, etc)
static bool ap_initialized = false;
static std::vector<std::pair<std::string, ap_messagefilter_t>> ap_cached_messages;
static std::string ap_player_name;
static std::string ap_seed_name; // As received from the server, no modifications
static std::string ap_seed_string;
static std::vector<ap_notification_icon_t> ap_notification_icons;
static bool ap_items_synced = false;

// Things primarily used for offline mode
static std::unordered_map<int64_t, int64_t> offline_location_info; // Map of location to item
static std::set<int64_t> log_checked_locations; // Location IDs that the server says have been done
static std::list<int64_t> log_received_items; // Item IDs that we've received in order, used to replay on reload

static AP_GetServerDataRequest race_mode_request; // Required to fetch from server

static std::filesystem::path ap_save_path;

#define SLOT_DATA_CALLBACK(func_name, output, condition) void func_name (int result) { if (condition) output = result; }

SLOT_DATA_CALLBACK(f_difficulty, ap_state.difficulty, (!ap_settings.override_skill) );
SLOT_DATA_CALLBACK(f_random_monsters, ap_state.random_monsters, (!ap_settings.override_monster_rando) );
SLOT_DATA_CALLBACK(f_random_items, ap_state.random_items, (!ap_settings.override_item_rando) );
SLOT_DATA_CALLBACK(f_random_music, ap_state.random_music, (!ap_settings.override_music_rando) );
SLOT_DATA_CALLBACK(f_flip_levels, ap_state.flip_levels, (!ap_settings.override_flip_levels) );
SLOT_DATA_CALLBACK(f_reset_level_on_death, ap_state.reset_level_on_death, (!ap_settings.override_reset_level_on_death) );

#ifdef BACKWARDS_COMPATIBILITY_1_2_0
SLOT_DATA_CALLBACK(f_episode1, ap_state.episodes[0], (ap_episode_count >= 0) );
SLOT_DATA_CALLBACK(f_episode2, ap_state.episodes[1], (ap_episode_count >= 1) );
SLOT_DATA_CALLBACK(f_episode3, ap_state.episodes[2], (ap_episode_count >= 2) );
SLOT_DATA_CALLBACK(f_episode4, ap_state.episodes[3], (ap_episode_count >= 3) );
SLOT_DATA_CALLBACK(f_episode5, ap_state.episodes[4], (ap_episode_count >= 4) );
SLOT_DATA_CALLBACK(f_ammo1start, ap_state.max_ammo_start[0], (ap_ammo_count > 0 && result > 0) );
SLOT_DATA_CALLBACK(f_ammo2start, ap_state.max_ammo_start[1], (ap_ammo_count > 1 && result > 0) );
SLOT_DATA_CALLBACK(f_ammo3start, ap_state.max_ammo_start[2], (ap_ammo_count > 2 && result > 0) );
SLOT_DATA_CALLBACK(f_ammo4start, ap_state.max_ammo_start[3], (ap_ammo_count > 3 && result > 0) );
SLOT_DATA_CALLBACK(f_ammo5start, ap_state.max_ammo_start[4], (ap_ammo_count > 4 && result > 0) );
SLOT_DATA_CALLBACK(f_ammo6start, ap_state.max_ammo_start[5], (ap_ammo_count > 5 && result > 0) );
SLOT_DATA_CALLBACK(f_ammo1add, ap_state.max_ammo_add[0], (ap_ammo_count > 0 && result > 0) );
SLOT_DATA_CALLBACK(f_ammo2add, ap_state.max_ammo_add[1], (ap_ammo_count > 1 && result > 0) );
SLOT_DATA_CALLBACK(f_ammo3add, ap_state.max_ammo_add[2], (ap_ammo_count > 2 && result > 0) );
SLOT_DATA_CALLBACK(f_ammo4add, ap_state.max_ammo_add[3], (ap_ammo_count > 3 && result > 0) );
SLOT_DATA_CALLBACK(f_ammo5add, ap_state.max_ammo_add[4], (ap_ammo_count > 4 && result > 0) );
SLOT_DATA_CALLBACK(f_ammo6add, ap_state.max_ammo_add[5], (ap_ammo_count > 5 && result > 0) );

void f_check_sanity(int result)
{
	// For backwards compatibility, we start with the checksanity locations suppressed,
	// and then unsuppress them here if checksanity is enabled.
	if (ap_backwards_compatibility && result > 0)
		suppressed_locations.clear();
}
#endif

void f_goal(std::string json_blob)
{
	Json::Value json = AP_ReadJson(json_blob);
	if (json.isInt())
	{
#ifdef BACKWARDS_COMPATIBILITY_1_2_0
		// We will fix the goal level count and list later, when we know episodes have been parsed.
		ap_state.goal = (json.asInt() == 1 ? 3 : 0);
#endif
		detected_old_apworld = true;
		return;
	}

	detected_old_apworld = false;
	ap_state.goal = json["type"].asInt();
	switch (ap_state.goal)
	{
	case 4: // Count and specific levels
	case 3: // Specific levels
	case 2: // Random levels
		{
			ap_state.goal_level_count = (int)json["levels"].size();
			ap_state.goal_level_list = new ap_level_index_t[ap_state.goal_level_count + 1];
			for (int i = 0; i < ap_state.goal_level_count; ++i)
			{
				const Json::Value& j_idx = json["levels"][i];
				ap_state.goal_level_list[i].ep = j_idx[0].asInt() - 1;
				ap_state.goal_level_list[i].map = j_idx[1].asInt() - 1;
			}
			ap_state.goal_level_list[ap_state.goal_level_count].ep = -1;
			ap_state.goal_level_list[ap_state.goal_level_count].map = -1;
		}
		if (ap_state.goal != 4)
			break;
		// fall through -- we wind up overwriting goal level count in this case intentionally
	case 1: // Some number of levels
		ap_state.goal_level_count = json["count"].asInt();
		break;
	default:
		break;
	}
}

void f_suppressed_locations(std::string json_blob)
{
	Json::Value json = AP_ReadJson(json_blob);
	for (const Json::Value& loc_id : json)
		suppressed_locations.insert(loc_id.asInt());
}

void f_episodes(std::string json_blob)
{
	Json::Value json = AP_ReadJson(json_blob);
	for (const Json::Value& episode : json)
	{
		int ep_int = episode.asInt() - 1;
		if (ep_int >= 0 && ep_int < ap_episode_count)
			ap_state.episodes[ep_int] = 1;
	}
}

void f_ammo_start(std::string json_blob)
{
	Json::Value json = AP_ReadJson(json_blob);
	for (int i = 0; i < ap_ammo_count && i < (int)json.size(); ++i)
		ap_state.max_ammo_start[i] = json[i].asInt();
}

void f_ammo_add(std::string json_blob)
{
	Json::Value json = AP_ReadJson(json_blob);
	for (int i = 0; i < ap_ammo_count && i < (int)json.size(); ++i)
		ap_state.max_ammo_add[i] = json[i].asInt();
}

void f_itemclr();
void f_itemrecv(int64_t item_id, bool notify_player);
void f_locrecv(int64_t loc_id);
void f_locinfo(std::vector<AP_NetworkItem> loc_infos);
void f_deathlink(std::string source, std::string cause);
void f_energylink(std::string json_blob);
int load_state(); // returns nonzero if successful
void save_state();
void APSend(std::string msg);

static void ap_fake_item_msg(int item_id, const char *sender = NULL);
static void ap_energylink_pool_update(void);
static int64_t ap_energylink_simget(void);
static void ap_energylink_simset(int64_t value);

// ===== PWAD SUPPORT =========================================================
// All of these are loaded from json on game startup.
// The following are large tables of game data, usually auto-generated by ap_gen_tool,
// that are parsed in gamedata.cpp.

static level_select_storage_t level_select_screens; // index:screen_num<ap_levelselect_t>
static map_tweaks_storage_t map_tweak_list; // <int episode, <int map, <ap_maptweak_t>>>
static level_info_storage_t preloaded_level_info; // index:episode<index:map<ap_level_info_t>>
static location_types_storage_t preloaded_location_types; // <int doomednum>
static location_table_storage_t preloaded_location_table; // <int episode, <int map, <int index, int64_t ap_id>>>
static item_table_storage_t preloaded_item_table; // <int64_t ap_id, ap_item_t>
static type_sprites_storage_t preloaded_type_sprites; // <int doomednum, std::string sprite_lump_name>
static rename_lumps_storage_t lump_remap_list; // <std::string file, std::vector<remap_entry_t>>
static obituary_storage_t obituary_list; // std::vector<obituary_t>
static energylink_shop_storage_t energylink_shop_items; // std::vector<int>

// All valid level index structures, for easier iteration.
static std::vector<ap_level_index_t> idx_all_levels;
static std::vector<ap_level_index_t> idx_avail_levels;

// ----------------------------------------------------------------------------

// Returns difference between versions based on strings.
// Negative means version passed in is older, positive means it's newer.
// Zero means unknown or no difference.
int ap_compare_version(const char *version)
{
	static int our_version = 0;
	int major, minor, revision;

	if (!our_version)
	{
		our_version = -1;
		if (sscanf(PACKAGE_VERSION, "%3d.%3d.%3d", &major, &minor, &revision) != 3)
			printf("warning: Couldn't parse PACKAGE_VERSION ('%s') as a version string.\n"
				"Version comparisons will be ignored.\n",
				PACKAGE_VERSION);
		else
			our_version = ((major*1000000) + (minor*1000) + (revision));
	}

	if (!version || !version[0] || our_version < 0)
		return 0;
	if (sscanf(version, "%3d.%3d.%3d", &major, &minor, &revision) != 3)
	{
		printf("warning: Ignoring invalid min_version ('%s').\n", version);
		return 0;
	}

	int their_version = ((major*1000000) + (minor*1000) + (revision));
	return their_version - our_version;
}

// Returns true if the complevel given is supported, false otherwise.
int ap_complevel_supported(int complevel)
{
	switch (complevel)
	{
		// Supported by default
		case -1: return true; // Engine defaults
		case  0: return true; // v1.2
		case  1: return true; // v1.666
		case  2: return true; // v1.9
		case  3: return true; // Ultimate Doom
		case  4: return true; // Final Doom

		// Extensions that may be supported in the future
		case  9: return false; // Boom-compatible
		case 11: return false; // MBF-compatible
		case 21: return false; // MBF21 (okay, this one is REALLY unlikely)

		default: return false; // Unknown complevel
	}
}

static Json::Value open_defs(const char *defs_file)
{
	APZipReader *world = APZipReader_FetchFromCache(":world:");
	APZipFile *f = APZipReader_GetFile(world, defs_file);
	if (!f)
	{
		printf("Definitions file '%s' is missing...\n", defs_file);
		return Json::nullValue;
	}

	Json::Value json = AP_ReadJson(f->data, f->size);
	if (json.isNull())
		printf("Failed to initialize game definitions\n");
	return json;
}

// Returns positive on successful load, 0 for failure.
int ap_preload_defs_for_game(const char *game_name)
{
	ap_world_info = ap_get_world(game_name);
	if (!ap_world_info)
	{
		printf("APDOOM: No valid apworld for the game '%s' exists.\n    Currently available games are:\n", game_name);
		const ap_worldinfo_t **games_list = ap_list_worlds();
		for (int i = 0; games_list[i]; ++i)
			printf("    - '%s' -> %s\n", games_list[i]->shortname, games_list[i]->fullname);
		return 0;
	}

	if (!ap_load_world(ap_world_info->shortname))
		return 0;

	if (ap_compare_version(ap_world_info->min_version) > 0)
	{
		printf("APDOOM: This world requires Archipelago Doom %s. This is version %s.\n",
			ap_world_info->min_version, PACKAGE_VERSION);
		return 0;
	}

	// Compatibility level support check.
	// Anything below 4 is either "engine defaults" or one of the vanilla games.
	if (!ap_complevel_supported(ap_world_info->complevel))
	{
		std::string complevel_name = "Unknown";
		switch (ap_world_info->complevel)
		{
			case 9:  complevel_name = "Boom-compatible"; break;
			case 11: complevel_name = "MBF-compatible";  break;
			case 21: complevel_name = "MBF21";           break;
			default: complevel_name = "Unknown";         break;
		}
		printf("APDOOM: This world requires compatibility level %d (%s),\n"
		       "which is not supported by this version of Archipelago Doom.\n",
		       ap_world_info->complevel, complevel_name.c_str());
		return 0;
	}


	Json::Value defs_json = open_defs(ap_world_info->definitions);
	if (defs_json.isNull())
		return 0;

	{ // Recognize supported IWADs, and set up game info for them automatically.
		std::string iwad_name = std::string(ap_world_info->iwad);
		if (iwad_name == "HERETIC.WAD")
			ap_base_game = ap_game_t::heretic;
		else if (iwad_name == "DOOM.WAD" || iwad_name == "CHEX.WAD" || iwad_name == "chex3v.wad")
			ap_base_game = ap_game_t::doom;
		else // All others are Doom 2 based, I think?
			ap_base_game = ap_game_t::doom2;
	}

	if (!json_parse_location_types(defs_json["ap_location_types"], preloaded_location_types)
		|| !json_parse_type_sprites(defs_json["type_sprites"], preloaded_type_sprites)
		|| !json_parse_item_table(defs_json["item_table"], preloaded_item_table)
		|| !json_parse_location_table(defs_json["location_table"], preloaded_location_table)
		|| !json_parse_level_info(defs_json["level_info"], preloaded_level_info)
		|| !json_parse_map_tweaks(defs_json["map_tweaks"], map_tweak_list)
		|| !json_parse_level_select(defs_json["level_select"], level_select_screens)
		|| !json_parse_rename_lumps(defs_json["rename_lumps"], lump_remap_list)
		|| !json_parse_energylink_shop(defs_json["energy_link_shop"], energylink_shop_items)
		|| !json_parse_game_info(defs_json["game_info"], ap_game_info)
		|| !json_parse_obituaries(defs_json["game_info"]["obituaries"], obituary_list)
	)
	{
		printf("APDOOM: Errors occurred while loading \"%s\".\n", game_name);
		return 0;
	}

	// Make list of ap_level_index_t structures for easier iteration
	for (int ep = 0; ep < (int)preloaded_level_info.size(); ++ep)
		for (int map = 0; map < (int)preloaded_level_info[ep].size(); ++map)
			idx_all_levels.emplace_back(ap_level_index_t{ep, map});
	idx_all_levels.emplace_back(ap_level_index_t{-1, -1});

#ifdef BACKWARDS_COMPATIBILITY_1_2_0
	if ((ap_backwards_compatibility = ap_world_info->is_backcompat_world))
	{
		printf("Emulating the behavior of Archipelago Doom 1.2.0.\n");
		json_parse_check_sanity(defs_json["check_sanity"], suppressed_locations);
	}
#endif

	return 1;
} 

// ----------------------------------------------------------------------------

const ap_worldinfo_t *ap_loaded_world_info(void)
{
	return ap_world_info;
}

int ap_is_location_type(int doom_type)
{
	return (int)preloaded_location_types.count(doom_type);
}

ap_levelselect_t *ap_get_level_select_info(unsigned int ep)
{
	if (ep >= level_select_screens.size())
		return NULL;
	return &level_select_screens[ep];
}

ap_level_index_t *ap_get_all_levels(void)
{
	return idx_all_levels.data();
}

ap_level_index_t *ap_get_available_levels(void)
{
	return idx_avail_levels.data();
}

// ----------------------------------------------------------------------------

// These are used to do iteration with ap_get_map_tweaks
static ap_level_index_t gmt_level;
static allowed_tweaks_t gmt_type_mask = TWEAK_END;
static unsigned int gmt_i = 0;

void ap_init_map_tweaks(ap_level_index_t idx, allowed_tweaks_t type_mask)
{
	// If map isn't present (has no tweaks), do nothing.
	// Also do nothing if AP functions are disabled.
	if (ap_game_mode == GAMEMODE_DISABLED
		|| map_tweak_list.count(idx.ep) == 0
		|| map_tweak_list[idx.ep].count(idx.map) == 0)
	{
		gmt_type_mask = TWEAK_END;
		return;
	}

	gmt_i = 0;
	gmt_level = idx;
	gmt_type_mask = type_mask;
}

ap_maptweak_t *ap_get_map_tweaks()
{
	if (gmt_type_mask != TWEAK_END)
	{
		std::vector<ap_maptweak_t> &tweak_list = map_tweak_list[gmt_level.ep][gmt_level.map];
		while (gmt_i < tweak_list.size())
		{
			ap_maptweak_t *tweak = &tweak_list[gmt_i++];
			if ((tweak->type & TWEAK_TYPE_MASK) != gmt_type_mask)
				continue;
			return tweak;
		}
		// Tweak list over, set sentinel value
		gmt_type_mask = TWEAK_END;
	}
	return NULL;
}

// ----------------------------------------------------------------------------
// Keeping these getter functions around makes management easier.

static std::vector<std::vector<ap_level_info_t>>& get_level_info_table()
{
	return preloaded_level_info;
}

static const std::map<int64_t, ap_item_t>& get_item_type_table()
{
	return preloaded_item_table;
}

static const std::map<int /* ep */, std::map<int /* map */, std::map<int /* index */, int64_t /* loc id */>>>& get_location_table()
{
	return preloaded_location_table;
}

const char* get_weapon_name(int weapon)
{
	return (weapon >= 0 && weapon < ap_weapon_count) ? ap_game_info.weapons[weapon].name : "UNKNOWN";
}

const char* get_ammo_name(int weapon)
{
	return (weapon >= 0 && weapon < ap_ammo_count) ? ap_game_info.ammo_types[weapon].name : "UNKNOWN";
}

const ap_item_t* ap_get_item(int item_id)
{
	const auto& item_it = preloaded_item_table.find(item_id);
	return (item_it != preloaded_item_table.end() ? &item_it->second : NULL);
}

const char* ap_get_sprite(int doom_type)
{
	const auto& sprite_it = preloaded_type_sprites.find(doom_type);
	return (sprite_it != preloaded_type_sprites.end() ? sprite_it->second.c_str() : NULL);
}

// ============================================================================


int ap_get_map_count(int ep)
{
	--ep;
	auto& level_info_table = get_level_info_table();
	if (ep < 0 || ep >= (int)level_info_table.size()) return -1;
	return (int)level_info_table[ep].size();
}


int ap_total_check_count(const ap_level_info_t *level_info)
{
	return level_info->true_check_count;
}


int ap_is_location_checked(ap_level_index_t idx, int index)
{
	auto level_state = ap_get_level_state(idx);
	for (int i = 0; i < level_state->check_count; ++i)
	{
		if (level_state->checks[i] == index) return true;
	}
	return false;
}


ap_level_info_t* ap_get_level_info(ap_level_index_t idx)
{
	auto& level_info_table = get_level_info_table();
	if (idx.ep < 0 || idx.ep >= (int)level_info_table.size()) return nullptr;
	if (idx.map < 0 || idx.map >= (int)level_info_table[idx.ep].size()) return nullptr;
	return &level_info_table[idx.ep][idx.map];
}


ap_level_state_t* ap_get_level_state(ap_level_index_t idx)
{
	return &ap_state.level_states[idx.ep * max_map_count + idx.map];
}


std::string string_to_hex(const char* str)
{
    static const char hex_digits[] = "0123456789ABCDEF";

	std::string out;
	std::string in = str;

    out.reserve(in.length() * 2);
    for (unsigned char c : in)
    {
        out.push_back(hex_digits[c >> 4]);
        out.push_back(hex_digits[c & 15]);
    }

    return out;
}


void recalc_max_ammo()
{
	for (int i = 0; i < ap_ammo_count; ++i)
	{
		const int recalc_max = ap_state.max_ammo_start[i]
		    + (ap_state.max_ammo_add[i] * ap_state.player_state.capacity_upgrades[i]);

		ap_state.player_state.max_ammo[i] = (recalc_max > 999) ? 999 : recalc_max;
	}
}

int validate_doom_location(ap_level_index_t idx, int index)
{
    ap_level_info_t* level_info = ap_get_level_info(idx);
    if (index >= level_info->thing_count) return 0;
	if (level_info->thing_infos[index].location_id <= 0) return 0;
	if (suppressed_locations.count(level_info->thing_infos[index].location_id)) return 0;
    return 1;
}

static void make_init_file(const char *contents)
{
	if (!ap_settings.temp_init_file)
		return;
	std::ofstream file(ap_settings.temp_init_file);
	if (file.is_open())
		file << contents;
}


static void set_save_path(std::string seed_name)
{
	if (ap_settings.save_dir != NULL)
		ap_save_path = ap_settings.save_dir;
	else
		ap_save_path = std::filesystem::current_path() / "save";

	bool is_numerical_seed = (seed_name.find_first_not_of("0123456789") == std::string::npos);
	ap_seed_string = (is_numerical_seed ? "AP_" : "") + seed_name + "_" + string_to_hex(ap_player_name.c_str());
	ap_save_path /= ap_world_info->shortname;
	ap_save_path /= ap_seed_string;
	ap_seed_name = seed_name;

	// Create a directory where saves will go for this AP seed.
#if defined(_WIN32) && defined(__GNUC__)
	printf("APDOOM: Save directory: %ls\n", ap_save_path.c_str());
#elif defined(_WIN32)
	printf("APDOOM: Save directory: %ws\n", ap_save_path.c_str());
#else
	printf("APDOOM: Save directory: %s\n", ap_save_path.c_str());
#endif
	std::filesystem::create_directories(ap_save_path);
}


int apdoom_init(ap_settings_t* settings)
{
#if 0 // If there's an invalid memory access being done here, I want to find it.
	ap_notification_icons.reserve(4096); // 1MB. A bit exessive, but I got a crash with invalid strings and I cannot figure out why. Let's not take any chances...
#endif
	memset(&ap_state, 0, sizeof(ap_state));

	settings->game = ap_world_info->apname;
	if (ap_base_game == ap_game_t::heretic)
	{
		ap_weapon_count = 9;
		ap_ammo_count = 6;
		ap_powerup_count = 9;
		ap_inventory_count = 14;
	}
	else // Doom or Doom 2, both use the same variables here
	{
		ap_weapon_count = 9;
		ap_ammo_count = 4;
		ap_powerup_count = 6;
		ap_inventory_count = 0;
	}

	const auto& level_info_table = get_level_info_table();
	ap_episode_count = (int)level_info_table.size();
	max_map_count = 0; // That's really the map count
	for (const auto& episode_level_info : level_info_table)
	{
		max_map_count = std::max(max_map_count, (int)episode_level_info.size());
	}

	ap_state.level_states = new ap_level_state_t[ap_episode_count * max_map_count];
	ap_state.episodes = new int[ap_episode_count];
	ap_state.player_state.powers = new int[ap_powerup_count];
	ap_state.player_state.weapon_owned = new int[ap_weapon_count];
	ap_state.player_state.ammo = new int[ap_ammo_count];
	ap_state.player_state.max_ammo = new int[ap_ammo_count];
	ap_state.player_state.inventory = ap_inventory_count ? new ap_inventory_slot_t[ap_inventory_count] : nullptr;

	memset(ap_state.level_states, 0, sizeof(ap_level_state_t) * ap_episode_count * max_map_count);
	memset(ap_state.episodes, 0, sizeof(int) * ap_episode_count);
	memset(ap_state.player_state.powers, 0, sizeof(int) * ap_powerup_count);
	memset(ap_state.player_state.weapon_owned, 0, sizeof(int) * ap_weapon_count);
	memset(ap_state.player_state.ammo, 0, sizeof(int) * ap_ammo_count);
	memset(ap_state.player_state.max_ammo, 0, sizeof(int) * ap_ammo_count);
	if (ap_inventory_count)
		memset(ap_state.player_state.inventory, 0, sizeof(ap_inventory_slot_t) * ap_inventory_count);

	ap_state.player_state.health = ap_game_info.start_health;
	ap_state.player_state.armor_points = ap_game_info.start_armor;
	ap_state.player_state.armor_type = 1;

	ap_state.player_state.ready_weapon = 1;
	ap_state.player_state.weapon_owned[0] = 1; // Fist
	ap_state.player_state.weapon_owned[1] = 1; // Pistol
	ap_state.player_state.ammo[0] = ap_game_info.weapons[1].start_ammo; // Clip

	// Ammo capacity management
	ap_state.max_ammo_start = new int[ap_ammo_count];
	ap_state.max_ammo_add = new int[ap_ammo_count];
	ap_state.player_state.capacity_upgrades = new int[ap_ammo_count];

	// default to regular max ammos for games without custom max ammo set
	for (int i = 0; i < ap_ammo_count; ++i)
	{
		ap_state.max_ammo_start[i] = ap_game_info.ammo_types[i].max_ammo;
		ap_state.max_ammo_add[i] = ap_game_info.ammo_types[i].max_ammo;
	}
	memset(ap_state.player_state.capacity_upgrades, 0, sizeof(int) * ap_ammo_count);
	recalc_max_ammo();

	// initialize checked location lists
	for (ap_level_index_t *idx = ap_get_all_levels(); idx->ep != -1; ++idx)
	{
		auto level_state = ap_get_level_state(*idx);

		level_state->max_check_count = ap_get_level_info(*idx)->check_count + 1;
		level_state->checks = new int64_t[level_state->max_check_count];
		for (int k = 0; k < level_state->max_check_count; ++k)
			level_state->checks[k] = -1;
	}

	ap_settings = *settings;
	ap_game_mode = ap_settings.gamemode;
	initial_timestamp = (int64_t)time(NULL);

	if (ap_settings.override_skill)
		ap_state.difficulty = ap_settings.skill;
	if (ap_settings.override_monster_rando)
		ap_state.random_monsters = ap_settings.monster_rando;
	if (ap_settings.override_item_rando)
		ap_state.random_items = ap_settings.item_rando;
	if (ap_settings.override_music_rando)
		ap_state.random_music = ap_settings.music_rando;
	if (ap_settings.override_flip_levels)
		ap_state.flip_levels = ap_settings.flip_levels;
	if (ap_settings.override_reset_level_on_death)
		ap_state.reset_level_on_death = ap_settings.reset_level_on_death;

	switch (ap_game_mode)
	{
	case GAMEMODE_DISABLED: // Disabling behaviors for demo play, etc
		// Do the barest minimum init impossible.
		for (int ep = 0; ep < ap_episode_count; ++ep)
			ap_state.episodes[ep] = 1;

		ap_player_name = "";
		ap_seed_string = "";
		ap_save_path = ".";
		break;

	case GAMEMODE_PRACTICE: // Practice game, no connection
		printf("APDOOM: Initializing Game: \"%s\", Practice Mode\n", settings->game);

		// Select all episodes.
		for (int ep = 0; ep < ap_episode_count; ++ep)
			ap_state.episodes[ep] = 1;

		// We know all levels will be enabled, so we can unlock them all here.
		// In practice + debug, lock all maps (to debug the level select)
		for (ap_level_index_t *idx = ap_get_all_levels(); idx->ep != -1; ++idx)
		{
			auto level_state = ap_get_level_state(*idx);
			level_state->unlocked = (ap_debug_mode ? 0 : 1);
			level_state->has_map = 1;
		}

		ap_player_name = "Player";

		srand((unsigned int)time(NULL));
		ap_seed_string = "practmp_" + std::to_string(rand());
		ap_save_path = std::filesystem::current_path() / ap_seed_string;
		std::filesystem::create_directories(ap_save_path);

		// If debugging, enable EnergyLink menus.
		if (ap_debug_mode)
		{
			f_energylink("1");
			ap_energylink_simset(10000 * AP_ENERGYLINK_RATIO);
		}
		break;

	case GAMEMODE_OFFLINE:
		printf("APDOOM: Initializing Game: \"%s\", Offline, Seed: %s\n", settings->game, settings->ip);
		{
			APZipReader *seedfile = APZipReader_FromFile(settings->ip);
			if (!seedfile)
			{
				printf("APDOOM: File does not exist or is not readable.\n");
				make_init_file("FileNotFound");
				return 0;
			}
			APZipFile *manifest_file = APZipReader_GetFile(seedfile, "archipelago.json");
			APZipFile *locations_file = APZipReader_GetFile(seedfile, "locations.dat");
			APZipFile *slotdata_file = APZipReader_GetFile(seedfile, "slot_data.json");

			// Every file is necessary, bail if anything's missing
			if (!manifest_file || !locations_file || !slotdata_file)
			{
				printf("APDOOM: The given seed file does not contain valid data, redownload and try again.\n");
				make_init_file("InvalidSeed");
				return 0;
			}

			// JSON structures inside of the .apdoom seed file.
			Json::Value manifest = AP_ReadJson(manifest_file->data, manifest_file->size);
			Json::Value slotdata = AP_ReadJson(slotdata_file->data, slotdata_file->size);
			Json::Value locations = AP_ReadObfuscatedJson(locations_file->data, locations_file->size);
			APZipReader_Close(seedfile);

			// Bail if any object is the wrong type, we're missing expected fields
			if (!manifest.isObject() || !slotdata.isObject() || !locations.isArray()
				|| !manifest.isMember("player_name") || !manifest.isMember("seed_name") || !manifest.isMember("game")
				|| !slotdata.isMember("episodes") || !slotdata.isMember("goal"))
			{
				printf("APDOOM: The given seed file does not contain valid data, redownload and try again.\n");
				make_init_file("InvalidSeed");
				return 0;
			}
			else if (manifest["game"].asString() != ap_world_info->apname)
			{
				printf("APDOOM: A valid seed file was loaded, but was for a different game.\n"
					   "Please use the correct game (%s) to load this seed file.\n", manifest["game"].asCString());
				make_init_file("InvalidGame");
				return 0;
			}

			ap_player_name = manifest["player_name"].asString();
			ap_race_mode = manifest["is_race"].asBool();
			set_save_path(manifest["seed_name"].asString());

			// Giant ugly block of emulating receiving slot data from the server
			if (slotdata.isMember("difficulty"))           f_difficulty(slotdata["difficulty"].asInt());
			if (slotdata.isMember("reset_level_on_death")) f_reset_level_on_death(slotdata["reset_level_on_death"].asInt());
			if (slotdata.isMember("random_monsters"))      f_random_monsters(slotdata["random_monsters"].asInt());
			if (slotdata.isMember("random_pickups"))       f_random_items(slotdata["random_pickups"].asInt());
			if (slotdata.isMember("random_music"))         f_random_music(slotdata["random_music"].asInt());
			if (slotdata.isMember("flip_levels"))          f_flip_levels(slotdata["flip_levels"].asInt());
			if (slotdata.isMember("goal"))                 f_goal(AP_DumpJson(slotdata["goal"]));
			if (slotdata.isMember("suppressed_locations")) f_suppressed_locations(AP_DumpJson(slotdata["suppressed_locations"]));
			if (slotdata.isMember("episodes"))             f_episodes(AP_DumpJson(slotdata["episodes"]));
			if (slotdata.isMember("ammo_start"))           f_ammo_start(AP_DumpJson(slotdata["ammo_start"]));
			if (slotdata.isMember("ammo_add"))             f_ammo_add(AP_DumpJson(slotdata["ammo_add"]));
			if (slotdata.isMember("energy_link"))          f_energylink(AP_DumpJson(slotdata["energy_link"]));

			// Calculate player's max ammo now that we know their ammo capacity settings.
			recalc_max_ammo();

			int state_loaded = load_state();
			for (auto &location : locations)
			{
				int64_t loc_id = location[0].asInt64();
				int64_t item_id = location[2].asInt64();
				int flags = location[1].asInt();

				if (loc_id < 0)
				{
					// This is a starting inventory item! Grant it immediately.
					if (state_loaded)
						continue;
					ap_fake_item_msg(item_id, "Archipelago");
					f_itemrecv(item_id, true);
				}
				else
				{
					// This is a regular item, mark where it's supposed to go.
					offline_location_info.insert({loc_id, item_id});
					if (flags & 1)
						ap_progressive_locations.insert(loc_id);
				}
			}
			ap_was_connected = true;
		}
		break;

	case GAMEMODE_ONLINE:
		printf("APDOOM: Initializing Game: \"%s\", Server: %s, Slot: %s\n", settings->game, settings->ip, settings->player_name);

		// Old versions of the Doom II APWorld did not put goal in slotdata at all.
		// This means f_goal never gets called for those slots.
		detected_old_apworld = true;

		AP_NetworkVersion version = {0, 6, 8};
		AP_SetClientVersion(&version);
		AP_Init(ap_settings.ip, ap_settings.game, ap_settings.player_name, ap_settings.passwd);
		AP_SetDeathLinkSupported(ap_settings.force_deathlink_off ? false : true);
		AP_SetDeathLinkRecvCallback(f_deathlink);
		AP_SetItemClearCallback(f_itemclr);
		AP_SetItemRecvCallback(f_itemrecv);
		AP_SetLocationCheckedCallback(f_locrecv);
		AP_SetLocationInfoCallback(f_locinfo);
		AP_RegisterSlotDataRawCallback("goal", f_goal);
		AP_RegisterSlotDataIntCallback("difficulty", f_difficulty);
		AP_RegisterSlotDataIntCallback("reset_level_on_death", f_reset_level_on_death);
		AP_RegisterSlotDataIntCallback("random_monsters", f_random_monsters);
		AP_RegisterSlotDataIntCallback("random_pickups", f_random_items);
		AP_RegisterSlotDataIntCallback("random_music", f_random_music);
#ifdef BACKWARDS_COMPATIBILITY_1_2_0
		if (ap_backwards_compatibility)
		{
			AP_RegisterSlotDataIntCallback("check_sanity", f_check_sanity);
			AP_RegisterSlotDataIntCallback("episode1", f_episode1);
			AP_RegisterSlotDataIntCallback("episode2", f_episode2);
			AP_RegisterSlotDataIntCallback("episode3", f_episode3);
			AP_RegisterSlotDataIntCallback("episode4", f_episode4);
			AP_RegisterSlotDataIntCallback("episode5", f_episode5);
			AP_RegisterSlotDataIntCallback("ammo1start", f_ammo1start);
			AP_RegisterSlotDataIntCallback("ammo2start", f_ammo2start);
			AP_RegisterSlotDataIntCallback("ammo3start", f_ammo3start);
			AP_RegisterSlotDataIntCallback("ammo4start", f_ammo4start);
			AP_RegisterSlotDataIntCallback("ammo5start", f_ammo5start);
			AP_RegisterSlotDataIntCallback("ammo6start", f_ammo6start);
			AP_RegisterSlotDataIntCallback("ammo1add", f_ammo1add);
			AP_RegisterSlotDataIntCallback("ammo2add", f_ammo2add);
			AP_RegisterSlotDataIntCallback("ammo3add", f_ammo3add);
			AP_RegisterSlotDataIntCallback("ammo4add", f_ammo4add);
			AP_RegisterSlotDataIntCallback("ammo5add", f_ammo5add);
			AP_RegisterSlotDataIntCallback("ammo6add", f_ammo6add);
		}
		else
		{
#endif
			AP_RegisterSlotDataRawCallback("suppressed_locations", f_suppressed_locations);
			AP_RegisterSlotDataRawCallback("episodes", f_episodes);
			AP_RegisterSlotDataRawCallback("ammo_start", f_ammo_start);
			AP_RegisterSlotDataRawCallback("ammo_add", f_ammo_add);
#ifdef BACKWARDS_COMPATIBILITY_1_2_0
		}
#endif
		AP_RegisterSlotDataRawCallback("energy_link", f_energylink);
		if (ap_base_game != ap_game_t::heretic)
			AP_RegisterSlotDataIntCallback("flip_levels", f_flip_levels);
		AP_Start();

		// Block DOOM until connection succeeded or failed
		auto start_time = std::chrono::steady_clock::now();
		while (!ap_was_connected)
		{
			switch (AP_GetConnectionStatus())
			{
			case AP_ConnectionStatus::Connected:
				// Connected, but not authenticated. Likely fetching datapackages.
				break;
			case AP_ConnectionStatus::Authenticated:
			{
#ifdef BACKWARDS_COMPATIBILITY_1_2_0
				if (detected_old_apworld && ap_backwards_compatibility)
				{
					if (!ap_settings.override_monster_rando && ap_state.random_monsters >= 2)
						++ap_state.random_monsters; // Move past "same type" that didn't exist
					if (!ap_settings.override_item_rando && ap_state.random_items >= 2)
						++ap_state.random_items; // Move past "same type" that didn't exist
				}
				else if (ap_backwards_compatibility)
				{
					printf("APDOOM: You are trying to connect to a 2.0 slot with 1.2.0 backwards compatibility.\n");
					printf("  Please use the regular (beta) world.\n");
					make_init_file("IncompatibleVersion");
					return 0;
				}
				else
#endif
				if (detected_old_apworld)
				{
					printf("APDOOM: Older versions of the APWorld are not supported.\n");
					printf("  Please use APDOOM 1.2.0 to connect to this slot.\n");
					make_init_file("OldWorldVersion");
					return 0;
				}

				printf("APDOOM: Authenticated\n");
				AP_GetRoomInfo(&ap_room_info);

				// If debugging, print detailed room info.
				if (ap_debug_mode)
				{
					printf("APDOOM: Room Info:\n");
					printf("  Network Version: %i.%i.%i\n", ap_room_info.version.major, ap_room_info.version.minor, ap_room_info.version.build);
					printf("  Tags:\n");
					for (const auto& tag : ap_room_info.tags)
						printf("    %s\n", tag.c_str());
					printf("  Password required: %s\n", ap_room_info.password_required ? "true" : "false");
					printf("  Permissions:\n");
					for (const auto& permission : ap_room_info.permissions)
						printf("    %s = %i:\n", permission.first.c_str(), permission.second);
					printf("  Hint cost: %i\n", ap_room_info.hint_cost);
					printf("  Location check points: %i\n", ap_room_info.location_check_points);
					printf("  Data package checksums:\n");
					for (const auto& kv : ap_room_info.datapackage_checksums)
						printf("    %s = %s:\n", kv.first.c_str(), kv.second.c_str());
					printf("  Seed name: %s\n", ap_room_info.seed_name.c_str());
					printf("  Time: %f\n", ap_room_info.time);
				}

				ap_player_name = ap_settings.player_name;
				set_save_path(ap_room_info.seed_name);

				// Calculate player's max ammo now that we know their ammo capacity settings.
				// We want load_state to be able to override this though, because the server could potentially lag and
				// not process our Sync immediately. Loading max ammo from the ap state handles that brief period.
				recalc_max_ammo();

				load_state();

				// Ask the server for race mode state.
				race_mode_request.key = "_read_race_mode";
				race_mode_request.type = AP_DataType::Int;
				race_mode_request.value = &ap_race_mode;
				AP_GetServerData(&race_mode_request);

				ap_was_connected = true;
				break;
			}
			case AP_ConnectionStatus::ConnectionRefused:
				switch (AP_GetErrorType())
				{
				default:
					printf("APDOOM: Failed to connect to server, check your connection settings.\n");
					make_init_file("ConnectFailed");
					break;

				case AP_ErrorType::InvalidSlot:
					printf("APDOOM: Server reports slot name is invalid.\n"
					       "Check your player name and connection settings.\n");
					make_init_file("InvalidSlot");
					break;

				case AP_ErrorType::InvalidGame:
					printf("APDOOM: Server reports slot name is valid, but is playing a different game.\n"
					       "Check your player name and connection settings.\n");
					make_init_file("InvalidGame");
					break;

				case AP_ErrorType::IncompatibleVersion:
					printf("APDOOM: Server reports your version is incompatible with the server.\n"
					       "You may need to update APDoom.\n");
					make_init_file("IncompatibleVersion");
					break;

				case AP_ErrorType::InvalidPassword:
					printf("APDOOM: Server reports your password is invalid, check for typos and try again.\n");
					make_init_file("InvalidPassword");
					break;
				}
				return 0;
			default:
				// Not connected yet, check for timeout.
				if (std::chrono::steady_clock::now() - start_time > std::chrono::seconds(10))
				{
					printf("APDOOM: Failed to connect to server (timeout 10s), check your connection settings.\n");
					make_init_file("ConnectFailed");
					return 0;
				}
				break;
			}
			if (!ap_was_connected)
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
		break;
	} // switch (ap_game_mode)

	// ------------------------------------------------------------------------
	// At this point, we are ready to play and know our settings.
	// Make sure our game state is set up appropriately.

	// If none episode is selected, select the first one.
	int ep_count = 0;
	for (int i = 0; i < ap_episode_count; ++i)
		if (ap_state.episodes[i])
			ep_count++;
	if (!ep_count)
	{
		printf("APDOOM: No episode selected, selecting episode 1\n");
		ap_state.episodes[0] = 1;
	}

	// We can now set the available level list properly, because we now know it.
	for (ap_level_index_t *idx = ap_get_all_levels(); idx->ep != -1; ++idx)
	{
		if (ap_state.episodes[idx->ep])
			idx_avail_levels.push_back(*idx);
	}
	idx_avail_levels.emplace_back(ap_level_index_t{-1, -1});

#ifdef BACKWARDS_COMPATIBILITY_1_2_0
	if (ap_backwards_compatibility && ap_state.goal > 0)
	{
		// Mimic "complete boss levels" for Doom 1 and Heretic
		ap_state.goal_level_list = new ap_level_index_t[6]; // 5 episodes + terminator

		ap_state.goal_level_count = 0;
		for (ap_level_index_t *idx = ap_get_available_levels(); idx->ep != -1; ++idx)
		{
			if (idx->map + 1 == 8)
			{
				ap_state.goal_level_list[ap_state.goal_level_count].ep = idx->ep;
				ap_state.goal_level_list[ap_state.goal_level_count].map = idx->map;
				++ap_state.goal_level_count;
			}
		}
		ap_state.goal_level_list[ap_state.goal_level_count].ep = -1;
		ap_state.goal_level_list[ap_state.goal_level_count].map = -1;
	}
#endif

	// Set up true check counts now
	for (ap_level_index_t *idx = ap_get_all_levels(); idx->ep != -1; ++idx)
	{
		auto level_info = ap_get_level_info(*idx);
		level_info->true_check_count = level_info->check_count;

		for (int k = 0; k < level_info->thing_count; ++k)
		{
			if (suppressed_locations.count(level_info->thing_infos[k].location_id))
				--level_info->true_check_count;
		}
	}

	// Randomly flip levels based on the seed
	if (ap_state.flip_levels == 1)
	{
		printf("APDOOM: All levels flipped\n");
		for (ap_level_index_t *idx = ap_get_all_levels(); idx->ep != -1; ++idx)
			ap_get_level_state(*idx)->flipped = 1;
	}
	else if (ap_state.flip_levels == 2)
	{
		printf("APDOOM: Levels randomly flipped\n");
		ap_srand(31337);
		for (ap_level_index_t *idx = ap_get_all_levels(); idx->ep != -1; ++idx)
			ap_get_level_state(*idx)->flipped = ap_rand() % 2;
	}

	{ // Music Shuffle
		std::vector<int> music_pool;
		int track = 0;

		// Map original music to every level to start
		for (ap_level_index_t *idx = ap_get_all_levels(); idx->ep != -1; ++idx)
			ap_get_level_state(*idx)->music = ap_get_level_info(*idx)->music;

		switch (ap_state.random_music)
		{
		case 1: // Shuffle selected only
			for (ap_level_index_t *idx = ap_get_available_levels(); idx->ep != -1; ++idx)
				music_pool.push_back(ap_get_level_state(*idx)->music);
			goto post_init_music;
		case 2: // Shuffle all music
			for (ap_level_index_t *idx = ap_get_all_levels(); idx->ep != -1; ++idx)
				music_pool.push_back(ap_get_level_state(*idx)->music);
			goto post_init_music;
		default:
			break;

		post_init_music:
			ap_srand(67890);
			ap_shuffle(music_pool.data(), music_pool.size());

			printf("APDOOM: Random Music:\n");
			for (ap_level_index_t *idx = ap_get_available_levels(); idx->ep != -1; ++idx)
			{
				const int mus = music_pool[track++];
				ap_get_level_state(*idx)->music = mus;
				printf("  E%2i M%2i: %s\n", idx->ep + 1, idx->map + 1, music_id_to_name(mus));
			}
		}
	}

	// Scout locations to see which are progressive
	if (ap_game_mode != GAMEMODE_ONLINE)
	{
		// Do no action when offline.
	}
	else if (ap_progressive_locations.empty())
	{
		std::set<int64_t> location_scouts;

		const auto& loc_table = get_location_table();
		for (const auto& kv1 : loc_table)
		{
			if (!ap_state.episodes[kv1.first - 1])
				continue;
			for (const auto& kv2 : kv1.second)
			{
				for (const auto& kv3 : kv2.second)
				{
					if (kv3.first == -1) continue;

					if (validate_doom_location({kv1.first - 1, kv2.first - 1}, kv3.first))
					{
						location_scouts.insert(kv3.second);
					}
				}
			}
		}
		
		printf("APDOOM: Scouting for %i locations...\n", (int)location_scouts.size());
		AP_SendLocationScouts(location_scouts, 0);

		// Wait for location infos
		auto start_time = std::chrono::steady_clock::now();
		while (ap_progressive_locations.empty())
		{
			apdoom_update();
		
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			if (std::chrono::steady_clock::now() - start_time > std::chrono::seconds(10))
			{
				printf("APDOOM: Timeout waiting for LocationScouts. 10s\n  Do you have a VPN active?\n  Checks will all look non-progression.");
				break;
			}
		}
	}
	else
	{
		printf("APDOOM: Scout locations cached loaded\n");
	}
	
	if (ap_game_mode != GAMEMODE_DISABLED)
		printf("APDOOM: Initialized\n");
	ap_initialized = true;
	make_init_file("OK");
	return 1;
}


void apdoom_shutdown(int is_error)
{
	// Demo playback can cause this function to be called multiple times.
	// Don't actually try to shut things down multiple times if this happens.
	static int times_shutdown = 0;
	if (times_shutdown++) return;

	if (is_error)
	{
		// Reset the player to the level select for save safety.
		ap_state.ep = 0;
		ap_state.map = 0;
	}

	if (ap_was_connected)
		save_state();
	if (ap_game_mode == GAMEMODE_ONLINE)
		AP_Shutdown();

	// May as well clean up after ourselves
	deallocate_level_select(level_select_screens);
	deallocate_level_info(preloaded_level_info);
}


void apdoom_save_state()
{
	if (ap_was_connected)
		save_state();
}


static void json_get_int(const Json::Value& json, int& out_or_default)
{
	if (json.isInt())
		out_or_default = json.asInt();
}


static void json_get_bool_or(const Json::Value& json, int& out_or_default)
{
	if (json.isInt())
		out_or_default |= json.asInt();
}


const char* get_power_name(int weapon)
{
	switch (weapon)
	{
		case 0: return "Invulnerability";
		case 1: return "Strength";
		case 2: return "Invisibility";
		case 3: return "Hazard suit";
		case 4: return "Computer area map";
		case 5: return "Infrared";
		default: return "UNKNOWN";
	}
}


int load_state()
{
	printf("APDOOM: Load state\n");

	std::ifstream f(ap_save_path / "apstate.json");
	if (!f.is_open())
	{
		printf("  None found.\n");
		return 0; // Could be no state yet, that's fine
	}
	Json::Value json;
	try
	{
		f >> json;
	}
	catch (...)
	{
		f.close();
		printf("  Error loading state.\n");
		return 0;
	}

	f.close();

	if (json.get("_game_mode", GAMEMODE_ONLINE) != ap_game_mode)
	{
		printf("  State is for the wrong game mode; ignoring.\n");
		return 0;
	}

	initial_timestamp = json.get("launcher_data", Json::objectValue).get("_initial_timestamp", 0).asInt64();
	if (!initial_timestamp)
		initial_timestamp = (int64_t)time(NULL);

	// Player state
	json_get_int(json["player"]["health"], ap_state.player_state.health);
	json_get_int(json["player"]["armor_points"], ap_state.player_state.armor_points);
	json_get_int(json["player"]["armor_type"], ap_state.player_state.armor_type);
	json_get_int(json["player"]["ready_weapon"], ap_state.player_state.ready_weapon);
	json_get_int(json["player"]["kill_count"], ap_state.player_state.kill_count);
	json_get_int(json["player"]["item_count"], ap_state.player_state.item_count);
	json_get_int(json["player"]["secret_count"], ap_state.player_state.secret_count);
	for (int i = 0; i < ap_powerup_count; ++i)
		json_get_int(json["player"]["powers"][i], ap_state.player_state.powers[i]);
	for (int i = 0; i < ap_weapon_count; ++i)
		json_get_bool_or(json["player"]["weapon_owned"][i], ap_state.player_state.weapon_owned[i]);
	for (int i = 0; i < ap_ammo_count; ++i)
	{
		json_get_int(json["player"]["ammo"][i], ap_state.player_state.ammo[i]);

		// Only load max ammos from save if we haven't synced our items yet!
		// Otherwise we may be overwriting more up-to-date data.
		if (!ap_items_synced)
			json_get_int(json["player"]["max_ammo"][i], ap_state.player_state.max_ammo[i]);		
	}
	for (int i = 0; i < ap_inventory_count; ++i)
	{
		const auto& inventory_slot = json["player"]["inventory"][i];
		json_get_int(inventory_slot["type"], ap_state.player_state.inventory[i].type);
		json_get_int(inventory_slot["count"], ap_state.player_state.inventory[i].count);
	}

	printf("  Player State:\n");
	printf("    Health %i:\n", ap_state.player_state.health);
	printf("    Armor points %i:\n", ap_state.player_state.armor_points);
	printf("    Armor type %i:\n", ap_state.player_state.armor_type);
	printf("    Ready weapon: %s\n", get_weapon_name(ap_state.player_state.ready_weapon));
	printf("    Kill count %i:\n", ap_state.player_state.kill_count);
	printf("    Item count %i:\n", ap_state.player_state.item_count);
	printf("    Secret count %i:\n", ap_state.player_state.secret_count);
	printf("    Active powerups:\n");
	for (int i = 0; i < ap_powerup_count; ++i)
		if (ap_state.player_state.powers[i])
			printf("    %s\n", get_power_name(i));
	printf("    Owned weapons:\n");
	for (int i = 0; i < ap_weapon_count; ++i)
		if (ap_state.player_state.weapon_owned[i])
			printf("      %s\n", get_weapon_name(i));
	printf("    Ammo:\n");
	for (int i = 0; i < ap_ammo_count; ++i)
		printf("      %s = %i / %i\n", get_ammo_name(i),
			ap_state.player_state.ammo[i],
			ap_state.player_state.max_ammo[i]);

	// Level states
	for (int i = 0; i < ap_episode_count; ++i)
	{
		int map_count = ap_get_map_count(i + 1);
		for (int j = 0; j < map_count; ++j)
		{
			auto level_state = ap_get_level_state(ap_level_index_t{i, j});
			Json::Value &json_level = json["episodes"][i][j];

			// Backwards compatibility ignored: Rely on server state to update old keys values
			Json::Value json_keys = json_level.get("keys", Json::arrayValue);
			for (int key = 0; key < 6; ++key)
				json_get_bool_or(json_keys[key], level_state->keys[key]);

			json_get_bool_or(json_level["completed"], level_state->completed);
			json_get_bool_or(json_level["has_map"], level_state->has_map);
			json_get_bool_or(json_level["unlocked"], level_state->unlocked);
			json_get_bool_or(json_level["special"], level_state->special);
			// We don't save checks or check_count -- server state is treated as authoritative
		}
	}

	// Item queue
	for (const auto& item_id_json : json["item_queue"])
	{
		ap_item_queue.push_back(item_id_json.asInt64());
	}

	json_get_int(json["ep"], ap_state.ep);
	printf("  Enabled episodes: ");
	int first = 1;
	for (int i = 0; i < ap_episode_count; ++i)
	{
		json_get_int(json["enabled_episodes"][i], ap_state.episodes[i]);
		if (ap_state.episodes[i])
		{
			if (!first) printf(", ");
			first = 0;
			printf("%i", i + 1);
		}
	}
	printf("\n");
	json_get_int(json["map"], ap_state.map);
	printf("  Episode: %i\n", ap_state.ep);
	printf("  Map: %i\n", ap_state.map);

	// Gamemode-dependent fields
	if (ap_game_mode == GAMEMODE_ONLINE)
	{
		for (const auto& prog_json : json["progressive_locations"])
		{
			ap_progressive_locations.insert(prog_json.asInt64());
		}
	}
	else if (ap_game_mode == GAMEMODE_OFFLINE)
	{
		ap_energylink_simset(json["energy_link"].asInt64());

		// Replay locations and items to restore our state
		for (const auto& loc_id_json : json["server_log"]["checked_locations"])
			f_locrecv(loc_id_json.asInt64());
		for (const auto& item_id_json : json["server_log"]["received_items"])
			f_itemrecv(item_id_json.asInt64(), false);
	}
	
	json_get_bool_or(json["victory"], ap_state.victory);
	printf("  Victory state: %s\n", ap_state.victory ? "true" : "false");
	return 1;
}


static Json::Value serialize_level(int ep, int map)
{
	auto level_state = ap_get_level_state(ap_level_index_t{ep - 1, map - 1});

	Json::Value json_level;

	Json::Value json_keys(Json::arrayValue);
	for (int key = 0; key < 6; ++key)
		json_keys.append(level_state->keys[key]);
	json_level["keys"] = json_keys;

	json_level["completed"] = level_state->completed;
	json_level["has_map"] = level_state->has_map;
	json_level["unlocked"] = level_state->unlocked;
	json_level["special"] = level_state->special;
	// We don't save checks or check_count -- server state is treated as authoritative

	return json_level;
}


void save_state()
{
	if (ap_game_mode == GAMEMODE_PRACTICE || ap_game_mode == GAMEMODE_DISABLED)
		return; // Don't save state for practice, or if disabled.

	Json::Value json;
	json["_game_mode"] = ap_game_mode;

	// Connection info
	Json::Value json_launchdata;
	json_launchdata["_last_timestamp"] = (int64_t)time(NULL);
	json_launchdata["_initial_timestamp"] = initial_timestamp;

	if (ap_settings.extra_args)
		json_launchdata["extra_args"] = ap_settings.extra_args;

	Json::Value json_override(Json::objectValue);
	if (ap_settings.override_skill)
		json_override["skill"] = ap_settings.skill + 1; // This matches the -skill parameter.
	if (ap_settings.override_monster_rando)
		json_override["monster_rando"] = ap_settings.monster_rando;
	if (ap_settings.override_item_rando)
		json_override["item_rando"] = ap_settings.item_rando;
	if (ap_settings.override_music_rando)
		json_override["music_rando"] = ap_settings.music_rando;
	if (ap_settings.override_flip_levels)
		json_override["flip_levels"] = ap_settings.flip_levels;
	if (ap_settings.override_reset_level_on_death)
		json_override["reset_level_on_death"] = ap_settings.reset_level_on_death;
	if (ap_settings.force_deathlink_off)
		json_override["no_deathlink"] = 1;
	json_launchdata["overrides"] = json_override;

	json_launchdata["game"] = ap_settings.game;
	json_launchdata["seed_name"] = ap_seed_name;
	json_launchdata["is_race"] = ap_race_mode;

	if (ap_game_mode == GAMEMODE_ONLINE)
	{
		json_launchdata["address"] = ap_settings.ip;
		json_launchdata["slot_name"] = ap_settings.player_name;
		json_launchdata["server_pass"] = ap_settings.passwd;
	}
	else
	{
		json_launchdata["slot_name"] = ap_player_name;
		json_launchdata["seed_path"] = ap_settings.ip;		
	}

	json["launcher_data"] = json_launchdata;

	// Player state
	Json::Value json_player;
	json_player["health"] = ap_state.player_state.health;
	json_player["armor_points"] = ap_state.player_state.armor_points;
	json_player["armor_type"] = ap_state.player_state.armor_type;
	json_player["ready_weapon"] = ap_state.player_state.ready_weapon;
	json_player["kill_count"] = ap_state.player_state.kill_count;
	json_player["item_count"] = ap_state.player_state.item_count;
	json_player["secret_count"] = ap_state.player_state.secret_count;

	Json::Value json_powers(Json::arrayValue);
	for (int i = 0; i < ap_powerup_count; ++i)
		json_powers.append(ap_state.player_state.powers[i]);
	json_player["powers"] = json_powers;

	Json::Value json_weapon_owned(Json::arrayValue);
	for (int i = 0; i < ap_weapon_count; ++i)
		json_weapon_owned.append(ap_state.player_state.weapon_owned[i]);
	json_player["weapon_owned"] = json_weapon_owned;

	Json::Value json_ammo(Json::arrayValue);
	for (int i = 0; i < ap_ammo_count; ++i)
		json_ammo.append(ap_state.player_state.ammo[i]);
	json_player["ammo"] = json_ammo;

	Json::Value json_max_ammo(Json::arrayValue);
	for (int i = 0; i < ap_ammo_count; ++i)
		json_max_ammo.append(ap_state.player_state.max_ammo[i]);
	json_player["max_ammo"] = json_max_ammo;

	Json::Value json_inventory(Json::arrayValue);
	for (int i = 0; i < ap_inventory_count; ++i)
	{
		if (ap_state.player_state.inventory[i].type == 9) // Don't include wings to player inventory, they are per level
			continue;
		Json::Value json_inventory_slot;
		json_inventory_slot["type"] = ap_state.player_state.inventory[i].type;
		json_inventory_slot["count"] = ap_state.player_state.inventory[i].count;
		json_inventory.append(json_inventory_slot);
	}
	json_player["inventory"] = json_inventory;

	json["player"] = json_player;

	// Level states
	Json::Value json_episodes(Json::arrayValue);
	for (int i = 0; i < ap_episode_count; ++i)
	{
		Json::Value json_levels(Json::arrayValue);
		int map_count = ap_get_map_count(i + 1);
		for (int j = 0; j < map_count; ++j)
		{
			json_levels.append(serialize_level(i + 1, j + 1));
		}
		json_episodes.append(json_levels);
	}
	json["episodes"] = json_episodes;

	// Item queue
	Json::Value json_item_queue(Json::arrayValue);
	for (auto item_id : ap_item_queue)
	{
		json_item_queue.append(item_id);
	}
	json["item_queue"] = json_item_queue;

	json["ep"] = ap_state.ep;
	for (int i = 0; i < ap_episode_count; ++i)
		json["enabled_episodes"][i] = ap_state.episodes[i] ? true : false;
	json["map"] = ap_state.map;

	json["victory"] = ap_state.victory;

	json["version"] = APDOOM_VERSION_FULL_TEXT;

	// Gamemode-dependent fields
	if (ap_game_mode == GAMEMODE_ONLINE)
	{
		// Progression items (So we don't scout everytime we connect)
		for (auto loc_id : ap_progressive_locations)
		{
			json["progressive_locations"].append(loc_id);
		}
	}
	else if (ap_game_mode == GAMEMODE_OFFLINE)
	{ 
		json["energy_link"] = ap_energylink_simget();

		// Location data is always loaded from the seed file so we don't save it here.
		// We *are* the server, though, so we need to save checked location IDs like it would
		Json::Value json_checked(Json::arrayValue);
		for (int64_t location_id : log_checked_locations)
			json_checked.append(location_id);

		// Same for received items, so we can replay them on load
		Json::Value json_received(Json::arrayValue);
		for (int64_t item_id : log_received_items)
			json_received.append(item_id);

		json["server_log"] = Json::objectValue;
		json["server_log"]["checked_locations"] = json_checked;
		json["server_log"]["received_items"] = json_received;
	}


	std::ofstream f(ap_save_path / "apstate.json");
	if (!f.is_open())
	{
		printf("Failed to save AP state.\n");
#if WIN32
		MessageBoxA(nullptr, "Failed to save player state. That's bad.", "Error", MB_OK);
#endif
		return; // Ok that's bad. we won't save player state
	}
	f << json;
}


void f_itemclr()
{
	// This gets called when (re)connecting to the server.
	// Any items that we need to keep track of, that can be collected multiple times,
	// need to be cleared out here; otherwise, we will double count them on reconnect.
	memset(ap_state.player_state.capacity_upgrades, 0, sizeof(int) * ap_ammo_count);
}


static const std::map<int, int> doom_keys_map = {{5, 0}, {40, 3}, {6, 1}, {39, 4}, {13, 2}, {38, 5}};
static const std::map<int, int> heretic_keys_map = {{80, 0}, {73, 1}, {79, 2}};


const std::map<int, int>& get_keys_map()
{
	switch (ap_base_game)
	{
		default: // Indeterminate state? Default to Doom 1
		case ap_game_t::doom: return doom_keys_map;
		case ap_game_t::doom2: return doom_keys_map;
		case ap_game_t::heretic: return heretic_keys_map;
	}
}


int get_map_doom_type()
{
	switch (ap_base_game)
	{
		default: // Indeterminate state? Default to Doom 1
		case ap_game_t::doom: return 2026;
		case ap_game_t::doom2: return 2026;
		case ap_game_t::heretic: return 35;
	}
}


// Crispy Doom can handle the SSG in Doom 1 if the sprites exist for it, so allow it.
static const std::map<int, int> doom_weapons_map = {{2001, 2}, {2002, 3}, {2003, 4}, {2004, 5}, {2006, 6}, {2005, 7}, {82, 8}};
static const std::map<int, int> heretic_weapons_map = {{2005, 7}, {2001, 2}, {53, 3}, {2003, 5}, {2002, 6}, {2004, 4}};


const std::map<int, int>& get_weapons_map()
{
	switch (ap_base_game)
	{
		default: // Indeterminate state? Default to Doom 1
		case ap_game_t::doom: return doom_weapons_map;
		case ap_game_t::doom2: return doom_weapons_map;
		case ap_game_t::heretic: return heretic_weapons_map;
	}
}


std::string get_exmx_name(const std::string& name)
{
	auto pos = name.find_first_of('(');
	if (pos == std::string::npos) return name;
	return name.substr(pos);
}


// Split from f_itemrecv so that the item queue can call it without side-effects
// This handles everything that requires us be in game, notification icons included
static void process_received_item(int64_t item_id)
{
	const auto& item_type_table = get_item_type_table();
	auto it = item_type_table.find(item_id);
	if (it == item_type_table.end())
		return; // Skip -- This is probably redundant, but whatever

	ap_item_t item = it->second;
	std::string notif_text;

	// If the item has an associated episode/map, note that
	if (item.ep != -1)
	{
		ap_level_index_t idx = {item.ep - 1, item.map - 1};
		ap_level_info_t* level_info = ap_get_level_info(idx);

		notif_text = get_exmx_name(level_info->name);
	}

	// Give item to in-game player
	int given = ap_settings.give_item_callback(item.doom_type, item.ep, item.map);

	// Add notification icon
	const char *sprite = ap_get_sprite(item.doom_type);
	if (sprite)
	{
		ap_notification_icon_t notif;
		snprintf(notif.sprite, 9, "%s", sprite);
		notif.t = 0;
		notif.text[0] = '\0'; // For now
		if (notif_text != "")
		{
			snprintf(notif.text, 40, "%s", notif_text.c_str());
		}
		notif.xf = AP_NOTIF_SIZE / 2 + AP_NOTIF_PADDING;
		notif.yf = -200.0f + AP_NOTIF_SIZE / 2;
		notif.state = AP_NOTIF_STATE_PENDING;
		notif.velx = 0.0f;
		notif.vely = 0.0f;
		notif.oldx = notif.x = (int)notif.xf;
		notif.oldy = notif.y = (int)notif.yf;
		notif.disabled = !given;
		ap_notification_icons.push_back(notif);
	}
}

void f_itemrecv(int64_t item_id, bool notify_player)
{
	if (!notify_player) // Notify is only false upon receiving a sync packet.
		ap_items_synced = true;
	if (ap_game_mode == GAMEMODE_OFFLINE) // Save item receive order when we have no server to remind us
		log_received_items.push_back(item_id);

	const auto& item_type_table = get_item_type_table();
	auto it = item_type_table.find(item_id);
	if (it == item_type_table.end())
		return; // Skip
	ap_item_t item = it->second;

	ap_level_index_t idx = {item.ep - 1, item.map - 1};
	auto level_state = ap_get_level_state(idx);

	// Backpack?
	if (item.doom_type == 8)
	{
		for (int i = 0; i < ap_ammo_count; ++i)
			++ap_state.player_state.capacity_upgrades[i];
		recalc_max_ammo();
	}

	// Single ammo capacity upgrade?
	if (item.doom_type >= 65001 && item.doom_type <= 65006)
	{
		int ammo_num = item.doom_type - 65001;
		if (ammo_num < ap_ammo_count)
			++ap_state.player_state.capacity_upgrades[ammo_num];
		recalc_max_ammo();
	}

	// Key?
	const auto& keys_map = get_keys_map();
	auto key_it = keys_map.find(item.doom_type);
	if (key_it != keys_map.end())
		level_state->keys[key_it->second] = 1;

	// Weapon?
	const auto& weapons_map = get_weapons_map();
	auto weapon_it = weapons_map.find(item.doom_type);
	if (weapon_it != weapons_map.end())
		ap_state.player_state.weapon_owned[weapon_it->second] = 1;

	// Map?
	if (item.doom_type == get_map_doom_type())
		level_state->has_map = 1;

	// Level unlock?
	if (item.doom_type == -1)
		level_state->unlocked = 1;

	// Level complete?
	if (item.doom_type == -2)
		level_state->completed = 1;

	// Ignore inventory items, the game will add them up

	if (!notify_player) return;

	if (!ap_is_in_game)
		ap_item_queue.push_back(item_id);
	else
		process_received_item(item_id);
}


bool find_location(int64_t loc_id, int &ep, int &map, int &index)
{
	ep = -1;
	map = -1;
	index = -1;

	const auto& loc_table = get_location_table();
	for (const auto& loc_map_table : loc_table)
	{
		for (const auto& loc_index_table : loc_map_table.second)
		{
			for (const auto& loc_index : loc_index_table.second)
			{
				if (loc_index.second == loc_id)
				{
					ep = loc_map_table.first;
					map = loc_index_table.first;
					index = loc_index.first;
					break;
				}
			}
			if (ep != -1) break;
		}
		if (ep != -1) break;
	}
	return (ep > 0);
}


void f_locrecv(int64_t loc_id)
{
	// Track locations the server says are checked
	log_checked_locations.insert(loc_id);

	// Find where this location is
	int ep = -1;
	int map = -1;
	int index = -1;
	if (!find_location(loc_id, ep, map, index))
	{
		printf("APDOOM: In f_locrecv, loc id not found: %i\n", (int)loc_id);
		return; // Loc not found
	}

	ap_level_index_t idx = {ep - 1, map - 1};

	// Make sure we didn't already check it
	if (ap_is_location_checked(idx, index)) return;
	if (index < 0) return;

	auto level_state = ap_get_level_state(idx);
	level_state->checks[level_state->check_count++] = index;

	if (level_state->check_count >= level_state->max_check_count)
		printf("APDOOM: In f_locrecv: more checks made than expected. this WILL write out of bounds, please report this\n");
}


void f_locinfo(std::vector<AP_NetworkItem> loc_infos)
{
	for (const auto& loc_info : loc_infos)
	{
		if (loc_info.flags & 1)
			ap_progressive_locations.insert(loc_info.location);
	}
}


const char* apdoom_get_save_dir()
{
	static std::string local_save_path = ap_save_path.string();
	return local_save_path.c_str();
}


void apdoom_remove_save_dir(void)
{
	if (ap_game_mode != GAMEMODE_PRACTICE || ap_seed_string.substr(0, 8) != "practmp_")
		return; // Don't attempt to remove anything that isn't a practice save
	// We don't support redirecting temp saves, so this shouldn't be able to do anything nasty.
	std::filesystem::remove_all(ap_save_path);
}


void apdoom_check_location(ap_level_index_t idx, int index)
{
	int64_t id = 0;
	const auto& loc_table = get_location_table();

	auto it1 = loc_table.find(idx.ep + 1);
	if (it1 == loc_table.end()) return;

	auto it2 = it1->second.find(idx.map + 1);
	if (it2 == it1->second.end()) return;

	auto it3 = it2->second.find(index);
	if (it3 == it2->second.end()) return;

	id = it3->second;
	if (suppressed_locations.count(id) || log_checked_locations.count(id))
		return; // Server says we shouldn't check, either suppressed or already done

	switch (ap_game_mode)
	{
		case GAMEMODE_ONLINE:
		{
			AP_SendItem(id);
			// No further operations -- we wait until AP tells us
			// f_locrecv() will get called by APCpp
		}
		break;

		case GAMEMODE_OFFLINE:
		{
			f_locrecv(id);

			if (!offline_location_info.count(id))
				return; // No item placed there

			int64_t item_id = offline_location_info[id];
			ap_fake_item_msg(item_id);
			f_itemrecv(item_id, true);
		}
		break;

		default: // GAMEMODE_PRACTICE, GAMEMODE_DISABLED
		{
			int64_t item_id;

			f_locrecv(id);

			// Get the item that's supposed to be in that location.
			ap_level_info_t* level_info = ap_get_level_info(idx);
			if (index == -1) // Complete location for level
				item_id = 99999;
			else
				item_id = level_info->thing_infos[index].doom_type;

			// If it exists in the item table already, great.
			// If not, append the episode and map numbers and try again.
			const auto& item_type_table = get_item_type_table();
			if (!item_type_table.count(item_id))
			{
				item_id += (idx.ep + 1) * 10'000'000;
				item_id += (idx.map + 1) * 100'000;
			}

			// Send the item to ourselves as if we were playing.
			if (item_type_table.count(item_id))
			{
				ap_fake_item_msg(item_id);
				f_itemrecv(item_id, true);
			}
		}
		break;
	}
}


int apdoom_is_location_progression(ap_level_index_t idx, int index)
{
	const auto& loc_table = get_location_table();

	auto it1 = loc_table.find(idx.ep + 1);
	if (it1 == loc_table.end()) return 0;

	auto it2 = it1->second.find(idx.map + 1);
	if (it2 == it1->second.end()) return 0;

	auto it3 = it2->second.find(index);
	if (it3 == it2->second.end()) return 0;

	int64_t id = it3->second;

	return (int)ap_progressive_locations.count(id);
}

void apdoom_complete_level(ap_level_index_t idx)
{
	//if (ap_state.level_states[ep - 1][map - 1].completed) return; // Already completed
    ap_get_level_state(idx)->completed = 1;
    if (ap_game_mode != GAMEMODE_DISABLED)
		apdoom_check_location(idx, -1); // -1 is complete location
}


// Attempt to make level index; failure is a possibility
ap_level_index_t ap_try_make_level_index(int gameepisode, int gamemap)
{
	// For PWAD support: Level info struct has gameepisode/gamemap, don't make assumptions
	const auto& table = get_level_info_table();
	for (int ep = 0; ep < (int)table.size(); ++ep)
	{
		for (int map = 0; map < (int)table[ep].size(); ++map)
		{
			if (table[ep][map].game_episode == gameepisode && table[ep][map].game_map == gamemap)
				return {ep, map};
		}
	}
	return {-1, -1};
}

// For when failure can't be a possibility due to array access; default to episode 1 map 1
ap_level_index_t ap_make_level_index(int gameepisode, int gamemap)
{
	ap_level_index_t idx = ap_try_make_level_index(gameepisode, gamemap);
	if (idx.ep == -1)
	{
		printf("APDOOM: Episode %d, Map %d isn't in the Archipelago level table!\n", gameepisode, gamemap);
		return {0, 0};
	}
	return idx;
}

int ap_index_to_ep(ap_level_index_t idx)
{
	const auto& table = get_level_info_table();
	return table[idx.ep][idx.map].game_episode;
}


int ap_index_to_map(ap_level_index_t idx)
{
	const auto& table = get_level_info_table();
	return table[idx.ep][idx.map].game_map;
}


void apdoom_check_victory()
{
	if (ap_state.victory)
	{
		// Silently resend victory state, just in case connection got dropped as we actually won
		if (ap_game_mode == GAMEMODE_ONLINE)
			AP_StoryComplete();
		return;
	}

	int complete_level_count = 0;

	switch (ap_state.goal)
	{
	case 4: // Count and specific levels
	case 3: // Specific levels
	case 2: // Random levels
		for (int i = 0; ap_state.goal_level_list[i].ep != -1; ++i)
		{
			if (!ap_get_level_state(ap_state.goal_level_list[i])->completed)
				return;
		}
		if (ap_state.goal != 4)
			break;
		// fall through
	case 1: // Some count of levels
		for (int ep = 0; ep < ap_episode_count; ++ep)
		{
			if (!ap_state.episodes[ep]) continue;
		
			const int map_count = ap_get_map_count(ep + 1);
			for (int map = 0; map < map_count; ++map)
			{
				if (ap_get_level_state(ap_level_index_t{ep, map})->completed)
					++complete_level_count;
			}
		}
		if (complete_level_count < ap_state.goal_level_count)
			return;
		break;
	default: // All levels
		for (int ep = 0; ep < ap_episode_count; ++ep)
		{
			if (!ap_state.episodes[ep]) continue;
		
			const int map_count = ap_get_map_count(ep + 1);
			for (int map = 0; map < map_count; ++map)
			{
				if (!ap_get_level_state(ap_level_index_t{ep, map})->completed)
					return;
			}
		}
		break;
	}

	ap_state.victory = 1;

	if (ap_game_mode == GAMEMODE_ONLINE)
		AP_StoryComplete();
	else
		printf("APDOOM: Your goal has been completed! Congratulations!\n");
	ap_settings.victory_callback();
}


void apdoom_send_message(const char* msg)
{
	if (ap_game_mode != GAMEMODE_ONLINE)
	{
		// Fake "send" the message
		std::string colored_msg = "~2" + std::string(ap_player_name) + ": " + msg;
		ap_settings.message_callback(colored_msg.c_str(), ap_messagefilter_t::MSGFILTER_PLAYERCHAT);
		return;
	}
	Json::Value say_packet;
	say_packet[0]["cmd"] = "Say";
	say_packet[0]["text"] = msg;
	Json::FastWriter writer;
	APSend(writer.write(say_packet));
}


const ap_notification_icon_t* ap_get_notification_icons(int* count)
{
	*count = (int)ap_notification_icons.size();
	return ap_notification_icons.data();
}


int ap_get_highest_episode()
{
	int highest = 0;
	for (int i = 0; i < ap_episode_count; ++i)
		if (ap_state.episodes[i])
			highest = i;
	return highest;
}


int ap_validate_doom_location(ap_level_index_t idx, int doom_type, int index)
{
	ap_level_info_t* level_info = ap_get_level_info(idx);
    if (index >= level_info->thing_count) return -1;
	if (level_info->thing_infos[index].doom_type != doom_type) return -1;
	if (level_info->thing_infos[index].location_id <= 0) return 0;
	if (suppressed_locations.count(level_info->thing_infos[index].location_id)) return 0;
    return 1;
}


/*
    black: "000000"
    red: "EE0000"
    green: "00FF7F"  # typically a location
    yellow: "FAFAD2"  # typically other slots/players
    blue: "6495ED"  # typically extra info (such as entrance)
    magenta: "EE00EE"  # typically your slot/player
    cyan: "00EEEE"  # typically regular item
    slateblue: "6D8BE8"  # typically useful item
    plum: "AF99EF"  # typically progression item
    salmon: "FA8072"  # typically trap item
    white: "FFFFFF"  # not used, if you want to change the generic text color change color in Label

    (byte *) &cr_none, // 0 (RED)
    (byte *) &cr_dark, // 1 (DARK RED)
    (byte *) &cr_gray, // 2 (WHITE) normal text
    (byte *) &cr_green, // 3 (GREEN) location
    (byte *) &cr_gold, // 4 (YELLOW) player
    (byte *) &cr_red, // 5 (RED, same as cr_none)
    (byte *) &cr_blue, // 6 (BLUE) extra info such as Entrance
    (byte *) &cr_red2blue, // 7 (BLUE) items
    (byte *) &cr_red2green // 8 (DARK EDGE GREEN)
*/
void apdoom_update()
{
	if (ap_initialized)
	{
		if (!ap_cached_messages.empty())
		{
			for (const auto& cached_msg : ap_cached_messages)
				ap_settings.message_callback(cached_msg.first.c_str(), cached_msg.second);
			ap_cached_messages.clear();
		}
	}

	while (AP_IsMessagePending())
	{
		AP_Message* msg = AP_GetLatestMessage();

		std::string colored_msg;
		ap_messagefilter_t filtertype = ap_messagefilter_t::MSGFILTER_NONE;

		switch (msg->type)
		{
			case AP_MessageType::Countdown:
			{
				AP_CountdownMessage* o_msg = static_cast<AP_CountdownMessage*>(msg);
				if (o_msg->text.find("Starting countdown") != std::string::npos)
					colored_msg = "~3" + std::to_string(o_msg->timer) + "~2 second countdown starting...";
				else if (o_msg->timer == 0)
					colored_msg = "~3GO!";
				// Otherwise colored_msg is left empty to not send a client message.

				// Yes, we have to handle a negative countdown.
				ap_countdown_timer = std::max(o_msg->timer, 0);
				ap_countdown_display = (o_msg->timer > 0 ? 35*10 : 35*3);
				break;
			}
			case AP_MessageType::ItemSend:
			{
				AP_ItemSendMessage* o_msg = static_cast<AP_ItemSendMessage*>(msg);
				colored_msg = "~9" + o_msg->item + "~2 was sent to ~4" + o_msg->recvPlayer;
				break;
			}
			case AP_MessageType::ItemRecv:
			{
				AP_ItemRecvMessage* o_msg = static_cast<AP_ItemRecvMessage*>(msg);
				colored_msg = "~2Received ~9" + o_msg->item + "~2 from ~4" + o_msg->sendPlayer;
				break;
			}
			case AP_MessageType::Hint:
			{
				AP_HintMessage* o_msg = static_cast<AP_HintMessage*>(msg);
				colored_msg = "~9" + o_msg->item + "~2 from ~4" + o_msg->sendPlayer + "~2 to ~4" + o_msg->recvPlayer + "~2 at ~3" + o_msg->location + (o_msg->checked ? " (Checked)" : " (Unchecked)");
				break;
			}
			default:
			{
				if (msg->printType == "Join" || msg->printType == "Part")
					filtertype = ap_messagefilter_t::MSGFILTER_JOINPART;
				else if (msg->printType == "TagsChanged")
					filtertype = ap_messagefilter_t::MSGFILTER_TAGCHANGE;
				else if (msg->printType == "Tutorial")
					filtertype = ap_messagefilter_t::MSGFILTER_TUTORIAL;
				else if (msg->printType == "Chat")
					filtertype = ap_messagefilter_t::MSGFILTER_PLAYERCHAT;
				else if (msg->printType == "ServerChat")
					filtertype = ap_messagefilter_t::MSGFILTER_SERVERCHAT;
				colored_msg = "~2" + msg->text;
				break;
			}
		}

		printf("APDOOM: %s\n", msg->text.c_str());

		if (!colored_msg.empty())
		{
			if (ap_initialized)
				ap_settings.message_callback(colored_msg.c_str(), filtertype);
			else
				ap_cached_messages.push_back({colored_msg, filtertype});
		}

		AP_ClearLatestMessage();
	}

	// Check if we're in game, then dequeue the items
	if (ap_is_in_game)
	{
		while (!ap_item_queue.empty())
		{
			auto item_id = ap_item_queue.front();
			ap_item_queue.erase(ap_item_queue.begin());
			process_received_item(item_id);
		}
	}

	// Update notification icons
	float previous_y = 2.0f;
	for (auto it = ap_notification_icons.begin(); it != ap_notification_icons.end();)
	{
		auto& notification_icon = *it;

		if (notification_icon.state == AP_NOTIF_STATE_PENDING && previous_y > -100.0f)
		{
			notification_icon.state = AP_NOTIF_STATE_DROPPING;
		}
		if (notification_icon.state == AP_NOTIF_STATE_PENDING)
		{
			++it;
			continue;
		}

		if (notification_icon.state == AP_NOTIF_STATE_DROPPING)
		{
			notification_icon.vely += 0.15f + (float)(ap_notification_icons.size() / 4) * 0.25f;
			if (notification_icon.vely > 8.0f) notification_icon.vely = 8.0f;
			notification_icon.yf += notification_icon.vely;
			if (notification_icon.yf >= previous_y - AP_NOTIF_SIZE - AP_NOTIF_PADDING)
			{
				notification_icon.yf = previous_y - AP_NOTIF_SIZE - AP_NOTIF_PADDING;
				notification_icon.vely *= -0.3f / ((float)(ap_notification_icons.size() / 4) * 0.05f + 1.0f);

				notification_icon.t += (int)ap_notification_icons.size() / 4 + 1; // Faster the more we have queued (4 can display on screen)
				if (notification_icon.t > 350 * 3 / 4) // ~7.5sec
				{
					notification_icon.state = AP_NOTIF_STATE_HIDING;
				}
			}
		}

		if (notification_icon.state == AP_NOTIF_STATE_HIDING)
		{
			notification_icon.velx -= 0.14f + (float)(ap_notification_icons.size() / 4) * 0.1f;
			notification_icon.xf += notification_icon.velx;
			if (notification_icon.xf < -AP_NOTIF_SIZE / 2)
			{
				it = ap_notification_icons.erase(it);
				continue;
			}
		}

		notification_icon.oldx = notification_icon.x;
		notification_icon.oldy = notification_icon.y;
		notification_icon.x = (int)notification_icon.xf;
		notification_icon.y = (int)notification_icon.yf;
		previous_y = notification_icon.yf;

		++it;
	}

	// Hide countdown timer after long enough.
	if (ap_countdown_display > 0 && --ap_countdown_display == 0)
		ap_countdown_timer = -1;

	ap_energylink_pool_update();
}

// Remote data per slot
void ap_remote_set(const char *key, int per_slot, int value)
{
	if (ap_game_mode != GAMEMODE_ONLINE)
		return;

	AP_SetServerDataRequest rq;
	if (per_slot)
		rq.key += "<Slot" + std::to_string(AP_GetPlayerID()) + ">";
	rq.key += key;
	rq.operations = { {"replace", &value} };
	rq.default_value = 0;
	rq.type = AP_DataType::Int;
	rq.want_reply = false;

	AP_SetServerData(&rq);
}

static void ap_fake_item_msg(int item_id, const char *sender)
{
	const auto& item_type_table = get_item_type_table();
	auto it = item_type_table.find(item_id);
	if (it == item_type_table.end())
		return;

	if (!sender)
		sender = ap_player_name.c_str();

	std::string msg = std::string("Received ") + it->second.name + " from " + sender;
	printf("APDOOM: %s\n", msg.c_str());

	std::string colored_msg = std::string("~2Received ~9") + it->second.name + "~2 from ~4" + sender;
	if (ap_initialized)
		ap_settings.message_callback(colored_msg.c_str(), ap_messagefilter_t::MSGFILTER_NONE);
	else
		ap_cached_messages.push_back({colored_msg, ap_messagefilter_t::MSGFILTER_NONE});
}

// ----------------------------------------------------------------------------
// Consistent randomness based on seed (xorshift64*)
static uint64_t xorshift_base = 0;
static uint64_t xorshift_seed = 1;

static uint64_t hash_seed(const char *str)
{
    uint64_t hash = 5381;
    int c;

    while ((c = *str++))
        hash = ((hash << 5) + hash) + c; /* hash * 33 + c */

    return hash;
}

void ap_srand(int hash)
{
	if (!xorshift_base)
		xorshift_base = hash_seed(ap_seed_string.c_str());

	xorshift_seed = xorshift_base;
	do {
		xorshift_seed += (hash * 19937) + 1;
	} while (!xorshift_seed);
}

unsigned int ap_rand(void)
{
	xorshift_seed ^= xorshift_seed << 17;
	xorshift_seed ^= xorshift_seed >> 31;
	xorshift_seed ^= xorshift_seed << 8;
	return (unsigned int)((xorshift_seed * 1181783497276652981LL) >> 32);
}

// Fisher-Yates shuffle of an array of ints of given length.
void ap_shuffle(int *arr, int len)
{
	int idx;
	for (int i = len - 1; i > 0; --i)
	{
		if ((idx = ap_rand() % (i + 1)) != i)
			std::swap(arr[idx], arr[i]);
	}
}

// ----------------------------------------------------------------------------
// Lump remapping
std::vector<remap_entry_t> *loaded_remap_table = nullptr;

void ap_init_remap(const char *filename)
{
	std::string lower_filename;
	for (size_t i = 0; i < strlen(filename); ++i)
		lower_filename += tolower((const unsigned char)filename[i]);

	loaded_remap_table = nullptr;
	if (lump_remap_list.count(lower_filename))
		loaded_remap_table = &lump_remap_list[lower_filename];
}

int ap_do_remap(char *lump_name)
{
	if (!loaded_remap_table)
		return false;
	for (remap_entry_t &remap : *loaded_remap_table)
	{
		if (remap.rename(lump_name))
			return true;
	}
	return false;
}

// ----------------------------------------------------------------------------
// DeathLink & Obituary tagging system

static std::string deathlink_message; // From the multiworld to us
static std::string deathlink_sent_msg; // From us to the multiworld
static std::set<std::string> upcoming_obit_tags; // List of obit tags and weights for upcoming death

void f_deathlink(std::string source, std::string cause)
{
	if (!cause.empty() && cause.find_first_not_of(' ') != std::string::npos)
		deathlink_message = cause;
	else
		deathlink_message = source + " killed you.";
	printf("APDOOM: Received death: %s\n", deathlink_message.c_str());
	deathlink_message = "~5" + deathlink_message;
}

void APDOOM_ObitTags_Clear(void)
{
	upcoming_obit_tags.clear();
	upcoming_obit_tags.insert("GENERIC");
}

void APDOOM_ObitTags_Add(const char *fmt, ...)
{
	static char buf[32];
	va_list args;

	va_start(args, fmt);
#if defined(WIN32) && _MSC_VER < 1400
	_vsnprintf(buf, 31, fmt, args);
#else
	vsnprintf(buf, 31, fmt, args);
#endif
	buf[31] = 0;
	va_end(args);

	upcoming_obit_tags.insert(buf);
}

const char *APDOOM_SendDeath()
{
	// Always show obituary messages in debug mode, to debug obit tags.
	// Also always show obituary messages if the user requested it.
	if (!ap_debug_mode && !ap_settings.always_show_obituaries)
	{
		if (ap_game_mode != GAMEMODE_ONLINE || !AP_DeathLinkEnabled())
			return NULL;
	}

	int best_score = -1;
	int cur_score = -1;
	deathlink_sent_msg = "%YOU% died."; // Default "GENERIC" text

	for (obituary_t& obit : obituary_list)
	{
		if ((cur_score = obit.score(upcoming_obit_tags)) > best_score)
		{
			best_score = cur_score;
			deathlink_sent_msg = obit.get_text();
		}
	}

	// If debugging, show tags related to a given death.
	if (ap_debug_mode)
	{
		bool first = true;
		printf("APDOOM: Obituary tags: ");
		for (const std::string &tag : upcoming_obit_tags)
		{
			if (tag == "GENERIC") continue;
			printf("%s%s", (first ? "" : ", "), tag.c_str());
			first = false;
		}
		printf("\n");
	}

	// We've gotten the best obituary, now put the player's name in there
    constexpr std::string_view pname_you{"%YOU%"};
    size_t pname_marker = deathlink_sent_msg.find(pname_you);
    if (pname_marker != std::string::npos)
        deathlink_sent_msg.replace(pname_marker, pname_you.size(), ap_player_name);

    if (ap_game_mode == GAMEMODE_ONLINE && AP_DeathLinkEnabled())
    {
		AP_DeathLinkSend(deathlink_sent_msg);
		printf("APDOOM: Sent death: %s\n", deathlink_sent_msg.c_str());
    }
    else
    {
		printf("APDOOM: Player died: %s\n", deathlink_sent_msg.c_str());    	
    }

	// Colorize before sending C-side.
	deathlink_sent_msg = "~5" + deathlink_sent_msg;
	return deathlink_sent_msg.c_str();
}

void APDOOM_ClearDeath()
{
	AP_DeathLinkClear();
}

const char *APDOOM_ReceiveDeath()
{
	if (AP_DeathLinkPending())
		return deathlink_message.c_str();
	return NULL;
}

// ----------------------------------------------------------------------------
// Save file reading (for launcher)
static std::vector<ap_savesettings_t> savedata_cache;
char memo_buffer[64 + 1];

const ap_savesettings_t *APDOOM_FindSaves(int *save_count)
{
	ap_savesettings_t tmp_savedata;
	bool insert;

	savedata_cache.clear();
	savedata_cache.reserve(16);

	const std::filesystem::path save_dir(std::filesystem::current_path() / "save");
	if (std::filesystem::is_directory(save_dir))
	{
		const ap_worldinfo_t **games_list = ap_list_worlds();
		for (int i = 0; games_list[i]; ++i)
		{
			const std::filesystem::path game_save_dir(save_dir / games_list[i]->shortname);
			if (!std::filesystem::is_directory(game_save_dir))
				continue;

			tmp_savedata.world = games_list[i];
			for (auto const &entry : std::filesystem::directory_iterator(game_save_dir))
			{
				if (!entry.is_directory())
					continue; // Not a directory?

				std::ifstream f(entry.path() / "apstate.json");
				if (!f.is_open())
					continue; // State json is missing or not openable

				insert = false;
				try
				{
					Json::Value json;
					f >> json;

					if (json["launcher_data"].isObject())
					{
						tmp_savedata.victory = json["victory"].asBool();
						tmp_savedata.game_mode = json.get("_game_mode", GAMEMODE_ONLINE).asInt();

						json = json["launcher_data"];
						tmp_savedata.last_timestamp = json["_last_timestamp"].asInt64();
						tmp_savedata.initial_timestamp = json["_initial_timestamp"].asInt64();
						tmp_savedata.is_race = json.get("is_race", false).asBool();
						snprintf(tmp_savedata.slot_name, 64 + 1, "%s", json["slot_name"].asCString());
						snprintf(tmp_savedata.seed_name, 64 + 1, "%s", json.get("seed_name", "").asCString());
						if (tmp_savedata.game_mode == GAMEMODE_ONLINE)
						{
							snprintf(tmp_savedata.address, 128 + 1, "%s", json["address"].asCString());
							snprintf(tmp_savedata.password, 128 + 1, "%s", json["server_pass"].asCString());
							tmp_savedata.seed_path[0] = 0;
						}
						else if (tmp_savedata.game_mode == GAMEMODE_OFFLINE)
						{
							snprintf(tmp_savedata.address, 128 + 1, "%s", "(offline seed)");
							tmp_savedata.password[0] = 0;
							snprintf(tmp_savedata.seed_path, 256 + 1, "%s", json["seed_path"].asCString());
						}
						else
							continue;
						snprintf(tmp_savedata.extra_cmdline, 256 + 1, "%s", json.get("extra_args", "").asCString());

						json = json.get("overrides", Json::objectValue);
						tmp_savedata.skill = json.get("skill", -1).asInt();
						tmp_savedata.monster_rando = json.get("monster_rando", -1).asInt();
						tmp_savedata.item_rando = json.get("item_rando", -1).asInt();
						tmp_savedata.music_rando = json.get("music_rando", -1).asInt();
						tmp_savedata.flip_levels = json.get("flip_levels", -1).asInt();
						tmp_savedata.reset_level = json.get("reset_level_on_death", -1).asInt();
						tmp_savedata.no_deathlink = json.get("no_deathlink", -1).asInt();

						insert = true;
					}
				}
				catch (...) {} // Don't include this save game.
				f.close();

				if (!insert)
					continue;

				std::string path_from_cwd = std::filesystem::relative(entry.path()).string();
				snprintf(tmp_savedata.path, 256 + 1, "%s", path_from_cwd.c_str());

				APDOOM_GetSaveMemo(&tmp_savedata);
				if (!memo_buffer[0])
				{
					time_t save_timestamp = (time_t)tmp_savedata.initial_timestamp;
					strftime(memo_buffer, 64 + 1, "%b %d %Y", localtime(&save_timestamp));
				}

				snprintf(tmp_savedata.description, 64 + 1, "%s%s: %s", 
					(tmp_savedata.game_mode == GAMEMODE_OFFLINE ? "\xA2" : ""),
					memo_buffer, tmp_savedata.slot_name);
				savedata_cache.emplace_back(tmp_savedata);
			}
		}
	}

	std::sort(savedata_cache.begin(), savedata_cache.end(),
		[](const ap_savesettings_t& a, const ap_savesettings_t& b) { return a.initial_timestamp > b.initial_timestamp; });

	*save_count = savedata_cache.size();
	savedata_cache.emplace_back(ap_savesettings_t{}).world = NULL;
	return savedata_cache.data();
}

const char *APDOOM_GetSaveMemo(const ap_savesettings_t *save)
{
	memset(memo_buffer, 0, sizeof(memo_buffer));

	std::ifstream f(std::filesystem::current_path() / save->path / "memo.txt");
	if (f.is_open())
		f.read(memo_buffer, 64);
	for (char *c = memo_buffer; *c; ++c)
		*c = (*c == '\n' ? ' ' : *c);
	return memo_buffer;
}

int APDOOM_SetSaveMemo(const ap_savesettings_t *save, const char *str)
{
	std::ofstream f(std::filesystem::current_path() / save->path / "memo.txt");
	if (!f.is_open())
		return 0;
	f << str;
	return 1;
}

int APDOOM_DeleteSave(const ap_savesettings_t *save)
{
	std::ifstream f(std::filesystem::current_path() / save->path / "apstate.json");
	if (!f.is_open())
		return 0;

	// Make completely sure we're deleting the right save.
	int confirm = 0;
	try
	{
		Json::Value json;
		f >> json;

		if (json["launcher_data"].isObject() &&
			json["launcher_data"]["_initial_timestamp"].asInt64() == save->initial_timestamp)
		{ confirm = 1; }
	}
	catch (...) { confirm = 0; }

	f.close();
	if (confirm)
		std::filesystem::remove_all(std::filesystem::current_path() / save->path);
	return confirm;
}

const ap_seedfileinfo_t* APDOOM_GetSeedFileInfo(const char *path)
{
	APZipReader *seedfile = APZipReader_FromFile(path);
	if (!seedfile)
		return NULL;

	APZipFile *manifest_file = APZipReader_GetFile(seedfile, "archipelago.json");
	APZipFile *locations_file = APZipReader_GetFile(seedfile, "locations.dat");
	APZipFile *slotdata_file = APZipReader_GetFile(seedfile, "slot_data.json");

	// Every file is necessary, bail if anything's missing
	if (!manifest_file || !locations_file || !slotdata_file)
	{
		APZipReader_Close(seedfile);
		return NULL;
	}

	Json::Value manifest = AP_ReadJson(manifest_file->data, manifest_file->size);
	Json::Value slotdata = AP_ReadJson(slotdata_file->data, slotdata_file->size);
	Json::Value locations = AP_ReadObfuscatedJson(locations_file->data, locations_file->size);
	APZipReader_Close(seedfile);

	// Bail if any object is the wrong type, or we're missing expected fields
	if (!manifest.isObject() || !slotdata.isObject() || !locations.isArray()
		|| !manifest.isMember("player_name") || !manifest.isMember("seed_name") || !manifest.isMember("game")
		|| !slotdata.isMember("episodes") || !slotdata.isMember("goal"))
	{
		return NULL;
	}

	static ap_seedfileinfo_t seedinfo;
	snprintf(seedinfo.player_name, 64 + 1, "%s", manifest["player_name"].asCString());
	snprintf(seedinfo.seed_name, 64 + 1, "%s", manifest["seed_name"].asCString());
	snprintf(seedinfo.game, 256 + 1, "%s", manifest["game"].asCString());
	seedinfo.is_race = manifest.get("is_race", false).asBool();
	return &seedinfo;
}

// ----------------------------------------------------------------------------
// EnergyLink support
static bool energylink_enabled = false;
static bool energylink_pause_takes = false;
static std::string energylink_pool = "";

static int64_t energylink_available = 0; // Total energy in pool.
static int64_t energylink_unsent_adds = 0; // Positive energy adjustment not sent to server yet
static int64_t energylink_unsent_takes = 0; // Negative energy adjustment not sent to server yet
static int64_t energylink_pending_item = 0;

static int energylink_send_period = 8 * 35;

void f_setreply(const AP_SetReply& setreply)
{
	if (!energylink_enabled || setreply.key != energylink_pool)
		return;
	std::string valuestr = (*(std::string*)setreply.value);

	if (valuestr[0] == '-')
	{
		energylink_available = 0;
	}
	else if (valuestr.find_first_of('e') != std::string::npos)
	{
		// The Json library does an automatic conversion to double, but we don't care;
		// if the value would be high enough to reach that point, we're over our max anyway.
		energylink_available = AP_ENERGYLINK_MAX;
	}
	else try
	{
		energylink_available = (int64_t)std::min(stoull(valuestr), (long long unsigned int)AP_ENERGYLINK_MAX);
	}
	catch (std::out_of_range &)
	{
		energylink_available = AP_ENERGYLINK_MAX;
	}
	catch (...)
	{
		energylink_available = 0;
	}

	//printf("EnergyLink updated, new energy credit total: %d\n", APDOOM_EnergyLink_DisplayEnergy());
	energylink_pause_takes = false;

	// If this is an EnergyLink message for sending an item, then catch that and "give" the item.
	if (!setreply.extra_data.empty()
		&& setreply.slot == AP_GetPlayerID() && setreply.uuid == std::to_string(AP_GetUUID()))
	{
		Json::Value json = AP_ReadJson(setreply.extra_data);
		int item_id = json.get("item", 0).asInt();

		if (item_id)
		{
			ap_fake_item_msg(item_id, "EnergyLink");
			f_itemrecv(item_id, true);
		}
	}
}

void f_energylink(std::string json_blob)
{
	std::string custom_pool;

	Json::Value json = AP_ReadJson(json_blob);
	if (json.isInt())
	{
		energylink_enabled = (json.asInt() > 0);
	}
	else if (json.isString())
	{
		energylink_enabled = true;
		custom_pool = json.asString();
	}

	if (energylink_enabled && ap_game_mode != GAMEMODE_ONLINE)
	{
		printf("APDOOM: EnergyLink simulation initialized.\n");
	}
	else if (energylink_enabled)
	{
		energylink_pool = "EnergyLink" + std::to_string(AP_GetPlayerTeam());
		if (!custom_pool.empty())
			energylink_pool += "(" + custom_pool + ")";
		AP_RegisterSetReplyCallback(f_setreply);

		// APCpp would try to set the default to {} (an object) if we asked it to. That's *bad*.
		AP_SetNotify(energylink_pool, AP_DataType::Raw, false);

		// So we need to do it ourself.
		std::string zero = "0";

		AP_SetServerDataRequest rq;
		rq.key = energylink_pool;
		rq.default_value = &zero;
		rq.type = AP_DataType::Raw;
		rq.want_reply = true;
		rq.operations = { {"default", &zero} };
		AP_SetServerData(&rq);

		printf("APDOOM: EnergyLink initialized. Pool: %s\n", energylink_pool.c_str());
	}
}

static int64_t ap_energylink_simget(void)
{
	return (ap_game_mode != GAMEMODE_ONLINE) ? energylink_available : 0;
}

static void ap_energylink_simset(int64_t value)
{
	if (ap_game_mode == GAMEMODE_ONLINE)
		return;
	energylink_available = value;
	if (energylink_available < 0)
		energylink_available = 0;
	else if (energylink_available > AP_ENERGYLINK_MAX)
		energylink_available = AP_ENERGYLINK_MAX;
}

static void ap_energylink_pool_update(void)
{
	// Only send updates about once every 8 seconds, unless a Take occurs.
	if (!energylink_enabled || --energylink_send_period >= 0)
		return;

	energylink_send_period = 8*35; // Next update in 8 seconds from now
	if (!energylink_unsent_adds && !energylink_unsent_takes)
		return;

	if (ap_game_mode != GAMEMODE_ONLINE)
	{
		// We're offline, don't send anything to the server. Do the adjustments ourselves.
		energylink_available += energylink_unsent_adds;
		energylink_available -= energylink_unsent_takes;
		if (energylink_available < 0)
			energylink_available = 0;
		else if (energylink_available > AP_ENERGYLINK_MAX)
			energylink_available = AP_ENERGYLINK_MAX;

		if (energylink_pending_item)
		{
			ap_fake_item_msg(energylink_pending_item, "EnergyLink");
			f_itemrecv(energylink_pending_item, true);
			energylink_pause_takes = false;
		}
	}
	else
	{
		std::string addstr;
		std::string takestr;
		std::string zero = "0";

		AP_SetServerDataRequest rq;
		rq.key = energylink_pool;
		rq.default_value = &zero;
		rq.type = AP_DataType::Raw;
		rq.want_reply = true;

		if (energylink_unsent_adds)
		{
			addstr = std::to_string(energylink_unsent_adds);
			rq.operations.push_back(AP_DataStorageOperation{"add", &addstr});
		}
		if (energylink_unsent_takes)
		{
			takestr = std::to_string(energylink_unsent_takes * -1);
			rq.operations.push_back(AP_DataStorageOperation{"add", &takestr});
		}
		if (energylink_pending_item)
		{
			// Since this is so simple, let's not waste time with the Json library
			rq.extra_data = "{\"item\": " + std::to_string(energylink_pending_item) + "}";
		}

		rq.operations.push_back(AP_DataStorageOperation{"max", &zero});
		AP_SetServerData(&rq);
	}
	energylink_unsent_adds = energylink_unsent_takes = energylink_pending_item = 0;
}

int APDOOM_EnergyLink_Enabled(void)
{
	return (int)energylink_enabled;
}

void APDOOM_EnergyLink_GiveEnergy(int64_t energy)
{
	if (energylink_enabled)
		energylink_unsent_adds += energy;
}

int APDOOM_EnergyLink_TakeEnergyForItem(int64_t energy, int item)
{
	if (!energylink_enabled || energylink_pause_takes || energy > energylink_available)
		return 0;

	energylink_unsent_takes += energy;
	energylink_pending_item = item;
	energylink_send_period = 0; // Force an instant update
	energylink_pause_takes = true;
	return 1;
}

int APDOOM_EnergyLink_DisplayEnergy(void)
{
	return (int)(energylink_available / AP_ENERGYLINK_RATIO);
}

const int* APDOOM_EnergyLink_ShopItemList(int* count)
{
	if (count)
		*count = energylink_shop_items.size() - 1;
	return energylink_shop_items.data();
}
