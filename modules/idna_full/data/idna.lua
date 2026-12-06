-- The Unicode tables for host names (korvid/idna/idna.h): what UTS 46 says of every code
-- point, the data NFC needs, and the classes the bidi and joiner rules read. Writes
--
--   modules/idna_full/src/idna_tables.inl   the mapping and the classes
--   modules/idna_full/src/nfc_tables.inl    combining classes, decompositions, compositions
--   modules/idna_small/src/idna_small.inl   the code points a label can hold with no table
--                                           but core's case folding
--
-- from the Unicode files beside this script and core's CaseFolding.txt, which must all be
-- one version. Run it again when they are replaced by a newer Unicode's:
--
--   kormake exec modules/idna_full/data/idna.lua
--
-- idna_full_tests and idna_small_tests read IdnaTestV2.txt and NormalizationTest.txt beside
-- this script and hold the tables to every line, version included.
local here = (arg and arg[0] or ""):match("^(.*)/[^/]*$") or "."

local function read(path)
    local f = assert(io.open(path, "rb"))
    local text = f:read("a")
    f:close()
    return text
end

-- Calls fn(first, last, fields...) for each data line of a file in the UCD's
-- "XXXX..YYYY ; a ; b # comment" shape.
local function each_range(text, fn)
    for whole in text:gmatch("[^\n]+") do
        local line = whole:gsub("#.*$", "")
        if line:match("%S") then
            local fields = {}
            for field in (line .. ";"):gmatch("%s*([^;]-)%s*;") do fields[#fields + 1] = field end
            local a, b = fields[1]:match("^(%x+)%.%.(%x+)$")
            if not a then a = fields[1]; b = a end
            fn(tonumber(a, 16), tonumber(b, 16), fields)
        end
    end
end

local function cps_of(text)
    local t = {}
    for x in text:gmatch("%x+") do t[#t + 1] = tonumber(x, 16) end
    return t
end

-- ---- the files -----------------------------------------------------------------------------
local map_text = read(here .. "/IdnaMappingTable.txt")
local version = map_text:match("# Version: ([%d%.]+)")
assert(version, "IdnaMappingTable.txt: no version line")
local function same_version(name, text, pattern)
    local v = text:match(pattern)
    assert(v == version, string.format("%s is Unicode %s, IdnaMappingTable.txt is %s", name, tostring(v), version))
end
local norm_text = read(here .. "/DerivedNormalizationProps.txt")
same_version("DerivedNormalizationProps.txt", norm_text, "^# DerivedNormalizationProps%-([%d%.]+)%.txt")
local join_text = read(here .. "/DerivedJoiningType.txt")
same_version("DerivedJoiningType.txt", join_text, "^# DerivedJoiningType%-([%d%.]+)%.txt")
local fold_text = read(here .. "/../../core/data/CaseFolding.txt")
same_version("core's CaseFolding.txt", fold_text, "^# CaseFolding%-([%d%.]+)%.txt")
same_version("IdnaTestV2.txt", read(here .. "/IdnaTestV2.txt"), "# Version: ([%d%.]+)")
same_version("NormalizationTest.txt", read(here .. "/NormalizationTest.txt"), "^# NormalizationTest%-([%d%.]+)%.txt")
-- UnicodeData.txt carries no version: it is taken from the same directory as the others.

-- UTS 46: status[cp] is "V" (valid, or a deviation: this is the nontransitional reading),
-- "D" disallowed, "I" ignored or "M" mapped, with mapping[cp] the code points.
local status, mapping = {}, {}
local covered = 0
each_range(map_text, function(a, b, f)
    local s = ({ valid = "V", deviation = "V", disallowed = "D", ignored = "I", mapped = "M" })[f[2]]
    assert(s, "IdnaMappingTable.txt: status " .. f[2])
    local m = s == "M" and cps_of(f[3]) or nil
    assert(s ~= "M" or #m >= 1)
    for cp = a, b do status[cp] = s; mapping[cp] = m end
    covered = covered + (b - a + 1)
end)
assert(covered == 0x110000, "IdnaMappingTable.txt does not cover every code point")

-- UnicodeData: general category Mark, combining class, bidi class, canonical decomposition.
local is_mark, ccc, bidi, decomp = {}, {}, {}, {}
do
    local range_first
    for line in read(here .. "/UnicodeData.txt"):gmatch("[^\n]+") do
        local f = {}
        for field in (line .. ";"):gmatch("([^;]*);") do f[#f + 1] = field end
        local cp = tonumber(f[1], 16)
        local first = cp
        if f[2]:match(", First>$") then range_first = cp
        else
            if f[2]:match(", Last>$") then first = range_first end
            for c = first, cp do
                if f[3]:sub(1, 1) == "M" then is_mark[c] = true end
                if f[4] ~= "0" then ccc[c] = tonumber(f[4]) end
                bidi[c] = f[5]
            end
            if f[6] ~= "" and f[6]:sub(1, 1) ~= "<" then decomp[cp] = cps_of(f[6]) end
        end
    end
end

local excluded, qc_not_yes = {}, {}
each_range(norm_text, function(a, b, f)
    if f[2] == "Full_Composition_Exclusion" then for cp = a, b do excluded[cp] = true end end
    if f[2] == "NFC_QC" then for cp = a, b do qc_not_yes[cp] = true end end
end)

local joining = {}
each_range(join_text, function(a, b, f)
    for cp = a, b do joining[cp] = f[2] end
end)

local fold = {}
for line in fold_text:gmatch("[^\n]+") do
    local from, to = line:match("^(%x+); [CS]; (%x+);")
    if from then fold[tonumber(from, 16)] = tonumber(to, 16) end
end

-- ---- NFC's data ----------------------------------------------------------------------------
-- A code point's full canonical decomposition (Hangul is arithmetic, in the code).
local function nfd(cp, out)
    local d = decomp[cp]
    if not d then out[#out + 1] = cp
    else for _, c in ipairs(d) do nfd(c, out) end end
    return out
end

local function units(cps) -- UTF-16, as a list of numbers
    local u = {}
    for _, cp in ipairs(cps) do
        if cp < 0x10000 then u[#u + 1] = cp
        else cp = cp - 0x10000; u[#u + 1] = 0xD800 + (cp >> 10); u[#u + 1] = 0xDC00 + (cp & 0x3FF) end
    end
    return u
end

-- A pool of UTF-16 sequences, each put where an equal run already is if there is one.
local function new_pool() return { text = "", count = 0 } end
local function pool_add(pool, cps)
    local u = units(cps)
    local bytes = {}
    for i, x in ipairs(u) do bytes[i] = string.pack("<I2", x) end
    local s = table.concat(bytes)
    local from = 1
    while true do
        local at = pool.text:find(s, from, true)
        if not at then break end
        if at % 2 == 1 then return (at - 1) // 2, #u end
        from = at + 1
    end
    local at = pool.count
    pool.text = pool.text .. s
    pool.count = pool.count + #u
    return at, #u
end
local function pool_rows(pool, o)
    local row = {}
    for i = 0, pool.count - 1 do
        row[#row + 1] = string.format("0x%04X", (string.unpack("<I2", pool.text, i * 2 + 1)))
        if #row == 12 or i == pool.count - 1 then o[#o + 1] = "    " .. table.concat(row, ", ") .. ","; row = {} end
    end
end
local function rows(list, per, o)
    local row = {}
    for i, x in ipairs(list) do
        row[#row + 1] = x
        if #row == per or i == #list then o[#o + 1] = "    " .. table.concat(row, ", ") .. ","; row = {} end
    end
end
local function write(path, o)
    local w = assert(io.open(path, "wb"))
    w:write(table.concat(o, "\n"), "\n")
    w:close()
end

local sorted_decomp = {}
for cp in pairs(decomp) do sorted_decomp[#sorted_decomp + 1] = cp end
table.sort(sorted_decomp)

local nfc_pool = new_pool()
local decomp_rows, decomp_at, longest = {}, {}, 0
-- The longest first, so the short ones are found inside them.
local by_length = {}
for _, cp in ipairs(sorted_decomp) do by_length[#by_length + 1] = { cp, nfd(cp, {}) } end
table.sort(by_length, function(a, b) if #a[2] ~= #b[2] then return #a[2] > #b[2] end return a[1] < b[1] end)
local where = {}
for _, e in ipairs(by_length) do
    local at, n = pool_add(nfc_pool, e[2])
    where[e[1]] = { at, n }
    if #e[2] > longest then longest = #e[2] end
end
assert(longest <= 4, "a canonical decomposition longer than 4 code points")
assert(nfc_pool.count < 65536)
for _, cp in ipairs(sorted_decomp) do
    decomp_rows[#decomp_rows + 1] = string.format("0x%08X", cp | (where[cp][2] << 21))
    decomp_at[#decomp_at + 1] = tostring(where[cp][1])
end

local compose = {}
for _, cp in ipairs(sorted_decomp) do
    local d = decomp[cp]
    if #d == 2 and not excluded[cp] then compose[#compose + 1] = { d[1], d[2], cp } end
end
table.sort(compose, function(a, b) if a[1] ~= b[1] then return a[1] < b[1] end return a[2] < b[2] end)
local compose_rows = {}
for _, p in ipairs(compose) do compose_rows[#compose_rows + 1] = string.format("0x%016XULL", (p[1] << 42) | (p[2] << 21) | p[3]) end

-- Combining classes as runs: each entry is where a run starts and its class, to the next.
local ccc_rows, last_ccc = {}, -1
for cp = 0, 0x10FFFF do
    local c = ccc[cp] or 0
    if c ~= last_ccc then ccc_rows[#ccc_rows + 1] = string.format("0x%08X", (cp << 8) | c); last_ccc = c end
end

do
    local o = {}
    o[#o + 1] = "// Made by modules/idna_full/data/idna.lua from UnicodeData.txt and"
    o[#o + 1] = "// DerivedNormalizationProps.txt (Unicode " .. version .. "): do not edit."
    o[#o + 1] = "// Combining classes, as runs: (first code point << 8) | class, each to the next entry."
    o[#o + 1] = "constexpr u32 k_nfc_ccc[] = {"
    rows(ccc_rows, 8, o)
    o[#o + 1] = "};"
    o[#o + 1] = "// Full canonical decompositions, sorted: code point | (UTF-16 units << 21), and where in the pool."
    o[#o + 1] = "constexpr u32 k_nfc_decomp[] = {"
    rows(decomp_rows, 8, o)
    o[#o + 1] = "};"
    o[#o + 1] = "constexpr u16 k_nfc_decomp_at[] = {"
    rows(decomp_at, 16, o)
    o[#o + 1] = "};"
    o[#o + 1] = "constexpr u16 k_nfc_pool[] = {"
    pool_rows(nfc_pool, o)
    o[#o + 1] = "};"
    o[#o + 1] = "// What two code points compose to, sorted: (first << 42) | (second << 21) | composite."
    o[#o + 1] = "constexpr u64 k_nfc_compose[] = {"
    rows(compose_rows, 4, o)
    o[#o + 1] = "};"
    write(here .. "/../src/nfc_tables.inl", o)
end
local nfc_bytes = #ccc_rows * 4 + #decomp_rows * 6 + nfc_pool.count * 2 + #compose_rows * 8

-- ---- the mapping, as runs ------------------------------------------------------------------
-- Each run is one kind:
--   V valid   D disallowed   I ignored
--   F as core's simple case folding has it: valid where folding leaves the code point,
--     mapped to what it folds to where it does not
--   N mapped to its canonical decomposition, which the NFC tables hold already
--   S mapped to one sequence, the whole run to the same
--   R mapped to one code point each, the run's first to the pool's, the rest counting up
local function same_cps(a, b)
    if #a ~= #b then return false end
    for i = 1, #a do if a[i] ~= b[i] then return false end end
    return true
end
local function kinds_of(cp)
    local s = status[cp]
    if s == "D" then return { D = true } end
    if s == "I" then return { I = true } end
    local f = fold[cp] or cp
    if s == "V" then return { V = true, F = (f == cp) or nil } end
    local m = mapping[cp]
    local k = { S = m }
    if #m == 1 then
        k.R = m[1] - cp
        if m[1] == f and f ~= cp then k.F = true end
    end
    if decomp[cp] and same_cps(m, nfd(cp, {})) then k.N = true end
    return k
end
local function meet(run, k) -- what of the run's kinds the next code point also is
    local out, any = {}, false
    for name, v in pairs(run) do
        local w = k[name]
        local ok
        if name == "S" then ok = w and same_cps(v, w)
        elseif name == "R" then ok = (w == v)
        else ok = (w == true) end
        if ok then out[name] = v; any = true end
    end
    return any and out or nil
end

local map_pool = new_pool()
local runs = {} -- { first, kind, seq }
do
    local first, run = 0, kinds_of(0)
    local function close()
        local kind = run.V and "V" or run.D and "D" or run.I and "I" or run.F and "F" or run.N and "N" or run.R and "R" or "S"
        runs[#runs + 1] = { first, kind, (kind == "R" or kind == "S") and mapping[first] or nil }
    end
    for cp = 1, 0x10FFFF do
        local k = kinds_of(cp)
        local both = meet(run, k)
        if both then run = both
        else close(); first = cp; run = k end
    end
    close()
end
-- A run of one mapped code point is S whichever it was: the same bytes, one path fewer.
for i, r in ipairs(runs) do
    local next_first = runs[i + 1] and runs[i + 1][1] or 0x110000
    if r[2] == "R" and next_first - r[1] == 1 then r[2] = "S" end
end
local kind_code = { V = 0, D = 1, I = 2, F = 3, N = 4, S = 5, R = 6 }
local map_rows, map_at, kind_count = {}, {}, {}
-- The longest sequences first into the pool.
local seqs = {}
for _, r in ipairs(runs) do if r[3] then seqs[#seqs + 1] = r end end
table.sort(seqs, function(a, b) if #a[3] ~= #b[3] then return #a[3] > #b[3] end return a[1] < b[1] end)
local longest_map = 0
for _, r in ipairs(seqs) do
    r.at, r.n = pool_add(map_pool, r[3])
    if #r[3] > longest_map then longest_map = #r[3] end
end
assert(map_pool.count < 65536)
for _, r in ipairs(runs) do
    assert((r.n or 0) < 256)
    map_rows[#map_rows + 1] = string.format("0x%08X", r[1] | (kind_code[r[2]] << 21) | ((r.n or 0) << 24))
    map_at[#map_at + 1] = tostring(r.at or 0)
    kind_count[r[2]] = (kind_count[r[2]] or 0) + 1
end

-- ---- the classes the bidi and joiner rules read, for code points a name may hold ------------
local bidi_code = { L = 0, R = 1, AL = 2, AN = 3, EN = 4, ES = 5, CS = 6, ET = 7, ON = 8, BN = 9, NSM = 10 }
local join_code = { L = 1, R = 2, D = 3, T = 4 } -- U and C: 0
local function props_of(cp)
    if status[cp] ~= "V" then return 0 end -- the rules refuse it before they ask
    local b = bidi_code[bidi[cp] or "L"] or 11
    local j = join_code[joining[cp] or "U"] or 0
    return b | (j << 4) | ((is_mark[cp] and 1 or 0) << 7) | (((ccc[cp] or 0) == 9 and 1 or 0) << 8)
end
local props_rows, last_props = {}, -1
for cp = 0, 0x10FFFF do
    local p = props_of(cp)
    if p ~= last_props then props_rows[#props_rows + 1] = string.format("0x%08X", cp | (p << 21)); last_props = p end
end

do
    local o = {}
    o[#o + 1] = "// Made by modules/idna_full/data/idna.lua from IdnaMappingTable.txt, UnicodeData.txt and"
    o[#o + 1] = "// DerivedJoiningType.txt (Unicode " .. version .. "): do not edit."
    o[#o + 1] = string.format('constexpr const char* k_idna_version = "%s";', version)
    o[#o + 1] = "// UTS 46's mapping, as runs: first code point | (kind << 21) | (UTF-16 units << 24), each to"
    o[#o + 1] = "// the next entry. Kinds: 0 valid, 1 disallowed, 2 ignored, 3 as core's simple case folding"
    o[#o + 1] = "// has it, 4 mapped to its canonical decomposition, 5 mapped to the pool's sequence, 6 mapped"
    o[#o + 1] = "// to the pool's code point plus the distance from the run's first."
    o[#o + 1] = "constexpr u32 k_idna_map[] = {"
    rows(map_rows, 8, o)
    o[#o + 1] = "};"
    o[#o + 1] = "constexpr u16 k_idna_map_at[] = {"
    rows(map_at, 16, o)
    o[#o + 1] = "};"
    o[#o + 1] = "constexpr u16 k_idna_map_pool[] = {"
    pool_rows(map_pool, o)
    o[#o + 1] = "};"
    o[#o + 1] = "// Classes, as runs, zero for a code point no name may hold: first code point | (bidi << 21)"
    o[#o + 1] = "// | (joining << 25) | (mark << 28) | (virama << 29). Bidi and joining as tables.h numbers them."
    o[#o + 1] = "constexpr u32 k_idna_props[] = {"
    rows(props_rows, 8, o)
    o[#o + 1] = "};"
    write(here .. "/../src/idna_tables.inl", o)
end
local map_bytes = #map_rows * 6 + map_pool.count * 2
local props_bytes = #props_rows * 4

-- ---- the small list ------------------------------------------------------------------------
-- The code points from U+0080 up for which a label needs no table but core's case folding:
-- UTS 46 gives what folding gives, and that result is valid, is itself when folded, can
-- neither change nor combine under NFC, is no mark, no joiner, and is not right-to-left.
-- ASCII is the rules' own: every ASCII code point must be valid, or a capital mapped to its
-- small letter, or the list's promise does not hold.
for cp = 0, 0x7F do
    local upper = cp >= 0x41 and cp <= 0x5A
    assert(upper and (status[cp] == "M" and #mapping[cp] == 1 and mapping[cp][1] == cp + 32) or (not upper and status[cp] == "V"),
           string.format("U+%04X: ASCII the small list's rules do not expect", cp))
end
local rtl = { R = true, AL = true, AN = true }
local function settled(r) -- a result: what a label may hold after the rules
    return status[r] == "V" and (fold[r] or r) == r and not qc_not_yes[r] and not ccc[r] and not is_mark[r]
        and not rtl[bidi[r] or "L"] and bidi[r] ~= nil and r ~= 0x200C and r ~= 0x200D
end
local function simple(cp)
    local f = fold[cp] or cp
    if status[cp] == "V" then return f == cp and settled(cp) end
    if status[cp] == "M" then return #mapping[cp] == 1 and mapping[cp][1] == f and f ~= cp and settled(f) end
    return false
end
local small, small_cps, small_rows = {}, 0, {}
do
    local first
    for cp = 0x80, 0x110000 do
        local yes = cp < 0x110000 and simple(cp)
        if yes then
            local f = fold[cp] or cp
            assert(simple(f), string.format("U+%04X folds out of the list", cp))
            small_cps = small_cps + 1
            first = first or cp
        elseif first then
            small[#small + 1] = { first, cp - 1 }
            first = nil
        end
    end
end
do
    local o = {}
    o[#o + 1] = "// Made by modules/idna_full/data/idna.lua from the files beside it (Unicode " .. version .. "): do not edit."
    o[#o + 1] = "// The code points from U+0080 up that a label can hold with no table but core's simple case"
    o[#o + 1] = "// folding: sorted ranges, first code point | ((how many - 1) << 21), none longer than 2,048."
    o[#o + 1] = string.format('constexpr const char* k_idna_small_version = "%s";', version)
    o[#o + 1] = "constexpr u32 k_idna_small_ranges[] = {"
    for _, r in ipairs(small) do
        local first = r[1]
        while first <= r[2] do
            local n = math.min(r[2] - first + 1, 2048)
            small_rows[#small_rows + 1] = string.format("0x%08X", first | ((n - 1) << 21))
            first = first + n
        end
    end
    rows(small_rows, 8, o)
    o[#o + 1] = "};"
    write(here .. "/../../idna_small/src/idna_small.inl", o)
end

print(string.format("Unicode %s", version))
print(string.format("mapping: %d runs (V %d, D %d, I %d, F %d, N %d, S %d, R %d), pool %d units, longest %d: %d bytes",
    #map_rows, kind_count.V or 0, kind_count.D or 0, kind_count.I or 0, kind_count.F or 0, kind_count.N or 0, kind_count.S or 0, kind_count.R or 0,
    map_pool.count, longest_map, map_bytes))
print(string.format("classes: %d runs: %d bytes", #props_rows, props_bytes))
print(string.format("nfc: %d class runs, %d decompositions, pool %d units, %d compositions: %d bytes",
    #ccc_rows, #decomp_rows, nfc_pool.count, #compose_rows, nfc_bytes))
print(string.format("full tables: %d bytes", map_bytes + props_bytes + nfc_bytes))
print(string.format("small list: %d ranges, %d code points: %d bytes", #small, small_cps, #small_rows * 4))
return 0
