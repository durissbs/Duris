/****************************************************************************
 *
 *  File: wikihelp.c                                            Part of Duris
 *  Usage: wiki-formatted help: rendering, flattening, and racial stats
 *
 *  Copyright 1990, 1991 - see LICENSE for complete information
 *
 *  Additions since 2025 by the Duris maintainers and since 2026 by
 *    LuminariMUD maintainers are public domain (Unlicense, see LICENSE)
 *
 *  Created by: Duris, LuminariMUD, Zusuk                  Date: 2026-09-23
 *
 ****************************************************************************/

#include "core/prototypes.h"
#include "core/utility.h"
#include "core/utils.h"
#include "cmd/wikihelp.h"
#include "cmd/help_cache.h"
#include <algorithm>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include "classes/specializations.h"
#include "sql/sql.h"
#include "string.h"
using namespace std;

extern struct race_names race_names_table[];
extern struct class_names class_names_table[];
extern int class_table[LAST_RACE + 1][CLASS_COUNT + 1];
extern char *specdata[][MAX_SPEC];
extern const char *stat_to_string3(int);
extern int allowed_secondary_classes[][5];
extern const mcname multiclass_names[];

void debug(const char *format, ...);

/* strip characters from front and back of string */
string trim(string const &str, char const *sep_chars)
{
	string::size_type const first = str.find_first_not_of(sep_chars);
	return (first == string::npos) ?
		       string() :
		       str.substr(first, str.find_last_not_of(sep_chars) - first + 1);
}

/* replace a string with another string in a string */
string str_replace(string haystack_, const char *needle_, const char *replace_)
{
	const string needle(needle_);
	if (needle.empty())
		return haystack_;
	string result;
	result.reserve(haystack_.size());
	size_t begin = 0;
	for (size_t pos = haystack_.find(needle); pos != string::npos;
	     pos = haystack_.find(needle, begin))
	{
		result.append(haystack_, begin, pos - begin);
		result += replace_;
		begin = pos + needle.size();
	}
	result.append(haystack_, begin, string::npos);
	return result;
}

static void append_help_link(string &output, const string &topic, OutputLinks *links)
{
	const size_t begin = output.size();
	output += topic;
	if (links && links->size() < OUTPUT_LINK_MAX_COUNT)
	{
		const OutputLink link{ begin, output.size(), OutputLinkKind::Command,
				       "help " + trim(topic, " \t\r\n") };
		append_output_links(*links, std::span(&link, 1), 0, output.size());
	}
}

// Only authored help adopts [[topic]] syntax. Malformed references remain
// readable; no arbitrary output scanner can create a command link.
static string dewikify(string str, OutputLinks *links)
{
	if (links)
		links->clear();
	str = str_replace(std::move(str), "'''", "");
	string result;
	for (size_t position = 0; position < str.size();)
	{
		if (str.compare(position, 2, "[["))
		{
			result += str[position++];
			continue;
		}
		const size_t end = str.find("]]", position + 2);
		if (end == string::npos)
		{
			result.append(str, position, string::npos);
			break;
		}
		const string topic = str.substr(position + 2, end - position - 2);
		const OutputLink candidate{ 0, topic.size(), OutputLinkKind::Command,
					    "help " + trim(topic, " \t\r\n") };
		if (topic.find_first_of("[]") != string::npos ||
		    !valid_output_links(std::span(&candidate, 1), topic.size()))
			result.append(str, position, end + 2 - position);
		else
		{
			result += "&+c";
			append_help_link(result, topic, links);
			result += "&n";
		}
		position = end + 2;
	}
	return result;
}

string dewikify(string str)
{
	return dewikify(std::move(str), nullptr);
}

string tolower(string str_)
{
	string str(str_);
#ifndef _OSX_
	transform(str.begin(), str.end(), str.begin(), (int (*)(int))tolower);
#endif
	return str;
}

string wiki_help(string str)
{
	return wiki_help(std::move(str), nullptr);
}

// Only the narrow distance band can contribute to a one/two-edit suggestion.
static int help_spelling_distance(std::string_view query, std::string_view title, int limit)
{
	if (title.size() > 256 || query.size() > title.size() + limit ||
	    title.size() > query.size() + limit)
		return limit + 1;
	// Equal ends cannot contribute edits. Long catalog prefixes otherwise make
	// even the narrow band repeat the same comparison hundreds of times.
	while (!query.empty() && !title.empty() &&
	       std::tolower(static_cast<unsigned char>(query.front())) ==
		       std::tolower(static_cast<unsigned char>(title.front())))
	{
		query.remove_prefix(1);
		title.remove_prefix(1);
	}
	while (!query.empty() && !title.empty() &&
	       std::tolower(static_cast<unsigned char>(query.back())) ==
		       std::tolower(static_cast<unsigned char>(title.back())))
	{
		query.remove_suffix(1);
		title.remove_suffix(1);
	}
	if (query.empty() || title.empty())
		return query.size() + title.size();
	int rows[2][257];
	std::fill(rows[0], rows[0] + 257, limit + 1);
	std::fill(rows[1], rows[1] + 257, limit + 1);
	int *previous = rows[0], *current = rows[1];
	for (size_t j = 0; j <= std::min(title.size(), size_t(limit)); ++j)
		previous[j] = j;
	for (size_t i = 1; i <= query.size(); ++i)
	{
		current[0] = i <= size_t(limit) ? i : limit + 1;
		int best = limit + 1;
		const size_t first = i > size_t(limit) ? i - limit : 1;
		const size_t last = std::min(title.size(), i + limit);
		if (first > 1)
			current[first - 1] = limit + 1;
		if (last < title.size())
			current[last + 1] = limit + 1;
		for (size_t j = first; j <= last; ++j)
		{
			const int cost = std::tolower(static_cast<unsigned char>(query[i - 1])) !=
					 std::tolower(static_cast<unsigned char>(title[j - 1]));
			current[j] = std::min(
				{ previous[j] + 1, current[j - 1] + 1, previous[j - 1] + cost });
			best = std::min(best, current[j]);
		}
		if (best > limit)
			return limit + 1;
		std::swap(previous, current);
	}
	return previous[title.size()];
}

