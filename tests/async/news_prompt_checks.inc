static void news_prompt_matrix()
{
	char_data actor{}, other{}, body{};
	pc_only_data pc{}, other_pc{};
	npc_only_data npc{};
	descriptor_data desc{};
	actor.only.pc = &pc;
	other.only.pc = &other_pc;
	body.only.npc = &npc;
	body.specials.act = ACT_ISNPC;
	pc.pid = 42;
	other_pc.pid = 43;
	actor.in_room = other.in_room = NOWHERE;
	actor.player.name = writable_arg("Reader");
	actor.desc = &desc;
	desc.character = &actor;
	desc.connected = CON_PLAYING;
	actor.specials.position = STAT_NORMAL;
	actor.points.max_hit = actor.points.max_mana = actor.points.max_vitality = 100;
	pc.prompt = PROMPT_HIT | PROMPT_MOVE;
	const auto prompt = [&]()
	{
		desc.prompt_mode = true;
		make_prompt(&desc);
		return drain(&desc);
	};
	const auto read = [&](const char *argument = "")
	{
		command_action = [arg = std::string(argument)](P_char ch) mutable { do_news(ch, arg.data(), 0); };
		if (IS_SET(actor.specials.act, PLR_PAGING_ON))
			process_with_paging(&actor, writable_arg("news"));
		else
			command_interpreter(&actor, writable_arg("news"));
		std::string shown = drain(&desc);
		while (desc.showstr_count)
		{
			show_string(&desc, writable_arg(""));
			shown += drain(&desc);
		}
		return shown;
	};
	assert(publish_news("first news\n"));
	assert(has_unread_news(&actor) && has_unread_news(&other));
	assert(prompt().find("(news)") != std::string::npos);
	const int before = save_calls;
	assert(read().find("first news") != std::string::npos);
	assert(!IS_SET(actor.specials.act, PLR_PAGING_ON));
	do_toggle(&actor, writable_arg("paging on"), 0);
	assert(IS_SET(actor.specials.act, PLR_PAGING_ON));
	drain(&desc);
	assert(!has_unread_news(&actor) && has_unread_news(&other));
	assert(saved_owner == &actor && save_calls == before + 1);
	assert(prompt().find("(news)") == std::string::npos);
	read();
	assert(save_calls == before + 1);
	assert(publish_news("first news\n") && !has_unread_news(&actor));
	assert(publish_news("second news\n") && has_unread_news(&actor));
	for (auto rejected :
	     { player_save_pipeline_result::capture_failed,
	       player_save_pipeline_result::unavailable, player_save_pipeline_result::invalid })
	{
		save_result = rejected;
		assert(read().find("try 'news' again") != std::string::npos);
		assert(has_unread_news(&actor));
	}
	save_result = player_save_pipeline_result::coalesced;
	read();
	assert(!has_unread_news(&actor));
	save_result = player_save_pipeline_result::queued;

	// An existing pager owns A even if B is published while it is open.
	std::string pages;
	for (int line = 1; line <= 100; ++line)
		pages += "A" + std::to_string(line) + "\n";
	assert(publish_news(pages));
	pc.screen_length = 2;
	REMOVE_BIT(actor.specials.act, PLR_PAGING_ON);
	command_action = [](P_char ch) { do_news(ch, writable_arg(""), 0); };
	command_interpreter(&actor, writable_arg("news"));
	assert(desc.showstr_count && !has_unread_news(&actor));
	assert(!IS_SET(actor.specials.act, PLR_PAGING_ON));
	assert(std::string(desc.showstr_head).find("A1") != std::string::npos);
	assert(publish_news("B\n") && has_unread_news(&actor));
	assert(prompt().find("(news)") == std::string::npos);
	show_string(&desc, writable_arg("q"));
	drain(&desc);
	assert(prompt().find("(news)") != std::string::npos);
	assert(!IS_SET(actor.specials.act, PLR_PAGING_ON));
	SET_BIT(actor.specials.act, PLR_PAGING_ON);

	for (unsigned mask : { unsigned(PROMPT_HIT), unsigned(PROMPT_HIT | PROMPT_TWOLINE),
			       unsigned(PROMPT_TWOLINE), unsigned(PROMPT_TWOLINE | PROMPT_STATUS) })
	{
		pc.prompt = mask;
		for (int terminal : { TERM_ANSI, TERM_MSP })
		{
			desc.term_type = terminal;
			const auto shown = prompt();
			const auto marker = shown.find("(news)");
			assert(marker != std::string::npos &&
			       shown.find("(news)", marker + 1) == std::string::npos);
			if (terminal == TERM_MSP)
				assert(shown.find("</prompt>", marker) != std::string::npos);
		}
	}
	pc.prompt = 0;
	assert(prompt().empty());
	SET_BIT(actor.specials.act, PLR_SMARTPROMPT);
	assert(prompt().find("(news)") != std::string::npos);
	REMOVE_BIT(actor.specials.act, PLR_SMARTPROMPT);
	pc.prompt = PROMPT_HIT;
	char *editing = nullptr;
	desc.str = &editing;
	assert(prompt() == "] ");
	desc.str = nullptr;
	desc.confirm_state = CONFIRM_AWAIT;
	assert(prompt().empty());
	desc.confirm_state = 0;
	desc.connected = CON_MAIN_MENU;
	assert(prompt().empty());
	desc.connected = CON_PLAYING;
	desc.term_type = TERM_ANSI;

	// The MUD view includes its heading and web footer in the 50,000-byte cap.
	const std::string header = "&+WDuris News\n\n";
	const std::string web_link = "https://playduris.com/news?tab=mud";
	const std::string short_news = "Short news.\n";
	assert(publish_news(short_news));
	assert(read().find(web_link) != std::string::npos);
	const size_t overhead = output_length - short_news.size();
	assert(overhead > header.size() + web_link.size());
	const size_t body_limit = 50000 - overhead;
	const std::string parameter_news = "Visit https://example.test/?a=1&name=two#part\n";
	assert(publish_news(parameter_news));
	const auto parameter_output = read();
	char parameter_plain[MAX_STRING_LENGTH];
	AnsiString(parameter_output.c_str()).plain(parameter_plain);
	assert(std::string(parameter_plain).find(parameter_news) != std::string::npos);
	assert(!has_unread_news(&actor));
	for (size_t length : { body_limit - 1, body_limit })
	{
		const std::string fitting = std::string(length - 1, 'x') + "\n";
		assert(publish_news(fitting));
		assert(read().find(web_link) != std::string::npos);
		assert(output_length == length + overhead && output_length <= 50000);
		assert(std::string(command_output).substr(header.size(), length) == fitting);
		assert(current_news().text == fitting && !has_unread_news(&actor));
	}

	// Stop before a paragraph that crosses the cap, even above the old command limit.
	std::string recent = "&+YLatest news&n\n";
	const std::string line = "A complete news entry with its conditions and limits.\n";
	while (recent.size() + line.size() < body_limit - 100)
		recent += line;
	const std::string archive =
		recent + "\nOLDER ARCHIVE\n" + std::string(MAX_COMMAND_OUTPUT, 'x');
	assert(publish_news(archive));
	const std::string archive_hash = current_news().fingerprint;
	const std::string shown = read();
	assert(shown.find("Latest news") != std::string::npos);
	assert(shown.find(web_link) != std::string::npos && shown.ends_with("&n\n"));
	assert(shown.find("OLDER ARCHIVE") == std::string::npos);
	assert(output_length <= 50000 && output_length > 49000);
	const std::string excerpt = command_output;
	assert(excerpt.starts_with(header + recent));
	assert(current_news().text == archive && current_news().fingerprint == archive_hash);
	assert(std::string(pc.last_read_news_hash) == archive_hash && !has_unread_news(&actor));
	assert(publish_news(archive + "archived correction") && has_unread_news(&actor));
	read();
	assert(std::string(command_output) == excerpt && !has_unread_news(&actor));

	// Without blank lines, drop the incomplete line, including its color/UTF-8 bytes.
	const std::string partial_line = recent + "&+C" + std::string(200, 'y') + "\xc3\xa9&n\n";
	assert(publish_news(partial_line));
	assert(read().find(web_link) != std::string::npos);
	assert(std::string(command_output) == excerpt);
	assert(current_news().text == partial_line);
	// A single oversized line cannot be displayed intact; the web link still works.
	assert(publish_news(std::string(body_limit + 1, 'z')));
	assert(read().find(web_link) != std::string::npos);
	assert(output_length == overhead && !has_unread_news(&actor));

	// A prior refused output still prevents acknowledgement.
	assert(publish_news("after overflow\n"));
	command_action = [](P_char ch)
	{
		send_to_char(std::string(MAX_COMMAND_OUTPUT, 'x').c_str(), ch);
		do_news(ch, writable_arg(""), 0);
	};
	process_with_paging(&actor, writable_arg("news"));
	if (desc.showstr_count)
		show_string(&desc, writable_arg("q"));
	drain(&desc);
	assert(has_unread_news(&actor));
	// Long NPC names cannot crowd out the marker or MSP closing frame.
	char_data enemy{};
	npc_only_data enemy_npc{};
	std::string long_name(MAX_INPUT_LENGTH, 'e');
	enemy.only.npc = &enemy_npc;
	enemy.specials.act = ACT_ISNPC;
	enemy.player.name = long_name.data();
	enemy.points.hit = enemy.points.max_hit = 100;
	enemy.specials.position = STAT_NORMAL;
	enemy.specials.fighting = &actor;
	actor.specials.fighting = &enemy;
	actor.in_room = enemy.in_room = 0;
	pc.prompt = PROMPT_HIT | PROMPT_ENEMY | PROMPT_ENEMY_COND | PROMPT_STATUS;
	desc.term_type = TERM_MSP;
	const auto crowded = prompt();
	assert(crowded.size() < MAX_INPUT_LENGTH && crowded.find("(news)") != std::string::npos &&
	       crowded.ends_with("&n\n</prompt>\n"));

	// The shared footer must leave the final combat/status color before the
	// notification, using the same foreground as the prompt frame.
	enemy.player.name = writable_arg("Enemy");
	actor.points.hit = enemy.points.hit = 20;
	const auto check_footer = [&](const std::string &content, int foreground)
	{
		const auto shown = prompt();
		const bool msp = desc.term_type == TERM_MSP;
		const auto plain = plain_text(shown);
		assert(plain == (msp ? "\n<prompt>\n" + content + "\n</prompt>\n" : content));
		const auto marker = plain.find("(news)");
		assert(marker != std::string::npos && marker > 0 &&
		       plain.find("(news)", marker + 1) == std::string::npos);
		const AnsiString styled(shown.c_str());
		for (size_t i = marker - 1; i <= marker + 6; ++i)
			assert(styled.attr(i) == ATTR_FG(foreground)); // space, marker and >
		for (const char *label : { "TC: pretty hurt", "EC: pretty hurt" })
		{
			const auto condition = plain.find(label);
			if (condition != std::string::npos)
				for (size_t i = condition + 4; i < condition + strlen(label); ++i)
					assert(styled.attr(i) == ATTR_FG(28));
		}
		const std::string frame = foreground == 18 ? "&+g" : "&+C";
		assert(shown.ends_with(frame + " (news)> " + (msp ? "&n\n</prompt>\n" : "&n")));
		return shown;
	};
	int combat_cases = 0;
	for (unsigned conditions : { unsigned(PROMPT_TANK_COND), unsigned(PROMPT_ENEMY_COND),
				     unsigned(PROMPT_TANK_COND | PROMPT_ENEMY_COND) })
		for (bool split : { false, true })
			for (int terminal : { TERM_ANSI, TERM_MSP })
				for (int foreground : { 18, 27 })
				{
					OutputProfilePreferences preference;
					if (foreground == 27)
						preference.set_color(OutputChannel::Prompt,
								     ATTR_FG(27));
					pc.output_preferences = preference.state();
					pc.prompt = conditions | PROMPT_HIT |
						    (split ? PROMPT_TWOLINE : 0);
					desc.term_type = terminal;
					std::string expected = split ? "< 20h >\n<" : "< 20h";
					if (conditions & PROMPT_TANK_COND)
						expected += " TC: pretty hurt";
					if (conditions & PROMPT_ENEMY_COND)
						expected += " EC: pretty hurt";
					const auto shown =
						check_footer(expected + " (news)> ", foreground);
					char converted[MAX_STRING_LENGTH];
					AnsiString(shown.c_str()).term(converted, TL_BLINK);
					const std::string frame = foreground == 18 ? "\x1b[0;32m" :
										     "\x1b[0;1;36m";
					assert(std::string(converted).find(frame + " (news)> ") !=
					       std::string::npos);
					++combat_cases;
				}
	assert(combat_cases == 24);
	pc.output_preferences = {};
	desc.term_type = TERM_ANSI;
	actor.points.ward = enemy.points.ward = 5;
	for (unsigned condition : { unsigned(PROMPT_TANK_COND), unsigned(PROMPT_ENEMY_COND) })
	{
		pc.prompt = PROMPT_HIT | PROMPT_WARD | condition;
		const std::string label = condition == PROMPT_TANK_COND ? "TC" : "EC";
		const auto shown =
			check_footer("< 20h " + label + ": pretty hurt (warded) (news)> ", 18);
		const auto ward = plain_text(shown).find("(warded)");
		for (size_t i = ward; i < ward + strlen("(warded)"); ++i)
			assert(AnsiString(shown.c_str()).attr(i) == ATTR_FG(27));
	}
	actor.points.ward = enemy.points.ward = 0;
	pc.prompt = PROMPT_HIT | PROMPT_ENEMY_COND | PROMPT_VIS;
	actor.player.level = MAXLVLMORTAL + 1;
	pc.wiz_invis = 7;
	check_footer("< 20h EC: pretty hurt Vis: 7 (news)> ", 18);
	actor.player.level = 0;
	pc.wiz_invis = 0;
	pc.prompt = PROMPT_HIT | PROMPT_ENEMY_COND;
	SET_BIT(actor.specials.act, PLR_AFK);
	check_footer("< 20h EC: pretty hurt (AFK) (news)> ", 18);
	REMOVE_BIT(actor.specials.act, PLR_AFK);
	desc.term_type = TERM_GENERIC;
	const auto generic = check_footer("< 20h EC: pretty hurt (news)> ", 18);
	AnsiString uncolored(generic.c_str());
	uncolored.colorize(0); // process_output's TERM_GENERIC path
	char converted[MAX_STRING_LENGTH];
	uncolored.term(converted, TL_BLINK);
	assert(std::string(converted) == "< 20h EC: pretty hurt (news)> ");
	desc.term_type = TERM_ANSI;
	assert(read().find("after overflow") != std::string::npos);
	const std::string read_prompt = "&+g<&+r 20h&+c EC:&+R pretty hurt&+g> &n";
	assert(!has_unread_news(&actor) && prompt() == read_prompt);
	assert(publish_news("") && !has_unread_news(&actor) && prompt() == read_prompt);
	assert(publish_news("after color checks\n"));
	actor.specials.fighting = nullptr;
	actor.in_room = NOWHERE;
	pc.prompt = PROMPT_HIT;
	desc.term_type = TERM_ANSI;
	check_footer("< 20h (news)> ", 18);
	printf("News prompt: %d combat color cases, wards, visibility, AFK, terminal output and read controls passed\n",
	       combat_cases);

	// Ownership and delivery use different bodies while switched or morphed.
	body.desc = &desc;
	desc.character = &body;
	desc.original = &actor;
	assert(prompt().find("(news)") != std::string::npos);
	SET_BIT(body.specials.act, PLR_PAGING_ON);
	command_action = [](P_char ch) { do_news(ch, writable_arg(""), 0); };
	process_with_paging(&body, writable_arg("news"));
	if (desc.showstr_count)
		show_string(&desc, writable_arg("q"));
	drain(&desc);
	assert(!has_unread_news(&body) && saved_owner == &actor);
	desc.original = nullptr;
	morphed = &body;
	npc.orig_char = &actor;
	assert(publish_news("morphed news\n"));
	assert(prompt().find("(news)") != std::string::npos);
	process_with_paging(&body, writable_arg("news"));
	if (desc.showstr_count)
		show_string(&desc, writable_arg("q"));
	drain(&desc);
	assert(!has_unread_news(&body) && saved_owner == &actor);
	morphed = nullptr;
	const int saved = save_calls;
	do_news(&body, writable_arg(""), 0);
	do_news(nullptr, writable_arg(""), 0);
	assert(save_calls == saved && !has_unread_news(&body));
	desc.character = &actor;
	assert(publish_news(""));
	assert(read().find("unavailable") != std::string::npos && save_calls == saved);
	assert(!has_unread_news(&actor));
	// Each account has one acknowledgement; separate accounts stay independent.
	acct_entry account{}, sibling{}, unrelated{};
	descriptor_data other_desc{}, unrelated_desc{};
	char_data stranger{};
	pc_only_data stranger_pc{};
	stranger.only.pc = &stranger_pc;
	stranger_pc.pid = 44;
	stranger.desc = &unrelated_desc;
	unrelated_desc.character = &stranger;
	unrelated_desc.account = &unrelated;
	desc.account = &account;
	other.desc = &other_desc;
	other_desc.character = &other;
	other_desc.account = &sibling;
	sibling_account = &sibling;
	REMOVE_BIT(actor.specials.act, PLR_PAGING_ON);
	assert(publish_news("account edition A\n"));
	assert(has_unread_news(&actor) && has_unread_news(&other) && has_unread_news(&stranger));
	const int writes = account_save_calls;
	assert(read("invalid").find("Usage:") != std::string::npos);
	assert(has_unread_news(&actor) && account_save_calls == writes);
	const auto marked = read("read");
	assert(marked.find("News marked as read.") != std::string::npos &&
	       marked.find("account edition A") == std::string::npos);
	assert(!desc.showstr_count && !IS_SET(actor.specials.act, PLR_PAGING_ON));
	assert(!has_unread_news(&actor) && !has_unread_news(&other) && has_unread_news(&stranger));
	assert(account_save_calls == writes + 1);
	assert(std::string(account.acct_last_read_news_hash) == current_news().fingerprint);
	assert(!*other_pc.last_read_news_hash);
	read("read");
	assert(account_save_calls == writes + 1);
	assert(publish_news("account edition B\n"));
	assert(has_unread_news(&actor) && has_unread_news(&other));
	account_save_ok = false;
	const auto old_account_hash = std::string(account.acct_last_read_news_hash);
	assert(read("read").find("Unable to save") != std::string::npos);
	assert(!has_unread_news(&actor) && has_unread_news(&other));
	assert(std::string(account.acct_last_read_news_hash) == old_account_hash);
	account_save_ok = true;
	read("read"); // A legacy per-character read can still populate the account.
	assert(!has_unread_news(&other) && has_unread_news(&stranger));
	assert(publish_news("account edition C\n"));
	save_result = player_save_pipeline_result::unavailable;
	assert(read("read").find("Unable to save") != std::string::npos);
	assert(has_unread_news(&actor) && has_unread_news(&other));
	save_result = player_save_pipeline_result::queued;
	// The descriptor's account is used even when the original PC is switched.
	desc.character = &body;
	desc.original = &actor;
	body.desc = &desc;
	actor.desc = nullptr;
	do_news(&body, writable_arg("read"), 0);
	assert(!has_unread_news(&body) && !has_unread_news(&other));
	assert(has_unread_news(&stranger));
	drain(&desc);
	desc.original = nullptr;
	desc.character = &actor;
	actor.desc = &desc;
	desc.account = nullptr;
	sibling_account = nullptr;

	for (const std::string &value : { std::string(), std::string(64, 'a'), std::string(63, 'a'),
					  std::string(64, 'G'), std::string("a\0bad", 5) })
	{
		assert(apply_string(&actor,
				    { player_status_string_field::last_read_news_hash, value }));
		assert(std::string(pc.last_read_news_hash) ==
		       (value == std::string(64, 'a') ? value : ""));
	}
	command_action = {};
	delete GET_PLAYER_LOG(&actor);
	delete GET_PLAYER_LOG(&other);
	GET_PLAYER_LOG(&actor) = GET_PLAYER_LOG(&other) = nullptr;
}
