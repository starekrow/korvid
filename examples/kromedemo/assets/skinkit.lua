-- kromedemo/skinkit's behaviours (Krome slice 8, KR36): written in Lua on what the kernel
-- gives every behaviour, to find what a skin's widgets cannot be written with.
--
-- The path slider: its thumb follows a quadratic Bezier through three points, its use's
-- (w.params: p0, p1, p2, Krome slice 9's KR36a) as fractions of the node's size, else from its
-- bottom left, bowed up through its top, to its bottom right. The thumb and the dots are placed
-- by fractions (l=..% and t=..%, KR30's edges), less half their size, which is read from the
-- part once laid out (w:part_rect, KR36b) and the style's until then.

local function clamp(v, lo, hi) if v < lo then return lo elseif v > hi then return hi end return v end
local function range(w) if w.hi > w.lo then return w.lo, w.hi end return 0, 100 end
local function settle(w, v)
  local lo, hi = range(w)
  if w.step > 0 then v = lo + math.floor((v - lo) / w.step + 0.5) * w.step end
  return clamp(v, lo, hi)
end

local curve = { { 0.06, 0.85 }, { 0.5, -0.55 }, { 0.94, 0.85 } }
local sizes = { thumb = 12, dot = 4 } -- the styles', until a part has been laid out

-- A point "x,y" of the use's, else the one here.
local function point(w, i)
  local text = w.params and w.params["p" .. (i - 1)] or ""
  local x, y = text:match("^%s*(-?[%d.]+)%s*,%s*(-?[%d.]+)%s*$")
  if x then return { tonumber(x), tonumber(y) } end
  return curve[i]
end

-- The curve at t, as fractions of the node.
local function at(w, t)
  local p0, p1, p2 = point(w, 1), point(w, 2), point(w, 3)
  local a, b, c = (1 - t) * (1 - t), 2 * (1 - t) * t, t * t
  return a * p0[1] + b * p1[1] + c * p2[1], a * p0[2] + b * p1[2] + c * p2[2]
end

-- A part's centre at fraction (fx, fy) of the node: its edges by fraction, less half its size.
local function place(w, part, fx, fy, kind)
  local r = w:part_rect(part)
  local size = (r and r.w > 0) and r.w or sizes[kind]
  w:part(part, "l", string.format("%.4f%%-%g", fx * 100, size / 2))
  w:part(part, "t", string.format("%.4f%%-%g", fy * 100, size / 2))
end

-- The t whose point is nearest (x, y), in the node's logical pixels: 64 samples, then a
-- finer look either side of the best.
local function nearest(w, x, y)
  local W, H = math.max(1, w.rect.w), math.max(1, w.rect.h)
  local function d2(t) local fx, fy = at(w, t); return (fx * W - x) ^ 2 + (fy * H - y) ^ 2 end
  local best, bd = 0, d2(0)
  for i = 1, 64 do local t = i / 64; local d = d2(t); if d < bd then best, bd = t, d end end
  local lo, hi = math.max(0, best - 1 / 64), math.min(1, best + 1 / 64)
  for i = 0, 32 do local t = lo + (hi - lo) * i / 32; local d = d2(t); if d < bd then best, bd = t, d end end
  return best
end

local function set_at(w, x, y)
  local lo, hi = range(w)
  w:set(settle(w, lo + (hi - lo) * nearest(w, x, y)))
end

local pathslider = {
  press = function(w, x, y) set_at(w, x, y) end,
  drag = function(w, x, y) set_at(w, x, y) end,
  -- std's slider's keys and wheel.
  key = function(w, name)
    local lo, hi = range(w)
    local step = w.step > 0 and w.step or (hi - lo) / 100
    local v = tonumber(w.value) or lo
    if name == "left" or name == "down" then w:set(settle(w, v - step))
    elseif name == "right" or name == "up" then w:set(settle(w, v + step))
    elseif name == "pagedown" then w:set(settle(w, v - (hi - lo) / 10))
    elseif name == "pageup" then w:set(settle(w, v + (hi - lo) / 10))
    elseif name == "home" then w:set(lo)
    elseif name == "end" then w:set(hi)
    else return false end
    return true
  end,
  wheel = function(w, dy)
    local lo, hi = range(w)
    local step = w.step > 0 and w.step or (hi - lo) / 100
    w:set(settle(w, (tonumber(w.value) or lo) + (dy > 0 and step or -step)))
    return true
  end,
  update = function(w)
    if not w.state.dots or (w.rect.w > 0 and not w.state.dots_laid) then
      for i = 0, 8 do local fx, fy = at(w, i / 8); place(w, "dot" .. i, fx, fy, "dot") end
      w.state.dots = true
      w.state.dots_laid = w.rect.w > 0
    end
    local lo, hi = range(w)
    local fx, fy = at(w, clamp(((tonumber(w.value) or lo) - lo) / (hi - lo), 0, 1))
    place(w, "thumb", fx, fy, "thumb")
  end,
}

return { pathslider = pathslider }