static void append_help_suggestions(string &output, const help_catalog &catalog,
				    const string &query, OutputLinks *links)
{
	const auto non_ascii = [](unsigned char c) { return c >= 128; };
	if (query.size() < 3 || query.size() > 256 || query.find_first_of("%_") != string::npos ||
	    std::any_of(query.begin(), query.end(), non_ascii))
		return;
	const int limit = query.size() < 5 ? 1 : 2;
	using candidate = std::pair<int, const help_page *>;
	const auto less = [](const candidate &a, const candidate &b)
	{
		if (a.first != b.first)
			return a.first < b.first;
		const auto &left = a.second->fields[0];
		const auto &right = b.second->fields[0];
		if (help_title_equal(left, right))
			return left < right;
		return std::lexicographical_compare(left.begin(), left.end(), right.begin(),
						    right.end(),
						    [](unsigned char x, unsigned char y)
						    { return std::tolower(x) < std::tolower(y); });
	};
	std::vector<candidate> best;
	best.reserve(6);
	for (const auto &page : catalog)
	{
		const auto &title = page.fields[0];
		if (std::any_of(title.begin(), title.end(), non_ascii))
			continue;
		const int distance = help_spelling_distance(query, title, limit);
		if (distance > limit)
			continue;
		const candidate next{ distance, &page };
		auto duplicate =
			std::find_if(best.begin(), best.end(), [&](const candidate &entry)
				     { return help_title_equal(entry.second->fields[0], title); });
		if (duplicate != best.end())
		{
			if (!less(next, *duplicate))
				continue;
			best.erase(duplicate);
		}
		best.insert(std::lower_bound(best.begin(), best.end(), next, less), next);
		if (best.size() > 5)
			best.pop_back();
	}
	if (best.empty())
		return;
	output += "\nDid you mean:\n";
	for (const auto &entry : best)
	{
		output += " &+c";
		append_help_link(output, entry.second->fields[0], links);
		output += "&n\n";
	}
}

string wiki_help(string str, OutputLinks *links)
{
	if (links)
		links->clear();
	const auto *catalog = help_cache_get();
	if (!catalog)
		return "&+GHelp is temporarily unavailable while its catalog loads. Please try again shortly.";
	const string original = str;
	str = trim(str, " \t\r\n");
	if (str.empty())
		return wiki_help_single("help", links);
	std::vector<const help_page *> matches;
	const help_page *exact = nullptr;
	bool overflow = false;
	for (const auto &page : *catalog)
		if (help_title_equal(page.fields[0], str))
		{
			if (!exact)
				exact = &page;
		}
		else if (help_title_matches(page.fields[0], str))
		{
			if (matches.size() < WIKIHELP_RESULTS_LIMIT)
				matches.push_back(&page);
			else
				overflow = true;
		}
	if (!exact && matches.empty())
	{
		logit(LOG_HELP, "%s", original.c_str());
		string result = "&+GSorry, but there are no help topics that match your search.";
		append_help_suggestions(result, *catalog, str, links);
		return result;
	}
	if (exact && matches.empty())
		return wiki_help_single(exact->fields[0], links);
	if (!exact && matches.size() == 1)
		return wiki_help_single(matches.front()->fields[0], links);
	std::string result;
	if (exact)
		result = wiki_help_single(exact->fields[0], links) +
			 "\n\n&+GThe following help topics also matched your search:\n";
	else
		result = "&+GThe following help topics matched your search:\n";
	for (const auto *page : matches)
	{
		result += " &+c";
		append_help_link(result, page->fields[0], links);
		result += "\n";
	}
	if (overflow)
		result += "&+GMore topics matched; use a longer name.\n";
	return result;
}

