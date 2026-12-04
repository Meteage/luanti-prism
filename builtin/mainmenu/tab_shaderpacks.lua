-- Luanti
-- SPDX-License-Identifier: LGPL-2.1-or-later

local C = mm_theme.COLORS

-- Scanned once when the tab is entered (or when the user presses Refresh),
-- never from the per-frame formspec builder.
local packs = {}
local scanned = false
local editing_params = false
local param_error = nil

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

local function trim(s)
	return (s:gsub("^%s+", ""):gsub("%s+$", ""))
end

local function parse_number(s)
	local n = tonumber(s)
	if not n or n ~= n or n == math.huge or n == -math.huge then
		return nil
	end
	return n
end

local function vector_components(value)
	if value:sub(1, 1) == "(" and value:sub(-1) == ")" then
		value = trim(value:sub(2, -2))
	end
	local parts = {}
	for part in value:gmatch("[^,%s]+") do
		parts[#parts + 1] = part
	end
	return parts
end

-- Mirrors the value parsing in shaderpack.cpp so an invalid override is caught
-- here instead of rejecting the whole pack on world entry.
local function valid_param_value(kind, value)
	value = trim(value)
	if value == "" then
		return true
	end
	if kind == "bool" then
		local lower = value:lower()
		return lower == "true" or lower == "false"
	elseif kind == "int" then
		local n = parse_number(value)
		return n ~= nil and n == math.floor(n) and
				n >= -2147483648 and n <= 2147483647
	elseif kind == "float" then
		return parse_number(value) ~= nil
	elseif kind == "vec2" or kind == "vec3" or kind == "vec4" then
		local count = tonumber(kind:sub(4))
		local parts = vector_components(value)
		if #parts ~= count then
			return false
		end
		for _, part in ipairs(parts) do
			if not parse_number(part) then
				return false
			end
		end
		return true
	end
	-- Unclassified values: allow bool or one to four numeric components,
	-- using parentheses and comma/space separated components as the engine does.
	local lower = value:lower()
	if lower == "true" or lower == "false" then
		return true
	end
	local parts = vector_components(value)
	if #parts == 1 then
		return parse_number(parts[1]) ~= nil
	elseif #parts >= 2 and #parts <= 4 then
		for _, part in ipairs(parts) do
			if not parse_number(part) then
				return false
			end
		end
		return true
	end
	return false
end

-- Collect adjustable uniforms from pack.conf. Values may be overridden by
-- minetest.conf keys so built-in packs can be tuned without editing them.
-- v2 packs can describe controls with param.<scope>.<name>.* metadata.
local PARAM_META_FIELDS = {
	type = true, min = true, max = true, step = true,
	label = true, description = true, enum = true,
}

local function parse_params(conf, pack_name)
	local params = {}
	local seen = {}
	local pass_names = {}

	for pass_name in (conf:get("passes") or ""):gmatch("[^,]+") do
		pass_name = trim(pass_name)
		if pass_name ~= "" then
			pass_names[pass_name] = true
		end
	end
	for _, key in ipairs(conf:get_names()) do
		local pass_name = key:match("^pass%.([^.]+)%.")
		if pass_name then
			pass_names[pass_name] = true
		end
	end

	local function meta_value(base, field, legacy_base)
		local value = clean_meta(conf:get(base .. "." .. field))
		if not value and legacy_base then
			value = clean_meta(conf:get(legacy_base .. "." .. field))
		end
		return value
	end

	local function meta_number(base, field, legacy_base)
		local value = meta_value(base, field, legacy_base)
		if not value then
			return nil
		end
		return parse_number(value)
	end

	local function meta_enum(base, legacy_base)
		local value = meta_value(base, "enum", legacy_base)
		local result = {}
		if not value then
			return result
		end
		for part in value:gmatch("[^,]+") do
			part = trim(part)
			if part ~= "" then
				result[#result + 1] = part
			end
		end
		return result
	end

	local function add(scope, pass_name, name, key)
		local id = scope .. "/" .. (pass_name or "") .. "/" .. name
		if seen[id] then
			return
		end
		local default = conf:get(key)
		if not default then
			return
		end
		seen[id] = true

		local meta_base = "param." .. scope
		if scope == "pass" then
			meta_base = meta_base .. "." .. pass_name
		end
		meta_base = meta_base .. "." .. name
		-- Pack-level uniforms also accept the shorthand
		-- uniform.<name>.<field> used by the early v2 spec.
		local legacy_meta_base = scope == "uniform"
				and ("uniform." .. name) or nil

		local explicit_type = meta_value(meta_base, "type", legacy_meta_base)
		if explicit_type then
			explicit_type = explicit_type:lower()
		end
		if explicit_type ~= "float" and explicit_type ~= "int" and
				explicit_type ~= "bool" and explicit_type ~= "vec2" and
				explicit_type ~= "vec3" and explicit_type ~= "vec4" then
			explicit_type = nil
		end

		local setting_key
		if scope == "pass" then
			setting_key = "shader_pack_override." .. pack_name .. ".pass." ..
					pass_name .. "." .. name
		else
			setting_key = "shader_pack_override." .. pack_name .. "." ..
					scope .. "." .. name
		end
		local value = core.settings:get(setting_key) or default
		value = trim(value)

		local kind = explicit_type
		if not kind then
			kind = "string"
			if value == "true" or value == "false" then
				kind = "bool"
			elseif tonumber(value) then
				kind = value:find("[%.eE]") and "float" or "int"
			elseif value:find(",") then
				kind = "vector"
			end
		end

		local heuristic_min, heuristic_max
		if kind == "int" then
			local n = tonumber(value) or 0
			heuristic_min = math.min(0, n * 2)
			heuristic_max = math.max(10, n * 2)
		elseif kind == "float" then
			local n = tonumber(value) or 0
			heuristic_min = math.min(0, n * 2)
			heuristic_max = math.max(1, n * 2)
		else
			heuristic_min, heuristic_max = 0, 1
		end

		local min = meta_number(meta_base, "min", legacy_meta_base)
				or heuristic_min
		local max = meta_number(meta_base, "max", legacy_meta_base)
				or heuristic_max
		if max <= min then
			max = min + 1
		end
		local step = meta_number(meta_base, "step", legacy_meta_base)
		if kind == "int" then
			step = step or 1
			if step < 1 then
				step = 1
			end
		elseif kind == "float" then
			if step and step <= 0 then
				step = nil
			end
		else
			step = nil
		end

		params[#params + 1] = {
			scope = scope,
			pass_name = pass_name,
			name = name,
			key = key,
			default = default,
			value = value,
			kind = kind,
			min = min,
			max = max,
			step = step,
			label = meta_value(meta_base, "label", legacy_meta_base) or name,
			description = meta_value(meta_base, "description",
					legacy_meta_base),
			enum = meta_enum(meta_base, legacy_meta_base),
			setting_key = setting_key,
		}
	end

	for _, key in ipairs(conf:get_names()) do
		local name
		local pass_name
		if key:match("^uniform%.") then
			local path = key:sub(#"uniform." + 1)
			local _, suffix = path:match("^(.+)%.([^.]+)$")
			if not (suffix and PARAM_META_FIELDS[suffix]) then
				add("uniform", nil, path, key)
			end
		elseif key:match("^nodes%.uniform%.") then
			name = key:sub(#"nodes.uniform." + 1)
			add("nodes", nil, name, key)
		elseif key:match("^objects%.uniform%.") then
			name = key:sub(#"objects.uniform." + 1)
			add("objects", nil, name, key)
		else
			pass_name, name = key:match("^pass%.([^.]+)%.uniform%.(.+)$")
			if pass_name then
				add("pass", pass_name, name, key)
			end
		end
	end

	-- v1 pass uniform fallback: <pass>.uniform.<name>
	for _, key in ipairs(conf:get_names()) do
		local prefix, name = key:match("^(.+)%.uniform%.(.+)$")
		if prefix and pass_names[prefix] and prefix ~= "nodes" and
				prefix ~= "objects" then
			add("pass", prefix, name, key)
		end
	end

	table.sort(params, function(a, b)
		if a.scope ~= b.scope then
			return a.scope < b.scope
		end
		if (a.pass_name or "") ~= (b.pass_name or "") then
			return (a.pass_name or "") < (b.pass_name or "")
		end
		return a.name < b.name
	end)
	return params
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
		params = parse_params(conf, name),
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
	if editing_params and active_pack then
		actions[#actions + 1] = {type = "link", name = "shaderpacks_back",
				label = fgettext("Back"), width = 1.0}
	elseif active ~= "" then
		actions[#actions + 1] = {type = "link", name = "shaderpacks_disable",
				label = fgettext("Disable shaders"), width = 1.6}
		if active_pack and #active_pack.params > 0 then
			actions[#actions + 1] = {type = "link", name = "shaderpacks_params",
					label = fgettext("Parameters"), width = 1.3}
		end
	end
	actions[#actions + 1] = {type = "link", name = "shaderpacks_refresh",
			label = fgettext("Refresh"), width = 1.2}
	actions[#actions + 1] = {type = "link", name = "shaderpacks_open",
			label = fgettext("Open folder"), width = 1.4}
	local action_pos = mm_layout.right_align(CW - 0.1, 0.12, actions, {gap = 0.2})
	for _, pos in ipairs(action_pos) do
		text_link(out, pos.x, pos.y, pos.w, pos.name, pos.label)
	end

	-- Parameter editor ------------------------------------------------------
	if editing_params and active_pack and #active_pack.params > 0 then
		local panel_y = header_h + 0.2
		local panel_h = CH - panel_y - 0.45
		out[#out + 1] = ("box[0,%f;%f,%f;%s]"):format(panel_y, CW, panel_h,
				C.card)
		out[#out + 1] = ("label[0.15,%f;%s]"):format(panel_y + 0.12,
				core.colorize(C.accent,
						fitted_escaped(fgettext("Parameters: $1", active_pack.title),
								CW - 0.3)))

		local list_y = panel_y + 0.65
		local label_w = 4.7
		for i, p in ipairs(active_pack.params) do
			local y = list_y + (i - 1) * 0.82
			local prefix = p.scope == "pass" and (p.pass_name .. " · ")
					or (p.scope .. " · ")
			out[#out + 1] = ("label[0.05,%f;%s]"):format(y,
					core.colorize(C.text, fitted(prefix .. p.label, label_w)))
			if p.description then
				out[#out + 1] = ("label[0.15,%f;%s]"):format(y + 0.34,
						core.colorize(C.text_dim,
								fitted(p.description, label_w)))
			end

			local field_name = "param_" .. i
			local tooltip = p.description and
					("tooltip[%s;%s]"):format(field_name,
							core.formspec_escape(p.description)) or ""

			if #p.enum > 0 then
				local selected = 1
				for index, option in ipairs(p.enum) do
					if option == p.value then
						selected = index
						break
					end
				end
				local options = {}
				for index, option in ipairs(p.enum) do
					options[index] = core.formspec_escape(option)
				end
				out[#out + 1] = ("dropdown[5.0,%f;%f,0.5;%s;%s;%d]"):format(
						y + 0.3, CW - 5.5, field_name,
						table.concat(options, ","), selected)
				if tooltip ~= "" then
					out[#out + 1] = tooltip
				end
			elseif p.kind == "bool" then
				local selected = p.value == "true" and "true" or "false"
				out[#out + 1] = ("checkbox[5.0,%f;%s;;%s]"):format(
						y + 0.3, field_name, selected)
				out[#out + 1] = ("label[5.6,%f;%s]"):format(y + 0.28,
						core.colorize(C.text_dim, p.value))
				if tooltip ~= "" then
					out[#out + 1] = tooltip
				end
			elseif p.kind == "float" or p.kind == "int" then
				local range = p.max - p.min
				local numeric = math.max(p.min,
						math.min(p.max, parse_number(p.value) or p.min))
				if p.step and p.step > 0 then
					numeric = p.min +
							math.floor((numeric - p.min) / p.step + 0.5) * p.step
					numeric = math.max(p.min, math.min(p.max, numeric))
				end
				local value = math.floor((numeric - p.min) / range * 1000 + 0.5)
				value = math.max(0, math.min(1000, value))
				local smallstep = 5
				if p.step and p.step > 0 then
					smallstep = math.floor(p.step / range * 1000 + 0.5)
					smallstep = math.max(1, math.min(1000, smallstep))
				end
				local largestep = math.min(1000, smallstep * 10)
				out[#out + 1] = ("scrollbaroptions[min=0;max=1000;smallstep=%d;" ..
						"largestep=%d;thumbsize=0]"):format(smallstep, largestep)
				out[#out + 1] = ("scrollbar[5.0,%f;%f,0.3;horizontal;%s;%d]"):format(
						y + 0.3, CW - 8.6, field_name, value)
				local shown = p.kind == "int"
						and ("%d"):format(tonumber(p.value) or 0)
						or ("%.3g"):format(tonumber(p.value) or 0)
				out[#out + 1] = ("label[%f,%f;%s]"):format(CW - 3.4, y + 0.28,
						core.colorize(C.text_dim, shown))
				if tooltip ~= "" then
					out[#out + 1] = tooltip
				end
			else
				out[#out + 1] = ("field[5.0,%f;%f,0.5;%s;;%s]"):format(
						y + 0.05, CW - 5.5, field_name,
						core.formspec_escape(p.value))
				if tooltip ~= "" then
					out[#out + 1] = tooltip
				end
			end
		end
		if param_error then
			out[#out + 1] = ("label[0.15,%f;%s]"):format(CH - 1.75,
					core.colorize(C.danger,
							fitted_escaped(param_error, CW - 0.3)))
		end
		out[#out + 1] = ("button[0.15,%f;2.0,0.6;shaderparams_apply;%s]"):format(
				CH - 1.45, fgettext("Apply"))
		out[#out + 1] = ("button[2.3,%f;2.0,0.6;shaderparams_reset;%s]"):format(
				CH - 1.45, fgettext("Reset"))
		out[#out + 1] = ("label[%f,%f;%s]"):format(4.5, CH - 1.15,
				core.colorize(C.text_dim,
						fitted_escaped(fgettext("Parameters take effect when you enter a world."),
								CW - 4.7)))
		return table.concat(out)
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

	if fields.shaderpacks_params then
		editing_params = true
		param_error = nil
		return true
	end

	if fields.shaderpacks_back then
		editing_params = false
		param_error = nil
		return true
	end

	if fields.shaderpacks_disable then
		core.settings:set("shader_pack", "")
		editing_params = false
		param_error = nil
		rescan()
		return true
	end

	local active = (core.settings:get("shader_pack") or ""):trim()
	local active_pack
	for _, pack in ipairs(packs) do
		if pack.name == active then
			active_pack = pack
			break
		end
	end

	if fields.shaderparams_apply and active_pack then
		local invalid = {}
		for i, p in ipairs(active_pack.params) do
			local field_name = "param_" .. i
			local value
			local bad = false
			if #p.enum > 0 then
				if fields[field_name] ~= nil then
					local index = tonumber(fields[field_name])
					value = index and p.enum[math.floor(index + 0.5)]
					bad = value == nil
				end
			elseif p.kind == "bool" then
				value = fields[field_name] == "true" and "true" or "false"
			elseif p.kind == "float" or p.kind == "int" then
				-- Only changed scrollbars may be present in fields. Keep the
				-- existing value when this one was not submitted.
				local raw = tonumber(fields[field_name])
				if raw then
					raw = math.max(0, math.min(1000, raw))
					local n = p.min + (p.max - p.min) * raw / 1000
					if p.step and p.step > 0 then
						n = p.min +
								math.floor((n - p.min) / p.step + 0.5) * p.step
						n = math.max(p.min, math.min(p.max, n))
					end
					if p.kind == "int" then
						n = math.floor(n + 0.5)
						value = ("%d"):format(n)
					else
						value = ("%.3f"):format(n)
					end
				end
			else
				local submitted = fields[field_name]
				if submitted ~= nil then
					value = trim(submitted)
				end
			end
			if value ~= nil then
				if bad or not valid_param_value(p.kind, value) then
					invalid[#invalid + 1] = p.label or p.name
				elseif value ~= "" then
					core.settings:set(p.setting_key, value)
				else
					core.settings:remove(p.setting_key)
				end
			end
		end
		if #invalid > 0 then
			param_error = fgettext("Invalid values were not saved: $1",
					table.concat(invalid, ", "))
		else
			param_error = nil
		end
		core.settings:write()
		rescan()
		return true
	end

	if fields.shaderparams_reset and active_pack then
		for _, p in ipairs(active_pack.params) do
			core.settings:remove(p.setting_key)
		end
		param_error = nil
		core.settings:write()
		rescan()
		return true
	end

	for i, pack in ipairs(packs) do
		if fields["shaderpack_card_" .. i] then
			core.settings:set("shader_pack", pack.name)
			editing_params = false
			param_error = nil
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
