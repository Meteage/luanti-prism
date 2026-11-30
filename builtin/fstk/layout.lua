-- Luanti
-- SPDX-License-Identifier: LGPL-2.1-or-later
--
-- Lightweight layout helpers for the formspec main menu.
--
-- This module returns coordinates and measures text.  It never produces
-- formspec strings.  All values are in formspec design units (the same units
-- used by size[] / container[]).
--
-- On engines with core.get_text_width()/core.get_formspec_unit_size() the
-- width comes from the real font engine.  Older engines (or a headless build
-- where the API returns 0) fall back to a deliberately generous heuristic
-- ("wide rather than narrow") so translated labels never overlap.

mm_layout = {}

-- Logical size of the vertical main-menu layout (see fstk/tabview.lua,
-- plan.W / plan.H).  Kept in sync manually.
local CANVAS_W = 25.0
local CANVAS_H = 14.2
mm_layout.DESIGN_W = CANVAS_W
mm_layout.DESIGN_H = CANVAS_H

-- Fallback: 1 design unit in pixels at a 1400x900 window.  Only used when
-- core.get_window_info() and the measurement API are unavailable.
local FALLBACK_UNIT_PX = 49.4

-- Per-character widths in em.  These are heuristics, not font metrics.
local EM_CJK = 1.0
local EM_LATIN = 0.5
local EM_PUNCT = 0.35

-- Element metrics in design units.  "pad" is one-sided for checkbox (right
-- padding after the label) and two-sided for button/link.
local METRICS = {
	checkbox = {box = 0.5, pad = 0.10, h = 0.42},
	button   = {box = 0.0, pad = 0.25, h = 0.70},
	label    = {box = 0.0, pad = 0.00, h = 0.32},
	link     = {box = 0.0, pad = 0.12, h = 0.32},
	icon     = {box = 0.0, pad = 0.00, h = 0.38},
	field    = {box = 0.0, pad = 0.00, h = 0.70},
	pwdfield = {box = 0.0, pad = 0.00, h = 0.70},
}
mm_layout.METRICS = METRICS

--------------------------------------------------------------------------------
-- UTF-8 helpers (Lua 5.1 / LuaJIT have no utf8 library)
--------------------------------------------------------------------------------

local function utf8_next(s, i)
	local b = s:byte(i)
	if not b then
		return nil, i
	end

	local n, cp
	if b < 0x80 then
		n, cp = 1, b
	elseif b < 0xC0 then
		-- stray continuation byte: treat as replacement character
		return 0xFFFD, i + 1
	elseif b < 0xE0 then
		n, cp = 2, b - 0xC0
	elseif b < 0xF0 then
		n, cp = 3, b - 0xE0
	else
		n, cp = 4, b - 0xF0
	end

	for k = 1, n - 1 do
		local c = s:byte(i + k)
		if not c then
			return cp, i + n
		end
		cp = cp * 64 + (c - 0x80)
	end
	return cp, i + n
end

--------------------------------------------------------------------------------
-- Heuristic character widths
--------------------------------------------------------------------------------

local function is_cjk(cp)
	return (cp >= 0x1100 and cp <= 0x11FF) -- Hangul Jamo
		or (cp >= 0x2E80 and cp <= 0x303F) -- CJK radicals / punctuation
		or (cp >= 0x3040 and cp <= 0x30FF) -- kana
		or (cp >= 0x3100 and cp <= 0x31BF) -- Bopomofo / Hangul compat
		or (cp >= 0x3200 and cp <= 0x4DBF) -- enclosed / ext A
		or (cp >= 0x4E00 and cp <= 0x9FFF) -- CJK unified ideographs
		or (cp >= 0xA960 and cp <= 0xA97F)
		or (cp >= 0xAC00 and cp <= 0xD7AF) -- Hangul syllables
		or (cp >= 0xF900 and cp <= 0xFAFF) -- CJK compatibility
		or (cp >= 0xFE30 and cp <= 0xFE4F)
		or (cp >= 0xFF01 and cp <= 0xFF60) -- fullwidth forms
		or (cp >= 0xFFE0 and cp <= 0xFFE6)
		or (cp >= 0x1F300 and cp <= 0x1FAFF) -- emoji
		or (cp >= 0x20000 and cp <= 0x3FFFD) -- CJK ext B and beyond