// display racial stats for a race category help file
string wiki_racial_stats(string title)
{
	string return_str, race_str;
	char race[MAX_STRING_LENGTH], buf[MAX_STRING_LENGTH] = "";
	int i;

	for (i = 0; i <= RACE_PLAYER_MAX; i++)
	{
		if (!strcmp(tolower(race_names_table[i].normal).c_str(), tolower(title).c_str()))
		{
			race_str += race_names_table[i].no_spaces;
			break;
		}
	}

	return_str += "==Racial Statistics==\n\n";

	if (i > RACE_PLAYER_MAX)
	{
		return_str += "No data found for race '";
		return_str += title;
		return_str += "&n'\n";
		return return_str;
	}

	return_str += "Strength    : &+c";
	snprintf(race, MAX_STRING_LENGTH, "stats.str.%s", race_str.c_str());
	// return_str += stat_to_string3((int)get_property(race, 100));
	snprintf(buf, MAX_STRING_LENGTH, "%d", (int)get_property(race, 100));
	return_str += buf;
	return_str += "&n\n";
	return_str += "Agility     : &+c";
	snprintf(race, MAX_STRING_LENGTH, "stats.agi.%s", race_str.c_str());
	// return_str += stat_to_string3((int)get_property(race, 100));
	snprintf(buf, MAX_STRING_LENGTH, "%d", (int)get_property(race, 100));
	return_str += buf;
	return_str += "&n\n";
	return_str += "Dexterity   : &+c";
	snprintf(race, MAX_STRING_LENGTH, "stats.dex.%s", race_str.c_str());
	// return_str += stat_to_string3((int)get_property(race, 100));
	snprintf(buf, MAX_STRING_LENGTH, "%d", (int)get_property(race, 100));
	return_str += buf;
	return_str += "&n\n";
	return_str += "Constitution: &+c";
	snprintf(race, MAX_STRING_LENGTH, "stats.con.%s", race_str.c_str());
	// return_str += stat_to_string3((int)get_property(race, 100));
	snprintf(buf, MAX_STRING_LENGTH, "%d", (int)get_property(race, 100));
	return_str += buf;
	return_str += "&n\n";
	return_str += "Power       : &+c";
	snprintf(race, MAX_STRING_LENGTH, "stats.pow.%s", race_str.c_str());
	// return_str += stat_to_string3((int)get_property(race, 100));
	snprintf(buf, MAX_STRING_LENGTH, "%d", (int)get_property(race, 100));
	return_str += buf;
	return_str += "&n\n";
	return_str += "Intelligence: &+c";
	snprintf(race, MAX_STRING_LENGTH, "stats.int.%s", race_str.c_str());
	// return_str += stat_to_string3((int)get_property(race, 100));
	snprintf(buf, MAX_STRING_LENGTH, "%d", (int)get_property(race, 100));
	return_str += buf;
	return_str += "&n\n";
	return_str += "Wisdom      : &+c";
	snprintf(race, MAX_STRING_LENGTH, "stats.wis.%s", race_str.c_str());
	// return_str += stat_to_string3((int)get_property(race, 100));
	snprintf(buf, MAX_STRING_LENGTH, "%d", (int)get_property(race, 100));
	return_str += buf;
	return_str += "&n\n";
	return_str += "Charisma    : &+c";
	snprintf(race, MAX_STRING_LENGTH, "stats.cha.%s", race_str.c_str());
	// return_str += stat_to_string3((int)get_property(race, 100));
	snprintf(buf, MAX_STRING_LENGTH, "%d", (int)get_property(race, 100));
	return_str += buf;
	return_str += "&n\n";
	return_str += "Luck        : &+c";
	snprintf(race, MAX_STRING_LENGTH, "stats.luc.%s", race_str.c_str());
	// return_str += stat_to_string3((int)get_property(race, 100));
	snprintf(buf, MAX_STRING_LENGTH, "%d", (int)get_property(race, 100));
	return_str += buf;
	return_str += "&n\n";
	return_str += "Karma       : &+c";
	snprintf(race, MAX_STRING_LENGTH, "stats.kar.%s", race_str.c_str());
	// return_str += stat_to_string3((int)get_property(race, 100));
	snprintf(buf, MAX_STRING_LENGTH, "%d", (int)get_property(race, 100));
	return_str += buf;
	return_str += "&n\n";
	return_str += "\n==Racial Traits==\n\n";
	// Removing damage output because this is more of a fine tuning function
	// for imm's, and will only confuse players.
	// return_str += "Damage Output: &+c";
	// snprintf(race, MAX_STRING_LENGTH, "damage.totalOutput.racial.%s", race_str.c_str());
	// return_str += stat_to_string_spell_pulse(get_property(race, 1.000));
	// return_str += "&n\n";
	return_str += "Combat Pulse : &+c";
	snprintf(race, MAX_STRING_LENGTH, "damage.pulse.racial.%s", race_str.c_str());
	return_str += stat_to_string_damage_pulse(get_property(race, 14.000));
	return_str += "&n\n";
	return_str += "Spell Pulse  : &+c";
	snprintf(race, MAX_STRING_LENGTH, "spellcast.pulse.racial.%s", race_str.c_str());
	return_str += stat_to_string_spell_pulse(get_property(race, 1.000));
	return_str += "&n\n";
	return return_str;
}

