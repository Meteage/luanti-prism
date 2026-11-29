-- Luanti
-- SPDX-License-Identifier: LGPL-2.1-or-later
--
-- Shared pixel-style look for the main menu and its dialogs.
-- Keep all menu colors here so the UI stays consistent.

mm_theme = {}

mm_theme.COLORS = {
	edge_dark  = "#0a0c10ff",
	edge_light = "#3c4352ff",
	panel      = "#1d2128ff",
	panel_alt  = "#171a20ff",
	surface    = "#262b34ff",
	surface_hi = "#333a46ff",
	sidebar    = "#0b0d10B4",
	card       = "#1e232bff",
	card_edge  = "#3a4150ff",
	accent     = "#d9a441ff",
	accent_lit = "#e8bc63ff",
	accent_txt = "#17140fff",
	text       = "#e8e2d2",
	text_dim   = "#9aa1ad",
	danger     = "#a8493b",
}

local C = mm_theme.COLORS

-- Styles that should apply to every form in the main menu.
function mm_theme.tex(name)
	return core.formspec_escape(defaulttexturedir .. name)
end

function mm_theme.prelude()
	return table.concat({
		"style_type[label;textcolor=" .. C.text .. "]",
		"style_type[button;bgimg=" .. mm_theme.tex("ui_pixel_btn.png") ..
			";bgimg_middle=8;border=false;textcolor=" .. C.text .. "]",
		"style_type[button_exit;bgimg=" .. mm_theme.tex("ui_pixel_btn.png") ..
			";bgimg_middle=8;border=false;textcolor=" .. C.text .. "]",
		"style_type[checkbox;textcolor=" .. C.text .. "]",
	})
end

-- Style a button as the primary action of a form.
function mm_theme.primary(name)
	return ("style[%s;bgimg=%s;bgimg_middle=8;border=false;textcolor=%s]"):format(
			name, mm_theme.tex("ui_pixel_btn_gold.png"), C.accent_txt)
end

-- Insert the global styles directly after the size[] element.
function mm_theme.inject(fs)
	if fs == nil or fs == "" then
		return fs
	end
	local _, send = fs:find("size%s*%[[^%]]*%]")
	if not send then
		return mm_theme.prelude() .. fs
	end
	return fs:sub(1, send) .. mm_theme.prelude() .. fs:sub(send + 1)
end

-- Draw a chunky pixel frame behind a dialog of the given formspec size.
function mm_theme.frame(fs)
	if fs == nil or fs == "" then
		return fs
	end
	local _, send = fs:find("size%s*%[[^%]]*%]")
	if not send then
		return fs
	end
	local w, h = fs:match("size%s*%[%s*([%d%.]+)%s*,%s*([%d%.]+)")
	if not w then
		return fs
	end
	w, h = tonumber(w), tonumber(h)
	local b = 0.1
	local boxes = ("box[0,0;%f,%f;%s]box[%f,%f;%f,%f;%s]"):format(
			w, h, C.edge_dark, b, b, w - 2 * b, h - 2 * b, C.panel)
	return fs:sub(1, send) .. boxes .. fs:sub(send + 1)
end