end

local function is_zero_width(cp)
	return (cp >= 0x0300 and cp <= 0x036F) -- combining marks
		or (cp >= 0x200B and cp <= 0x200D) -- zero-width space / joiners
		or cp == 0xFEFF -- BOM
end

local function is_punctuation(cp)
	if cp == 0x20 or cp == 0xA0 or cp == 0x00B7 or cp == 0x2022 then
		return true
	end
	-- ASCII punctuation (but not digits / letters)
	return (cp >= 0x21 and cp <= 0x2F)
		or (cp >= 0x3A and cp <= 0x40)
		or (cp >= 0x5B and cp <= 0x60)
		or (cp >= 0x7B and cp <= 0x7E)
		-- general punctuation block (dashes, quotes, ellipsis, ...)
		or (cp >= 0x2010 and cp <= 0x2027)
		or (cp >= 0x2030 and cp <= 0x205E)
end

local function char_em(cp)
	if is_zero_width(cp) then
		return 0
	elseif is_cjk(cp) then
		return EM_CJK
	elseif is_punctuation(cp) then
		return EM_PUNCT
	end
	return EM_LATIN
end

--------------------------------------------------------------------------------
-- Current font / design-unit ratio
--
-- A formspec unit is not a fixed physical size: the engine picks an inventory
-- image size from the window size, gui_scaling and DPI.  That makes text
-- occupy *more* units on small/high-DPI windows.  Reproducing that decision
-- here keeps the heuristic correct on both desktop and touch devices instead
-- of baking in a single desktop ratio.
--------------------------------------------------------------------------------

local function window_info()
	if core and core.get_window_info then
		local ok, info = pcall(core.get_window_info)
		if ok then
			return info
		end
	end
	return nil
end

local function setting_number(name, default)
	if core and core.settings then
		local value = core.settings:get(name)
		if value ~= nil then
			return tonumber(value) or default
		end
	end
	return default
end

local function real_gui_scaling(info)
	if info and info.real_gui_scaling and info.real_gui_scaling > 0 then
		return info.real_gui_scaling
	end
	return 1.1
end

-- The main menu scales text down on high-DPI touch screens with
-- style_type[...;font_size=*TOUCH_FONT_SCALE].
local function font_scale()
	if TOUCH_UI and TOUCH_FONT_SCALE and TOUCH_FONT_SCALE > 0 then
		return TOUCH_FONT_SCALE
	end
	return 1.0
end

-- Font size in pixels, matching FontEngine::initFont().
local function font_px(info)
	info = info or window_info()
	return setting_number("font_size", 16) * real_gui_scaling(info) * font_scale()
end

-- One design unit in pixels, matching GUIFormSpecMenu::calculateImgsize() for
-- size[DESIGN_W,DESIGN_H,false] with the default 0.05 padding.
local function unit_px(info)
	info = info or window_info()
	if not info or not info.size or not info.size.x or info.size.x <= 0 then
		return FALLBACK_UNIT_PX
	end
	local sw, sh = info.size.x, info.size.y
	if not sh or sh <= 0 then
		return FALLBACK_UNIT_PX
	end

	local gui = setting_number("gui_scaling", 1.1)
	if gui <= 0 then
		gui = 1.1
	end
	local density = real_gui_scaling(info) / gui
	local fixed_imgsize = 0.5555 * (density * 96) * gui

	-- Engine uses the padded screen for the "preferred" size.
	local padded_min = math.min(sw, sh) * 0.9
	local prefer_imgsize = math.max(padded_min / 15 * gui, fixed_imgsize)

	local fitx_imgsize = (sw * 0.9) / (1.25 * (0.5 + mm_layout.DESIGN_W))
	local fity_imgsize = (sh * 0.9) /
			((15 / 13) * (0.85 + mm_layout.DESIGN_H))

	local imgsize = math.min(prefer_imgsize, math.min(fitx_imgsize, fity_imgsize))
	if imgsize <= 0 then
		return FALLBACK_UNIT_PX
	end
	-- spacing.X = imgsize * 5/4 (inventory slot spacing)
	return imgsize * 1.25