// Display Classes and specs based on whats allowed in the code.
string wiki_classes(string title)
{
	string return_str;
	int i, found = 0;

	for (i = 0; i <= RACE_PLAYER_MAX; i++)
	{
		if (!strcmp(tolower(race_names_table[i].normal).c_str(), tolower(title).c_str()))
		{
			break;
		}
	}

	return_str += "==Class list==\n\n";

	if (i > RACE_PLAYER_MAX)
	{
		return_str += "No data found for race '";
		return_str += title;
		return_str += "&n'\n";
		return return_str;
	}

	for (int cls = 1; cls <= CLASS_COUNT; cls++)
	{
		if (class_table[i][cls] != 5)
		{
			found = 1;
			return_str += "* ";
			return_str += pad_ansi(class_names_table[cls].ansi, 12);
			return_str += "&n: ";
			return_str += single_spec_list(i, cls);
			return_str += "\n";
		}
	}
	if (!found)
		return_str += "No classes available.\n";

	return return_str;
}

string wiki_specs(string title)
{
	string return_str;
	int i, j, found = 0;

	for (i = 0; i <= CLASS_COUNT; i++)
	{
		if (!strcmp(tolower(class_names_table[i].normal).c_str(), tolower(title).c_str()))
		{
			break;
		}
	}

	return_str += "==Specializations==\n\n";

	if (i > CLASS_COUNT)
	{
		return_str += "No data found for class '";
		return_str += title;
		return_str += "'&n\n";
		return return_str;
	}

	for (j = 0; j < MAX_SPEC; j++)
	{
		if (!strcmp(specdata[i][j], "") || !strcmp(specdata[i][j], "Not Used"))
		{
			continue;
		}
		found = TRUE;
		return_str += "* ";
		return_str += string(specdata[i][j]);
		return_str += "\n";
	}

	if (!found)
	{
		return_str += "No specializations found.\n";
	}

	return return_str;
}

string wiki_innates(string title, int type)
{
	string return_str;
	int i = 0, j = 0, found = 0;

	if (type == WIKI_RACE)
	{
		for (i = 0; i <= RACE_PLAYER_MAX; i++)
		{
			if (!strcmp(tolower(race_names_table[i].normal).c_str(),
				    tolower(title).c_str()))
			{
				found = 1;
				break;
			}
		}
	}

	if (type == WIKI_CLASS)
	{
		for (i = 0; i <= CLASS_COUNT; i++)
		{
			if (!strcmp(tolower(class_names_table[i].normal).c_str(),
				    tolower(title).c_str()))
			{
				found = 2;
				break;
			}
		}
	}

	if (type == WIKI_SPEC)
	{
		// Skip "CLASS_NONE"
		for (i = 1; i <= CLASS_COUNT; i++)
		{
			for (j = 0; j < MAX_SPEC; j++)
			{
				if (!strcmp(tolower(strip_ansi(specdata[i][j])).c_str(),
					    tolower(title).c_str()))
				{
					found = 2;
					break;
				}
			}
			if (found == 2)
			{
				// Specs range from 1-4 not 0-3.
				j++;
				break;
			}
		}
	}

	return_str += "==Innate abilities==\n\n";

	if (!found)
	{
		return_str += "No entries found.\n";
		return return_str;
	}

	return_str += list_innates(((found == 1) ? i : 0), ((found == 2) ? i : 0), j);

	return return_str;
}

string wiki_races(string title, int type)
{
	string return_str;
	int cls = CLASS_COUNT + 1, spec = 0, race;
	bool found = false;

	if (type == WIKI_CLASS)
	{
		spec = 0;
		// Find class to search for.
		for (cls = 0; cls <= CLASS_COUNT; cls++)
		{
			if (!strcmp(tolower(class_names_table[cls].normal).c_str(),
				    tolower(title).c_str()))
			{
				break;
			}
		}
	}
	else if (type == WIKI_SPEC)
	{
		found = FALSE;
		for (cls = 0; cls <= CLASS_COUNT; cls++)
		{
			for (spec = 0; spec < MAX_SPEC; spec++)
			{
				if (!strcmp(tolower(strip_ansi(specdata[cls][spec])).c_str(),
					    tolower(title).c_str()))
				{
					found = TRUE;
					break;
				}
			}
			if (found == TRUE)
			{
				// Specs range from 1-4 not 0-3.
				spec++;
				break;
			}
		}
	}

	return_str += "==Allowed races==\n\n";

	if (cls > CLASS_COUNT)
	{
		if (type == WIKI_CLASS)
		{
			return_str += "No data found for class '";
		}
		else if (type == WIKI_SPEC)
		{
			return_str += "No data found for spec '";
		}
		else
		{
			return_str += "Unknown type.  Plz report to a God.\n";
			return return_str;
		}
		return_str += title;
		return_str += "&n'\n";
		return return_str;
	}

	found = FALSE;
	for (race = 1; race <= RACE_PLAYER_MAX; race++)
	{
		// Class not allowed for race.
		if (class_table[race][cls] == 5)
		{
			continue;
		}
		// Spec not allowed for race.
		if (type == WIKI_SPEC && !is_allowed_race_spec(race, 1 << (cls - 1), spec))
		{
			continue;
		}
		if (!found)
		{
			return_str += "&+W*&n ";
			found = TRUE;
		}
		else
		{
			return_str += ", ";
		}
		return_str += string(race_names_table[race].ansi);
		return_str += "&n";
	}

	if (!found)
	{
		return_str += "None.\n";
		return return_str;
	}

	return_str += "\n";
	return return_str;
}

