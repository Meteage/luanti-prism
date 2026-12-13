-- Luanti
-- Copyright (C) 2014 sapier
-- SPDX-License-Identifier: LGPL-2.1-or-later


--------------------------------------------------------------------------------
-- A tabview implementation                                                   --
-- Usage:                                                                     --
-- tabview.create: returns initialized tabview raw element                    --
-- element.add(tab): add a tab declaration                                    --
-- element.handle_buttons()                                                   --
-- element.handle_events()                                                    --
-- element.getFormspec() returns formspec of tabview                          --
--------------------------------------------------------------------------------

--------------------------------------------------------------------------------
local function add_tab(self,tab)
	assert(tab.size == nil or (type(tab.size) == table and
			tab.size.x ~= nil and tab.size.y ~= nil))
	assert(tab.cbf_formspec ~= nil and type(tab.cbf_formspec) == "function")
	assert(tab.cbf_button_handler == nil or
			type(tab.cbf_button_handler) == "function")
	assert(tab.cbf_events == nil or type(tab.cbf_events) == "function")

	local newtab = {
		name = tab.name,
		caption = tab.caption,
		button_handler = tab.cbf_button_handler,
		event_handler = tab.cbf_events,
		get_formspec = tab.cbf_formspec,
		tabsize = tab.tabsize,
		formspec_version = tab.formspec_version or 6,
		on_change = tab.on_change,
		section = tab.section,
		nav_icon = tab.nav_icon,
		tabdata = {},
	}

	self.tablist[#self.tablist + 1] = newtab

	if self.last_tab_index == #self.tablist then
		self.current_tab = tab.name
		if tab.on_activate ~= nil then
			tab.on_activate(nil,tab.name)
		end
	end
end

--------------------------------------------------------------------------------
local NAV_ICONS = {
	["local"] = "ui_nav_play.png",
	online = "ui_nav_online.png",
	content = "ui_nav_content.png",
	about = "ui_nav_info.png",
}

local function nav_caption(self, tab)
	local caption = tab.caption
	if type(caption) == "function" then
		caption = caption(self)
	end
	return caption
end

local function sidebar_row(out, x, w, max_right, y, name, label, icon, selected)
	local C = mm_theme.COLORS
	local h = 0.72
	local icon_size = mm_layout.height("icon")
	local label_h = mm_layout.height("label")

	-- icon slot + label, so translators can make the caption as long as the
	-- language needs without hard-coded offsets.
	local pos = mm_layout.row(x + 0.2, y, {
		{type = "icon", width = icon_size, gap = 0.17,
				dy = (h - icon_size) / 2},
		{type = "label", label = label, dy = (h - label_h) / 2},
	})
	local icon_pos, label_pos = pos[1], pos[2]
	label = mm_layout.fit_text(label, max_right - label_pos.x)

	if selected then
		out[#out + 1] = ("box[%f,%f;0.08,%f;%s]"):format(x, y, h, C.accent)
	end
	out[#out + 1] = ("image[%f,%f;%f,%f;%s]"):format(icon_pos.x, icon_pos.y,
			icon_size, icon_size, mm_theme.tex(icon))
	out[#out + 1] = ("label[%f,%f;%s]"):format(label_pos.x, label_pos.y,
			core.colorize(selected and C.text or C.text_dim, label))
	-- transparent click target, drawn last so it sits on top
	out[#out + 1] = ("style[%s;border=false;bgcolor=#00000000]"):format(name)
	out[#out + 1] = ("image_button[%f,%f;%f,%f;%s;%s;]"):format(x, y, w, h,
			mm_theme.tex("ui_blank.png"), name)
end

local function sidebar_formspec(self, plan)
	local C = mm_theme.COLORS
	local SW, H = plan.SW, plan.H
	local out = {}
	local x = 0.35
	local w = SW - 0.7
	local max_right = SW - 0.15

	-- brand
	out[#out + 1] = ("image[0.4,0.42;0.62,0.62;%s]"):format(mm_theme.tex("logo.png"))
	out[#out + 1] = "label[1.14,0.6;Luanti Prism]"
	local version = ""
	if core.get_version then
		version = core.get_version().string or ""
	end
	out[#out + 1] = ("label[1.14,1.0;%s]"):format(core.colorize(C.text_dim, version))
	out[#out + 1] = ("box[0.3,1.35;%f,0.04;%s]"):format(SW - 0.6, C.edge_light)

	-- grouped pages (about is rendered at the bottom instead)
	local y = 1.65
	local about_index
	for i, tab in ipairs(self.tablist) do
		if tab.name == "about" then
			about_index = i
		else

			sidebar_row(out, x, w, max_right, y, "tabselect_" .. i,
					nav_caption(self, tab),
					tab.nav_icon or NAV_ICONS[tab.name] or "ui_nav_info.png",
					i == self.last_tab_index)
			y = y + 0.84
		end
	end

	-- bottom: about + settings
	local by = H - 1.95
	out[#out + 1] = ("box[0.3,%f;%f,0.04;%s]"):format(by - 0.3, SW - 0.6, C.edge_light)
	if about_index then
		sidebar_row(out, x, w, max_right, by, "tabselect_" .. about_index,
				nav_caption(self, self.tablist[about_index]),
				NAV_ICONS.about, about_index == self.last_tab_index)
	end
	if self.end_button then
		sidebar_row(out, x, w, max_right, by + 0.82, self.end_button.name,
				self.end_button.label, "settings_btn.png", false)
	end
	return table.concat(out)
end

--------------------------------------------------------------------------------
local function get_window_formspec_size()
	-- Use a logical size slightly larger than max_formspec_size so the engine
	-- clamps it and the menu fills the whole window.
	local aspect = 1.6
	if core.get_window_info then
		local info = core.get_window_info()
		if info then
			if info.size and info.size.y and info.size.y > 0 then
				aspect = info.size.x / info.size.y
			elseif info.max_formspec_size and info.max_formspec_size.y > 0 then
				aspect = info.max_formspec_size.x / info.max_formspec_size.y
			end
		end
	end
	local H = 14.5
	return H * aspect, H
end

--------------------------------------------------------------------------------
local function get_formspec(self)
	if self.hidden or (self.parent ~= nil and self.parent.hidden) then
		return ""
	end
	local tab = self.tablist[self.last_tab_index]
	local orig_tsize = tab.tabsize or { width = self.width, height = self.height }
	local TOUCH_GUI = core.settings:get_bool("touch_gui")

	local plan
	if self.vertical then
		local W, H = 25.0, 14.2
		local SW = 4.6
		local CX = SW + 0.95
		local CY = 0.65
		local CW = W - CX - 0.95
		local CH = H - CY - 0.65
		plan = { W = W, H = H, SW = SW, CX = CX, CY = CY, CW = CW, CH = CH }
		CONTENT_X, CONTENT_Y, CONTENT_W, CONTENT_H = CX, CY, CW, CH

		-- the old gamebar is replaced by the subgame switcher in the local tab
		local bar = ui.find_by_name("game_button_bar")
		if bar then
			bar.hidden = true
		end
	end

	local content, prepend = tab.get_formspec(self, tab.name, tab.tabdata, tab.tabsize)

	if plan then
		local C = mm_theme.COLORS
		local W, H, SW = plan.W, plan.H, plan.SW
		local out = {}

		if tab.formspec_version then
			out[#out + 1] = ("formspec_version[%d]"):format(tab.formspec_version)
		end
		out[#out + 1] = ("size[%f,%f,false]"):format(W, H)
		out[#out + 1] = "anchor[0.5,0.5]"
		out[#out + 1] = "bgcolor[;neither]"

		-- High-DPI touch screens report a much bigger font, which overflows the
		-- fixed 25x14.2 layout. Scale the text down to keep the proportions.
		if TOUCH_UI and TOUCH_FONT_SCALE and TOUCH_FONT_SCALE ~= 1 then
			local fs = ("*%s"):format(TOUCH_FONT_SCALE)
			for _, el in ipairs({"label", "button", "button_exit", "checkbox",
					"field", "pwdfield", "textlist", "hypertext", "vertlabel",
					"tabheader"}) do
				out[#out + 1] = ("style_type[%s;font_size=%s]"):format(el, fs)
			end
		end

		-- dark scrim so text stays readable over the background
		local scrim = mm_game_theme.has_image_bg and "#0a0c10b4" or "#0a0c1066"
		out[#out + 1] = ("box[0,0;%f,%f;%s]"):format(W, H, scrim)
		out[#out + 1] = ("box[0,0;%f,%f;%s]"):format(SW, H, C.sidebar)
		out[#out + 1] = ("box[%f,0;0.04,%f;#ffffff12]"):format(SW - 0.02, H)

		out[#out + 1] = ("label[%f,%f;%s]"):format(plan.CX, H - 0.4,
				core.colorize("#3f4550", "Luanti Prism " ..
						(core.get_version and core.get_version().string or "")))

		out[#out + 1] = sidebar_formspec(self, plan)
		out[#out + 1] = ("container[%f,%f]"):format(plan.CX, plan.CY)
		out[#out + 1] = content
		out[#out + 1] = "container_end[]"
		return table.concat(out)
	end

	local tsize = { width = orig_tsize.width, height = orig_tsize.height }
	tsize.height = tsize.height
		+ TABHEADER_H -- tabheader included in formspec size
		+ (TOUCH_GUI and GAMEBAR_OFFSET_TOUCH or GAMEBAR_OFFSET_DESKTOP)
		+ GAMEBAR_H -- gamebar included in formspec size

	if self.parent == nil and not prepend then
		prepend = string.format("size[%f,%f,%s]", tsize.width, tsize.height,
				dump(self.fixed_size))

		local anchor_pos = TABHEADER_H + orig_tsize.height / 2
		prepend = prepend .. ("anchor[0.5,%f]"):format(anchor_pos / tsize.height)

		if tab.formspec_version then
			prepend = ("formspec_version[%d]"):format(tab.formspec_version) .. prepend
		end
	end

	local end_button_size = 0.75

	local tab_header_size = { width = tsize.width, height = TABHEADER_H }
	if self.end_button then
		tab_header_size.width = tab_header_size.width - end_button_size - 0.1
	end

	local formspec = (prepend or "")
	formspec = formspec .. ("bgcolor[;neither]container[0,%f]box[0,0;%f,%f;%s]box[0.1,0.1;%f,%f;%s]"):format(
			TABHEADER_H, orig_tsize.width, orig_tsize.height, mm_theme.COLORS.edge_dark,
			orig_tsize.width - 0.2, orig_tsize.height - 0.2, mm_theme.COLORS.panel)
	formspec = formspec .. self:tab_header(tab_header_size) .. content

	if self.end_button then
		formspec = formspec ..
				("style[%s;noclip=true;border=false]"):format(self.end_button.name) ..
				("tooltip[%s;%s]"):format(self.end_button.name, self.end_button.label) ..
				("image_button[%f,%f;%f,%f;%s;%s;]"):format(
						self.width - end_button_size,
						(-tab_header_size.height - end_button_size) / 2,
						end_button_size,
						end_button_size,
						core.formspec_escape(self.end_button.icon),
						self.end_button.name)
	end

	formspec = formspec .. "container_end[]"

	return formspec
end

--------------------------------------------------------------------------------
local function handle_buttons(self,fields)

	if self.hidden then
		return false
	end

	if self:handle_tab_buttons(fields) then
		return true
	end

	if self.end_button and fields[self.end_button.name] then
		return self.end_button.on_click(self)
	end

	if self.glb_btn_handler ~= nil and
		self.glb_btn_handler(self, fields) then
		return true
	end

	local tab = self.tablist[self.last_tab_index]
	if tab.button_handler ~= nil then
		return tab.button_handler(self, fields, tab.name, tab.tabdata)
	end

	return false
end

--------------------------------------------------------------------------------
local function handle_events(self,event)

	if self.hidden then
		return false
	end

	if self.glb_evt_handler ~= nil and
		self.glb_evt_handler(self,event) then
		return true
	end

	local tab = self.tablist[self.last_tab_index]
	if tab.evt_handler ~= nil then
		return tab.evt_handler(self, event, tab.name, tab.tabdata)
	end

	return false
end


--------------------------------------------------------------------------------
local function tab_header(self, size)
	local toadd = ""

	for i = 1, #self.tablist do
		if toadd ~= "" then
			toadd = toadd .. ","
		end

		local caption = self.tablist[i].caption
		if type(caption) == "function" then
			caption = caption(self)
		end

		toadd = toadd .. caption
	end
	return string.format("tabheader[%f,%f;%f,%f;%s;%s;%i;true;false]",
			self.header_x, self.header_y, size.width, size.height, self.name, toadd, self.last_tab_index)
end

--------------------------------------------------------------------------------
local function switch_to_tab(self, index)
	--first call on_change for tab to leave
	if self.tablist[self.last_tab_index].on_change ~= nil then
		self.tablist[self.last_tab_index].on_change("LEAVE",
				self.current_tab, self.tablist[index].name)
	end

	--update tabview data
	self.last_tab_index = index
	local old_tab = self.current_tab
	self.current_tab = self.tablist[index].name

	if (self.autosave_tab) then
		core.settings:set(self.name .. "_LAST",self.current_tab)
	end

	-- call for tab to enter
	if self.tablist[index].on_change ~= nil then
		self.tablist[index].on_change("ENTER",
				old_tab,self.current_tab)
	end
end

--------------------------------------------------------------------------------
local function handle_tab_buttons(self,fields)
	for k in pairs(fields) do core.log('warning', 'TABF ' .. tostring(k)) end
	--save tab selection to config file
	if fields[self.name] then
		local index = tonumber(fields[self.name])
		switch_to_tab(self, index)
		return true
	end

	-- vertical sidebar entries
	for i = 1, #self.tablist do
		if fields["tabselect_" .. i] then
			switch_to_tab(self, i)
			return true
		end
	end

	return false
end

--------------------------------------------------------------------------------
local function set_tab_by_name(self, name)
	for i=1,#self.tablist,1 do
		if self.tablist[i].name == name then
			switch_to_tab(self, i)
			return true
		end
	end

	return false
end

--------------------------------------------------------------------------------
local function hide_tabview(self)
	self.hidden=true

	--call on_change as we're not gonna show self tab any longer
	if self.tablist[self.last_tab_index].on_change ~= nil then
		self.tablist[self.last_tab_index].on_change("LEAVE",
				self.current_tab, nil)
	end
end

--------------------------------------------------------------------------------
local function show_tabview(self)
	self.hidden=false

	-- call for tab to enter
	if self.tablist[self.last_tab_index].on_change ~= nil then
		self.tablist[self.last_tab_index].on_change("ENTER",
				nil,self.current_tab)
	end
end

local tabview_metatable = {
	add                       = add_tab,
	handle_buttons            = handle_buttons,
	handle_events             = handle_events,
	get_formspec              = get_formspec,
	show                      = show_tabview,
	hide                      = hide_tabview,
	delete                    = function(self) ui.delete(self) end,
	set_parent                = function(self,parent) self.parent = parent end,
	set_autosave_tab          =
			function(self,value) self.autosave_tab = value end,
	set_tab                   = set_tab_by_name,
	set_global_button_handler =
			function(self,handler) self.glb_btn_handler = handler end,
	set_global_event_handler =
			function(self,handler) self.glb_evt_handler = handler end,
	set_fixed_size =
			function(self,state) self.fixed_size = state end,
	set_vertical =
			function(self, state, cfg)
				self.vertical = state
				cfg = cfg or {}
				self.sidebar_w = cfg.sidebar_w or 4.5
				self.content_x = cfg.content_x or 4.7
				self.content_y = cfg.content_y or 0.15
			end,
	set_end_button =
			function(self, v) self.end_button = v end,
	tab_header = tab_header,
	handle_tab_buttons = handle_tab_buttons
}

tabview_metatable.__index = tabview_metatable

--------------------------------------------------------------------------------
function tabview_create(name, size, tabheaderpos)
	local self = {}

	self.name     = name
	self.type     = "toplevel"
	self.width    = size.x
	self.height   = size.y
	self.header_x = tabheaderpos.x
	self.header_y = tabheaderpos.y

	setmetatable(self, tabview_metatable)

	self.fixed_size     = true
	self.hidden         = true
	self.current_tab    = nil
	self.last_tab_index = 1
	self.tablist        = {}
	self.vertical       = false
	self.sidebar_w      = 4.5
	self.content_x      = 4.7
	self.content_y      = 0.15

	self.autosave_tab   = false

	ui.add(self)
	return self
end
