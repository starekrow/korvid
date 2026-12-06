-- The case folding table for paths (core utf8.h, utf8_fold): Unicode's simple case folding,
-- the C and S lines of CaseFolding.txt (status F, full folding to several characters, and T,
-- Turkic, are left out). Writes modules/core/src/casefold.inl. Run it again when the file is
-- replaced by a newer Unicode's:
--
--   kormake exec modules/core/data/casefold.lua
--
-- core_tests reads CaseFolding.txt beside this script and checks the table against it,
-- version included, so a table made from another file fails there.
local here = (arg and arg[0] or ""):match("^(.*)/[^/]*$") or "."
local src = here .. "/CaseFolding.txt"
local out = here .. "/../src/casefold.inl"

local f = assert(io.open(src, "rb"))
local text = f:read("a")
f:close()
local version = text:match("^# CaseFolding%-([%d%.]+)%.txt")
assert(version, src .. ": no version line (# CaseFolding-X.Y.Z.txt)")

local pairs_ = {}
for line in text:gmatch("[^\n]+") do
    local from, status, to = line:match("^(%x+); ([CS]); (%x+);")
    if from then pairs_[#pairs_ + 1] = { tonumber(from, 16), tonumber(to, 16) } end
end
table.sort(pairs_, function(a, b) return a[1] < b[1] end)

local o = {}
o[#o + 1] = "// Made by modules/core/data/casefold.lua from CaseFolding-" .. version .. ".txt: do not edit."
o[#o + 1] = "// Unicode's simple case folding (statuses C and S), sorted by code point."
o[#o + 1] = string.format('constexpr const char* k_casefold_version = "%s";', version)
o[#o + 1] = string.format("constexpr u32 k_casefold_count = %d;", #pairs_)
o[#o + 1] = "constexpr u32 k_casefold[][2] = {"
local row = {}
for i, p in ipairs(pairs_) do
    row[#row + 1] = string.format("{0x%04X, 0x%04X}", p[1], p[2])
    if #row == 6 or i == #pairs_ then o[#o + 1] = "    " .. table.concat(row, ", ") .. ","; row = {} end
end
o[#o + 1] = "};"
local w = assert(io.open(out, "wb"))
w:write(table.concat(o, "\n"), "\n")
w:close()
print(string.format("%s: %d mappings from Unicode %s", out, #pairs_, version))
return 0