// Display a single help topic. Resolve redirects without recursion or I/O.
string wiki_help_single(string str)
{
	return wiki_help_single(std::move(str), nullptr);
}

string wiki_help_single(string str, OutputLinks *links)
{
	if (links)
		links->clear();
	const auto *catalog = help_cache_get();
	if (!catalog)
		return "&+GHelp is temporarily unavailable while its catalog loads. Please try again shortly.";
	const help_page *selected = nullptr;
	for (unsigned depth = 0; depth < 8; ++depth)
	{
		selected = nullptr;
		for (const auto &page : *catalog)
			if (help_title_equal(page.fields[0], str))
			{
				selected = &page;
				break;
			}
		if (!selected)
			return "&+GHelp topic not found.";
		const auto &fields = selected->fields;
		if (fields[2] != "1" || fields[1].rfind("Redirect: ", 0) != 0)
			break;
		str = trim(fields[1].substr(10), " \t\r\n");
		selected = nullptr;
	}
	if (!selected)
		return "&+GHelp redirect limit exceeded.";
	const char *row[5];
	for (size_t i = 0; i < 5; ++i)
		row[i] = selected->fields[i].c_str();
	string return_str, title;
	int dashes;

	return_str = "&+c";
	return_str += row[0];
	return_str += "&N - Last Edited: &+w";
	// A header that recorded only a day is stored as midnight; show the day.
	string edited = row[3];
	if (edited.size() > 9 && edited.ends_with(" 00:00:00"))
		edited.erase(edited.size() - 9);
	return_str += edited;
	return_str += "&n by &+w";
	return_str += (row[4] == NULL) ? "Unknown" : row[4];

	dashes = ansi_strlen(return_str.c_str());
	return_str += "&N\n&+L";
	while (dashes-- > 0)
	{
		return_str += "=";
	}
	return_str += "&N\n";

	OutputLinks body_links;
	const string body = dewikify(trim(string(row[1]), " \t\n"), links ? &body_links : nullptr);
	if (links)
		append_output_links(*links, body_links, return_str.size(),
				    return_str.size() + body.size());
	return_str += body;

	// Race type help files
	if (atoi(row[2]) == 25)
	{
		title += row[0];
		return_str += "\n\n";
		return_str += wiki_classes(title);
		return_str += "\n";
		return_str += wiki_racial_stats(title);
		return_str += "\n";
		return_str += wiki_innates(title, WIKI_RACE);
	}
	// Class type help files
	else if (atoi(row[2]) == 9)
	{
		title += row[0];
		return_str += "\n\n";
		return_str += wiki_races(title, WIKI_CLASS);
		return_str += "\n";
		return_str += wiki_innates(title, WIKI_CLASS);
		return_str += "\n";
		return_str += wiki_specs(title);
	}
	// Spec type help files
	else if (atoi(row[2]) == 16)
	{
		title += row[0];
		// Dunno why it requires two carriage returns here, but it does.
		return_str += "\n\n";
		return_str += wiki_races(title, WIKI_SPEC);
		return_str += "\n";
		return_str += wiki_innates(title, WIKI_SPEC);
		return_str += "\n";
		return_str += wiki_skills(title, WIKI_SPEC);
		return_str += "\n";
		return_str += wiki_spells(title, WIKI_SPEC);
	}
	// Class skillsets type help files
	else if (atoi(row[2]) == 10)
	{
		// Need to pull " Skills" off the title.
		char buf[MAX_INPUT_LENGTH];
		one_argument(row[0], buf);
		title += buf;
		return_str += "\n\n";
		return_str += wiki_innates(title, WIKI_CLASS);
		return_str += "\n";
		return_str += wiki_skills(title, WIKI_CLASS);
		return_str += "\n";
		return_str += wiki_spells(title, WIKI_CLASS);
	}

	// Yeah, yeah.. I know this is a hack..
	if (!strcmp(row[0], "Multiclass"))
	{
		return_str += wiki_multiclass(row[0]);
	}
	else if (!strcmp(row[0], "Races"))
	{
		return_str += wiki_pcraces(row[0]);
	}

	return return_str;
}

