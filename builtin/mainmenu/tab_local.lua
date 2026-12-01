-- Luanti
-- Copyright (C) 2014 sapier
-- SPDX-License-Identifier: LGPL-2.1-or-later


local current_game
local valid_disabled_settings = {
	["enable_damage"] = true,
	["creative_mode"] = true,
	["enable_server"] = true,
}

-- Name and port stored to persist when updating the formspec
local current_name = core.settings:get("name")
local current_port = core.settings:get("port")

local function tex(name)
	return core.formspec_escape(defaulttexturedir .. name)
end

-- Currently chosen game (used for theming, filtering and the hero banner)
function current_game()
	local gameid = core.settings:get("menu_last_game")
	local game = gameid and pkgmgr.find_by_gameid(gameid)
	-- Fall back to first game installed if one exists.
	if not game and #pkgmgr.games > 0 then
		local picked_game
		if pkgmgr.games[1].id == "devtest" and #pkgmgr.games > 1 then
			picked_game = 2
		else
			picked_game = 1
		end
		game = pkgmgr.games[picked_game]
		core.settings:set("menu_last_game", game.id)
	end
	return game
end

-- Apply menu changes from given game
function apply_game(game)
	core.settings:set("menu_last_game", game.id)
	menudata.worldlist:set_filtercriteria(game.id)

	mm_game_theme.set_game(game)

	local index = filterlist.get_current_index(menudata.worldlist,
			tonumber(core.settings:get("mainmenu_last_selected_world"))) or 0
	local count = #menudata.worldlist:get_list()
	if index < 1 then
		index = count
	end
	menu_worldmt_legacy(index)
end

local function get_disabled_settings(game)
	if not game then
		return {}
	end

	local gameconfig = Settings(game.path .. "/game.conf")
	local disabled_settings = {}
	if gameconfig then
		local disabled_settings_str = (gameconfig:get("disabled_settings") or ""):split()
		for _, value in pairs(disabled_settings_str) do
			local state = false
			value = value:trim()
			if string.sub(value, 1, 1) == "!" then
				state = true
				value = string.sub(value, 2)
			end
			if valid_disabled_settings[value] then
				disabled_settings[value] = state
			else
				core.log("error", "Invalid disabled setting in game.conf: " .. tostring(value))
			end
		end
	end
	return disabled_settings
end

local function game_header(game)
	if game and game.path then
		local menu_dir = game.path .. DIR_DELIM .. "menu"
		for _, f in ipairs(core.get_dir_list(menu_dir, false)) do
			if f == "header.png" then
				return menu_dir .. DIR_DELIM .. "header.png"
			end
		end
	end
	return nil
end
local function game_screenshot(game)
	if game and game.path then
		for _, f in ipairs(core.get_dir_list(game.path, false)) do
			if f == "screenshot.png" then
				return game.path .. DIR_DELIM .. "screenshot.png"
			end
		end
	end
	return defaulttexturedir .. "no_screenshot.png"
end

local function world_thumbnail(world, game)
	if world and world.path then
		for _, f in ipairs(core.get_dir_list(world.path, false)) do
			if f == "screenshot.png" then
				return world.path .. DIR_DELIM .. "screenshot.png"
			end
		end
	end
	return game_screenshot(game)
end

local function world_creative(world)
	if not world then
		return false
	end
	local conf = Settings(world.path .. DIR_DELIM .. "world.mt")
	return conf and conf:get_bool("creative_mode") or false
end

local function set_selected(tabdata, index)
	tabdata.sel = index
	core.settings:set("mainmenu_last_selected_world",
			menudata.worldlist:get_raw_index(index))
	menu_worldmt_legacy(index)
end