end

local function em_unit()
	local up = unit_px()
	if up <= 0 then
		up = FALLBACK_UNIT_PX
	end
	return font_px() / up
end

-- Forward declaration; defined in the text measurement section below.
local measured_unit_px

-- Exposed for debugging / tests.
function mm_layout.metrics()
	local info = window_info()
	local measured = measured_unit_px()
	return {
		font_px = font_px(info),
		unit_px = measured or unit_px(info),
		em = em_unit(),
		measured = measured ~= nil,
	}
end

--------------------------------------------------------------------------------
-- Text measurement
--------------------------------------------------------------------------------

-- Remove formspec color escapes (#RRGGBB / #RRGGBBAA) before measuring.
local function strip_color(text)
	return (text:gsub("#%x%x%x%x%x%x%x%x", ""):gsub("#%x%x%x%x%x%x", ""))
end

-- The engine's real size of one formspec unit, or nil when the API is not
-- available / returns 0 (older engine or a headless build).
measured_unit_px = function()
	if not (core and core.get_formspec_unit_size) then
		return nil
	end
	local ok, value = pcall(core.get_formspec_unit_size, CANVAS_W, CANVAS_H)
	if ok and type(value) == "number" and value > 0 then
		return value
	end
	return nil
end

-- Font size (in the same unit as the "font_size" setting) that tabview.lua
-- actually renders with.  It injects style_type[...;font_size=*TOUCH_FONT_SCALE]
-- on touch devices, and the engine evaluates a relative size as
-- floor(factor * default_font_size) (see StyleSpec::getFont()).
local function style_font_size()
	return math.max(1, math.floor(setting_number("font_size", 16) * font_scale()))
end

-- Width in physical pixels reported by the engine, or nil when unavailable.
local function measured_text_width(text)
	if not (core and core.get_text_width) then
		return nil
	end
	local ok, value = pcall(core.get_text_width, text, style_font_size())
	if ok and type(value) == "number" and value > 0 then
		return value
	end
	return nil
end

--- Measure the rendered width of a label in formspec design units.
function mm_layout.text_width(text)
	if text == nil then
		return 0
	end
	text = strip_color(tostring(text))
	if text == "" then
		return 0
	end

	-- Real font metrics: both the measured width and the unit size are in
	-- physical pixels, so their ratio is already in design units.  Neither
	-- value needs a TOUCH_FONT_SCALE correction here: the font size passed to
	-- get_text_width() is already the factor tabview.lua applies to the text,
	-- and get_formspec_unit_size() uses the real DPI/window.
	local upx = measured_unit_px()
	if upx then
		local px = measured_text_width(text)
		if px then
			return px / upx
		end
	end

	-- Fallback heuristic for engines without the measurement API.
	local em = 0
	local i = 1
	while i <= #text do
		local cp, next_i = utf8_next(text, i)
		if not cp then
			break
		end
		em = em + char_em(cp)
		i = next_i
	end
	return em * em_unit()
end

--- Truncate text with an ellipsis so it fits in max_width design units.
-- Returns the original string when it already fits.
function mm_layout.fit_text(text, max_width)
	if text == nil or max_width == nil or max_width <= 0 then
		return text or ""
	end
	if mm_layout.text_width(text) <= max_width then
		return text
	end

	-- U+2026 HORIZONTAL ELLIPSIS (UTF-8)
	local ellipsis = "\226\128\166"
	local ellipsis_width = mm_layout.text_width(ellipsis)
	if ellipsis_width > max_width then
		return ""
	end

	-- Collect UTF-8 character boundaries, then binary-search the longest
	-- prefix that still fits with the ellipsis.  This uses text_width() for
	-- every candidate, so it also works with real font metrics.
	local offsets = {1}
	local i = 1
	while i <= #text do
		local _, next_i = utf8_next(text, i)
		if not next_i or next_i <= i then
			break
		end
		offsets[#offsets + 1] = next_i
		i = next_i
	end

	local lo, hi = 1, #offsets - 1
	local best = 0
	while lo <= hi do
		local mid = math.floor((lo + hi) / 2)
		local prefix = text:sub(1, offsets[mid + 1] - 1)
		if mm_layout.text_width(prefix) + ellipsis_width <= max_width then
			best = mid
			lo = mid + 1
		else
			hi = mid - 1
		end
	end
	if best == 0 then
		return ellipsis
	end
	return text:sub(1, offsets[best + 1] - 1) .. ellipsis
end

--------------------------------------------------------------------------------
-- Row layout
--------------------------------------------------------------------------------

local function element_width(item)
	local kind = item.type or "label"
	local meta = METRICS[kind] or METRICS.label
	local text = item.label or ""
	local text_w = mm_layout.text_width(text)

	local width
	if kind == "checkbox" then
		width = meta.box + text_w + meta.pad
	elseif kind == "button" then
		width = meta.box + text_w + meta.pad * 2
	elseif kind == "link" then
		width = text_w + meta.pad * 2
	elseif kind == "field" or kind == "pwdfield" then
		width = item.width or 3.0
	else
		width = text_w
	end

	if item.width and item.width > width then
		width = item.width
	end
	if item.min_width and item.min_width > width then
		width = item.min_width
	end
	return width
end

local function element_pos(item, x, y, width)
	local kind = item.type or "label"
	local meta = METRICS[kind] or METRICS.label
	local top = y + (item.dy or 0)
	return {
		type = kind,
		name = item.name,
		label = item.label,
		value = item.value,
		x = x,
		y = top,
		w = width,
		h = item.h or meta.h,
		right = x + width,
	}
end

--- Lay out items left to right.
-- Each item is {type=..., label=..., width=..., min_width=..., gap=..., dy=...}.
-- `width` is a minimum total width (useful for click targets); labels/buttons
-- grow when the translated text is wider than that.  `gap` is the space after
-- the item.  opts.equal=true gives every item the width of the widest one.
function mm_layout.row(x, y, items, opts)
	opts = opts or {}
	local gap = opts.gap or 0.2

	local widths = {}
	local max_width = 0
	for i, item in ipairs(items) do
		widths[i] = element_width(item)
		max_width = math.max(max_width, widths[i])
	end

	local column = max_width + gap
	local cursor = x
	local out = {}
	for i, item in ipairs(items) do
		local px = opts.equal and (x + (i - 1) * column) or cursor
		out[i] = element_pos(item, px, y, widths[i])
		if not opts.equal then
			cursor = px + widths[i] + (item.gap or gap)
		end
	end
	return out
end

--- Lay out items aligned to x_right.
-- Items are given in visual left-to-right order; the last item's right edge
-- is x_right.  This is what the "Delete / Select Mods / New World" row needs.
function mm_layout.right_align(x_right, y, items, opts)
	opts = opts or {}
	local gap = opts.gap or 0.2

	local widths = {}
	local total = 0
	for i, item in ipairs(items) do
		widths[i] = element_width(item)
		total = total + widths[i]
		if i < #items then
			total = total + (item.gap or gap)
		end
	end

	local cursor = x_right - total
	local out = {}
	for i, item in ipairs(items) do
		out[i] = element_pos(item, cursor, y, widths[i])
		cursor = cursor + widths[i] + (item.gap or gap)
	end
	return out
end

--- Height of an element type in design units (for vertical spacing).
function mm_layout.height(kind)
	local meta = METRICS[kind]
	return meta and meta.h or METRICS.label.h
end