// Reference profiles use authored prose, with live grants supplied separately.
string wiki_help_prose(string title, string section)
{
	string text;
	for (unsigned depth = 0; depth < 8; ++depth)
	{
		const auto *catalog = help_cache_get();
		if (!catalog)
			return "";
		text.clear();
		for (const auto &page : *catalog)
			if (help_title_equal(page.fields[0], title))
			{
				title = page.fields[0];
				text = page.fields[1];
				break;
			}
		text = trim(text, " \t\r\n");
		// Imported parsed-help pages retain their edit header and underline.
		while (!text.empty())
		{
			const size_t end = text.find('\n');
			const string line = trim(text.substr(0, end), " \t\r");
			if (strcasecmp(line.c_str(), title.c_str()) &&
			    line.find(" - Last Edited:") == string::npos &&
			    line.find_first_not_of('=') != string::npos)
				break;
			text = end == string::npos ? "" : trim(text.substr(end + 1), " \t\r\n");
		}
		if (text.rfind("Redirect:", 0) != 0)
			break;
		title = trim(text.substr(9), " \t\r\n");
		text.clear();
	}
	if (!section.empty())
	{
		const string marker = "==" + section + "==\n";
		const size_t begin = text.find(marker);
		if (begin == string::npos)
			return "";
		text = text.substr(begin + marker.size());
	}
	text = trim(text, " \t\r\n");
	if (text.rfind("==", 0) == 0)
		return "";
	return dewikify(trim(text.substr(0, text.find("\n==")), " \t\r\n"));
}

string wiki_race_description(string title)
{
	return wiki_help_prose(title, "");
}

struct cmd_attrib_data cmd_attribs[CMD_ATTRIB_MAX];

void load_cmd_attributes()
{
	FILE *cmd_file;
	char line[MAX_STRING_LENGTH];
	char attributes[MAX_STRING_LENGTH];
	int count = 0, i = 0;
	bool ch_attributes[ATT_MAX];
	bool vi_attributes[ATT_MAX];

	for (count = 0; count < CMD_ATTRIB_MAX; count++)
	{
		cmd_attribs[count].name = cmd_attribs[count].attributes = NULL;
	}

	cmd_file = fopen("docs/lib/information/command_attributes.txt", "r");
	if (!cmd_file)
	{
		logit(LOG_DEBUG, "Could not open command_attributes.txt.");
		return;
	}

	count = 0;
	while (fgets(line, sizeof line, cmd_file) != NULL)
	{
		if (count >= CMD_ATTRIB_MAX)
		{
			logit(LOG_DEBUG,
			      "command_attributes.txt: entry limit reached, remaining entries skipped.");
			break;
		}
		// First line is the name.
		cmd_attribs[count].name = strdup(line);
		attributes[0] = '\0';
#define APPEND_ATTR(text)                                         \
	do                                                        \
	{                                                         \
		size_t __attr_len = strlen(attributes);           \
		size_t __attr_add = strlen(text);                 \
		if (__attr_len + __attr_add < sizeof(attributes)) \
			strcat(attributes, text);                 \
	} while (0)
		// Set all attributes to false
		for (i = 0; i < ATT_MAX; i++)
		{
			ch_attributes[i] = FALSE;
			vi_attributes[i] = FALSE;
		}
		// Following lines are attributes until '~' is encountered.
		REQUIRED_FGETS(line, sizeof line, cmd_file);
		while (line[0] != '~')
		{
			// If GET_C_STR
			if (line[6] == 'S')
			{
				if (line[10] == 'v')
					vi_attributes[ATT_STR] = TRUE;
				else
					ch_attributes[ATT_STR] = TRUE;
			}
			else if (line[6] == 'D')
			{
				if (line[10] == 'v')
					vi_attributes[ATT_DEX] = TRUE;
				else
					ch_attributes[ATT_DEX] = TRUE;
			}
			else if (line[6] == 'A')
			{
				if (line[10] == 'v')
					vi_attributes[ATT_AGI] = TRUE;
				else
					ch_attributes[ATT_AGI] = TRUE;
			}
			else if (line[6] == 'C' && line[7] == 'O')
			{
				if (line[10] == 'v')
					vi_attributes[ATT_CON] = TRUE;
				else
					ch_attributes[ATT_CON] = TRUE;
			}
			else if (line[6] == 'P')
			{
				if (line[10] == 'v')
					vi_attributes[ATT_POW] = TRUE;
				else
					ch_attributes[ATT_POW] = TRUE;
			}
			else if (line[6] == 'I')
			{
				if (line[10] == 'v')
					vi_attributes[ATT_INT] = TRUE;
				else
					ch_attributes[ATT_INT] = TRUE;
			}
			else if (line[6] == 'W')
			{
				if (line[10] == 'v')
					vi_attributes[ATT_WIS] = TRUE;
				else
					ch_attributes[ATT_WIS] = TRUE;
			}
			else if (line[6] == 'C' && line[7] == 'H')
			{
				if (line[10] == 'v')
					vi_attributes[ATT_CHA] = TRUE;
				else
					ch_attributes[ATT_CHA] = TRUE;
			}
			else if (line[6] == 'K')
			{
				if (line[10] == 'v')
					vi_attributes[ATT_KAR] = TRUE;
				else
					ch_attributes[ATT_KAR] = TRUE;
			}
			else if (line[6] == 'L')
			{
				if (line[10] == 'v')
					vi_attributes[ATT_LUK] = TRUE;
				else
					ch_attributes[ATT_LUK] = TRUE;
			}
			else
			{
				logit(LOG_DEBUG, "Bad line in command_attributes.txt: ");
				logit(LOG_DEBUG, "%s", line);
			}
			REQUIRED_FGETS(line, sizeof line, cmd_file);
		}
		// create the list of attributes.
		attributes[0] = '\0';
		for (i = 0; i < ATT_MAX; i++)
			if (ch_attributes[i] || vi_attributes[i])
				break;
		if (i < ATT_MAX)
			APPEND_ATTR(
				"The following character attributes are used in execution of this ability (if any):\n");
		if (ch_attributes[ATT_STR])
			APPEND_ATTR("Char's Strength.\n");
		if (vi_attributes[ATT_STR])
			APPEND_ATTR("Victim's Strength.\n");
		if (ch_attributes[ATT_DEX])
			APPEND_ATTR("Char's Dexterity.\n");
		if (vi_attributes[ATT_DEX])
			APPEND_ATTR("Victim's Dexterity.\n");
		if (ch_attributes[ATT_AGI])
			APPEND_ATTR("Char's Agility.\n");
		if (vi_attributes[ATT_AGI])
			APPEND_ATTR("Victim's Agility.\n");
		if (ch_attributes[ATT_CON])
			APPEND_ATTR("Char's Constitution.\n");
		if (vi_attributes[ATT_CON])
			APPEND_ATTR("Victim's Constitution.\n");
		if (ch_attributes[ATT_POW])
			APPEND_ATTR("Char's Power.\n");
		if (vi_attributes[ATT_POW])
			APPEND_ATTR("Victim's Power.\n");
		if (ch_attributes[ATT_INT])
			APPEND_ATTR("Char's Intelligence.\n");
		if (vi_attributes[ATT_INT])
			APPEND_ATTR("Victim's Intelligence.\n");
		if (ch_attributes[ATT_WIS])
			APPEND_ATTR("Char's Wisdom.\n");
		if (vi_attributes[ATT_WIS])
			APPEND_ATTR("Victim's Wisdom.\n");
		if (ch_attributes[ATT_CHA])
			APPEND_ATTR("Char's Charisma.\n");
		if (vi_attributes[ATT_CHA])
			APPEND_ATTR("Victim's Charisma.\n");
		if (ch_attributes[ATT_KAR])
			APPEND_ATTR("Char's Karma.\n");
		if (vi_attributes[ATT_KAR])
			APPEND_ATTR("Victim's Karma.\n");
		if (ch_attributes[ATT_LUK])
			APPEND_ATTR("Char's Luck.\n");
		if (vi_attributes[ATT_LUK])
			APPEND_ATTR("Victim's Luck.\n");

		// add list to the array.
		cmd_attribs[count++].attributes = strdup(attributes);
	}
}

