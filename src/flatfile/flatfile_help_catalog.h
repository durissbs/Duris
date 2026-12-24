/****************************************************************************
 *
 *  File: flatfile_help_catalog.h                               Part of Duris
 *  Usage: flat-file help catalog types and interface
 *
 *  Copyright 1990, 1991 - see LICENSE for complete information
 *
 *  Additions since 2025 by the Duris maintainers and since 2026 by
 *    LuminariMUD maintainers are public domain (Unlicense, see LICENSE)
 *
 *  Created by: Duris, LuminariMUD, Zusuk                  Date: 2026-09-23
 *
 ****************************************************************************/

#ifndef DURIS_FLATFILE_HELP_CATALOG_H
#define DURIS_FLATFILE_HELP_CATALOG_H

#include <cstddef>
#include <string>
#include <vector>

struct flatfile_help_entry
{
	std::string title;
	std::string text;
	std::string last_update{};
	std::string last_update_by = "Unknown";
};

struct flatfile_help_catalog
{
	std::vector<flatfile_help_entry> entries;
};

bool flatfile_help_catalog_load(const std::string &project_root, flatfile_help_catalog *catalog,
				std::string *error);
bool flatfile_information_read(const std::string &project_root, const std::string &name,
			       std::string *contents, std::string *error,
			       size_t maximum_bytes = 8 * 1024 * 1024);
const flatfile_help_entry *flatfile_help_catalog_find(const flatfile_help_catalog &catalog,
						      const std::string &title);
std::vector<const flatfile_help_entry *>
flatfile_help_catalog_search(const flatfile_help_catalog &catalog, const std::string &query,
			     size_t limit);

#endif
