-- Luanti
-- SPDX-License-Identifier: LGPL-2.1-or-later

local C = mm_theme.COLORS

-- Scanned once when the tab is entered (or when the user presses Refresh),
-- never from the per-frame formspec builder.
local packs = {}
local scanned = false

local function tex(name)
	return mm_theme.tex(name)
end

local function safe_dir_list(path, want_dirs)
	local ok, list = pcall(core.get_dir_list, path, want_dirs)
	if ok and type(list) == "table" then
		return list
	end
	return {}
end

local function user_shaderpacks_dir()
	return core.get_user_path() .. DIR_DELIM .. "shaderpacks"
end

local function share_shaderpacks_dir()
	return core.get_texturepath_share() .. DIR_DELIM .. ".." ..
			DIR_DELIM .. "client" .. DIR_DELIM .. "shaderpacks"
end

local function clean_meta(value)
	if type(value) ~= "string" then
		return nil
	end
	value = value:gsub("[\r\n]+", " "):trim()
	if value == "" then
		return nil
	end
	return value
end

local function read_pack(dir, name, source)
	local has_conf = false
	for _, file in ipairs(safe_dir_list(dir, false)) do
		if file == "pack.conf" then
			has_conf = true
			break
		end
	end
	if not has_conf then
		return nil
	end

	local conf = Settings(dir .. DIR_DELIM .. "pack.conf")
	if not conf then
		return nil
	end

	return {
		name = name,
		title = clean_meta(conf:get("title")) or name,
		description = clean_meta(conf:get("description"))
				or fgettext("No description"),
		author = clean_meta(conf:get("author")),
		source = source,
	}
end

