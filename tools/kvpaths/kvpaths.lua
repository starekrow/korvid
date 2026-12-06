-- kvpaths: paths in the engine's formats (engine slice 15, docs/design/paths.md).
--
--   kormake exec tools/kvpaths/kvpaths.lua migrate [--as /assets/MODULE/PATH] [--dry] FILE...
--
-- migrate rewrites a file's paths from the asset root, as the formats read them before
-- slice 15 ("kromedemo/skin.png" from anywhere), to where they are written: relative where
-- the target is in the file's own module ("skin.png" in /assets/kromedemo/gallery.kim),
-- absolute where it is not ("/assets/krome/icons/check.svg"). A path already absolute, a
-- "{parameter}", an "@binding" and an empty one are left as they are. Run it once on a tree:
-- a second run would read the new paths as old ones.
--
-- A file's place is /assets/<module>/<its path under the module's assets/>, the module being
-- the name in the module.lua beside that assets/ directory; --as names it for a file that
-- is not in a module's assets. The format is the file's extension:
--   .kim             script "..", an image's content, image=, mask=, font= naming a file
--   .material.json   "texture"
--   .sheet.json      "texture"
--   .spui.json       the style's textures, its font, and every sound of its "sounds" (sprite_ui)
--   .lua             a Krome script's kim("FILE", screen): what a script's nodes name as image=,
--                    mask= or font= is not rewritten (a model's values, read from /assets,
--                    look the same); check those by hand
-- Each change is printed as `FILE:LINE: OLD -> NEW`; --dry prints and writes nothing.

local M = {}

local function read(path)
    local f = io.open(path, "rb")
    if not f then return nil end
    local t = f:read("a")
    f:close()
    return t
end

local function write(path, text)
    local f = assert(io.open(path, "wb"))
    f:write(text)
    f:close()
end