char *attrib_help(char *arg)
{
	int count = 0;

	while (cmd_attribs[count].name != NULL)
	{
		if (strstr(cmd_attribs[count].name, arg))
		{
			return cmd_attribs[count].attributes;
		}
		count++;
	}

	return NULL;
}

string wiki_spells(string title, int type)
{
	string return_str;
	int i, j;
	bool found = FALSE;

	if (type == WIKI_CLASS)
	{
		for (i = 0; i <= CLASS_COUNT; i++)
		{
			if (!strcmp(tolower(class_names_table[i].normal).c_str(),
				    tolower(title).c_str()))
			{
				found = TRUE;
				j = 0;
				break;
			}
		}
	}

	if (type == WIKI_SPEC)
	{
		for (i = 0; i <= CLASS_COUNT; i++)
		{
			for (j = 0; j < MAX_SPEC; j++)
			{
				if (!strcmp(tolower(strip_ansi(specdata[i][j])).c_str(),
					    tolower(title).c_str()))
				{
					found = TRUE;
					break;
				}
			}
			if (found == TRUE)
			{
				// Specs range from 1-4 not 0-3.
				j++;
				break;
			}
		}
	}

	return_str += "==Spells==\n";

	if (!found)
	{
		return_str += "\nNo entries found.\n";
		return return_str;
	}

	// List spells( class, spec )
	return_str += list_spells(i, j);

	// If Bard, then show songs after spells.
	if (i == flag2idx(CLASS_BARD))
	{
		if (j == 0)
		{
			return_str += "\n==Songs==\n";
		}
		else
		{
			return_str += "\n==Spec Songs==\n";
		}
		return_str += list_songs(i, j);
	}
	return return_str;
}

string wiki_skills(string title, int type)
{
	string return_str;
	int i, j;
	bool found = FALSE;

	if (type == WIKI_CLASS)
	{
		for (i = 0; i <= CLASS_COUNT; i++)
		{
			if (!strcmp(tolower(class_names_table[i].normal).c_str(),
				    tolower(title).c_str()))
			{
				found = TRUE;
				j = 0;
				break;
			}
		}
	}

	if (type == WIKI_SPEC)
	{
		for (i = 0; i <= CLASS_COUNT; i++)
		{
			for (j = 0; j < MAX_SPEC; j++)
			{
				if (!strcmp(tolower(strip_ansi(specdata[i][j])).c_str(),
					    tolower(title).c_str()))
				{
					found = TRUE;
					break;
				}
			}
			if (found == TRUE)
			{
				// Specs range from 1-4 not 0-3.
				j++;
				break;
			}
		}
	}

	return_str += "==Skills==\n";

	if (!found)
	{
		return_str += "\nNo entries found.\n";
		return return_str;
	}

	// List spells( class, spec )
	return_str += list_skills(i, j);

	return return_str;
}