local function rescan()
	local result = {}
	local seen = {}

	local function scan(root, source)
		for _, name in ipairs(safe_dir_list(root, true)) do
			if name ~= "." and name ~= ".." and not seen[name] then
				local pack = read_pack(root .. DIR_DELIM .. name, name, source)
				if pack then
					-- User packs are scanned first, so they win on a name clash.
					seen[name] = true
					result[#result + 1] = pack
				end
			end
		end
	end

	scan(user_shaderpacks_dir(), "user")
	scan(share_shaderpacks_dir(), "builtin")

	table.sort(result, function(a, b)
		local at, bt = a.title:lower(), b.title:lower()
		if at == bt then
			return a.name < b.name
		end
		return at < bt
	end)

	packs = result
	scanned = true
end

local function open_user_folder()
	local dir = user_shaderpacks_dir()
	local ok = pcall(core.create_dir, dir)
	if not ok then
		core.log("warning", "Could not create shader pack directory: " .. dir)
	end
	pcall(core.open_dir, dir)
end

local function text_link(out, x, y, w, id, label)
	out[#out + 1] = ("label[%f,%f;%s]"):format(x, y,
			core.colorize(C.text_dim, label))
	out[#out + 1] = ("style[%s;border=false;bgcolor=#00000000]"):format(id)
	out[#out + 1] = ("image_button[%f,%f;%f,0.5;%s;%s;]"):format(
			x - 0.12, y - 0.1, w, tex("ui_blank.png"), id)
end

local function badge_width(text)
	return math.max(1.0, mm_layout.text_width(text) + 0.35)
end

local function badge(out, x, y, text, bgcolor, textcolor)
	local w = badge_width(text)
	out[#out + 1] = ("box[%f,%f;%f,0.42;%s]"):format(x, y, w, bgcolor)
	out[#out + 1] = ("label[%f,%f;%s]"):format(x + 0.13, y + 0.08,
			core.colorize(textcolor, text))
end

-- Escape unescaped text (pack metadata/paths) before fitting it to a label.
local function fitted(text, max_width)
	return mm_layout.fit_text(core.formspec_escape(text), max_width)
end

-- Text coming from fgettext() is already formspec-escaped.
local function fitted_escaped(text, max_width)
	return mm_layout.fit_text(text, max_width)
end

local function get_formspec(tabview, name, tabdata)
	if not scanned then
		rescan()
	end

	local CW = CONTENT_W or 18.5
	local CH = CONTENT_H or 12.9
	local out = {}

	-- Header -----------------------------------------------------------------
	local label_h = mm_layout.height("label")
	local header_h = 1.55
	local title_y = 0.12
	local status_y = title_y + label_h + 0.18
	local postproc_y = status_y + label_h + 0.18

	out[#out + 1] = ("box[0,0;%f,%f;#0b0d1080]"):format(CW, header_h)
	out[#out + 1] = ("box[0,0;%f,0.05;%s]"):format(CW, C.accent .. "88")
	out[#out + 1] = ("label[0.15,%f;%s]"):format(title_y,
			core.colorize(C.accent, fgettext("Shader Packs")))

	local active = (core.settings:get("shader_pack") or ""):trim()
	local active_pack
	for _, pack in ipairs(packs) do
		if pack.name == active then
			active_pack = pack
			break
		end
	end

	local status, status_color
	if active == "" then
		status = fgettext("Shaders disabled")
		status_color = C.text_dim
	elseif active_pack then
		status = fgettext("Current shader pack: $1", active_pack.title)
		status_color = C.text
	else
		status = fgettext("Current setting: $1 (not found)", active)
		status_color = C.danger
	end
	out[#out + 1] = ("label[0.15,%f;%s]"):format(status_y,
			core.colorize(status_color, fitted_escaped(status, CW - 0.3)))

	local postproc = core.settings:get_bool("enable_post_processing")
	local postproc_text = postproc
			and fgettext("Built-in post-processing is on: the pack runs after it.")
			or fgettext("Built-in post-processing is off: only the shader pack runs.")
	out[#out + 1] = ("label[0.15,%f;%s]"):format(postproc_y,
			core.colorize(C.text_dim, fitted_escaped(postproc_text, CW - 0.3)))

	local actions = {}
	if active ~= "" then
		actions[#actions + 1] = {type = "link", name = "shaderpacks_disable",
				label = fgettext("Disable shaders"), width = 1.6}
	end
	actions[#actions + 1] = {type = "link", name = "shaderpacks_refresh",
			label = fgettext("Refresh"), width = 1.2}
	actions[#actions + 1] = {type = "link", name = "shaderpacks_open",
			label = fgettext("Open folder"), width = 1.4}
	local action_pos = mm_layout.right_align(CW - 0.1, 0.12, actions, {gap = 0.2})
	for _, pos in ipairs(action_pos) do
		text_link(out, pos.x, pos.y, pos.w, pos.name, pos.label)
	end

	-- Pack cards -------------------------------------------------------------
	local cards_y = header_h + 0.2
	local footer_y = CH - 0.32
	local scroll_h = math.max(2.0, footer_y - 0.35 - cards_y)

	if #packs == 0 then
		out[#out + 1] = ("label[0.15,%f;%s]"):format(cards_y + 0.2,
				core.colorize(C.text, fgettext("No shader packs found.")))
		out[#out + 1] = ("label[0.15,%f;%s]"):format(cards_y + 0.7,
				core.colorize(C.text_dim, fgettext("Put shader packs in:")))
		out[#out + 1] = ("label[0.15,%f;%s]"):format(cards_y + 1.05,
				core.colorize(C.text, fitted(user_shaderpacks_dir(), CW - 0.4)))
	else
		local cols = TOUCH_UI and 2 or 3
		local gap = TOUCH_UI and 0.3 or 0.28
		local card_w = (CW - 0.45 - gap * (cols - 1)) / cols
		local card_h = TOUCH_UI and 2.8 or 2.6
		local text_w = card_w - 0.3
		local title_dy = 0.18
		local desc_dy = title_dy + label_h + 0.4
		local author_dy = desc_dy + label_h + 0.2

		out[#out + 1] = ("scroll_container[0,%f;%f,%f;shaderpacks_scroll;vertical;0.1;0]"):format(
				cards_y, CW - 0.2, scroll_h)
		for i, pack in ipairs(packs) do
			local cx = ((i - 1) % cols) * (card_w + gap)
			local cy = math.floor((i - 1) / cols) * (card_h + gap)
			local is_active = (active ~= "" and pack.name == active)

			out[#out + 1] = ("box[%f,%f;%f,%f;%s]"):format(cx, cy, card_w, card_h, C.card)
			out[#out + 1] = ("box[%f,%f;%f,0.04;%s]"):format(cx, cy, card_w,
					is_active and C.accent or C.card_edge)
			out[#out + 1] = ("label[%f,%f;%s]"):format(cx + 0.15, cy + title_dy,
					core.colorize(C.text, fitted(pack.title, text_w)))
			out[#out + 1] = ("label[%f,%f;%s]"):format(cx + 0.15, cy + desc_dy,
					core.colorize(C.text_dim, fitted(pack.description, text_w)))
			if pack.author then
				out[#out + 1] = ("label[%f,%f;%s]"):format(cx + 0.15, cy + author_dy,
						core.colorize(C.text_dim,
								fitted_escaped(fgettext("by $1", pack.author), text_w)))
			end

			local source = pack.source == "builtin"
					and fgettext("Built-in") or fgettext("User")
			badge(out, cx + 0.15, cy + card_h - 0.5, source, C.surface_hi, C.text_dim)
			if is_active then
				local label = fgettext("Enabled")
				local w = badge_width(label)
				badge(out, cx + card_w - 0.15 - w, cy + card_h - 0.5,
						label, C.accent, C.accent_txt)
			end

			if is_active then
				out[#out + 1] = ("box[%f,%f;%f,0.05;%s]"):format(cx, cy, card_w, C.accent)
				out[#out + 1] = ("box[%f,%f;%f,0.05;%s]"):format(cx, cy + card_h - 0.05,
						card_w, C.accent)
				out[#out + 1] = ("box[%f,%f;0.05,%f;%s]"):format(cx, cy, card_h, C.accent)
				out[#out + 1] = ("box[%f,%f;0.05,%f;%s]"):format(cx + card_w - 0.05, cy,
						card_h, C.accent)
			end

			out[#out + 1] = ("style[shaderpack_card_%d;border=false;bgcolor=#00000000]"):format(i)
			out[#out + 1] = ("image_button[%f,%f;%f,%f;%s;shaderpack_card_%d;]"):format(
					cx, cy, card_w, card_h, tex("ui_blank.png"), i)
		end
		out[#out + 1] = "scroll_container_end[]"
	end

	out[#out + 1] = ("label[0,%f;%s]"):format(footer_y,
			core.colorize(C.text_dim,
					fitted_escaped(fgettext("Shaders take effect when you enter a world."),
							CW - 0.2)))

	return table.concat(out)
end

local function main_button_handler(this, fields, name, tabdata)
	if fields.shaderpacks_refresh then
		rescan()
		return true
	end

	if fields.shaderpacks_open then
		open_user_folder()
		return true
	end

	if fields.shaderpacks_disable then
		core.settings:set("shader_pack", "")
		rescan()
		return true
	end

	for i, pack in ipairs(packs) do
		if fields["shaderpack_card_" .. i] then
			core.settings:set("shader_pack", pack.name)
			rescan()
			return true
		end
	end

	return false
end

local function on_change(type)
	if type == "ENTER" then
		mm_game_theme.set_engine()
		rescan()
	end
end

return {
	name = "shaderpacks",
	caption = fgettext("Shader Packs"),
	cbf_formspec = get_formspec,
	cbf_button_handler = main_button_handler,
	on_change = on_change,
}