-- Segments of a '/'-or-'\' path, "." dropped and ".." applied; nil above the root.
local function segments(p)
    local out = {}
    for s in p:gmatch("[^/\\]+") do
        if s == ".." then
            if #out == 0 then return nil end
            out[#out] = nil
        elseif s ~= "." then
            out[#out + 1] = s
        end
    end
    return out
end

local function dirname(p) return p:match("^(.*)/[^/]*$") or "" end

-- The module a file of a module's assets/ is in, and its path under assets/.
local function place_of(file)
    local abs = file
    if abs:sub(1, 1) ~= "/" then
        local pwd = os.getenv("PWD") or "."
        abs = pwd .. "/" .. file
    end
    local parts = segments(abs)
    if not parts then return nil end
    for i = #parts - 1, 1, -1 do
        if parts[i] == "assets" then
            local mod_dir = "/" .. table.concat(parts, "/", 1, i - 1)
            local lua = read(mod_dir .. "/module.lua")
            local name = lua and lua:match('module%s*"([^"]+)"')
            if name then return "/assets/" .. name .. "/" .. table.concat(parts, "/", i + 1) end
        end
    end
    return nil
end

-- An old path (from the asset root) as it is written now in a file at `place`.
function M.rewrite(place, old)
    if old == "" or old:sub(1, 1) == "/" or old:sub(1, 1) == "\\" or old:sub(1, 1) == "{" or old:sub(1, 1) == "@" then return nil end
    local target = segments(old)
    if not target or #target == 0 then return nil end
    local here = segments(dirname(place)) -- {"assets", module, ...}
    if target[1] ~= here[2] then return "/assets/" .. table.concat(target, "/") end -- another module's: absolute
    -- The file's own module: relative to its directory.
    local t = { "assets" }
    for _, s in ipairs(target) do t[#t + 1] = s end
    local common = 0
    while common < #here and common < #t - 1 and here[common + 1] == t[common + 1] do common = common + 1 end
    local rel = {}
    for _ = common + 1, #here do rel[#rel + 1] = ".." end
    for i = common + 1, #t do rel[#rel + 1] = t[i] end
    return table.concat(rel, "/")
end

-- Every change in one line of code (a // comment's words are left), applied.
local function kim_line(place, code, changes, lineno)
    local function fix(prefix, old, suffix)
        local new = M.rewrite(place, old)
        if not new or new == old then return nil end
        changes[#changes + 1] = string.format("%d: %s -> %s", lineno, old, new)
        return prefix .. new .. suffix
    end
    -- script "x" at the start of a line
    code = code:gsub('^(%s*script%s+")([^"]*)(")', function(a, b, c) return fix(a, b, c) end)
    -- an image node's content: image "x"
    code = code:gsub('(%f[%w_]image%s+")([^"]*)(")', function(a, b, c) return fix(a, b, c) end)
    -- image="x", mask="x", font="x" naming a file
    code = code:gsub('(%f[%w_](%a+)=")([^"]*)(")', function(a, key, b, c)
        if key ~= "image" and key ~= "mask" and key ~= "font" then return nil end
        if key == "font" and not b:find("[./\\]") then return nil end -- an inline font's name
        return fix(a, b, c)
    end)
    return code
end

-- Where a line's comment starts, outside quotes; nil when it has none.
local function comment_at(line)
    local q = false
    local i = 1
    while i <= #line do
        local ch = line:sub(i, i)
        if ch == "\\" and q then i = i + 1
        elseif ch == '"' then q = not q
        elseif not q and line:sub(i, i + 1) == "//" then return i end
        i = i + 1
    end
    return nil
end

function M.kim(place, text, changes)
    local out, n = {}, 0
    for line in (text .. "\n"):gmatch("(.-)\n") do
        n = n + 1
        local c = comment_at(line)
        local code, rest = line, ""
        if c then code, rest = line:sub(1, c - 1), line:sub(c) end
        out[#out + 1] = kim_line(place, code, changes, n) .. rest
    end
    if out[#out] == "" then out[#out] = nil end
    return table.concat(out, "\n") .. (text:sub(-1) == "\n" and "\n" or "")
end

-- A JSON file's string members named in `keys` (anywhere in it), rewritten in place.
function M.json(place, text, keys, changes)
    local set = {}
    for _, k in ipairs(keys) do set[k] = true end
    local n = 1
    local out = text:gsub('()"([%w_]+)"(%s*:%s*)"([^"]*)"', function(at, key, colon, old)
        if not set[key] then return nil end
        local new = M.rewrite(place, old)
        if not new or new == old then return nil end
        local _, nl = text:sub(1, at):gsub("\n", "")
        changes[#changes + 1] = string.format("%d: %s -> %s", nl + 1, old, new)
        return '"' .. key .. '"' .. colon .. '"' .. new .. '"'
    end)
    return out
end

-- A sprite_ui document: "texture" and "font" members, and every value of its "sounds" map
-- (a sound's name to its path).
function M.spui(place, text, changes)
    text = M.json(place, text, { "texture", "font" }, changes)
    return (text:gsub('("sounds"%s*:%s*)(%b{})', function(head, body)
        local at = text:find(head, 1, true) or 1
        local inner = body:gsub('("[^"]*"%s*:%s*)"([^"]*)"', function(k, old)
            local new = M.rewrite(place, old)
            if not new or new == old then return nil end
            local _, nl = text:sub(1, at):gsub("\n", "")
            changes[#changes + 1] = string.format("%d: %s -> %s", nl + 1, old, new)
            return k .. '"' .. new .. '"'
        end)
        return head .. inner
    end))
end

-- A Krome script: the file of each kim("FILE", ...), outside comments.
function M.lua(place, text, changes)
    local out, n = {}, 0
    for line in (text .. "\n"):gmatch("(.-)\n") do
        n = n + 1
        local c = line:find("%-%-")
        local code, rest = line, ""
        if c then code, rest = line:sub(1, c - 1), line:sub(c) end
        code = code:gsub('(%f[%w_]kim%(%s*")([^"]*)(")', function(a, old, b)
            local new = M.rewrite(place, old)
            if not new or new == old then return nil end
            changes[#changes + 1] = string.format("%d: %s -> %s", n, old, new)
            return a .. new .. b
        end)
        out[#out + 1] = code .. rest
    end
    if out[#out] == "" then out[#out] = nil end
    return table.concat(out, "\n") .. (text:sub(-1) == "\n" and "\n" or "")
end

local formats = {
    { suffix = "%.kim$", run = function(place, text, ch) return M.kim(place, text, ch) end },
    { suffix = "%.material%.json$", run = function(place, text, ch) return M.json(place, text, { "texture" }, ch) end },
    { suffix = "%.sheet%.json$", run = function(place, text, ch) return M.json(place, text, { "texture" }, ch) end },
    { suffix = "%.spui%.json$", run = function(place, text, ch) return M.spui(place, text, ch) end },
    { suffix = "%.lua$", run = function(place, text, ch) return M.lua(place, text, ch) end },
}

function M.migrate(args)
    local as, dry, files = nil, false, {}
    local i = 1
    while i <= #args do
        local a = args[i]
        if a == "--as" then as = args[i + 1]; i = i + 1
        elseif a == "--dry" then dry = true
        else files[#files + 1] = a end
        i = i + 1
    end
    if #files == 0 then print("usage: kvpaths migrate [--as /assets/MODULE/PATH] [--dry] FILE..."); return 2 end
    local failed = 0
    for _, file in ipairs(files) do
        local fmt
        for _, f in ipairs(formats) do if file:find(f.suffix) then fmt = f end end
        local place = as or place_of(file)
        local text = read(file)
        if not fmt then print(file .. ": not a format kvpaths knows"); failed = failed + 1
        elseif not place then print(file .. ": not in a module's assets/ (give --as /assets/MODULE/PATH)"); failed = failed + 1
        elseif not text then print(file .. ": cannot read it"); failed = failed + 1
        else
            local changes = {}
            local new = fmt.run(place, text, changes)
            for _, c in ipairs(changes) do print(file .. ":" .. c) end
            if #changes > 0 and not dry then write(file, new) end
            print(string.format("%s (%s): %d path%s", file, place, #changes, #changes == 1 and "" or "s"))
        end
    end
    return failed > 0 and 1 or 0
end

local cmd = arg and arg[1]
if cmd == "migrate" then
    local rest = {}
    for k = 2, #arg do rest[#rest + 1] = arg[k] end
    return M.migrate(rest)
elseif cmd then
    print("kvpaths: no command '" .. cmd .. "' (migrate)")
    return 2
end
return M