string wiki_multiclass(string /*title*/)
{
	string return_str;
	int i, j, k;
	bool found;

	return_str = "\n\r\n\rHere are the options available to each class:";
	for (i = 1; i <= CLASS_COUNT; i++)
	{
		found = FALSE;
		for (j = 0; j < 5; j++)
		{
			// allowed_secondary_classes ends with a -1.
			if (allowed_secondary_classes[i][j] == -1)
				break;
			if (!found)
			{
				return_str += "\n\r* ";
				return_str += pad_ansi(class_names_table[i].ansi, 12);
				return_str += "&n: ";
			}
			else
			{
				return_str += ", ";
			}
			return_str +=
				class_names_table[flag2idx(allowed_secondary_classes[i][j])].ansi;
			return_str += "&n";
			found = TRUE;
		}
	}

	// This works, but we're missing a lotta multiclass names?
	return_str += "\n\r\n\r==Multi-Class Names==";

	// For each class (skipping CLASS_NONE)..
	for (i = 1; i <= CLASS_COUNT; i++)
	{
		// For each allowed secondary class
		for (j = 0; j < 5; j++)
		{
			// allowed_secondary_classes ends with a -1.
			if (allowed_secondary_classes[i][j] == -1)
			{
				break;
			}
			// i : 1 (warrior), j : 0, allowed_secondary_classes[i][j] : CLASS_MERCENARY
			// Find the corresponding multi-class name..
			for (k = 0; multiclass_names[k].cls1 != -1; k++)
			{
				// If cls1 and cls2 match..
				if (((multiclass_names[k].cls1 == (1 << (i - 1))) &&
				     (multiclass_names[k].cls2 ==
				      allowed_secondary_classes[i][j])) ||
				    ((multiclass_names[k].cls2 == (1 << (i - 1)) &&
				      (multiclass_names[k].cls1 ==
				       allowed_secondary_classes[i][j]))))
				{
					return_str += "\n\r* ";
					return_str += multiclass_names[k].mc_name;
					return_str += "&n: ";
					return_str += class_names_table[i].ansi;
					return_str += "&n / ";
					return_str +=
						class_names_table
							[flag2idx(allowed_secondary_classes[i][j])]
								.ansi;
					return_str += "&n";
					break;
				}
			}
			if (multiclass_names[k].cls1 == -1)
			{
				return_str += "\n\r&+RMulticlass: &n";
				return_str += "&n not found!";
			}
		}
	}
	return_str += "\n\r";

	return return_str;
}

string wiki_pcraces(string /*title*/)
{
	string return_str;
	bool found = FALSE;
	int i, j;

	return_str = "\n\n==Good Races==\n\n";
	for (i = 1; i <= RACE_PLAYER_MAX; i++)
	{
		// With a negative align, this won't include neutral races.
		if (!OLD_RACE_GOOD(i, -1))
			continue;
		// Hunt for an available class for the race.
		for (j = 1; j <= CLASS_COUNT; j++)
		{
			if (class_table[i][j] != 5)
				break;
		}
		if (j > CLASS_COUNT)
			continue;

		found = TRUE;
		return_str += "* ";
		return_str += string(race_names_table[i].ansi);
		return_str += "&n\n";
	}
	if (!found)
	{
		return_str += "No data found for Good races.\n";
	}

	found = FALSE;
	return_str += "\n==Evil Races==\n\n";
	for (i = 1; i <= RACE_PLAYER_MAX; i++)
	{
		// With a positive align, this won't include neutral races.
		if (!OLD_RACE_EVIL(i, 1))
			continue;
		// Hunt for an available class for the race.
		for (j = 1; j <= CLASS_COUNT; j++)
		{
			if (class_table[i][j] != 5)
				break;
		}
		if (j > CLASS_COUNT)
			continue;

		found = TRUE;
		return_str += "* ";
		return_str += string(race_names_table[i].ansi);
		return_str += "&n\n";
	}
	if (!found)
	{
		return_str += "No data found for Evil races.\n";
	}

	found = FALSE;
	return_str += "\n==Neutral Races==\n\n";
	for (i = 1; i <= RACE_PLAYER_MAX; i++)
	{
		if (!OLD_RACE_NEUTRAL(i))
			continue;
		// Hunt for an available class for the race.
		for (j = 1; j <= CLASS_COUNT; j++)
		{
			if (class_table[i][j] != 5)
				break;
		}
		if (j > CLASS_COUNT)
			continue;

		found = TRUE;
		return_str += "* ";
		return_str += string(race_names_table[i].ansi);
		return_str += "&n\n";
	}
	if (!found)
	{
		return_str += "No data found for Neutral races.\n";
	}

	return return_str;
}