local function text_link(out, x, y, w, id, label)
	out[#out + 1] = ("label[%f,%f;%s]"):format(x, y, core.colorize("#8a909b", label))
	out[#out + 1] = ("style[%s;border=false;bgcolor=#00000000]"):format(id)
	out[#out + 1] = ("image_button[%f,%f;%f,0.5;%s;%s;]"):format(
			x - 0.12, y - 0.1, w, tex("ui_blank.png"), id)
end

local function get_formspec(tabview, name, tabdata)
	local CW = CONTENT_W or 15.5
	local CH = CONTENT_H or 7.1

	-- Point the player to ContentDB when no games are found
	if #pkgmgr.games == 0 then
		local hint_size = math.max(8, math.floor(18 * (TOUCH_FONT_SCALE or 1)))
		local hypertext = ("<global valign=middle halign=center size=%d>"):format(hint_size) ..
				fgettext_ne("Luanti is a game-creation platform that allows you to play many different games.") .. "\n" ..
				fgettext_ne("Luanti doesn't come with a game by default.") .. " " ..
				fgettext_ne("You need to install a game before you can create a world.")
		return table.concat({
			"hypertext[0.375,0;", CW - 0.75, ",", CH * 0.6, ";ht;",
			core.formspec_escape(hypertext), "]",
			"button[", CW / 2 - 2.5, ",", CH * 0.7, ";5,1.2;game_open_cdb;",
			fgettext("Install a game"), "]"})
	end

	local list = menudata.worldlist:get_list()
	local index = filterlist.get_current_index(menudata.worldlist,
			tonumber(core.settings:get("mainmenu_last_selected_world"))) or 0
	if index < 1 and #list > 0 then
		index = 1
	end
	if index > #list then
		index = #list
	end
	tabdata.sel = index

	local world = list[index]
	local game = world and pkgmgr.find_by_gameid(world.gameid) or current_game()
	local disabled = get_disabled_settings(game)

	local out = {}

	-- subgame icon strip (classic horizontal selector) ----------------------
	local gameid = game and game.id
	local icon_sz, icon_gap = 0.82, 0.16
	local strip_n = #pkgmgr.games + 1
	local strip_w = strip_n * (icon_sz + icon_gap)
	local sx = 0.1
	local sy = 0.1
	out[#out + 1] = ("box[0,0;%f,1.02;#0b0d1080]"):format(CW)
	for i, g in ipairs(pkgmgr.games) do
		local ix = sx + (i - 1) * (icon_sz + icon_gap)
		local icon = (g.menuicon_path or "") ~= "" and g.menuicon_path
				or defaulttexturedir .. "no_screenshot.png"
		out[#out + 1] = ("image[%f,%f;%f,%f;%s]"):format(ix, sy, icon_sz, icon_sz,
				core.formspec_escape(icon))
		if g.id == gameid then
			out[#out + 1] = ("box[%f,%f;%f,0.05;%s]"):format(ix, sy + icon_sz + 0.03,
					icon_sz, mm_theme.COLORS.accent)
		end
		out[#out + 1] = ("style[game_btn_%d;border=false;bgcolor=#00000000]"):format(i)
		out[#out + 1] = ("image_button[%f,%f;%f,%f;%s;game_btn_%d;]"):format(
				ix - 0.04, sy - 0.04, icon_sz + 0.08, icon_sz + 0.12,
				tex("ui_blank.png"), i)
	end
	local px = sx + #pkgmgr.games * (icon_sz + icon_gap)
	out[#out + 1] = ("image[%f,%f;%f,%f;%s]"):format(px + 0.12, sy + 0.12,
			icon_sz - 0.24, icon_sz - 0.24, tex("plus.png"))
	out[#out + 1] = "style[game_menu_install;border=false;bgcolor=#00000000]"
	out[#out + 1] = ("image_button[%f,%f;%f,%f;%s;game_menu_install;]"):format(
			px - 0.04, sy - 0.04, icon_sz + 0.08, icon_sz + 0.12, tex("ui_blank.png"))

	-- hero ------------------------------------------------------------------
	local hero_y, hero_h = 1.15, 3.0
	-- flat panel: no screenshot behind the title
	out[#out + 1] = ("box[0,%f;%f,%f;#0b0d1080]"):format(hero_y, CW, hero_h)
	out[#out + 1] = ("box[0,%f;%f,0.05;%s]"):format(hero_y, CW,
			mm_theme.COLORS.accent .. "88")
	out[#out + 1] = ("label[0.5,%f;%s]"):format(hero_y + 0.42,
			core.colorize(mm_theme.COLORS.accent, fgettext("Current game")))
	local header = game_header(game)
	if header then
		out[#out + 1] = ("image[0.5,%f;13.0,1.5;%s]"):format(
				hero_y + 0.72, core.formspec_escape(header))
	else
		out[#out + 1] = ("hypertext[0.5,%f;14,1.3;;<style size=%d>%s</style>]"):format(
				hero_y + 0.78,
				math.max(20, math.floor(52 * (TOUCH_FONT_SCALE or 1))),
				core.hypertext_escape(game and (game.title or game.id) or "?"))
	end
	local meta = fgettext("$1 worlds", #list)
	if game and game.author and game.author ~= "" then
		meta = meta .. "   ·   " .. fgettext("by $1", game.author)
	end
	out[#out + 1] = ("label[0.5,%f;%s]"):format(hero_y + 2.42,
			core.colorize("#b9bec7", meta))

	if world then
		out[#out + 1] = mm_theme.primary("play")
		out[#out + 1] = ("button[%f,%f;2.9,0.8;play;%s]"):format(
				CW - 3.3, hero_y + 2.0, fgettext("Play Game"))
	end

	-- section header --------------------------------------------------------
	local sec_y = hero_y + hero_h + 0.35
	out[#out + 1] = ("label[0,%f;%s]"):format(sec_y,
			core.colorize(mm_theme.COLORS.text_dim, fgettext("Worlds")))
	local actions = {}
	if world then
		actions[#actions + 1] = {type = "link", name = "world_delete",
				label = fgettext("Delete"), width = 1.5}
		actions[#actions + 1] = {type = "link", name = "world_configure",
				label = fgettext("Select Mods"), width = 2.2}
	end
	actions[#actions + 1] = {type = "link", name = "world_create",
			label = "＋ " .. fgettext("New World"), width = 2.5}
	local action_pos = mm_layout.right_align(CW, sec_y, actions, {gap = 0.2})
	for _, pos in ipairs(action_pos) do
		text_link(out, pos.x, pos.y, pos.w, pos.name, pos.label)
	end

	-- world cards -----------------------------------------------------------
	local cards_y = sec_y + 0.55
	local options_h = TOUCH_UI and 2.6 or 2.0
	local scroll_h = math.max(2.5, CH - cards_y - options_h)
	local cols, gap = 3, 0.28
	local card_w = (CW - 0.45 - gap * (cols - 1)) / cols
	local thumb_h = card_w * 9 / 16
	local card_h = thumb_h + 0.78

	if #list == 0 then
		out[#out + 1] = ("label[0.1,%f;%s]"):format(cards_y + 0.3,
				core.colorize(mm_theme.COLORS.text_dim, fgettext("No worlds yet for this game.")))
	else
		out[#out + 1] = ("scroll_container[0,%f;%f,%f;world_scroll;vertical;0.1;0]"):format(
				cards_y, CW - 0.2, scroll_h)
		for i, w in ipairs(list) do
			local cx = ((i - 1) % cols) * (card_w + gap)
			local cy = math.floor((i - 1) / cols) * (card_h + gap)
			local selected = (i == index)
			out[#out + 1] = ("image[%f,%f;%f,%f;%s]"):format(cx, cy, card_w,
					thumb_h, core.formspec_escape(world_thumbnail(w, game)))
			-- subtle per-card tint + mode badge
			local tints = { "#d9a44110", "#4f7d3a10", "#5b7fa810", "#b4544a10" }
			out[#out + 1] = ("box[%f,%f;%f,%f;%s]"):format(cx, cy, card_w, thumb_h,
					tints[((i - 1) % #tints) + 1])
			out[#out + 1] = ("box[%f,%f;1.6,0.36;#0a0c10C0]"):format(cx + 0.12, cy + 0.12)
			out[#out + 1] = ("label[%f,%f;%s]"):format(cx + 0.2, cy + 0.2,
					core.colorize("#d6d9df", world_creative(w) and fgettext("Creative") or fgettext("Survival")))
			if selected then
				out[#out + 1] = ("box[%f,%f;%f,0.05;%s]"):format(cx, cy, card_w, mm_theme.COLORS.accent)
				out[#out + 1] = ("box[%f,%f;%f,0.05;%s]"):format(cx, cy + card_h - 0.05,
						card_w, mm_theme.COLORS.accent)
				out[#out + 1] = ("box[%f,%f;0.05,%f;%s]"):format(cx, cy, card_h, mm_theme.COLORS.accent)
				out[#out + 1] = ("box[%f,%f;0.05,%f;%s]"):format(cx + card_w - 0.05, cy,
						card_h, mm_theme.COLORS.accent)
			end
			out[#out + 1] = ("label[%f,%f;%s]"):format(cx + 0.1, cy + thumb_h + 0.1,
					core.colorize(mm_theme.COLORS.text, core.formspec_escape(w.name)))
			out[#out + 1] = ("label[%f,%f;%s]"):format(cx + 0.1, cy + thumb_h + 0.45,
					core.colorize(mm_theme.COLORS.text_dim,
							game and core.formspec_escape(game.title or game.id) or ""))
			out[#out + 1] = ("style[world_card_%d;border=false;bgcolor=#00000000]"):format(i)
			out[#out + 1] = ("image_button[%f,%f;%f,%f;%s;world_card_%d;]"):format(
					cx, cy, card_w, card_h, tex("ui_blank.png"), i)
		end
		out[#out + 1] = "scroll_container_end[]"
	end

	-- world options ---------------------------------------------------------
	-- Text width depends on the language, so the three checkboxes share the
	-- widest column instead of using one hard-coded offset for every locale.
	local touch = TOUCH_UI
	local opt_y = CH - (touch and 2.55 or 1.95)
	if world then
		local options = {}
		if disabled["creative_mode"] == nil then
			options[#options + 1] = {type = "checkbox", name = "cb_creative_mode",
					label = fgettext("Creative Mode"),
					value = core.settings:get_bool("creative_mode")}
		end
		if disabled["enable_damage"] == nil then
			options[#options + 1] = {type = "checkbox", name = "cb_enable_damage",
					label = fgettext("Enable Damage"),
					value = core.settings:get_bool("enable_damage")}
		end
		if disabled["enable_server"] == nil then
			options[#options + 1] = {type = "checkbox", name = "cb_server",
					label = fgettext("Host Server"),
					value = core.settings:get_bool("enable_server")}
		end
		local pos = mm_layout.row(0, opt_y, options,
				{equal = true, gap = 0.12})
		for _, p in ipairs(pos) do
			out[#out + 1] = ("checkbox[%f,%f;%s;%s;%s]"):format(
					p.x, p.y, p.name, p.label, dump(p.value))
		end
	end

	if core.settings:get_bool("enable_server") and disabled["enable_server"] == nil then
		-- Keep the field row below the checkbox row on every screen size.
		local fy = math.max(CH - 1.25,
				opt_y + mm_layout.height("checkbox") + 0.25)
		local fields = mm_layout.row(0, fy, {
			{type = "field", name = "te_playername",
					label = fgettext("Name"), width = 3.2, gap = 0.2},
			{type = "pwdfield", name = "te_passwd",
					label = fgettext("Password"), width = 3.0, gap = 0.2},
			{type = "field", name = "te_serverport",
					label = fgettext("Port"), width = 1.5, gap = 0.3},
			{type = "checkbox", name = "cb_server_announce",
					label = fgettext("Announce Server"), dy = 0.2,
					value = core.settings:get_bool("server_announce")},
		})
		out[#out + 1] = ("field[%f,%f;%f,0.7;%s;%s;%s]"):format(
				fields[1].x, fields[1].y, fields[1].w, fields[1].name,
				fields[1].label, core.formspec_escape(current_name))
		out[#out + 1] = ("pwdfield[%f,%f;%f,0.7;%s;%s]"):format(
				fields[2].x, fields[2].y, fields[2].w, fields[2].name,
				fields[2].label)
		out[#out + 1] = ("field[%f,%f;%f,0.7;%s;%s;%s]"):format(
				fields[3].x, fields[3].y, fields[3].w, fields[3].name,
				fields[3].label, core.formspec_escape(current_port))
		out[#out + 1] = ("checkbox[%f,%f;%s;%s;%s]"):format(
				fields[4].x, fields[4].y, fields[4].name, fields[4].label,
				dump(fields[4].value))
	end

	return table.concat(out)
end

local function start_game(this, fields, selected)
	if selected == nil or selected < 1 then
		return
	end
	gamedata.selected_world = menudata.worldlist:get_raw_index(selected)
	if gamedata.selected_world == 0 then
		return
	end

	local world = menudata.worldlist:get_raw_element(gamedata.selected_world)
	local game_obj
	if world then
		game_obj = pkgmgr.find_by_gameid(world.gameid)
		if game_obj then
			core.settings:set("menu_last_game", game_obj.id)
		end
	end

	local disabled_settings = get_disabled_settings(game_obj)
	for k, _ in pairs(valid_disabled_settings) do
		local v = disabled_settings[k]
		if v ~= nil then
			if k == "enable_server" and v == true then
				error("Setting 'enable_server' cannot be force-enabled! The game.conf needs to be fixed.")
			end
			core.settings:set_bool(k, disabled_settings[k])
		end
	end

	if core.settings:get_bool("enable_server") then
		gamedata.mode       = "host"
		gamedata.playername = fields["te_playername"] or current_name
		gamedata.password   = fields["te_passwd"] or ""
		gamedata.port       = fields["te_serverport"] or current_port
		gamedata.address    = ""

		core.settings:set("port", gamedata.port)
		if fields["te_serveraddr"] ~= nil then
			core.settings:set("bind_address", fields["te_serveraddr"])
		end
	else
		gamedata.mode = "singleplayer"
	end

	core.start()
end

local function main_button_handler(this, fields, name, tabdata)
	assert(name == "local")

	if fields.game_menu_install or fields.game_open_cdb then
		local maintab = ui.find_by_name("maintab")
		local dlg = create_contentdb_dlg("game")
		dlg:set_parent(maintab)
		maintab:hide()
		dlg:show()
		return true
	end

	for i, g in ipairs(pkgmgr.games) do
		if fields["game_btn_" .. i] then
			apply_game(g)
			return true
		end
	end

	if this.dlg_create_world_closed_at == nil then
		this.dlg_create_world_closed_at = 0
	end

	if fields["te_playername"] then
		current_name = fields["te_playername"]
	end
	if fields["te_serverport"] then
		current_port = fields["te_serverport"]
	end

	-- card selection / double-click to play
	local list = menudata.worldlist:get_list()
	for i = 1, #list do
		if fields["world_card_" .. i] then
			set_selected(tabdata, i)
			local now = core.get_us_time()
			local dbl = (this.last_world_card == i) and
					(now - (this.last_world_card_time or 0) < 350000)
			this.last_world_card = i
			this.last_world_card_time = now
			if dbl then
				this.last_world_card = nil
				start_game(this, fields, i)
			end
			return true
		end
	end

	if fields["cb_creative_mode"] then
		core.settings:set("creative_mode", fields["cb_creative_mode"])
		menu_worldmt(tabdata.sel, "creative_mode", fields["cb_creative_mode"])
		return true
	end

	if fields["cb_enable_damage"] then
		core.settings:set("enable_damage", fields["cb_enable_damage"])
		menu_worldmt(tabdata.sel, "enable_damage", fields["cb_enable_damage"])
		return true
	end

	if fields["cb_server"] then
		core.settings:set("enable_server", fields["cb_server"])
		return true
	end

	if fields["cb_server_announce"] then
		core.settings:set("server_announce", fields["cb_server_announce"])
		menu_worldmt(tabdata.sel, "server_announce", fields["cb_server_announce"])
		return true
	end

	if fields["play"] ~= nil or (fields["key_enter"] and tabdata.sel) then
		start_game(this, fields, tabdata.sel)
		return true
	end

	if fields["world_create"] ~= nil then
		this.dlg_create_world_closed_at = 0
		local dlg = create_create_world_dlg()
		dlg:set_parent(this)
		this:hide()
		dlg:show()
		return true
	end

	if fields["world_delete"] ~= nil then
		local selected = tabdata.sel
		if selected and selected <= menudata.worldlist:size() then
			local world = list[selected]
			if world and world.name and world.name ~= "" then
				local raw = menudata.worldlist:get_raw_index(selected)
				local dlg = create_delete_world_dlg(world.name, raw)
				dlg:set_parent(this)
				this:hide()
				dlg:show()
			end
		end
		return true
	end

	if fields["world_configure"] ~= nil then
		local selected = tabdata.sel
		if selected then
			local dlg = create_configure_world_dlg(
					menudata.worldlist:get_raw_index(selected))
			if dlg then
				dlg:set_parent(this)
				this:hide()
				dlg:show()
			end
		end
		return true
	end
end

local function on_change(type)
	if type == "ENTER" then
		local game = current_game()
		if game then
			apply_game(game)
		else
			mm_game_theme.set_engine()
		end
	elseif type == "LEAVE" then
		menudata.worldlist:set_filtercriteria(nil)
	end
end

--------------------------------------------------------------------------------
return {
	name = "local",
	caption = fgettext("Start Game"),
	cbf_formspec = get_formspec,
	cbf_button_handler = main_button_handler,
	on_change = on_change
}
